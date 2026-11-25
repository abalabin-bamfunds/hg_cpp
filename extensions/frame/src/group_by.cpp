#include <hg/frame/frame.hpp>
#include <hg/frame/tsc.hpp>
#include <hg/graph.hpp>
#include <hg/library/operators.hpp>
#include <hg/node.hpp>
#include <hg/overload.hpp>
#include <hg/scalar/list/scalar.hpp>
#include <hg/time_series/tsb/details/wiring.hpp>

#include "mixed_expression.hpp"
#include "aggregation_execution.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <memory>
#include <memory_resource>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

namespace hg::operators {

operator_<auto(frame::TSF<SCHEMA>, List<symbol>) -> frame::GroupByExpression>
    group_by{"group_by", {"source", "keys"}};
operator_<OUT, auto(frame::GroupByExpression, TSB<AGGREGATIONS>) -> OUT> agg{"agg", {"group", "aggregations"}};

} // namespace hg::operators

namespace hg::frame {

operator_<OUT, auto(TS_T) -> OUT> count_non_null{"count_non_null", {"values"}};
void register_count_non_null_reductions();

} // namespace hg::frame

namespace hg::frame::details {
namespace {

using namespace hg::literals;

template <template <typename, auto...> typename Field>
using AGG_SOURCE_SCHEMA = SchemaVariableDeclaration<"FRAME_GROUP_AGG_SOURCE_SCHEMA">;
template <template <typename, auto...> typename Field>
using AGG_RESULT_SCHEMA = SchemaVariableDeclaration<"FRAME_GROUP_AGG_RESULT_SCHEMA">;
template <template <typename, auto...> typename Field>
using AGG_COLUMN_SCHEMA = BundleSchemaVariableDeclaration<"FRAME_GROUP_AGG_COLUMNS", Field>;
template <template <typename, auto...> typename Field>
using AGG_PARAMETER_SCHEMA = BundleSchemaVariableDeclaration<"FRAME_GROUP_AGG_PARAMETERS", Field>;

struct Group {
    row_id_t output_row{no_row};
    std::size_t row_count{};
    util::index<> modified;
};

struct GroupByDefinition {
    std::vector<GroupingColumn> keys;
    std::vector<AggregationOperandGroup> expressions;
    std::vector<AggregationFunctionAdapter> aggregations;
    std::vector<PublicationColumn> publication_columns;
    AggregationPublicationLayout publication_layout;
};

class GroupByState {
  public:
    explicit GroupByState(allocator memory) : memory_{memory} {}
    GroupByState(const GroupByState &) = delete;
    ~GroupByState() { clear(); }

    void clear() noexcept {
        auto &memory = memory_.memory_resource();
        kernels_.clear();
        inputs_.clear();
        rows_.release(occupied_, memory);
        occupied_.release(memory);
        for (auto entry : groups_)
            entry.value.modified.release(memory);
        groups_.release(memory);
        touched_.release(memory);
        initialized_ = false;
    }

    void evaluate(const In<TSF<AGG_SOURCE_SCHEMA>> &source, const GroupByDefinition &definition,
                  const In<TSB<AGG_COLUMN_SCHEMA>, all_valid> &columns,
                  const In<TSB<AGG_PARAMETER_SCHEMA>, all_valid> &parameters,
                  const Out<TSF<AGG_RESULT_SCHEMA>> &output, std::pmr::memory_resource &scratch) {
        auto reset = util::scope_exit{[&]() noexcept { clear(); }};
        const auto visible = source.extension_descriptor().rows;
        if (initialized_ && output.valid()) {
            apply_changes(source, definition, columns, parameters, visible, scratch);
        } else {
            clear();
            output.clear();
            initialize(source, definition, columns, parameters, visible, scratch);
        }
        publish(output, definition, visible, scratch);
        initialized_ = true;
        reset.release();
    }

  private:
    void initialize(const In<TSF<AGG_SOURCE_SCHEMA>> &source, const GroupByDefinition &definition,
                    const In<TSB<AGG_COLUMN_SCHEMA>, all_valid> &columns,
                    const In<TSB<AGG_PARAMETER_SCHEMA>, all_valid> &parameters, const RowSet &visible,
                    std::pmr::memory_resource &scratch) {
        auto inputs = std::vector<const AggregationInputCache *>{definition.aggregations.size()};
        for (const auto &operand : definition.expressions) {
            const auto &aggregation = definition.aggregations[operand.aggregations.front()];
            auto input = aggregation.create_input(operand.input_retention, memory_);
            for (const auto index : operand.aggregations)
                inputs[index] = input.get();
            inputs_.push_back(std::move(input));
        }
        for (auto index = std::size_t{}; index != definition.aggregations.size(); ++index)
            kernels_.push_back(definition.aggregations[index].create(memory_, inputs[index]));
        update_membership(source, definition, visible, scratch);
        update_expressions(definition, columns, parameters, visible, nullptr, false, scratch);
    }

    void apply_changes(const In<TSF<AGG_SOURCE_SCHEMA>> &source, const GroupByDefinition &definition,
                       const In<TSB<AGG_COLUMN_SCHEMA>, all_valid> &columns,
                       const In<TSB<AGG_PARAMETER_SCHEMA>, all_valid> &parameters, const RowSet &visible,
                       std::pmr::memory_resource &scratch) {
        remove_rows(source, scratch);

        auto changes = std::pmr::vector<RowChanges>{&scratch};
        for (const auto &key : definition.keys) {
            const auto input = source.input_data().item(static_cast<item_id_t>(key.field_index));
            changes.push_back(key.changes(input));
        }
        const auto additions = source.changes();
        const auto has_additions = additions.added != nullptr && additions.added->any();
        if (has_additions)
            changes.push_back({additions.added});
        auto membership = EvaluationRows{visible, &scratch};
        membership.select_changes(changes);
        if (!membership.ids.empty())
            update_membership(source, definition, membership.requested, scratch);

        update_expressions(definition, columns, parameters, visible, &additions, has_additions, scratch);
    }

    void update_expressions(const GroupByDefinition &definition,
                            const In<TSB<AGG_COLUMN_SCHEMA>, all_valid> &columns,
                            const In<TSB<AGG_PARAMETER_SCHEMA>, all_valid> &parameters, const RowSet &visible,
                            const RowChanges *additions, bool has_additions, std::pmr::memory_resource &scratch) {
        for (auto expression_index = std::size_t{}; expression_index != definition.expressions.size();
             ++expression_index) {
            const auto &operand = definition.expressions[expression_index];
            const auto &expression = *operand.expression;
            const auto parameter = parameters.input_data().item(static_cast<item_id_t>(expression_index));
            if (additions != nullptr) {
                const auto columns_modified = std::ranges::any_of(expression.columns, [&](const ColumnBinding &binding) {
                    return columns.item_updated(binding.field_index);
                });
                if (!parameter.modified() && !columns_modified && !has_additions)
                    continue;
            }
            auto prepared_columns = PreparedColumns{
                columns.input_data(), std::span{expression.columns}, &scratch};
            auto prepared_parameters = PreparedParameters{expression, parameter, scratch};
            auto requested = EvaluationRows{visible, &scratch};
            if (additions != nullptr && !parameter.modified()) {
                if (has_additions)
                    prepared_columns.changes.push_back({additions->added});
                requested.select_changes(prepared_columns.changes);
            }
            update_expression_group(operand, inputs_[expression_index].get(), prepared_columns, prepared_parameters,
                                    visible, requested.requested, scratch);
        }
    }

    void update_expression_group(const AggregationOperandGroup &operand, AggregationInputCache *input,
                                 const PreparedColumns &prepared_columns,
                                 const PreparedParameters &prepared_parameters, const RowSet &visible,
                                 const RowSet &requested, std::pmr::memory_resource &scratch) {
        const auto &expression = *operand.expression;
        if (!prepared_columns.views.empty() && prepared_columns.views.front().visible_rows() != visible)
            throw std::invalid_argument{"aggregation operands must share the source row selection"};
        auto group_ids = std::pmr::vector<std::uint32_t>{&scratch};
        expression.for_each_result_batch(
            prepared_columns.views, prepared_parameters.parameter_addresses, requested, scratch,
            [&](std::span<const row_id_t> ids, const ColumnBatch<> &values) {
                group_ids.clear();
                group_ids.reserve(ids.size());
                for (const auto id : ids) {
                    const auto group = rows_[id];
                    group_ids.push_back(group);
                    mark(group, operand.aggregations);
                }
                for (const auto aggregate : operand.aggregations)
                    kernels_[aggregate]->update(ids, group_ids, values);
                if (input != nullptr)
                    input->update(ids, values);
            });
    }

    void mark(std::uint32_t group, std::span<const std::size_t> aggregations) {
        auto &memory = memory_.memory_resource();
        auto &modified = groups_.value_at(group).modified;
        // The first bit marks this operand's disjoint recipient set as dirty.
        if (!modified.set(static_cast<std::uint32_t>(aggregations.front()), memory))
            return;
        touched_.set(group, memory);
        for (const auto aggregate : aggregations.subspan(1))
            modified.set(static_cast<std::uint32_t>(aggregate), memory);
    }

    void mark_all(std::uint32_t group) {
        auto &memory = memory_.memory_resource();
        touched_.set(group, memory);
        auto &modified = groups_.value_at(group).modified;
        for (auto aggregate = std::size_t{}; aggregate != kernels_.size(); ++aggregate)
            modified.set(static_cast<std::uint32_t>(aggregate), memory);
    }

    void remove_rows(const In<TSF<AGG_SOURCE_SCHEMA>> &source, std::pmr::memory_resource &scratch) {
        auto ids = std::pmr::vector<row_id_t>{&scratch};
        auto group_ids = std::pmr::vector<std::uint32_t>{&scratch};
        const auto remove = [&](row_id_t id) {
            const auto group = rows_[id];
            ids.push_back(id);
            group_ids.push_back(group);
            --groups_.value_at(group).row_count;
            mark_all(group);
        };
        source.for_each_removed(remove);
        // Reference sampling marks every surviving row modified. Remove old contributions before any
        // current IDs are used; this also handles swaps without overwriting cached entries.
        if (source.has_row_id_remapping())
            source.for_each_row_id_remapping([&](row_id_t old_id, row_id_t) { remove(old_id); });
        if (ids.empty())
            return;
        for (auto &kernel : kernels_)
            kernel->remove(ids, group_ids);
        for (auto &input : inputs_)
            if (input != nullptr)
                input->remove(ids);
        for (const auto id : ids) {
            rows_.erase_at(id, memory_.memory_resource());
            occupied_.reset(id);
        }
    }

    void update_membership(const In<TSF<AGG_SOURCE_SCHEMA>> &source, const GroupByDefinition &definition,
                           const RowSet &requested, std::pmr::memory_resource &scratch) {
        auto views = std::pmr::vector<ErasedColumnSeriesView>{&scratch};
        for (const auto &key : definition.keys)
            views.push_back(key.read(source.input_data().item(static_cast<item_id_t>(key.field_index))));

        auto moved = std::pmr::vector<row_id_t>{&scratch};
        auto previous_groups = std::pmr::vector<std::uint32_t>{&scratch};
        auto new_groups = std::pmr::vector<std::uint32_t>{&scratch};
        auto key = GroupKey{&memory_.memory_resource()};
        key.reserve(definition.keys.size());
        for_each_aligned_column_batch(
            views, requested, scratch,
            [&](std::span<const row_id_t> ids, std::span<const ColumnBatch<>> batches) {
                for (auto position = std::size_t{}; position != ids.size(); ++position) {
                    key.clear();
                    for (auto index = std::size_t{}; index != definition.keys.size(); ++index)
                        definition.keys[index].append(key, batches[index], position, memory_);
                    const auto lookup = std::span<const KeyValue>{key};
                    auto [group, inserted] = groups_.try_emplace(std::move(key), memory_.memory_resource());
                    const auto group_index = groups_.find_position(lookup);
                    if (inserted)
                        for (auto &kernel : kernels_)
                            kernel->add_group(group_index);
                    const auto id = ids[position];
                    if (occupied_.contains(id)) {
                        const auto previous = rows_[id];
                        if (previous == group_index)
                            continue;
                        --groups_.value_at(previous).row_count;
                        mark_all(previous);
                        moved.push_back(id);
                        previous_groups.push_back(previous);
                        new_groups.push_back(group_index);
                        rows_[id] = group_index;
                    } else {
                        rows_.emplace_at(id, memory_.memory_resource(), group_index);
                        occupied_.set(id, memory_.memory_resource());
                    }
                    ++group->row_count;
                    mark_all(group_index);
                }
            });
        if (!moved.empty())
            for (auto &kernel : kernels_)
                kernel->move(moved, previous_groups, new_groups);
    }

    void publish(const Out<TSF<AGG_RESULT_SCHEMA>> &output, const GroupByDefinition &definition,
                 const RowSet &visible, std::pmr::memory_resource &scratch) {
        if (!touched_.any())
            return;

        auto &memory = memory_.memory_resource();
        const auto key_count = definition.keys.size();
        constexpr auto batch_capacity = std::size_t{256};
        std::array<std::uint32_t, batch_capacity> batch_groups;
        auto batch_size = std::size_t{};
        auto surviving_groups = std::size_t{};
        std::array<row_id_t, batch_capacity> batch_rows;
        auto erase_row_count = std::size_t{};
        const auto erase_groups = [&] {
            if (erase_row_count != 0)
                output.erase_batch(std::span<const row_id_t>{batch_rows}.first(erase_row_count));
            for (auto position = std::size_t{}; position != batch_size; ++position) {
                const auto group_index = batch_groups[position];
                for (auto &kernel : kernels_)
                    kernel->erase_group(group_index);
                groups_.value_at(group_index).modified.release(memory);
                groups_.erase(groups_.key_at(group_index), memory);
                touched_.reset(group_index);
            }
            batch_size = 0;
            erase_row_count = 0;
        };
        for (const auto group_index : touched_) {
            const auto &group = groups_.value_at(group_index);
            if (group.row_count != 0) {
                ++surviving_groups;
                continue;
            }
            batch_groups[batch_size++] = group_index;
            if (group.output_row != no_row)
                batch_rows[erase_row_count++] = group.output_row;
            if (batch_size == batch_capacity)
                erase_groups();
        }
        erase_groups();
        if (surviving_groups == 0)
            return;

        const auto membership = AggregationRows{
            visible, this, [](const void *context, row_id_t id) {
                return static_cast<const GroupByState *>(context)->rows_[id];
            }, [](const void *context, std::uint32_t group) {
                return static_cast<const GroupByState *>(context)->groups_.value_at(group).row_count;
            }};
        const auto buffer_capacity = std::min(surviving_groups, batch_capacity);
        auto buffer = AggregationPublicationBuffer{definition.publication_columns, definition.publication_layout,
                                               buffer_capacity, scratch, memory_};

        const auto publish_updates = [&] {
            if (batch_size == 0)
                return;
            buffer.begin_batch(batch_size);
            for (auto position = std::size_t{}; position != batch_size; ++position) {
                const auto group_index = batch_groups[position];
                const auto &group = groups_.value_at(group_index);
                batch_rows[position] = group.output_row;
                for (const auto aggregate : group.modified) {
                    const auto field = key_count + aggregate;
                    buffer.add_position(field, position);
                    if (auto value = kernels_[aggregate]->result(group_index, membership))
                        buffer.store(field, position, *value);
                }
            }
            for (auto aggregate = std::size_t{}; aggregate != kernels_.size(); ++aggregate) {
                const auto field = key_count + aggregate;
                if (!buffer.positions(field).empty())
                    buffer.set_batch(field, batch_size);
            }
            if (!buffer.set_batches().empty())
                output.set_batch(buffer.set_batches(), std::span{batch_rows}.first(batch_size));
            for (auto position = std::size_t{}; position != batch_size; ++position)
                groups_.value_at(batch_groups[position]).modified.clear();
            batch_size = 0;
        };

        for (const auto group_index : touched_) {
            const auto &group = groups_.value_at(group_index);
            if (group.output_row == no_row)
                continue;
            batch_groups[batch_size++] = group_index;
            if (batch_size == batch_capacity)
                publish_updates();
        }
        publish_updates();

        const auto publish_additions = [&] {
            if (batch_size == 0)
                return;
            buffer.begin_batch(batch_size);
            for (auto position = std::size_t{}; position != batch_size; ++position) {
                const auto group_index = batch_groups[position];
                const auto &key = groups_.key_at(group_index);
                for (auto index = std::size_t{}; index != key.size(); ++index) {
                    std::visit([&](const auto &value) {
                        using Value = std::remove_cvref_t<decltype(value)>;
                        if constexpr (std::same_as<Value, ScalarValue<string>>)
                            buffer.store(index, position, Scalar<>::from(value));
                        else if constexpr (!std::same_as<Value, std::monostate>)
                            buffer.store(index, position, Scalar<>::from<Value>(value));
                    }, key[index]);
                }
                for (auto aggregate = std::size_t{}; aggregate != kernels_.size(); ++aggregate) {
                    if (auto value = kernels_[aggregate]->result(group_index, membership))
                        buffer.store(key_count + aggregate, position, *value);
                }
            }
            for (auto column = std::size_t{}; column != definition.publication_columns.size(); ++column)
                buffer.add_batch(column, batch_size);
            output.add_batch(buffer.add_batches(), std::span{batch_rows}.first(batch_size));
            for (auto position = std::size_t{}; position != batch_size; ++position) {
                auto &group = groups_.value_at(batch_groups[position]);
                group.output_row = batch_rows[position];
                group.modified.clear();
            }
            batch_size = 0;
        };

        for (const auto group_index : touched_) {
            const auto &group = groups_.value_at(group_index);
            if (group.output_row != no_row)
                continue;
            batch_groups[batch_size++] = group_index;
            if (batch_size == batch_capacity)
                publish_additions();
        }
        publish_additions();

        touched_.clear();
    }

    allocator memory_;
    bool initialized_{};
    util::hash_dictionary<GroupKey, Group, GroupKeyHash, GroupKeyEqual> groups_;
    util::sparse_bunch<std::uint32_t> rows_;
    util::index<> occupied_;
    util::index<> touched_;
    std::vector<std::unique_ptr<AggregationInputCache>> inputs_;
    std::vector<std::unique_ptr<AggregationState>> kernels_;
};

struct GroupByNode {
    In<TSF<AGG_SOURCE_SCHEMA>> source;
    Scalar<Opaque<GroupByDefinition>> definition;
    In<TSB<AGG_COLUMN_SCHEMA>, all_valid> columns;
    In<TSB<AGG_PARAMETER_SCHEMA>, all_valid> parameters;
    State<GroupByState *> state;
    Out<TSF<AGG_RESULT_SCHEMA>> output;

    void start(EvaluationContext *context) const {
        auto memory = context->runtime_graph().allocation();
        *state = memory.new_object<GroupByState>(memory);
    }
    void evaluate(EvaluationContext *context) const {
        auto scratch = ScratchResource{context->scratch()};
        (*state)->evaluate(source, *definition, columns, parameters, output, scratch);
    }
    void on_invalidation() const {
        (*state)->clear();
        output.invalidate();
    }
    void stop(EvaluationContext *context) const noexcept {
        context->runtime_graph().allocation().delete_object(*state);
        *state = nullptr;
    }
};

const auto group_by_node = node<GroupByNode>();

void validate_grouping(const Schema &schema, std::span<const util::symbol> names) {
    if (names.empty())
        throw WiringError{"frame::group_by requires at least one column"};

    for (auto index = std::size_t{}; index != names.size(); ++index) {
        const auto name = names[index];
        const auto *field = schema.find(name);
        if (field == nullptr)
            throw WiringError{"frame::group_by names an unknown column"};
        if (std::ranges::find(names.first(index), name) != names.begin() + index)
            throw WiringError{"frame::group_by contains a repeated column name"};
        const auto &type = *field->type;
        if (std::addressof(type) != std::addressof(cpp_scalar_type<i64>()) &&
            std::addressof(type) != std::addressof(cpp_scalar_type<date_t>()) &&
            std::addressof(type) != std::addressof(cpp_scalar_type<date_time_t>()) &&
            std::addressof(type) != std::addressof(cpp_scalar_type<string>()) &&
            std::addressof(type) != std::addressof(cpp_scalar_type<symbol>()))
            throw WiringError{"frame::group_by supports only i64, date_t, date_time_t, string, or symbol columns"};
    }
}

std::vector<util::symbol> read_keys(WiringPoint group) {
    const auto argument = bundle_argument(group, util::symbol{"keys"});
    if (!argument.is_scalar() ||
        std::addressof(argument.type()) != std::addressof(scalar_type_traits<List<symbol>>::type()))
        throw WiringError{"frame group key names are not a wiring-time List<symbol>"};
    const auto scalar = argument.scalar();
    const auto values = Scalar<List<symbol>>::from(scalar);
    auto names = std::vector<util::symbol>{};
    names.reserve(values.size());
    for (auto index = std::size_t{}; index != values.size(); ++index)
        names.push_back(values[index].value());
    return names;
}

WiringPoint read_source(WiringPoint group) {
    const auto argument = bundle_argument(group, util::symbol{"source"});
    if (!argument.is_time_series())
        throw WiringError{"frame group expression does not retain its source TSF"};
    return argument.time_series();
}

const Schema &infer_group_schema(WiringPoint group, std::span<const WiringArgument> aggregations,
                                 std::vector<BoundAggregation> &bound, std::vector<util::symbol> &keys) {
    const auto source = read_source(group);
    const auto &source_schema = resolved_frame_schema(source);
    keys = read_keys(group);
    validate_grouping(source_schema, keys);

    auto fields = std::vector<SchemaField>{};
    fields.reserve(keys.size() + aggregations.size());
    for (const auto name : keys)
        fields.push_back(*source_schema.find(name));

    auto output_names = keys;
    bound.reserve(aggregations.size());
    auto operand_cache = OperandCache{};
    operand_cache.reserve(aggregations.size());
    for (const auto &aggregation : aggregations) {
        if (!aggregation.name())
            throw WiringError{"frame::agg assignments must have names"};
        const auto name = *aggregation.name();
        if (std::ranges::find(output_names, name) != output_names.end())
            throw WiringError{"frame::agg contains a duplicate output name"};
        output_names.push_back(name);
        auto resolved = bind_aggregation(source, aggregation, operand_cache);
        fields.push_back({name, resolved.kernel.result_type, false});
        bound.push_back(std::move(resolved));
    }

    auto key_names = std::vector<std::string_view>{};
    key_names.reserve(keys.size());
    for (const auto name : keys)
        key_names.push_back(name.text());
    const auto value = ScalarValue<List<string>>{std::span<const std::string_view>{key_names}};
    return anonymous_schema(fields, make_schema_metadata({schema_metadata_entry("hg.frame.key", value)}));
}

WiringPoint materialize_aggregation(WiringPoint group, std::span<const WiringArgument> aggregations) {
    auto bound = std::vector<BoundAggregation>{};
    auto keys = std::vector<util::symbol>{};
    const auto &result_schema = infer_group_schema(group, aggregations, bound, keys);
    const auto source = read_source(group);
    const auto &source_schema = resolved_frame_schema(source);
    auto definition = GroupByDefinition{};
    for (const auto &field : result_schema.fields()) {
        const auto column = publication_column(*field.type);
        definition.publication_columns.push_back(column);
    }
    definition.publication_layout.compile(definition.publication_columns);
    for (const auto key : keys)
        definition.keys.push_back(grouping_column(source_schema, key));
    const auto [columns, parameters] = compile_aggregation_operands(bound, definition.expressions);
    for (const auto &aggregation : bound)
        definition.aggregations.push_back(aggregation.kernel);
    auto type_map = TypeMap{};
    type_map.set(hg::details::schema_variable_instance<AGG_SOURCE_SCHEMA>(), &source_schema);
    type_map.set(hg::details::schema_variable_instance<AGG_RESULT_SCHEMA>(), &result_schema);
    return group_by_node(type_map, wp<TSF<AGG_SOURCE_SCHEMA>>{source},
                         ScalarValue<Opaque<GroupByDefinition>>{std::move(definition)},
                         wp<TSB<AGG_COLUMN_SCHEMA>>{columns}, wp<TSB<AGG_PARAMETER_SCHEMA>>{parameters});
}

WiringPoint build_aggregation(wp<GroupByExpression> group, wp<TSB<operators::AGGREGATIONS>> aggregations) {
    auto bound = std::vector<BoundAggregation>{};
    auto keys = std::vector<util::symbol>{};
    const auto fields = bundle_arguments(aggregations);
    const auto &schema = infer_group_schema(group, fields, bound, keys);
    const auto &type = frame_series_type(schema, TimeSeriesGuarantee::ordinary);
    auto &wiring = WiringContext::current().wiring();
    auto output = wiring.create_wp(type, hg::details::make_wiring_arguments(group, aggregations));
    const auto builder = [](wp<GroupByExpression> group, wp<TSB<operators::AGGREGATIONS>> aggregations) {
        return materialize_aggregation(group, bundle_arguments(aggregations));
    };
    output.add_materialisation_option(type, 0.0,
        hg::details::make_graph_input_signature<decltype(builder)>(util::symbol{"materialisation"}),
        WiringMaterialisationBuilder{[builder](std::span<const WiringArgument> arguments) {
            return hg::details::invoke_graph_function(builder, arguments);
        }});
    return output;
}

RequirementResult require_frame_output(const WiringArguments &arguments) {
    const auto mapping = arguments.type_map().find(hg::details::resolver_variable<OUT>());
    if (mapping == nullptr)
        return accept;
    const auto *type = std::get_if<const Type *>(mapping);
    const auto *series = type == nullptr || *type == nullptr ? nullptr : dynamic_cast<const TimeSeriesType *>(*type);
    if (dynamic_cast<const FrameSeriesType *>(series) == nullptr)
        return reject("frame::agg requires a TSF output type");
    return accept;
}

} // namespace

} // namespace hg::frame::details

namespace hg::frame {
namespace {

using namespace hg::literals;

template <typename OP>
void add_aggregation_expression_overloads(OP &operation, const ScalarDispatch<AggregationFunctionAdapter> &kernels) {
    const auto bind = [&kernels](auto operand) -> wp<OUT> {
        const auto operation = ScalarValue<AggregationOperation>{&kernels};
        return wp<OUT>{bundle<AggregationExpression>("operation"_n = operation.view(), "operand"_n = operand)};
    };
    operation.overload(graph<OUT>([bind](Scalar<Expression> expression) { return bind(expression); }));
    operation.overload(graph<OUT>(
        [bind](wp<details::MIXED_SERIES_LEFT> expression) { return bind(expression); }));
}

const auto aggregation_expression_overloads = [] {
    add_aggregation_expression_overloads(operators::sum_, sum_aggregation_kernels());
    add_aggregation_expression_overloads(frame::count_non_null, count_non_null_aggregation_kernels());
    add_aggregation_expression_overloads(operators::len_, row_count_aggregation_kernels());
    add_aggregation_expression_overloads(operators::mean, mean_aggregation_kernels());
    add_aggregation_expression_overloads(operators::min_, min_aggregation_kernels());
    add_aggregation_expression_overloads(operators::max_, max_aggregation_kernels());
    register_count_non_null_reductions();
    return true;
}();

const auto group_by_graph = operators::group_by.overload(graph(
    "name"_n = "frame_group_by",
    [](wp<TSF<SCHEMA>> source, Scalar<List<symbol>> keys) -> wp<GroupByExpression> {
        auto names = std::vector<util::symbol>{};
        names.reserve(keys.size());
        for (auto index = std::size_t{}; index != keys.size(); ++index)
            names.push_back(keys[index].value());
        details::validate_grouping(details::resolved_frame_schema(source), names);

        return bundle<GroupByExpression>("source"_n = source, "keys"_n = keys);
    }));

const auto aggregate_expression = operators::agg.overload(graph<OUT>(
    "name"_n = "frame_agg",
    require = [](const WiringArguments &arguments) { return details::require_frame_output(arguments); },
    [](wp<GroupByExpression> group,
       wp<TSB<operators::AGGREGATIONS>, var_kwargs> aggregations) -> wp<OUT> {
        return wp<OUT>{details::build_aggregation(group, wp<TSB<operators::AGGREGATIONS>>{aggregations})};
    }));

} // namespace
} // namespace hg::frame
