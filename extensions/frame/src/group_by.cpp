#include <hg/frame/frame.hpp>
#include <hg/frame/tsc.hpp>
#include <hg/graph.hpp>
#include <hg/library/operators.hpp>
#include <hg/node.hpp>
#include <hg/overload.hpp>
#include <hg/scalar/list/scalar.hpp>
#include <hg/time_series/tsb/details/wiring.hpp>

#include "mixed_expression.hpp"
#include "expression_evaluation.hpp"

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

using GroupKey = std::pmr::vector<KeyValue>;

struct GroupKeyHash {
    std::size_t operator()(std::span<const KeyValue> key) const {
        auto hash = std::size_t{};
        for (const auto &cell : key)
            hash ^= key_value_hash(cell) + std::size_t{0x9e3779b9} + (hash << 6) + (hash >> 2);
        return hash;
    }
};

struct GroupKeyEqual {
    bool operator()(std::span<const KeyValue> left, std::span<const KeyValue> right) const {
        return key_values_equal(left, right);
    }
};

struct Group {
    row_id_t output_row{no_row};
    std::size_t row_count{};
    util::index<> modified;
};

struct GroupingColumn {
    std::size_t field_index{};
    ErasedColumnSeriesView (*read)(const TimeSeriesInputData &);
    RowChanges (*changes)(const TimeSeriesInputData &);
    void (*append)(GroupKey &, const ColumnBatch<> &, std::size_t, allocator);
};

struct AggregationOperandGroup {
    CompiledExpressionOwner expression;
    std::vector<std::size_t> aggregations;
};

using OperandIdentity = std::variant<const void *, const hg::details::WiringRecord *>;
using OperandCache = std::unordered_map<OperandIdentity, WiringPoint>;

struct PublicationColumn {
    std::size_t value_alignment{};
    std::size_t value_bits{};
    std::size_t byte_prefix{};
    std::size_t bit_prefix{};
    void (*store)(void *, std::size_t, Scalar<>, allocator &){};
    void (*construct_frame_batch)(FrameColumnBatch *, std::size_t, std::size_t, const void *,
                                  const std::uint8_t *, std::span<const std::size_t>){};
    void (*finalize)(void *, std::size_t, const std::uint8_t *, allocator &) noexcept{};
};

template <cell_type Cell> PublicationColumn publication_column() {
    using Traits = scalar_storage_traits<Cell>;
    using Stored = cell_stored_t<Cell>;
    auto finalize = static_cast<void (*)(void *, std::size_t, const std::uint8_t *, allocator &) noexcept>(nullptr);
    if constexpr (Traits::requires_finalization)
        finalize = [](void *values, std::size_t size, const std::uint8_t *validity, allocator &memory) noexcept {
            for (auto position = std::size_t{}; position != size; ++position)
                if ((validity[position / 8] & (std::uint8_t{1} << (position % 8))) != 0)
                    Traits::destroy(static_cast<Stored *>(values) + position, memory);
        };
    return {
        .value_alignment = alignof(Stored),
        .value_bits = packed_column_value<Cell> ? std::size_t{1} : sizeof(Stored) * 8,
        .store = [](void *values, std::size_t position, Scalar<> value, allocator &memory) {
            const auto typed = Scalar<Cell>::from(value);
            if constexpr (std::same_as<Cell, bool>) {
                auto *bits = static_cast<std::uint8_t *>(values);
                const auto mask = std::uint8_t{1} << (position % 8);
                if (typed.value())
                    bits[position / 8] |= mask;
                else
                    bits[position / 8] &= static_cast<std::uint8_t>(~mask);
            } else {
                auto *destination = static_cast<Stored *>(values) + position;
                const auto &source = *static_cast<const Stored *>(typed.data());
                if constexpr (requires { Traits::copy_construct(destination, source, memory); })
                    Traits::copy_construct(destination, source, memory);
                else
                    Traits::construct(destination, Traits::read(source), memory);
            }
        },
        .construct_frame_batch = [](FrameColumnBatch *destination, std::size_t column, std::size_t size,
                                    const void *values, const std::uint8_t *validity,
                                    std::span<const std::size_t> positions) {
            auto selected_positions = std::optional<std::span<const std::size_t>>{};
            if (positions.size() != size)
                selected_positions = positions;
            std::construct_at(destination, column,
                              ColumnBatch<Cell>{0, size, static_cast<typename ColumnValueTraits<Cell>::pointer>(values),
                                                0, ColumnBatchValidity::from_bitmap(validity, 0)},
                              selected_positions);
        },
        .finalize = finalize};
}

PublicationColumn publication_column(const Type &type) {
    return visit_cell_type(type, []<typename Cell>(std::type_identity<Cell>) { return publication_column<Cell>(); });
}

struct GroupByPublicationLayout {
    std::size_t position_counts{};
    std::size_t set_batches{};
    std::size_t add_batches{};
    std::size_t positions{};
    std::size_t value_byte_stride{};
    std::size_t value_bit_count{};
    std::size_t alignment{std::max({alignof(std::size_t), alignof(FrameColumnBatch), alignof(ColumnBatch<>)})};

    static std::size_t align_offset(std::size_t offset, std::size_t alignment) noexcept {
        return (offset + alignment - 1) & ~(alignment - 1);
    }

    template <typename T> static std::size_t add_array(std::size_t &size, std::size_t count) noexcept {
        size = align_offset(size, alignof(T));
        const auto offset = size;
        size += count * sizeof(T);
        return offset;
    }

    void compile(std::span<PublicationColumn> columns) noexcept {
        auto offset = std::size_t{};
        position_counts = add_array<std::size_t>(offset, columns.size());
        set_batches = add_array<FrameColumnBatch>(offset, columns.size());
        add_batches = add_array<ColumnBatch<>>(offset, columns.size());
        positions = align_offset(offset, alignof(std::size_t));

        for (auto &column : columns) {
            alignment = std::max(alignment, column.value_alignment);
            if (column.value_bits == 1) {
                column.bit_prefix = value_bit_count++;
                continue;
            }
            value_byte_stride = align_offset(value_byte_stride, column.value_alignment);
            column.byte_prefix = value_byte_stride;
            value_byte_stride += column.value_bits / 8;
        }
        value_byte_stride = align_offset(value_byte_stride, alignment);
        for (auto &column : columns)
            if (column.value_bits == 1)
                column.byte_prefix = value_byte_stride;
    }
};

struct GroupByDefinition {
    std::vector<GroupingColumn> keys;
    std::vector<AggregationOperandGroup> expressions;
    std::vector<AggregationFunctionAdapter> aggregations;
    std::vector<PublicationColumn> publication_columns;
    GroupByPublicationLayout publication_layout;
};

class GroupByPublicationBuffer {
  public:
    GroupByPublicationBuffer(std::span<const PublicationColumn> columns, const GroupByPublicationLayout &layout,
                             std::size_t capacity, std::pmr::memory_resource &scratch, allocator memory)
        : columns_{columns}, layout_{layout}, capacity_{capacity}, scratch_{scratch}, memory_{memory} {
        if (columns_.empty())
            return;

        validity_bytes_ = (capacity_ + 7) / 8;
        const auto position_bytes = columns_.size() * capacity_ * sizeof(std::size_t);
        const auto validity_offset = layout_.positions + position_bytes;
        const auto values_offset = GroupByPublicationLayout::align_offset(
            validity_offset + columns_.size() * validity_bytes_, layout_.alignment);
        const auto value_bytes = layout_.value_byte_stride * capacity_ + layout_.value_bit_count * validity_bytes_;
        storage_size_ = values_offset + value_bytes;
        storage_ = static_cast<std::byte *>(scratch_.allocate(storage_size_, layout_.alignment));
        position_counts_ = reinterpret_cast<std::size_t *>(storage_ + layout_.position_counts);
        set_batches_ = reinterpret_cast<FrameColumnBatch *>(storage_ + layout_.set_batches);
        add_batches_ = reinterpret_cast<ColumnBatch<> *>(storage_ + layout_.add_batches);
        positions_ = reinterpret_cast<std::size_t *>(storage_ + layout_.positions);
        validity_ = reinterpret_cast<std::uint8_t *>(storage_ + validity_offset);
        values_ = storage_ + values_offset;

        const auto validity_size = columns_.size() * validity_bytes_;
        std::uninitialized_value_construct_n(validity_, validity_size);
        if (layout_.value_bit_count != 0)
            std::uninitialized_value_construct_n(
                reinterpret_cast<std::uint8_t *>(values_ + layout_.value_byte_stride * capacity_),
                layout_.value_bit_count * validity_bytes_);
    }

    GroupByPublicationBuffer(const GroupByPublicationBuffer &) = delete;
    GroupByPublicationBuffer &operator=(const GroupByPublicationBuffer &) = delete;

    ~GroupByPublicationBuffer() {
        finish_batch(false);
        clear_batch_descriptors();
        if (storage_ != nullptr)
            scratch_.deallocate(storage_, storage_size_, layout_.alignment);
    }

    void begin_batch(std::size_t size) noexcept {
        finish_batch(true);
        clear_batch_descriptors();
        for (auto column = std::size_t{}; column != columns_.size(); ++column)
            std::construct_at(position_counts_ + column, std::size_t{});
        active_size_ = size;
    }

    void store(std::size_t column, std::size_t position, Scalar<> value) {
        columns_[column].store(values(column), position, value, memory_);
        validity(column)[position / 8] |= std::uint8_t{1} << (position % 8);
    }

    void add_position(std::size_t column, std::size_t position) noexcept {
        std::construct_at(positions_ + column * capacity_ + position_counts_[column]++, position);
    }

    std::span<const std::size_t> positions(std::size_t column) const noexcept {
        return {positions_ + column * capacity_, position_counts_[column]};
    }

    ColumnBatch<> batch(std::size_t column, std::size_t size) const noexcept {
        return {0, size, values(column), 0, columns_[column].value_bits,
                ColumnBatchValidity::from_bitmap(validity(column), 0)};
    }

    void add_batch(std::size_t column, std::size_t size) {
        std::construct_at(add_batches_ + add_batch_count_, batch(column, size));
        ++add_batch_count_;
    }

    void set_batch(std::size_t column, std::size_t size) {
        columns_[column].construct_frame_batch(set_batches_ + set_batch_count_, column, size, values(column),
                                               validity(column), positions(column));
        ++set_batch_count_;
    }

    std::span<const FrameColumnBatch> set_batches() const noexcept {
        return {set_batches_, set_batch_count_};
    }

    std::span<const ColumnBatch<>> add_batches() const noexcept {
        return {add_batches_, add_batch_count_};
    }

  private:
    void finish_batch(bool reset) noexcept {
        if (active_size_ == 0)
            return;
        const auto bytes = (active_size_ + 7) / 8;
        for (auto column = std::size_t{}; column != columns_.size(); ++column) {
            if (columns_[column].finalize != nullptr)
                columns_[column].finalize(values(column), active_size_, validity(column), memory_);
            if (reset) {
                std::ranges::fill_n(validity(column), bytes, std::uint8_t{});
                if (columns_[column].value_bits == 1)
                    std::ranges::fill_n(static_cast<std::byte *>(values(column)), bytes, std::byte{});
            }
        }
        active_size_ = 0;
    }

    void clear_batch_descriptors() noexcept {
        if (set_batch_count_ != 0)
            std::destroy_n(set_batches_, set_batch_count_);
        if (add_batch_count_ != 0)
            std::destroy_n(add_batches_, add_batch_count_);
        set_batch_count_ = 0;
        add_batch_count_ = 0;
    }

    void *values(std::size_t column) noexcept {
        const auto &layout = columns_[column];
        return values_ + layout.byte_prefix * capacity_ + layout.bit_prefix * validity_bytes_;
    }
    const void *values(std::size_t column) const noexcept {
        const auto &layout = columns_[column];
        return values_ + layout.byte_prefix * capacity_ + layout.bit_prefix * validity_bytes_;
    }
    std::uint8_t *validity(std::size_t column) noexcept {
        return validity_ + column * validity_bytes_;
    }
    const std::uint8_t *validity(std::size_t column) const noexcept {
        return validity_ + column * validity_bytes_;
    }

    std::span<const PublicationColumn> columns_;
    const GroupByPublicationLayout &layout_;
    std::size_t capacity_{};
    std::size_t active_size_{};
    std::pmr::memory_resource &scratch_;
    allocator memory_;
    std::size_t storage_size_{};
    std::size_t validity_bytes_{};
    std::byte *storage_{};
    std::byte *values_{};
    std::uint8_t *validity_{};
    std::size_t *positions_{};
    std::size_t *position_counts_{};
    FrameColumnBatch *set_batches_{};
    ColumnBatch<> *add_batches_{};
    std::size_t set_batch_count_{};
    std::size_t add_batch_count_{};
};

class GroupByState {
  public:
    explicit GroupByState(allocator memory) : memory_{memory} {}
    GroupByState(const GroupByState &) = delete;
    ~GroupByState() { clear(); }

    void clear() noexcept {
        auto &memory = memory_.memory_resource();
        kernels_.clear();
        rows_.release(occupied_, memory);
        occupied_.release(memory);
        for (auto entry : groups_)
            entry.value.modified.release(memory);
        groups_.release(memory);
        touched_.release(memory);
    }

    void evaluate(const In<TSF<AGG_SOURCE_SCHEMA>> &source, const GroupByDefinition &definition,
                  const In<TSB<AGG_COLUMN_SCHEMA>, all_valid> &columns,
                  const In<TSB<AGG_PARAMETER_SCHEMA>, all_valid> &parameters,
                  const Out<TSF<AGG_RESULT_SCHEMA>> &output, std::pmr::memory_resource &scratch) {
        const auto visible = source.extension_descriptor().rows;
        if (output.valid()) {
            apply_changes(source, definition, columns, parameters, visible, scratch);
        } else {
            output.clear();
            initialize(source, definition, columns, parameters, visible, scratch);
        }
        publish(output, definition, visible, scratch);
    }

  private:
    void initialize(const In<TSF<AGG_SOURCE_SCHEMA>> &source, const GroupByDefinition &definition,
                    const In<TSB<AGG_COLUMN_SCHEMA>, all_valid> &columns,
                    const In<TSB<AGG_PARAMETER_SCHEMA>, all_valid> &parameters, const RowSet &visible,
                    std::pmr::memory_resource &scratch) {
        for (const auto &aggregation : definition.aggregations)
            kernels_.push_back(aggregation.create(memory_));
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
            update_expression_group(operand, prepared_columns, prepared_parameters,
                                    visible, requested.requested, scratch);
        }
    }

    void update_expression_group(const AggregationOperandGroup &operand, const PreparedColumns &prepared_columns,
                                 const PreparedParameters &prepared_parameters, const RowSet &visible,
                                 const RowSet &requested, std::pmr::memory_resource &scratch) {
        const auto &expression = *operand.expression;
        if (prepared_columns.views.front().visible_rows() != visible)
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
        auto buffer = GroupByPublicationBuffer{definition.publication_columns, definition.publication_layout,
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
    util::hash_dictionary<GroupKey, Group, GroupKeyHash, GroupKeyEqual> groups_;
    util::sparse_bunch<std::uint32_t> rows_;
    util::index<> occupied_;
    util::index<> touched_;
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

const Schema &resolved_frame_schema(WiringPoint source) {
    const auto *frame_type = dynamic_cast<const FrameSeriesType *>(std::addressof(source.type().dereferenced_type()));
    if (frame_type == nullptr)
        throw WiringError{"frame::group_by requires a TSF input"};
    const auto *schema = dynamic_cast<const Schema *>(std::addressof(frame_type->schema_type()));
    if (schema == nullptr || !schema->is_resolved())
        throw WiringError{"frame::group_by requires a resolved source schema"};
    return *schema;
}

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
            std::addressof(type) != std::addressof(cpp_scalar_type<string>()) &&
            std::addressof(type) != std::addressof(cpp_scalar_type<symbol>()))
            throw WiringError{"frame::group_by supports only i64, string, or symbol columns"};
    }
}

WiringArgument bundle_argument(WiringPoint bundle, util::symbol name) {
    const auto &type = static_cast<const TimeSeriesBundleType &>(bundle.type().dereferenced_type());
    const auto index = type.find_item_index(name);
    if (!index)
        throw WiringError{"frame group expression is missing a required field"};
    return hg::details::time_series_bundle_argument(bundle, *index);
}

std::vector<WiringArgument> bundle_arguments(WiringPoint bundle) {
    const auto &type = static_cast<const TimeSeriesBundleType &>(bundle.type().dereferenced_type());
    auto arguments = std::vector<WiringArgument>{};
    arguments.reserve(type.item_count());
    for (auto index = std::size_t{}; index != type.item_count(); ++index) {
        auto argument = hg::details::time_series_bundle_argument(bundle, index);
        argument.set_name(type.item_name(index));
        arguments.push_back(std::move(argument));
    }
    return arguments;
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

struct BoundAggregation {
    WiringPoint operand;
    AggregationFunctionAdapter kernel;
};

BoundAggregation bind_aggregation(WiringPoint source, const WiringArgument &descriptor, OperandCache &operand_cache) {
    if (!descriptor.is_time_series() || !AggregationExpression::type().accepts(descriptor.time_series().type()))
        throw WiringError{"frame::agg requires aggregation expressions"};
    const auto point = descriptor.time_series();
    const auto operation = bundle_argument(point, util::symbol{"operation"});
    if (!operation.is_scalar() || &operation.type() != &scalar_type_traits<AggregationOperation>::type())
        throw WiringError{"aggregation operation must be available during wiring"};
    const auto operation_value = operation.scalar();
    const auto &kernels = *Scalar<AggregationOperation>::from(operation_value).value();
    const auto argument = bundle_argument(point, util::symbol{"operand"});
    const auto typed_source = wp<TSF<AGG_SOURCE_SCHEMA>>{source};
    const auto operand = [&]() -> WiringPoint {
        if (argument.is_scalar() && &argument.type() == &scalar_type_traits<Expression>::type()) {
            const auto scalar = argument.scalar();
            const auto expression = Scalar<Expression>::from(scalar).value();
            const auto identity = OperandIdentity{expression.identity()};
            if (const auto found = operand_cache.find(identity); found != operand_cache.end())
                return found->second;
            auto bound = bind_expression(typed_source, expression);
            operand_cache.emplace(identity, bound);
            return bound;
        }
        if (argument.is_time_series() && is_mixed_expression_bundle_type(argument.time_series().type())) {
            const auto mixed = argument.time_series();
            const auto *identity = mixed.record()->source_identity();
            const auto key = OperandIdentity{identity};
            if (const auto found = operand_cache.find(key); found != operand_cache.end())
                return found->second;
            auto bound = bind_expression(typed_source, wp<>{mixed});
            operand_cache.emplace(key, bound);
            return bound;
        }
        throw WiringError{"aggregation requires a wiring-time Expression or a mixed column expression"};
    }();
    const auto &cell = static_cast<const ColumnSeriesType &>(operand.type().dereferenced_type()).cell_type();
    const auto *kernel = kernels.find(cell);
    if (kernel == nullptr)
        throw WiringError{"aggregation has no kernel for its operand cell type"};
    return {operand, *kernel};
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

GroupingColumn grouping_column(const Schema &schema, util::symbol name) {
    const auto *field = schema.find(name);
    const auto index = static_cast<std::size_t>(field - schema.fields().data());
    return visit_cell_type(static_cast<const ScalarType &>(*field->type),
        [&]<typename Cell>(std::type_identity<Cell>) -> GroupingColumn {
            if constexpr (std::same_as<Cell, i64> || std::same_as<Cell, string> || std::same_as<Cell, symbol>) {
                return {
                    index,
                    [](const TimeSeriesInputData &data) {
                        return ErasedColumnSeriesView{In<TSC<Cell>>{data}.extension_descriptor().storage};
                    },
                    [](const TimeSeriesInputData &data) { return In<TSC<Cell>>{data}.changes(); },
                    [](GroupKey &key, const ColumnBatch<> &batch, std::size_t position, allocator memory) {
                        if (!batch.is_valid(position)) {
                            key.emplace_back();
                            return;
                        }
                        const auto &value = static_cast<const cell_stored_t<Cell> *>(batch.values)[position];
                        if constexpr (std::same_as<Cell, string>)
                            key.emplace_back(ScalarValue<string>{Scalar<string>::from(value), memory});
                        else
                            key.emplace_back(scalar_storage_traits<Cell>::read(value));
                    }};
            } else {
                throw WiringError{"unsupported grouping cell type"};
            }
        });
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
    auto column_arguments = std::vector<WiringArgument>{};
    auto parameter_arguments = std::vector<WiringArgument>{};
    auto expression_groups = std::unordered_map<const void *, std::size_t>{};
    expression_groups.reserve(bound.size());
    for (auto index = std::size_t{}; index != bound.size(); ++index) {
        const auto *identity = bound[index].operand.record()->source_identity();
        auto expression_index = definition.expressions.size();
        const auto found = expression_groups.find(identity);
        if (found != expression_groups.end()) {
            expression_index = found->second;
        } else {
            expression_groups.emplace(identity, expression_index);
        }
        if (expression_index == definition.expressions.size()) {
            auto inputs = compile_column_expression(bound[index].operand, column_arguments.size());
            definition.expressions.push_back({inputs.expression.view().value(), {}});
            for (auto column : bundle_arguments(inputs.columns)) {
                column.set_name(util::symbol{"c" + std::to_string(column_arguments.size())});
                column_arguments.push_back(std::move(column));
            }
            parameter_arguments.emplace_back(util::symbol{"p" + std::to_string(expression_index)},
                                             inputs.parameters);
        }
        definition.expressions[expression_index].aggregations.push_back(index);
        definition.aggregations.push_back(bound[index].kernel);
    }
    const auto columns = bundle(std::span<const WiringArgument>{column_arguments});
    const auto parameters = bundle(std::span<const WiringArgument>{parameter_arguments});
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
