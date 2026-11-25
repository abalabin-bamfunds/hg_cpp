#include <hg/frame/pivot.hpp>
#include <hg/graph.hpp>
#include <hg/node.hpp>
#include <hg/overload.hpp>
#include <hg/scalar/bundle/scalar_type.hpp>
#include <hg/scalar/dict/scalar_type.hpp>
#include <hg/util/runtime_bunch.hpp>

#include "mixed_expression.hpp"
#include "aggregation_execution.hpp"

namespace hg::operators {
operator_<OUT, auto(frame::TSF<SCHEMA>, Opaque<frame::PivotConfiguration>, TSB<AGGREGATIONS>) -> OUT>
    pivot{"pivot", {"source", "configuration", "measures"}};
}

namespace hg::frame {

ScalarValue<> category_key(const ScalarType &type, const std::optional<Scalar<>> &value) {
    return visit_cell_type(type, [&]<typename T>(std::type_identity<T>) -> ScalarValue<> {
        if constexpr (std::same_as<T, i64> || std::same_as<T, date_t> || std::same_as<T, date_time_t> ||
                      std::same_as<T, string> || std::same_as<T, symbol>) {
            if (value)
                return ScalarValue<>{category_key<T>(Scalar<T>::from(*value).value())};
            return ScalarValue<>{category_key<T>(std::nullopt)};
        } else {
            throw std::invalid_argument{"pivot categories require i64, date_t, date_time_t, string, or symbol cells"};
        }
    });
}

ScalarValue<> category_key(const ScalarType &type, const std::optional<Scalar<>> &value, allocator memory) {
    return visit_cell_type(type, [&]<typename T>(std::type_identity<T>) -> ScalarValue<> {
        if constexpr (std::same_as<T, i64> || std::same_as<T, date_t> || std::same_as<T, date_time_t> ||
                      std::same_as<T, string> || std::same_as<T, symbol>) {
            using Category = NullableCategory<T>;
            if (value)
                return ScalarValue<>{bundle<Category::template Schema>(memory, Scalar<T>::from(*value))};
            return ScalarValue<>{bundle<Category::template Schema>(memory)};
        } else {
            throw std::invalid_argument{"pivot categories require i64, date_t, date_time_t, string, or symbol cells"};
        }
    });
}

namespace details {
namespace {
using namespace hg::literals;

template <template <typename, auto...> typename Field>
using PIVOT_SOURCE = SchemaVariableDeclaration<"FRAME_PIVOT_SOURCE">;
template <template <typename, auto...> typename Field>
using PIVOT_RESULT = SchemaVariableDeclaration<"FRAME_PIVOT_RESULT">;
template <template <typename, auto...> typename Field>
using PIVOT_COLUMNS = BundleSchemaVariableDeclaration<"FRAME_PIVOT_COLUMNS", Field>;
template <template <typename, auto...> typename Field>
using PIVOT_PARAMETERS = BundleSchemaVariableDeclaration<"FRAME_PIVOT_PARAMETERS", Field>;

void append_key(GroupKey &key, const KeyValue &cell, allocator memory) {
    std::visit([&](const auto &value) {
        using T = std::remove_cvref_t<decltype(value)>;
        if constexpr (std::same_as<T, ScalarValue<string>>)
            key.emplace_back(ScalarValue<string>{value.view(), memory});
        else
            key.emplace_back(value);
    }, cell);
}

std::optional<Scalar<>> key_scalar(const KeyValue &cell) {
    return std::visit([](const auto &value) -> std::optional<Scalar<>> {
        using T = std::remove_cvref_t<decltype(value)>;
        if constexpr (std::same_as<T, std::monostate>)
            return std::nullopt;
        else if constexpr (std::same_as<T, ScalarValue<string>>)
            return Scalar<>::from(value);
        else
            return Scalar<>::from<T>(value);
    }, cell);
}

const ScalarType &category_type(const ScalarType &type) {
    return visit_cell_type(type, []<typename T>(std::type_identity<T>) -> const ScalarType & {
        if constexpr (std::same_as<T, i64> || std::same_as<T, date_t> || std::same_as<T, date_time_t> ||
                      std::same_as<T, string> || std::same_as<T, symbol>)
            return cpp_scalar_type<Bundle<NullableCategory<T>::template Schema>>();
        else
            throw WiringError{"pivot axes require i64, date_t, date_time_t, string, or symbol columns"};
    });
}

// Horizontal measures map each output cell to one source row.
template <cell_type T> class PivotValue {
  public:
    static constexpr auto input_retention = AggregationInputRetention::values;

    PivotValue(allocator memory, AggregationInput<T> input) : memory_{memory}, input_{input} {}
    ~PivotValue() {
        auto &memory = memory_.memory_resource();
        groups_.release(group_ids_, memory);
        group_ids_.release(memory);
    }
    void add_group(std::uint32_t group) {
        groups_.emplace_at(group, memory_.memory_resource(), no_row);
        group_ids_.set(group, memory_.memory_resource());
    }
    void erase_group(std::uint32_t group) {
        groups_.erase_at(group, memory_.memory_resource());
        group_ids_.reset(group);
    }
    void remove(std::span<const row_id_t>, std::span<const std::uint32_t> groups) {
        for (const auto group : groups)
            groups_[group] = no_row;
    }
    void move(std::span<const row_id_t> rows, std::span<const std::uint32_t> previous,
              std::span<const std::uint32_t> groups) {
        for (auto index = std::size_t{}; index != rows.size(); ++index) {
            groups_[previous[index]] = no_row;
            groups_[groups[index]] = rows[index];
        }
    }
    void update(std::span<const row_id_t> rows, std::span<const std::uint32_t> groups, const ColumnBatch<T> &) {
        for (auto index = std::size_t{}; index != rows.size(); ++index)
            groups_[groups[index]] = rows[index];
    }
    std::optional<cell_value_t<T>> result(std::uint32_t group, const AggregationRows &) const {
        const auto row = groups_[group];
        if (row == no_row || !input_.is_valid(row))
            return std::nullopt;
        return input_.value(row);
    }

  private:
    allocator memory_;
    AggregationInput<T> input_;
    util::sparse_bunch<row_id_t> groups_;
    util::index<> group_ids_;
};

BoundAggregation bind_measure(WiringPoint source, const WiringArgument &argument, bool grouped, OperandCache &cache) {
    if (argument.is_time_series() && AggregationExpression::type().accepts(argument.time_series().type()))
        return bind_aggregation(source, argument, cache);
    if (grouped)
        throw WiringError{"grouped pivot measures require aggregate expressions"};
    const auto operand = bind_aggregation_operand(source, argument, cache);
    const auto &type = aggregation_operand_type(operand);
    return visit_cell_type(type, [&]<typename T>(std::type_identity<T>) -> BoundAggregation {
        using Factory = AggregationFunctionAdapterFactory<T, T, PivotValue<T>>;
        return {operand, {&type, PivotValue<T>::input_retention, &Factory::create_input, &Factory::create}};
    });
}

void validate_axes(const Schema &schema, std::span<const util::symbol> axes) {
    for (auto index = std::size_t{}; index != axes.size(); ++index) {
        const auto *field = schema.find(axes[index]);
        if (field == nullptr)
            throw WiringError{"pivot names an unknown axis column '" + std::string{axes[index].text()} + "'"};
        if (std::ranges::find(axes.first(index), axes[index]) != axes.begin() + index)
            throw WiringError{"pivot repeats an axis column '" + std::string{axes[index].text()} + "'"};
        const auto *scalar = type_cast<ScalarType>(field->type);
        if (scalar == nullptr || (scalar != &cpp_scalar_type<i64>() && scalar != &cpp_scalar_type<date_t>() &&
                                  scalar != &cpp_scalar_type<date_time_t>() &&
                                  scalar != &cpp_scalar_type<string>() && scalar != &cpp_scalar_type<symbol>()))
            throw WiringError{"pivot axes require top-level i64, date_t, date_time_t, string, or symbol columns: '" +
                              std::string{axes[index].text()} + "'"};
    }
}

void validate_levels(std::span<const std::size_t> levels, std::size_t depth, std::string_view name) {
    if (levels.empty())
        throw WiringError{"pivot requires at least one selected level for '" + std::string{name} + "'"};
    for (auto index = std::size_t{}; index != levels.size(); ++index) {
        if (levels[index] > depth)
            throw WiringError{"pivot level exceeds its axis count: " + std::to_string(levels[index]) +
                              " for '" + std::string{name} + "' with " + std::to_string(depth) + " axes"};
        if (std::ranges::find(levels.first(index), levels[index]) != levels.begin() + index)
            throw WiringError{"pivot repeats a selected level: " + std::to_string(levels[index]) +
                              " for '" + std::string{name} + "'"};
    }
}

bool selected(std::span<const std::size_t> levels, std::size_t depth) {
    return std::ranges::find(levels, depth) != levels.end();
}

struct PivotAxis {
    GroupingColumn column;
    const ScalarType *type{};
};
struct PivotHierarchyDefinition {
    std::size_t output_field{};
    std::vector<std::size_t> axes;
    std::vector<std::size_t> levels;
    std::vector<std::size_t> measures;
    std::vector<util::symbol> measure_names;
    std::size_t category_offset{};
    std::size_t depth{};
};
struct PivotStateDefinition {
    std::size_t row_level{};
    std::size_t hierarchy{};
    std::size_t column_level{};
    std::vector<std::size_t> measures;
};
struct PivotMeasureTarget { std::size_t state; std::size_t kernel; };
struct PivotDefinition {
    bool grouped{};
    const Schema *result_schema{};
    std::vector<PivotAxis> axes;
    std::vector<std::size_t> row_axes;
    std::vector<std::size_t> row_levels;
    std::vector<std::size_t> projection;
    std::vector<util::symbol> computed_names;
    std::vector<PivotHierarchyDefinition> hierarchies;
    std::vector<PivotStateDefinition> states;
    std::vector<AggregationFunctionAdapter> measures;
    std::vector<PublicationColumn> publication_columns;
    std::vector<AggregationPublicationLayout> publication_layouts;
    std::vector<PublicationColumn> row_columns;
    AggregationPublicationLayout row_layout;
    std::vector<AggregationOperandGroup> expressions;
    std::vector<std::vector<PivotMeasureTarget>> targets;
    std::vector<util::symbol> fixed_measure_names;
    std::vector<std::size_t> fixed_measure_fields;
    std::size_t category_count{};
};

const ScalarType &hierarchy_schema(const PivotHierarchyDefinition &hierarchy, const PivotDefinition &definition,
                                  std::size_t depth, const ScalarType &measures) {
    if (depth == hierarchy.axes.size())
        return measures;
    auto fields = std::vector<SchemaField>{};
    if (selected(hierarchy.levels, depth))
        fields.push_back({util::symbol{"totals"}, &measures, false});
    if (depth < hierarchy.depth) {
        const auto &child = hierarchy_schema(hierarchy, definition, depth + 1, measures);
        const auto &key = category_type(*definition.axes[hierarchy.axes[depth]].type);
        fields.push_back({util::symbol{"children"}, &dict_scalar_type(key, child), false});
    }
    return hierarchical_scalar_type(anonymous_schema(fields));
}

struct PivotWiring {
    PivotDefinition definition;
    std::vector<BoundAggregation> bound;
};

PivotWiring resolve_pivot(WiringPoint source, const PivotConfiguration &configuration,
                         std::span<const WiringArgument> measures) {
    const auto &schema = resolved_frame_schema(source);
    auto result = PivotWiring{};
    auto &definition = result.definition;
    definition.grouped = configuration.rows.has_value();
    auto cache = OperandCache{};
    for (const auto &measure : measures)
        result.bound.push_back(bind_measure(source, measure, definition.grouped, cache));
    for (const auto &bound : result.bound) {
        definition.measures.push_back(bound.kernel);
        auto column = publication_column(*bound.kernel.result_type);
        auto layout = AggregationPublicationLayout{};
        layout.compile(std::span{&column, 1});
        definition.publication_columns.push_back(column);
        definition.publication_layouts.push_back(layout);
    }
    definition.targets.resize(measures.size());
    auto fields = std::vector<SchemaField>{};
    auto key_names = std::vector<std::string_view>{};
    const auto append_field = [&](SchemaField field) {
        if (std::ranges::find(fields, field.name, &SchemaField::name) != fields.end())
            throw WiringError{"pivot contains a duplicate output name '" + std::string{field.name.text()} + "'"};
        fields.push_back(field);
    };
    const auto axis_index = [&](util::symbol name) {
        const auto column = grouping_column(schema, name);
        for (auto index = std::size_t{}; index != definition.axes.size(); ++index)
            if (definition.axes[index].column.field_index == column.field_index)
                return index;
        definition.axes.push_back({column, static_cast<const ScalarType *>(schema.find(name)->type)});
        return definition.axes.size() - 1;
    };
    if (configuration.rows) {
        const auto &rows = *configuration.rows;
        validate_axes(schema, rows.axes);
        validate_levels(rows.levels, rows.axes.size(), rows.level_column.text());
        if (rows.level_column.text().empty())
            throw WiringError{"grouped pivot requires a named integer level column"};
        append_field({rows.level_column, &cpp_scalar_type<i64>(), false});
        key_names.push_back(rows.level_column.text());
        const auto depth = *std::ranges::max_element(rows.levels);
        for (auto index = std::size_t{}; index != rows.axes.size(); ++index) {
            const auto axis = rows.axes[index];
            append_field(*schema.find(axis));
            definition.row_axes.push_back(index < depth ? axis_index(axis) : util::occupancy_index::npos);
            key_names.push_back(axis.text());
        }
        definition.row_levels = rows.levels;
        for (const auto fixed : configuration.fixed_columns)
            if (std::ranges::find(rows.axes, fixed) == rows.axes.end())
                throw WiringError{"grouped pivot fixed columns must be grouping axes or explicit aggregates: '" +
                                  std::string{fixed.text()} + "'"};
    } else {
        definition.row_levels.push_back(0);
        if (const auto *metadata = schema.metadata().find("hg.frame.key")) {
            const auto names = Scalar<List<string>>::from(metadata->runtime_type(), metadata->data());
            for (auto index = std::size_t{}; index != names.size(); ++index) {
                const auto name = util::symbol{names[index].value()};
                append_field(*schema.find(name));
                key_names.push_back(name.text());
            }
        }
        for (const auto fixed : configuration.fixed_columns) {
            const auto *field = schema.find(fixed);
            if (field == nullptr)
                throw WiringError{"pivot names an unknown fixed column '" + std::string{fixed.text()} + "'"};
            if (std::ranges::find(fields, fixed, &SchemaField::name) == fields.end())
                append_field(*field);
        }
        for (const auto &field : fields)
            definition.projection.push_back(static_cast<std::size_t>(schema.find(field.name) - schema.fields().data()));
    }
    if (configuration.measure_names.size() != configuration.measures.size())
        throw WiringError{"pivot fixed measure names and expressions have different sizes"};
    for (auto index = std::size_t{}; index != configuration.measures.size(); ++index) {
        const auto measure = configuration.measures[index];
        if (measure >= definition.measures.size())
            throw WiringError{"pivot measure index is out of range for '" +
                              std::string{configuration.measure_names[index].text()} + "': " + std::to_string(measure)};
        definition.fixed_measure_fields.push_back(fields.size());
        definition.fixed_measure_names.push_back(configuration.measure_names[index]);
        append_field({configuration.measure_names[index], definition.measures[measure].result_type, false});
    }
    for (const auto &column : configuration.columns) {
        validate_axes(schema, column.axes);
        validate_levels(column.levels, column.axes.size(), column.name.text());
        if (column.measure_names.empty() || column.measure_names.size() != column.measures.size())
            throw WiringError{"pivot hierarchy requires named measures: '" + std::string{column.name.text()} + "'"};
        auto hierarchy = PivotHierarchyDefinition{};
        hierarchy.output_field = fields.size();
        hierarchy.levels = column.levels;
        hierarchy.depth = *std::ranges::max_element(column.levels);
        hierarchy.category_offset = definition.category_count;
        definition.category_count += hierarchy.depth + 1;
        hierarchy.measures = column.measures;
        hierarchy.measure_names = column.measure_names;
        auto measure_fields = std::vector<SchemaField>{};
        for (auto index = std::size_t{}; index != column.measures.size(); ++index) {
            const auto measure = column.measures[index];
            if (measure >= definition.measures.size())
                throw WiringError{"pivot measure index is out of range for '" +
                                  std::string{column.measure_names[index].text()} + "' in '" +
                                  std::string{column.name.text()} + "': " + std::to_string(measure)};
            const auto name = column.measure_names[index];
            if (std::ranges::find(measure_fields, name, &SchemaField::name) != measure_fields.end())
                throw WiringError{"pivot repeats a hierarchy measure name '" + std::string{name.text()} +
                                  "' in '" + std::string{column.name.text()} + "'"};
            measure_fields.push_back({name, definition.measures[measure].result_type, false});
        }
        for (auto index = std::size_t{}; index != column.axes.size(); ++index)
            hierarchy.axes.push_back(index < hierarchy.depth ? axis_index(column.axes[index]) :
                                      util::occupancy_index::npos);
        const auto &measure_type = hierarchical_scalar_type(anonymous_schema(measure_fields));
        const auto &type = hierarchy_schema(hierarchy, definition, 0, measure_type);
        append_field({column.name, &type, false});
        definition.hierarchies.push_back(std::move(hierarchy));
    }
    if (configuration.columns.empty() && configuration.measures.empty())
        throw WiringError{"pivot requires at least one measure"};
    if (!definition.grouped) {
        for (auto index = definition.projection.size(); index != fields.size(); ++index)
            definition.computed_names.push_back(fields[index].name);
        definition.projection.resize(fields.size(), 0);
    }
    auto metadata = SchemaMetadata{};
    if (!key_names.empty()) {
        const auto names = ScalarValue<List<string>>{std::span<const std::string_view>{key_names}};
        metadata = make_schema_metadata({schema_metadata_entry("hg.frame.key", names)});
    }
    definition.result_schema = &anonymous_schema(fields, std::move(metadata));
    if (definition.grouped) {
        for (const auto &field : fields) {
            const auto *scalar = static_cast<const ScalarType *>(field.type);
            if (type_cast<DictScalarType>(scalar) != nullptr || type_cast<HierarchicalScalarType>(scalar) != nullptr)
                definition.row_columns.push_back(publication_column<i64>());
            else
                definition.row_columns.push_back(publication_column(*scalar));
        }
        definition.row_layout.compile(definition.row_columns);
    }
    const auto add_state = [&](std::size_t row_level, std::size_t hierarchy, std::size_t column_level,
                               const std::vector<std::size_t> &indices) {
        const auto state = definition.states.size();
        for (auto index = std::size_t{}; index != indices.size(); ++index)
            definition.targets[indices[index]].push_back({state, index});
        definition.states.push_back({row_level, hierarchy, column_level, indices});
    };
    for (auto level = std::size_t{}; level != definition.row_levels.size(); ++level) {
        if (!configuration.measures.empty())
            add_state(level, definition.hierarchies.size(), 0, configuration.measures);
        for (auto hierarchy = std::size_t{}; hierarchy != definition.hierarchies.size(); ++hierarchy)
            for (const auto depth : definition.hierarchies[hierarchy].levels)
                add_state(level, hierarchy, depth, definition.hierarchies[hierarchy].measures);
    }
    return result;
}

struct PivotCell {
    std::uint32_t row{};
    std::uint32_t category{};
    std::size_t count{};
    util::index<> modified;
    PivotCell(std::uint32_t row, std::uint32_t category) : row{row}, category{category} {}
};

struct PivotMoves {
    std::array<row_id_t, 256> ids;
    std::array<std::uint32_t, 256> previous;
    std::array<std::uint32_t, 256> next;
    std::size_t size{};
};

class PivotAggregation {
  public:
    PivotAggregation(const PivotStateDefinition &definition, const PivotDefinition &pivot,
                     std::span<const AggregationInputCache *const> inputs, allocator memory)
        : definition{&definition}, memory{memory} {
        for (const auto measure : definition.measures)
            kernels.push_back(pivot.measures[measure].create(memory, inputs[measure]));
    }
    ~PivotAggregation() {
        auto &resource = memory.memory_resource();
        kernels.clear();
        rows.release(occupied, resource);
        occupied.release(resource);
        for (auto cell : cells)
            cell.value.modified.release(resource);
        cells.release(resource);
        touched.release(resource);
    }
    std::uint32_t cell(std::uint32_t row, std::uint32_t category) {
        const auto key = (static_cast<std::uint64_t>(row) << 32) | category;
        auto [value, inserted] = cells.try_emplace(key, memory.memory_resource(), row, category);
        const auto position = cells.find_position(key);
        if (inserted) {
            for (auto &kernel : kernels)
                kernel->add_group(position);
            mark_all(position);
        }
        return position;
    }
    void mark(std::uint32_t group, std::size_t kernel) {
        auto &modified = cells.value_at(group).modified;
        if (modified.contains(static_cast<std::uint32_t>(kernel)))
            return;
        modified.set(static_cast<std::uint32_t>(kernel), memory.memory_resource());
        touched.set(group, memory.memory_resource());
    }
    void mark_all(std::uint32_t group) {
        touched.set(group, memory.memory_resource());
        cells.value_at(group).modified.set_range(0, static_cast<std::uint32_t>(kernels.size()), memory.memory_resource());
    }
    void move(PivotMoves &moves) {
        if (moves.size == 0)
            return;
        for (auto &kernel : kernels)
            kernel->move(std::span{moves.ids}.first(moves.size), std::span{moves.previous}.first(moves.size),
                         std::span{moves.next}.first(moves.size));
        moves.size = 0;
    }
    void assign(row_id_t id, std::uint32_t group, PivotMoves &moves) {
        auto &resource = memory.memory_resource();
        if (occupied.contains(id)) {
            const auto previous = rows[id];
            if (previous == group)
                return;
            --cells.value_at(previous).count;
            mark_all(previous);
            moves.ids[moves.size] = id;
            moves.previous[moves.size] = previous;
            moves.next[moves.size++] = group;
            if (moves.size == moves.ids.size())
                move(moves);
            rows[id] = group;
        } else {
            rows.emplace_at(id, resource, group);
            occupied.set(id, resource);
        }
        ++cells.value_at(group).count;
        mark_all(group);
    }
    void remove(std::span<const row_id_t> ids, std::pmr::memory_resource &scratch) {
        auto groups = std::pmr::vector<std::uint32_t>{&scratch};
        groups.reserve(ids.size());
        for (const auto id : ids) {
            const auto group = rows[id];
            groups.push_back(group);
            --cells.value_at(group).count;
            mark_all(group);
        }
        for (auto &kernel : kernels)
            kernel->remove(ids, groups);
        for (const auto id : ids) {
            rows.erase_at(id, memory.memory_resource());
            occupied.reset(id);
        }
    }
    AggregationRows membership(const RowSet &visible) const {
        return {visible, this,
            [](const void *context, row_id_t id) { return static_cast<const PivotAggregation *>(context)->rows[id]; },
            [](const void *context, std::uint32_t group) {
                return static_cast<const PivotAggregation *>(context)->cells.value_at(group).count;
            }};
    }
    const PivotStateDefinition *definition;
    allocator memory;
    util::hash_dictionary<std::uint64_t, PivotCell> cells;
    util::sparse_bunch<std::uint32_t> rows;
    util::index<> occupied;
    util::index<> touched;
    std::vector<std::unique_ptr<AggregationState>> kernels;
};

struct PivotRow {
    row_id_t output{no_row};
    std::size_t count{};
};
struct PivotCategory {
    std::size_t count{};
    std::size_t depth{};
    std::uint32_t parent{};
    std::pmr::vector<item_id_t> path;
    std::optional<ScalarValue<>> key;
    explicit PivotCategory(std::pmr::memory_resource &memory) : path{&memory} {}
};
struct PivotSourceRow {
    std::span<KeyValue> axes;
    std::span<std::uint32_t> row_groups;
    std::span<std::uint32_t> categories;
};
struct PivotSourceRowLayout {
    static constexpr auto alignment = std::max(alignof(KeyValue), alignof(std::uint32_t));

    explicit PivotSourceRowLayout(const PivotDefinition &definition)
        : axis_count{definition.axes.size()}, row_group_count{definition.row_levels.size()},
          category_count{definition.category_count},
          row_groups_offset{(sizeof(KeyValue) * axis_count + alignof(std::uint32_t) - 1) &
                            ~(alignof(std::uint32_t) - 1)},
          categories_offset{row_groups_offset + sizeof(std::uint32_t) * row_group_count},
          item{(categories_offset + sizeof(std::uint32_t) * category_count + alignment - 1) & ~(alignment - 1),
               alignment} {}

    PivotSourceRow view(void *memory) const noexcept {
        auto *bytes = static_cast<std::byte *>(memory);
        return {{static_cast<KeyValue *>(memory), axis_count},
                {reinterpret_cast<std::uint32_t *>(bytes + row_groups_offset), row_group_count},
                {reinterpret_cast<std::uint32_t *>(bytes + categories_offset), category_count}};
    }
    void construct(void *memory) const noexcept {
        const auto row = view(memory);
        std::uninitialized_value_construct_n(row.axes.data(), row.axes.size());
        std::uninitialized_fill_n(row.row_groups.data(), row_group_count + category_count,
                                  util::occupancy_index::npos);
    }
    void destroy(void *memory) const noexcept {
        std::destroy_n(static_cast<KeyValue *>(memory), axis_count);
    }

    const std::size_t axis_count;
    const std::size_t row_group_count;
    const std::size_t category_count;
    const std::size_t row_groups_offset;
    const std::size_t categories_offset;
    const util::runtime_item_layout item;
};
struct PivotCategories {
    util::hash_dictionary<GroupKey, PivotCategory, GroupKeyHash, GroupKeyEqual> values;
    util::index<> touched;
    ~PivotCategories() = default;
    void release(std::pmr::memory_resource &memory) {
        values.release(memory);
        touched.release(memory);
    }
};

class PivotState {
  public:
    PivotState(const PivotDefinition &definition, allocator memory)
        : definition_{definition}, memory_{memory}, row_layout_{definition} {}
    ~PivotState() { clear(); }
    void clear() noexcept {
        auto &memory = memory_.memory_resource();
        states_.clear();
        inputs_.clear();
        rows_.release_with(occupied_, row_layout_.item, memory, [&](void *row) { row_layout_.destroy(row); });
        occupied_.release(memory);
        groups_.release(memory);
        touched_groups_.release(memory);
        for (auto &categories : categories_)
            categories->release(memory);
        categories_.clear();
        initialized_ = false;
    }
    template <bool PreserveRows, typename Output>
    void evaluate(const In<TSF<PIVOT_SOURCE>> &source,
                  const In<TSB<PIVOT_COLUMNS>, all_valid> &columns,
                  const In<TSB<PIVOT_PARAMETERS>, all_valid> &parameters,
                  const Output &output, std::pmr::memory_resource &scratch) {
        auto reset = util::scope_exit{[&]() noexcept { clear(); }};
        const auto visible = source.extension_descriptor().rows;
        const auto initial = !initialized_;
        if constexpr (PreserveRows) {
            if (initial && output.valid())
                output.invalidate();
            static_cast<void>(output.bind_projection(source, definition_.projection));
        } else if (initial)
            output.clear();
        if (initial)
            initialize(output);
        else
            remove_rows(source, scratch);
        auto additions = util::index<>{};
        auto release_additions = util::scope_exit{[&]() noexcept { additions.release(scratch); }};
        auto changes = source.changes();
        const util::index<> *empty_additions{};
        if (changes.added != nullptr && changes.added->empty()) {
            empty_additions = changes.added;
            changes.added = nullptr;
        }
        if (source.has_row_id_remapping()) {
            if (changes.added != nullptr)
                for (const auto id : *changes.added)
                    additions.set(id, scratch);
            source.for_each_row_id_remapping([&](row_id_t, row_id_t id) { additions.set(id, scratch); });
            changes.added = &additions;
        }
        update_membership(source, output, visible, initial, changes, empty_additions, scratch);
        update_expressions(columns, parameters, visible, initial, changes, empty_additions, scratch);
        if constexpr (!PreserveRows)
            publish_rows(output, scratch);
        publish_cells<PreserveRows>(output, visible, scratch);
        prune_categories(output);
        initialized_ = true;
        reset.release();
    }
  private:
    template <typename Output> void initialize(const Output &output) {
        auto &memory = memory_.memory_resource();
        auto inputs = std::vector<const AggregationInputCache *>{definition_.measures.size()};
        for (const auto &operand : definition_.expressions) {
            const auto &measure = definition_.measures[operand.aggregations.front()];
            auto input = measure.create_input(operand.input_retention, memory_);
            for (const auto index : operand.aggregations)
                inputs[index] = input.get();
            inputs_.push_back(std::move(input));
        }
        for (const auto &state : definition_.states)
            states_.push_back(std::make_unique<PivotAggregation>(state, definition_, inputs, memory_));
        for (const auto &hierarchy : definition_.hierarchies) {
            auto categories = std::make_unique<PivotCategories>();
            auto key = GroupKey{&memory};
            auto [root, inserted] = categories->values.try_emplace(std::move(key), memory, memory);
            categories_.push_back(std::move(categories));
        }
        if (!definition_.grouped)
            return;
        for (auto level = std::size_t{}; level != definition_.row_levels.size(); ++level) {
            if (definition_.row_levels[level] != 0)
                continue;
            auto key = GroupKey{&memory};
            key.emplace_back(i64{});
            key.resize(definition_.row_axes.size() + 1);
            const auto lookup = std::span<const KeyValue>{key};
            auto [group, inserted] = groups_.try_emplace(std::move(key), memory);
            const auto index = groups_.find_position(lookup);
            touched_groups_.set(index, memory);
            for (auto &state : states_)
                if (state->definition->row_level == level && state->definition->column_level == 0)
                    static_cast<void>(state->cell(index, 0));
        }
    }
    void remove_rows(const In<TSF<PIVOT_SOURCE>> &source, std::pmr::memory_resource &scratch) {
        auto ids = std::pmr::vector<row_id_t>{&scratch};
        source.for_each_removed([&](row_id_t id) { ids.push_back(id); });
        if (source.has_row_id_remapping())
            source.for_each_row_id_remapping([&](row_id_t old_id, row_id_t) { ids.push_back(old_id); });
        if (ids.empty())
            return;
        for (auto &state : states_)
            state->remove(ids, scratch);
        for (auto &input : inputs_)
            if (input != nullptr)
                input->remove(ids);
        for (const auto id : ids) {
            const auto row = row_layout_.view(rows_.get(id, row_layout_.item));
            if (definition_.grouped)
                for (const auto group : row.row_groups) {
                    --groups_.value_at(group).count;
                    touched_groups_.set(group, memory_.memory_resource());
                }
            for (auto hierarchy = std::size_t{}; hierarchy != categories_.size(); ++hierarchy) {
                const auto &description = definition_.hierarchies[hierarchy];
                for (auto depth = std::size_t{1}; depth <= description.depth; ++depth) {
                    const auto category = row.categories[description.category_offset + depth];
                    --categories_[hierarchy]->values.value_at(category).count;
                    categories_[hierarchy]->touched.set(category, memory_.memory_resource());
                }
            }
            rows_.erase_at_with(id, row_layout_.item, memory_.memory_resource(),
                                [&](void *record) { row_layout_.destroy(record); });
            occupied_.reset(id);
        }
    }
    template <typename Output>
    void update_membership(const In<TSF<PIVOT_SOURCE>> &source, const Output &output, const RowSet &visible,
                           bool initial, const RowChanges &additions, const util::index<> *empty_additions,
                           std::pmr::memory_resource &scratch) {
        auto changes = std::pmr::vector<RowChanges>{&scratch};
        auto views = std::pmr::vector<ErasedColumnSeriesView>{&scratch};
        for (const auto &axis : definition_.axes) {
            const auto data = source.input_data().item(static_cast<item_id_t>(axis.column.field_index));
            auto change = axis.column.changes(data);
            if (change.added == empty_additions)
                change.added = nullptr;
            changes.push_back(change);
            views.push_back(axis.column.read(data));
        }
        if (additions.added != nullptr)
            changes.push_back({additions.added});
        auto requested = EvaluationRows{visible, &scratch};
        if (!initial)
            requested.select_changes(changes);
        if (requested.requested.count() == 0)
            return;
        auto &memory = memory_.memory_resource();
        requested.requested.each([&](row_id_t id) {
            if (occupied_.contains(id))
                return;
            occupied_.set(id, memory);
            auto release = util::scope_exit{[&]() noexcept { occupied_.reset(id); }};
            rows_.emplace_at_with(id, row_layout_.item, memory, [&](void *row) { row_layout_.construct(row); });
            release.release();
        });
        for (auto axis = std::size_t{}; axis != definition_.axes.size(); ++axis) {
            auto axis_rows = EvaluationRows{visible, &scratch};
            if (!initial) {
                const auto selection = std::array{changes[axis], RowChanges{additions.added}};
                axis_rows.select_changes(selection);
            }
            for_each_aligned_column_batch(std::span{views}.subspan(axis, 1), axis_rows.requested, scratch,
                [&](std::span<const row_id_t> ids, std::span<const ColumnBatch<>> batches) {
                    auto cell = GroupKey{&memory};
                    for (auto index = std::size_t{}; index != ids.size(); ++index) {
                        cell.clear();
                        definition_.axes[axis].column.append(cell, batches.front(), index, memory_);
                        row_layout_.view(rows_.get(ids[index], row_layout_.item)).axes[axis] = std::move(cell.front());
                    }
                });
        }
        auto moves = std::pmr::vector<PivotMoves>{states_.size(), &scratch};
        requested.requested.each([&](row_id_t id) {
            auto row = row_layout_.view(rows_.get(id, row_layout_.item));
            if (definition_.grouped)
                assign_row_groups(row);
            else
                row.row_groups[0] = id;
            for (auto hierarchy = std::size_t{}; hierarchy != categories_.size(); ++hierarchy)
                assign_categories(row, hierarchy, output);
            for (auto index = std::size_t{}; index != states_.size(); ++index) {
                auto &state = states_[index];
                const auto &description = *state->definition;
                const auto group = row.row_groups[description.row_level];
                const auto category = description.hierarchy == categories_.size() ? 0 :
                    row.categories[definition_.hierarchies[description.hierarchy].category_offset + description.column_level];
                state->assign(id, state->cell(group, category), moves[index]);
            }
        });
        for (auto index = std::size_t{}; index != states_.size(); ++index)
            states_[index]->move(moves[index]);
    }
    void assign_row_groups(PivotSourceRow &row) {
        auto &memory = memory_.memory_resource();
        auto key = GroupKey{&memory};
        for (auto level = std::size_t{}; level != definition_.row_levels.size(); ++level) {
            key.clear();
            const auto depth = definition_.row_levels[level];
            key.emplace_back(static_cast<i64>(depth));
            for (auto axis = std::size_t{}; axis != definition_.row_axes.size(); ++axis) {
                if (axis < depth)
                    append_key(key, row.axes[definition_.row_axes[axis]], memory_);
                else
                    key.emplace_back();
            }
            const auto lookup = std::span<const KeyValue>{key};
            auto [group, inserted] = groups_.try_emplace(std::move(key), memory);
            const auto index = groups_.find_position(lookup);
            const auto previous = row.row_groups[level];
            if (previous == index)
                continue;
            if (previous != util::occupancy_index::npos) {
                --groups_.value_at(previous).count;
                touched_groups_.set(previous, memory);
            }
            ++group->count;
            touched_groups_.set(index, memory);
            row.row_groups[level] = index;
        }
    }
    template <typename Output>
    void assign_categories(PivotSourceRow &row, std::size_t hierarchy, const Output &output) {
        const auto &description = definition_.hierarchies[hierarchy];
        auto &categories = *categories_[hierarchy];
        auto &memory = memory_.memory_resource();
        auto key = GroupKey{&memory};
        auto parent = std::uint32_t{};
        row.categories[description.category_offset] = parent;
        for (auto depth = std::size_t{1}; depth <= description.depth; ++depth) {
            append_key(key, row.axes[description.axes[depth - 1]], memory_);
            const auto lookup = std::span<const KeyValue>{key};
            auto index = categories.values.find_position(lookup);
            if (index == util::occupancy_index::npos) {
                auto owned_key = GroupKey{&memory};
                for (const auto &cell : key)
                    append_key(owned_key, cell, memory_);
                auto [category, inserted] = categories.values.try_emplace(std::move(owned_key), memory, memory);
                index = categories.values.find_position(lookup);
                category->depth = depth;
                category->parent = parent;
                auto writer = output.field(description.output_field);
                for (const auto item : categories.values.value_at(parent).path)
                    writer = writer.field(item);
                const auto dictionary = writer.field("children");
                category->key = category_key(*definition_.axes[description.axes[depth - 1]].type,
                                             key_scalar(key.back()));
                const auto child = dictionary.insert(category->key->view());
                category->path.assign(child.path().begin(), child.path().end());
            }
            const auto previous = row.categories[description.category_offset + depth];
            if (previous != index) {
                if (previous != util::occupancy_index::npos) {
                    --categories.values.value_at(previous).count;
                    categories.touched.set(previous, memory);
                }
                ++categories.values.value_at(index).count;
                categories.touched.set(index, memory);
                row.categories[description.category_offset + depth] = index;
            }
            parent = index;
        }
    }
    void update_expressions(const In<TSB<PIVOT_COLUMNS>, all_valid> &columns,
                            const In<TSB<PIVOT_PARAMETERS>, all_valid> &parameters, const RowSet &visible,
                            bool initial, const RowChanges &additions, const util::index<> *empty_additions,
                            std::pmr::memory_resource &scratch) {
        for (auto index = std::size_t{}; index != definition_.expressions.size(); ++index) {
            const auto &operand = definition_.expressions[index];
            const auto &expression = *operand.expression;
            const auto parameter = parameters.input_data().item(static_cast<item_id_t>(index));
            if (!initial && !parameter.modified() &&
                std::ranges::none_of(expression.columns, [&](const ColumnBinding &column) {
                    return columns.item_updated(column.field_index);
                }) && additions.added == nullptr)
                continue;
            auto prepared = PreparedColumns{columns.input_data(), expression.columns, &scratch};
            const auto values = PreparedParameters{expression, parameter, scratch};
            auto requested = EvaluationRows{visible, &scratch};
            if (!initial && !parameter.modified()) {
                for (auto &change : prepared.changes)
                    if (change.added == empty_additions)
                        change.added = nullptr;
                if (additions.added != nullptr)
                    prepared.changes.push_back({additions.added});
                requested.select_changes(prepared.changes);
            }
            expression.for_each_result_batch(prepared.views, values.parameter_addresses, requested.requested, scratch,
                [&](std::span<const row_id_t> ids, const ColumnBatch<> &batch) {
                    std::array<std::uint32_t, expression_batch_rows> group_storage;
                    auto groups = std::span{group_storage}.first(ids.size());
                    for (const auto measure : operand.aggregations)
                        for (const auto target : definition_.targets[measure]) {
                            auto &state = *states_[target.state];
                            for (auto position = std::size_t{}; position != ids.size(); ++position) {
                                groups[position] = state.rows[ids[position]];
                                state.mark(groups[position], target.kernel);
                            }
                            state.kernels[target.kernel]->update(ids, groups, batch);
                        }
                    if (inputs_[index] != nullptr)
                        inputs_[index]->update(ids, batch);
                });
        }
    }
    template <typename Output> void publish_rows(const Output &output, std::pmr::memory_resource &scratch) {
        auto ids = std::array<row_id_t, 256>{};
        auto groups = std::array<std::uint32_t, 256>{};
        auto count = std::size_t{};
        const auto erase = [&] {
            if (count != 0)
                output.erase_batch(std::span{ids}.first(count));
            count = 0;
        };
        for (const auto index : touched_groups_) {
            const auto &group = groups_.value_at(index);
            if (group.count != 0 || std::get<i64>(groups_.key_at(index).front()) == 0 || group.output == no_row)
                continue;
            ids[count++] = group.output;
            if (count == ids.size())
                erase();
        }
        erase();
        auto pending = std::pmr::vector<std::uint32_t>{&scratch};
        for (const auto index : touched_groups_) {
            const auto &group = groups_.value_at(index);
            if ((group.count != 0 || std::get<i64>(groups_.key_at(index).front()) == 0) && group.output == no_row)
                pending.push_back(index);
        }
        if (pending.empty())
            return;
        auto buffer = AggregationPublicationBuffer{definition_.row_columns, definition_.row_layout,
                                                   std::min(pending.size(), groups.size()),
                                                   scratch, memory_};
        const auto add = [&] {
            if (count == 0)
                return;
            buffer.begin_batch(count);
            for (auto position = std::size_t{}; position != count; ++position) {
                const auto &key = groups_.key_at(groups[position]);
                for (auto field = std::size_t{}; field != key.size(); ++field)
                    if (const auto value = key_scalar(key[field]))
                        buffer.store(field, position, *value);
            }
            auto batches = std::pmr::vector<ColumnBatch<>>{&scratch};
            for (auto field = std::size_t{}; field != definition_.row_columns.size(); ++field) {
                auto batch = buffer.batch(field, count);
                const auto *type = definition_.result_schema->field(field).type;
                if (type_cast<DictScalarType>(type) != nullptr || type_cast<HierarchicalScalarType>(type) != nullptr)
                    batch = ColumnBatch<>{0, count, nullptr, 0, 0, ColumnBatchValidity::all_invalid()};
                batches.push_back(batch);
            }
            output.add_batch(batches, std::span{ids}.first(count));
            for (auto position = std::size_t{}; position != count; ++position)
                groups_.value_at(groups[position]).output = ids[position];
            count = 0;
        };
        for (const auto index : pending) {
            groups[count++] = index;
            if (count == groups.size())
                add();
        }
        add();
    }
    template <typename Output>
    FrameFieldWriter measure_writer(const Output &output, const PivotStateDefinition &state,
                                     std::uint32_t category, std::size_t measure) const {
        if (state.hierarchy == categories_.size())
            return output.field(definition_.fixed_measure_fields[measure]);
        const auto &hierarchy = definition_.hierarchies[state.hierarchy];
        auto writer = output.field(hierarchy.output_field);
        for (const auto item : categories_[state.hierarchy]->values.value_at(category).path)
            writer = writer.field(item);
        if (state.column_level != hierarchy.axes.size())
            writer = writer.field("totals");
        return writer.field(measure);
    }
    template <bool PreserveRows, typename Output>
    void publish_cells(const Output &output, const RowSet &visible, std::pmr::memory_resource &scratch) {
        for (auto &state_pointer : states_) {
            auto &state = *state_pointer;
            const auto &description = *state.definition;
            const auto membership = state.membership(visible);
            auto erased = std::pmr::vector<std::uint32_t>{&scratch};
            auto routes = std::pmr::unordered_map<std::uint32_t, std::pmr::vector<std::uint32_t>>{&scratch};
            for (const auto index : state.touched) {
                const auto &cell = state.cells.value_at(index);
                routes[cell.category].push_back(index);
            }
            for (const auto &[category, cells] : routes) {
                for (auto kernel = std::size_t{}; kernel != state.kernels.size(); ++kernel) {
                    const auto measure = description.measures[kernel];
                    const auto &column = definition_.publication_columns[measure];
                    auto buffer = AggregationPublicationBuffer{std::span{&column, 1},
                        definition_.publication_layouts[measure], std::min(cells.size(), std::size_t{256}),
                        scratch, memory_};
                    auto ids = std::array<row_id_t, 256>{};
                    auto batch_cells = std::array<std::uint32_t, 256>{};
                    auto size = std::size_t{};
                    const auto writer = measure_writer(output, description, category, kernel);
                    const auto flush = [&] {
                        if (size == 0)
                            return;
                        buffer.begin_batch(size);
                        for (auto position = std::size_t{}; position != size; ++position) {
                            const auto cell_index = batch_cells[position];
                            const auto &cell = state.cells.value_at(cell_index);
                            const auto retain_empty = !PreserveRows &&
                                definition_.row_levels[description.row_level] == 0 && description.column_level == 0;
                            if (cell.count != 0 || retain_empty)
                                if (const auto value = state.kernels[kernel]->result(cell_index, membership))
                                    buffer.store(0, position, *value);
                        }
                        column.publish(writer, std::span{ids}.first(size), buffer.batch(0, size));
                        size = 0;
                    };
                    for (const auto index : cells) {
                        const auto &cell = state.cells.value_at(index);
                        if (!cell.modified.contains(static_cast<std::uint32_t>(kernel)))
                            continue;
                        auto row = static_cast<row_id_t>(cell.row);
                        auto row_live = occupied_.contains(row);
                        if constexpr (!PreserveRows) {
                            const auto &group = groups_.value_at(cell.row);
                            row_live = group.count != 0 || definition_.row_levels[description.row_level] == 0;
                            row = group.output;
                        }
                        if (!row_live)
                            continue;
                        ids[size] = row;
                        batch_cells[size++] = index;
                        if (size == ids.size())
                            flush();
                    }
                    flush();
                }
            }
            for (const auto index : state.touched) {
                auto &cell = state.cells.value_at(index);
                cell.modified.clear();
                const auto retain_empty = !PreserveRows && definition_.row_levels[description.row_level] == 0 &&
                                          description.column_level == 0;
                if (cell.count == 0 && !retain_empty)
                    erased.push_back(index);
            }
            for (const auto index : erased) {
                for (auto &kernel : state.kernels)
                    kernel->erase_group(index);
                state.cells.value_at(index).modified.release(memory_.memory_resource());
                state.cells.erase(state.cells.key_at(index), memory_.memory_resource());
            }
            state.touched.clear();
        }
        if constexpr (!PreserveRows) {
            for (const auto index : touched_groups_) {
                const auto &group = groups_.value_at(index);
                if (group.count == 0 && std::get<i64>(groups_.key_at(index).front()) != 0)
                    groups_.erase(groups_.key_at(index), memory_.memory_resource());
            }
            touched_groups_.clear();
        }
    }
    template <typename Output> void prune_categories(const Output &output) {
        for (auto hierarchy = std::size_t{}; hierarchy != categories_.size(); ++hierarchy) {
            auto &categories = *categories_[hierarchy];
            const auto &description = definition_.hierarchies[hierarchy];
            for (auto depth = description.depth; depth != 0; --depth)
                for (const auto index : categories.touched) {
                    const auto &category = categories.values.value_at(index);
                    if (category.depth != depth || category.count != 0)
                        continue;
                    auto writer = output.field(description.output_field);
                    for (const auto item : categories.values.value_at(category.parent).path)
                        writer = writer.field(item);
                    static_cast<void>(writer.field("children").erase(category.key->view()));
                }
            for (const auto index : categories.touched)
                if (categories.values.value_at(index).count == 0)
                    categories.values.erase(categories.values.key_at(index), memory_.memory_resource());
            categories.touched.clear();
        }
    }
    const PivotDefinition &definition_;
    allocator memory_;
    const PivotSourceRowLayout row_layout_;
    bool initialized_{};
    util::runtime_sparse_bunch rows_;
    util::index<> occupied_;
    util::hash_dictionary<GroupKey, PivotRow, GroupKeyHash, GroupKeyEqual> groups_;
    util::index<> touched_groups_;
    std::vector<std::unique_ptr<PivotCategories>> categories_;
    std::vector<std::unique_ptr<AggregationInputCache>> inputs_;
    std::vector<std::unique_ptr<PivotAggregation>> states_;
};

template <bool PreserveRows> struct PivotNode {
    In<TSF<PIVOT_SOURCE>> source;
    Scalar<Opaque<PivotDefinition>> definition;
    In<TSB<PIVOT_COLUMNS>, all_valid> columns;
    In<TSB<PIVOT_PARAMETERS>, all_valid> parameters;
    State<PivotState *> state;
    std::conditional_t<PreserveRows, Out<TSF<PIVOT_RESULT>, computed<>>, Out<TSF<PIVOT_RESULT>>> output;

    static const TimeSeriesRuntimeType &output_runtime_type(const WiringArguments &arguments) requires PreserveRows {
        const auto scalar = arguments.scalar("definition");
        const auto definition = Scalar<Opaque<PivotDefinition>>::from(*scalar);
        return frame_computed_time_series_runtime_type(*arguments.resolved_output_type(),
                                                        definition.value().computed_names);
    }
    void start(EvaluationContext *context) const {
        auto memory = context->runtime_graph().allocation();
        *state = memory.new_object<PivotState>(definition.value(), memory);
    }
    void evaluate(EvaluationContext *context) const {
        auto scratch = ScratchResource{context->scratch()};
        (*state)->template evaluate<PreserveRows>(source, columns, parameters, output, scratch);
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

WiringPoint materialize_pivot(WiringPoint source, Scalar<Opaque<PivotConfiguration>> configuration,
                               WiringPoint measure_bundle) {
    auto resolved = resolve_pivot(source, configuration.value(), bundle_arguments(measure_bundle));
    auto &definition = resolved.definition;
    const auto [columns, parameters] = compile_aggregation_operands(resolved.bound, definition.expressions);
    const auto *result_schema = definition.result_schema;
    const auto grouped = definition.grouped;
    auto config = ScalarValue<Opaque<PivotDefinition>>{std::move(definition)};
    if (grouped) {
        static const auto computation = node<PivotNode<false>>();
        return computation[type<schema_type<PIVOT_RESULT>> = *result_schema](wp<TSF<PIVOT_SOURCE>>{source}, std::move(config),
            wp<TSB<PIVOT_COLUMNS>>{columns}, wp<TSB<PIVOT_PARAMETERS>>{parameters});
    }
    static const auto computation = node<PivotNode<true>>();
    return computation[type<schema_type<PIVOT_RESULT>> = *result_schema](wp<TSF<PIVOT_SOURCE>>{source}, std::move(config),
        wp<TSB<PIVOT_COLUMNS>>{columns}, wp<TSB<PIVOT_PARAMETERS>>{parameters});
}

WiringPoint wire_pivot(wp<TSF<SCHEMA>> source, Scalar<Opaque<PivotConfiguration>> configuration,
                        wp<TSB<operators::AGGREGATIONS>> measures) {
    const auto resolved = resolve_pivot(source, configuration.value(), bundle_arguments(measures));
    const auto &type = frame_series_type(*resolved.definition.result_schema, TimeSeriesGuarantee::ordinary);
    auto &wiring = WiringContext::current().wiring();
    auto output = wiring.create_wp(type, hg::details::make_wiring_arguments(source, configuration, measures));
    const auto builder = [](wp<TSF<SCHEMA>> source, Scalar<Opaque<PivotConfiguration>> configuration,
                             wp<TSB<operators::AGGREGATIONS>> measures) {
        return materialize_pivot(source, configuration, measures);
    };
    output.add_materialisation_option(type, 0.0,
        hg::details::make_graph_input_signature<decltype(builder)>(util::symbol{"materialisation"}),
        WiringMaterialisationBuilder{[builder](std::span<const WiringArgument> arguments) {
            return hg::details::invoke_graph_function(builder, arguments);
        }});
    return output;
}

const auto registered_pivot = operators::pivot.overload(graph<OUT>(
    "name"_n = "frame_pivot",
    [](wp<TSF<SCHEMA>> source, Scalar<Opaque<PivotConfiguration>> configuration,
       wp<TSB<operators::AGGREGATIONS>> measures) -> wp<OUT> {
        return wp<OUT>{wire_pivot(source, configuration, measures)};
    }));

} // namespace
WiringPoint build_pivot(WiringPoint source, const PivotSpecification &specification) {
    auto configuration = PivotConfiguration{};
    configuration.rows = specification.rows;
    configuration.fixed_columns = specification.fixed_columns;
    auto measures = std::vector<WiringArgument>{};
    const auto append_measures = [&](const std::vector<WiringArgument> &arguments,
                                      std::vector<util::symbol> &names, std::vector<std::size_t> &indices) {
        for (const auto &argument : arguments) {
            if (!argument.name())
                throw WiringError{"pivot measures require names"};
            names.push_back(*argument.name());
            indices.push_back(measures.size());
            auto dependency = argument;
            dependency.set_name(util::symbol{"m" + std::to_string(measures.size())});
            measures.push_back(std::move(dependency));
        }
    };
    append_measures(specification.measures, configuration.measure_names, configuration.measures);
    for (const auto &hierarchy : specification.columns) {
        auto column = PivotColumnConfiguration{hierarchy.name, hierarchy.axes, hierarchy.levels};
        append_measures(hierarchy.measures, column.measure_names, column.measures);
        configuration.columns.push_back(std::move(column));
    }
    const auto dependencies = bundle(std::span<const WiringArgument>{measures});
    return operators::pivot(wp<TSF<SCHEMA>>{source},
        ScalarValue<Opaque<PivotConfiguration>>{std::move(configuration)},
        wp<TSB<operators::AGGREGATIONS>>{dependencies});
}

} // namespace details
} // namespace hg::frame
