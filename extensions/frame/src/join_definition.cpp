#include "join_definition.hpp"

#include <hg/time_series/tsb/details/wiring.hpp>

#include <algorithm>
#include <cassert>
#include <iterator>
#include <ranges>
#include <utility>

namespace hg::frame::details {

const Schema *requested_join_output_schema(const TypeMap &type_map) {
    const auto *mapping = type_map.find(hg::details::resolver_variable<OUT>());
    if (mapping == nullptr)
        return nullptr;
    const auto *mapped_type = std::get_if<const Type *>(mapping);
    const auto *time_series = mapped_type == nullptr || *mapped_type == nullptr
                                  ? nullptr
                                  : type_cast<TimeSeriesType>(*mapped_type);
    const auto *frame_type = dynamic_cast<const FrameSeriesType *>(time_series);
    if (frame_type == nullptr || !frame_type->guarantee().is_resolved() ||
        frame_type->guarantee().value() != TimeSeriesGuarantee::ordinary)
        throw WiringError{"frame::join requires an ordinary TSF output"};
    const auto *schema = dynamic_cast<const Schema *>(std::addressof(frame_type->schema_type()));
    if (schema == nullptr || !schema->is_resolved())
        throw WiringError{"frame::join requires a resolved output schema"};
    return schema;
}

const Schema &resolved_frame_schema(WiringPoint source, std::string_view context) {
    const auto *frame_type = dynamic_cast<const FrameSeriesType *>(std::addressof(source.type().dereferenced_type()));
    if (frame_type == nullptr)
        throw WiringError{std::string{context} + " requires TSF inputs"};
    const auto *schema = dynamic_cast<const Schema *>(std::addressof(frame_type->schema_type()));
    if (schema == nullptr || !schema->is_resolved())
        throw WiringError{std::string{context} + " requires resolved input schemas"};
    require_flat_frame_schema(*schema, "frame::join");
    return *schema;
}

std::optional<std::vector<std::string>> declared_frame_key(const Schema &schema) {
    const auto *entry = schema.metadata().find("hg.frame.key");
    if (entry == nullptr)
        return std::nullopt;

    const auto names = Scalar<List<string>>::from(entry->runtime_type(), entry->data());
    auto result = std::vector<std::string>{};
    result.reserve(names.size());
    for (auto index = std::size_t{}; index != names.size(); ++index)
        result.emplace_back(names[index].value());
    return result;
}

std::vector<WiringArgument> join_bundle_arguments(WiringPoint bundle, std::string_view context) {
    const auto *type = type_cast<TimeSeriesBundleType>(&bundle.type().dereferenced_type());
    if (type == nullptr)
        throw WiringError{std::string{context} + " must be a wiring bundle"};
    auto result = std::vector<WiringArgument>{};
    result.reserve(type->item_count());
    for (auto index = std::size_t{}; index != type->item_count(); ++index) {
        auto argument = hg::details::time_series_bundle_argument(bundle, index);
        argument.set_name(type->item_name(index));
        result.push_back(std::move(argument));
    }
    return result;
}

ResolvedJoinDefinition resolve_join_columns(std::span<const Schema *const> schemas,
                                           std::span<const JoinColumnMapping> matching,
                                           std::span<const JoinColumnMapping> output_columns,
                                           std::span<const util::symbol> output_keys) {
    auto result = ResolvedJoinDefinition{};
    result.inputs.reserve(schemas.size());
    for (const auto *schema : schemas)
        result.inputs.push_back({schema});

    const auto source_index = [&](const JoinSourceColumn &source, std::string_view role, util::symbol name) {
        const auto context = "frame::join " + std::string{role} + " '" + std::string{name.text()} + "'";
        assert(source.input < result.inputs.size());
        const auto &schema = *result.inputs[source.input].schema;
        const auto *field = schema.find(source.name);
        if (field == nullptr)
            throw WiringError{context + " names unknown source column '" + std::string{source.name.text()} +
                              "' in input " + std::to_string(source.input)};
        return static_cast<std::size_t>(field - schema.fields().data());
    };

    for (const auto &component : matching) {
        if (std::ranges::find(result.matching, component.name, &JoinMatchingComponent::name) != result.matching.end())
            throw WiringError{"frame::join repeats matching component '" + std::string{component.name.text()} + "'"};
        if (component.sources.empty())
            throw WiringError{"frame::join matching component '" + std::string{component.name.text()} +
                              "' has no source"};
        const auto component_index = result.matching.size();
        const Type *type{};
        for (const auto &source : component.sources) {
            const auto column = source_index(source, "matching component", component.name);
            auto &input = result.inputs[source.input];
            const auto *source_type = input.schema->field(column).type;
            const auto context = " (matching component '" + std::string{component.name.text()} + "', source '" +
                                 std::string{source.name.text()} + "' in input " + std::to_string(source.input) + ")";
            if (type != nullptr && type != source_type)
                throw WiringError{"frame::join matching columns must have the same scalar type" + context};
            type = source_type;
            if (type != std::addressof(cpp_scalar_type<i64>()) &&
                type != std::addressof(cpp_scalar_type<date_t>()) &&
                type != std::addressof(cpp_scalar_type<date_time_t>()) &&
                type != std::addressof(cpp_scalar_type<string>()) &&
                type != std::addressof(cpp_scalar_type<symbol>()))
                throw WiringError{"frame::join matching columns must be i64, date_t, date_time_t, string, or symbol" +
                                  context};
            if (std::ranges::find(input.matching, component_index, &JoinMatchingColumn::component) !=
                input.matching.end())
                throw WiringError{"frame::join matching component '" + std::string{component.name.text()} +
                                  "' has more than one source in input " + std::to_string(source.input)};
            input.matching.push_back({component_index, column});
        }
        result.matching.push_back({component.name, type});
    }

    for (auto &input : result.inputs) {
        const auto key = declared_frame_key(*input.schema);
        input.matching_unique = key && std::ranges::all_of(*key, [&](const std::string &name) {
            return std::ranges::any_of(input.matching, [&](const JoinMatchingColumn &column) {
                return input.schema->field(column.column).name == util::symbol{name};
            });
        });
    }

    const auto check_output_name = [&](util::symbol name) {
        if (std::ranges::find(result.columns, name, &ResolvedJoinColumn::name) != result.columns.end())
            throw WiringError{"frame::join has duplicate output column name '" + std::string{name.text()} + "'"};
    };
    for (const auto name : output_keys) {
        check_output_name(name);
        const auto component = std::ranges::find(result.matching, name, &JoinMatchingComponent::name);
        if (component == result.matching.end())
            throw WiringError{"frame::join output key names unknown matching component '" +
                              std::string{name.text()} + "'"};
        result.key_columns.push_back(result.columns.size());
        result.columns.push_back({name, component->type, {},
                                  static_cast<std::size_t>(component - result.matching.begin())});
    }
    for (const auto &mapping : output_columns) {
        check_output_name(mapping.name);
        if (mapping.sources.empty())
            throw WiringError{"frame::join output column '" + std::string{mapping.name.text()} + "' has no source"};
        auto column = ResolvedJoinColumn{mapping.name};
        column.sources.reserve(mapping.sources.size());
        for (const auto &source : mapping.sources) {
            const auto index = source_index(source, "output column", mapping.name);
            const auto *type = result.inputs[source.input].schema->field(index).type;
            if (column.type != nullptr && column.type != type)
                throw WiringError{"frame::join output column '" + std::string{mapping.name.text()} +
                                  "' sources must have the same scalar type"};
            column.type = type;
            column.sources.push_back({static_cast<std::uint32_t>(source.input), static_cast<std::uint32_t>(index)});
        }
        result.columns.push_back(std::move(column));
    }
    return result;
}

const Schema &ResolvedJoinDefinition::resolve_schema(const SchemaMetadata &metadata, const Schema *requested) const {
    auto fields = std::vector<SchemaField>{};
    fields.reserve(columns.size());
    for (const auto &column : columns)
        fields.push_back({column.name, column.type, false});
    const auto &expected = anonymous_schema(fields, metadata);
    if (requested == nullptr)
        return expected;
    if (!requested->is_resolved())
        throw WiringError{"frame::join requires a resolved output schema"};
    if (expected.field_count() != requested->field_count())
        throw WiringError{"frame::join output schema has a different number of columns"};
    for (auto index = std::size_t{}; index != expected.field_count(); ++index) {
        const auto &field = expected.field(index);
        const auto &candidate = requested->field(index);
        if (candidate.name != field.name || candidate.type != field.type || candidate.optional != field.optional)
            throw WiringError{"frame::join output schema fields do not match the join result"};
    }
    if (declared_frame_key(expected) != declared_frame_key(*requested))
        throw WiringError{"frame::join output schema has incompatible key metadata"};
    return *requested;
}

void ResolvedJoinDefinition::resolve_view(std::span<const JoinInputMode> modes) {
    assert(modes.size() == inputs.size());
    view.reset();
    for (auto domain = std::size_t{}; domain != inputs.size(); ++domain) {
        const auto &input = inputs[domain];
        if (modes[domain] != JoinInputMode::inner || input.matching.size() != matching.size())
            continue;
        const auto keys = declared_frame_key(*input.schema);
        if (!keys || keys->size() != key_columns.size())
            continue;
        auto plan = JoinViewPlan{.domain_input = domain};
        plan.projection.resize(columns.size());
        auto exact_key = true;
        for (auto key = std::size_t{}; key != keys->size(); ++key) {
            const auto column = key_columns[key];
            const auto component = *columns[column].matching_component;
            const auto route = std::ranges::find(input.matching, component, &JoinMatchingColumn::component);
            if (route == input.matching.end() ||
                input.schema->field(route->column).name != util::symbol{(*keys)[key]}) {
                exact_key = false;
                break;
            }
            plan.projection[column] = route->column;
        }
        if (!exact_key)
            continue;
        auto unique = true;
        for (auto other = std::size_t{}; other != inputs.size(); ++other) {
            if (other == domain)
                continue;
            if (!inputs[other].matching_unique) {
                unique = false;
                break;
            }
            plan.filtering = plan.filtering || modes[other] == JoinInputMode::inner;
        }
        if (!unique)
            continue;
        for (auto column = std::size_t{}; column != columns.size(); ++column) {
            const auto &field = columns[column];
            if (field.matching_component)
                continue;
            assert(field.sources.size() == 1);
            const auto route = field.sources.front();
            if (route.input == domain)
                plan.projection[column] = route.column;
            else
                plan.computed_columns.push_back(column);
        }
        view = std::move(plan);
        return;
    }
}

NamedJoinWiring resolve_named_join(WiringPoint inputs, std::span<const util::symbol> output_keys,
                                  const Schema *requested) {
    if (output_keys.empty())
        throw WiringError{"frame::join requires a nonempty output key"};

    auto result = NamedJoinWiring{};
    auto schemas = std::vector<const Schema *>{};
    auto matching = std::vector<JoinColumnMapping>{};
    auto columns = std::vector<JoinColumnMapping>{};
    const auto scalar_name = [](const WiringArgument &argument, const std::string &context) {
        if (!argument.is_scalar() || !argument.present() || &argument.type() != &cpp_scalar_type<string>())
            throw WiringError{context + " must be a scalar string known during wiring"};
        const auto value = argument.scalar();
        return util::symbol{Scalar<string>::from(value).value()};
    };
    for (const auto &input : join_bundle_arguments(inputs, "frame::join inputs")) {
        const auto name = *input.name();
        const auto context = "frame::join input '" + std::string{name.text()} + "'";
        if (!input.is_time_series())
            throw WiringError{context + " must be a wiring bundle"};
        const auto fields = join_bundle_arguments(input.time_series(), context);
        const WiringArgument *source{};
        const WiringArgument *mode{};
        const WiringArgument *on{};
        const WiringArgument *selected{};
        for (const auto &field : fields) {
            const auto field_name = field.name()->text();
            if (field_name == "source")
                source = &field;
            else if (field_name == "mode")
                mode = &field;
            else if (field_name == "on")
                on = &field;
            else if (field_name == "columns")
                selected = &field;
            else
                throw WiringError{context + " has unknown option '" + std::string{field_name} + "'"};
        }
        if (source == nullptr || !source->is_time_series())
            throw WiringError{context + " requires a source TSF"};
        const auto point = source->time_series();
        const auto &schema = resolved_frame_schema(point, context + " source");
        if (mode == nullptr)
            throw WiringError{context + " requires a mode"};
        const auto mode_name = scalar_name(*mode, context + " mode");
        if (mode_name != util::symbol{"inner"} && mode_name != util::symbol{"outer"})
            throw WiringError{context + " mode must be 'inner' or 'outer'"};

        const auto read_mapping = [&](const WiringArgument &mapping, std::string_view option) {
            const auto mapping_context = context + " " + std::string{option};
            if (!mapping.is_time_series())
                throw WiringError{mapping_context + " must be a wiring bundle"};
            auto values = std::vector<std::pair<util::symbol, util::symbol>>{};
            for (const auto &field : join_bundle_arguments(mapping.time_series(), mapping_context)) {
                const auto output = *field.name();
                values.emplace_back(output, scalar_name(field, mapping_context + " column '" +
                                                                std::string{output.text()} + "'"));
            }
            return values;
        };
        auto input_matching = std::vector<std::pair<util::symbol, util::symbol>>{};
        if (on != nullptr) {
            input_matching = read_mapping(*on, "on");
        } else if (const auto keys = declared_frame_key(schema)) {
            for (const auto &key : *keys)
                input_matching.emplace_back(util::symbol{key}, util::symbol{key});
        }
        const auto input_index = result.inputs.size();
        for (const auto &[component, column] : input_matching) {
            if (std::ranges::find(output_keys, component) == output_keys.end())
                throw WiringError{context + " on component '" + std::string{component.text()} +
                                  "' must occur in the output key; supply an explicit on mapping"};
            auto mapping = std::ranges::find(matching, component, &JoinColumnMapping::name);
            if (mapping == matching.end()) {
                matching.push_back({component, {}});
                mapping = std::prev(matching.end());
            }
            mapping->sources.push_back({input_index, column});
        }
        auto input_columns = std::vector<std::pair<util::symbol, util::symbol>>{};
        if (selected != nullptr) {
            input_columns = read_mapping(*selected, "columns");
        } else {
            for (const auto &field : schema.fields()) {
                if (std::ranges::any_of(input_matching, [&](const auto &mapping) {
                        return mapping.first == field.name && mapping.second == field.name;
                    }))
                    continue;
                input_columns.emplace_back(field.name, field.name);
            }
        }
        for (const auto &[output, column] : input_columns)
            columns.push_back({output, {{input_index, column}}});
        result.inputs.push_back(
            {name, point, mode_name == util::symbol{"inner"} ? JoinInputMode::inner : JoinInputMode::outer});
        schemas.push_back(&schema);
    }
    result.definition = resolve_join_columns(schemas, matching, columns, output_keys);
    auto modes = std::vector<JoinInputMode>{};
    modes.reserve(result.inputs.size());
    for (const auto &input : result.inputs)
        modes.push_back(input.mode);
    result.definition.resolve_view(modes);
    auto key_names = std::vector<std::string_view>{};
    key_names.reserve(output_keys.size());
    for (const auto key : output_keys)
        key_names.push_back(key.text());
    const auto key_value = ScalarValue<List<string>>{std::span<const std::string_view>{key_names}};
    const auto metadata = make_schema_metadata({schema_metadata_entry("hg.frame.key", key_value)});
    result.result_schema = &result.definition.resolve_schema(metadata, requested);
    return result;
}

} // namespace hg::frame::details
