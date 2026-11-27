#include <hg/frame/frame.hpp>
#include <hg/frame/tsc.hpp>
#include <hg/graph.hpp>
#include <hg/library/operators.hpp>
#include <hg/node.hpp>
#include <hg/overload.hpp>
#include <hg/scalar/bundle/scalar.hpp>
#include <hg/scalar/list/scalar.hpp>
#include <hg/scalar/opaque.hpp>
#include <hg/scalar/value.hpp>
#include <hg/time_series/ts/ts_input.hpp>
#include <hg/time_series/tsb/tsb_input.hpp>
#include <hg/type/time_series_bundle_type.hpp>
#include <hg/type/time_series_value_type.hpp>

#include "expression_evaluation.hpp"

#include <algorithm>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

#include "registration.hpp"

namespace hg::frame {
namespace {

using namespace hg::literals;

inline constexpr auto INPUT_G = guarantee_variable<"FRAME_COLLECT_INPUT_G">;

template <template <typename, auto...> typename Field>
using COLLECT_ROW = BundleSchemaVariableDeclaration<"FRAME_COLLECT_ROW", Field>;

template <template <typename, auto...> typename Field>
using COLLECT_RESULT = SchemaVariableDeclaration<"FRAME_COLLECT_RESULT">;

struct FrameCollectLayout {
    std::vector<std::size_t> source_fields;
    std::vector<std::size_t> key_fields;
    std::vector<std::size_t> data_fields;
};

const FrameSeriesType *requested_frame_type(const WiringArguments &arguments) {
    const auto *mapping = arguments.type_map().find(::hg::details::type_parameter<hg::OUT>());
    const auto *requested = mapping == nullptr ? nullptr : std::get_if<const Type *>(mapping);
    return requested == nullptr || *requested == nullptr ? nullptr : dynamic_cast<const FrameSeriesType *>(*requested);
}

const Schema *requested_frame_schema(const WiringArguments &arguments) {
    const auto *requested = requested_frame_type(arguments);
    if (requested == nullptr || !requested->guarantee().is_resolved() ||
        requested->guarantee().value() != TimeSeriesGuarantee::ordinary)
        return nullptr;

    try {
        const auto &resolved = requested->schema_type().resolve(arguments.type_map());
        const auto *schema = dynamic_cast<const Schema *>(std::addressof(resolved));
        return schema != nullptr && schema->is_resolved() ? schema : nullptr;
    } catch (const TypeResolutionError &error) {
        if (error.code() == TypeResolutionErrorCode::unmapped_variable)
            return nullptr;
        throw;
    }
}

const Schema &row_schema(const WiringPoint &source, bool fields_are_time_series) {
    const auto &type = source.type().dereferenced_type();
    const Schema *schema = nullptr;
    if (fields_are_time_series) {
        const auto *bundle = type_cast<TimeSeriesBundleType>(std::addressof(type));
        schema = bundle == nullptr ? nullptr : dynamic_cast<const Schema *>(std::addressof(bundle->schema_type()));
    } else {
        const auto *value = type_cast<TimeSeriesValueType>(std::addressof(type));
        const auto *bundle = value == nullptr ? nullptr : type_cast<HierarchicalScalarType>(
                                                                std::addressof(value->value_type()));
        schema = bundle == nullptr ? nullptr : dynamic_cast<const Schema *>(std::addressof(bundle->schema_type()));
    }
    if (schema == nullptr || !schema->is_resolved())
        throw WiringError{"frame collect requires a resolved Bundle or TSB row schema"};
    return *schema;
}

const Schema &inferred_frame_schema(const WiringPoint &source, bool fields_are_time_series) {
    const auto &source_schema = row_schema(source, fields_are_time_series);
    auto fields = std::vector<SchemaField>{};
    fields.reserve(source_schema.field_count());
    auto needs_schema = fields_are_time_series;
    for (const auto &field : source_schema.fields()) {
        auto *cell_type = field.type;
        if (fields_are_time_series) {
            const auto *value = type_cast<TimeSeriesValueType>(field.type);
            if (value == nullptr)
                throw WiringError{"frame collect TSB fields must be scalar time series"};
            cell_type = std::addressof(value->value_type());
        }
        needs_schema = needs_schema || field.optional;
        fields.push_back({field.name, cell_type, false});
    }

    if (!needs_schema)
        return source_schema;
    return anonymous_schema(fields, source_schema.metadata());
}

FrameCollectLayout make_layout(const WiringPoint &source, const Schema &target, bool fields_are_time_series) {
    const auto &source_schema = row_schema(source, fields_are_time_series);
    auto layout = FrameCollectLayout{
        std::vector<std::size_t>(target.field_count()),
        {},
        {},
    };

    const auto *key_entry = target.metadata().find("hg.frame.key");
    if (key_entry != nullptr) {
        const auto key_names = Scalar<List<string>>::from(key_entry->runtime_type(), key_entry->data());
        layout.key_fields.reserve(key_names.size());
        for (auto index = std::size_t{}; index != key_names.size(); ++index) {
            const auto *field = target.find(util::symbol{key_names[index].value()});
            if (field == nullptr)
                throw WiringError{"frame collect key fields must exist in the output schema"};
            layout.key_fields.push_back(static_cast<std::size_t>(field - target.fields().data()));
        }
    }

    for (auto target_index = std::size_t{}; target_index != target.field_count(); ++target_index) {
        const auto &target_field = target.field(target_index);
        const auto source_field = std::ranges::find(source_schema.fields(), target_field.name, &SchemaField::name);
        if (source_field == source_schema.fields().end())
            throw WiringError{"frame collect row fields must match output frame columns by name"};

        const Type *cell_type = source_field->type;
        if (fields_are_time_series) {
            const auto *value = type_cast<TimeSeriesValueType>(source_field->type);
            if (value == nullptr)
                throw WiringError{"frame collect TSB fields must be scalar time series"};
            cell_type = std::addressof(value->value_type());
        }
        if (cell_type != target_field.type)
            throw WiringError{"frame collect row field type does not match its output column"};

        try {
            static_cast<void>(visit_cell_type(*cell_type, []<typename Cell>(std::type_identity<Cell>) {}));
        } catch (const std::invalid_argument &) {
            throw WiringError{"frame collect requires flat scalar columns"};
        }
        layout.source_fields[target_index] = static_cast<std::size_t>(source_field - source_schema.fields().begin());
        if (std::ranges::find(layout.key_fields, target_index) == layout.key_fields.end())
            layout.data_fields.push_back(target_index);
    }

    return layout;
}

KeyValue key_value(const std::optional<Scalar<>> &value) {
    if (!value)
        return std::monostate{};

    return visit_cell_type(value->type(), [&]<typename Cell>(std::type_identity<Cell>) -> KeyValue {
        if constexpr (std::same_as<Cell, i64> || std::same_as<Cell, date_t> || std::same_as<Cell, date_time_t> ||
                      std::same_as<Cell, symbol>) {
            return Scalar<Cell>::from(*value).value();
        } else if constexpr (std::same_as<Cell, string>) {
            return ScalarValue<string>{Scalar<string>::from(*value)};
        } else {
            throw std::invalid_argument{"frame collect key has an unsupported cell type"};
        }
    });
}

template <template <template <typename, auto...> typename> typename Row, auto... SeriesProperties, auto... Properties>
void read_row(const In<TS<Bundle<Row>, SeriesProperties...>, Properties...> &source,
              const FrameCollectLayout &layout, std::span<std::optional<Scalar<>>> values) {
    std::ranges::fill(values, std::nullopt);
    const auto row = source.value_view();
    for (auto index = std::size_t{}; index != layout.source_fields.size(); ++index) {
        const auto source_index = layout.source_fields[index];
        if (row.present(source_index)) {
            const auto field_value = row[source_index];
            values[index] = Scalar<>::from(field_value);
        }
    }
}

template <template <template <typename, auto...> typename> typename Row, auto... SeriesProperties, auto... Properties>
void read_row(const In<TSB<Row, SeriesProperties...>, Properties...> &source,
              const FrameCollectLayout &layout, std::span<std::optional<Scalar<>>> values) {
    std::ranges::fill(values, std::nullopt);
    for (auto index = std::size_t{}; index != layout.source_fields.size(); ++index) {
        const auto field = source[layout.source_fields[index]];
        const auto input = In<TS<SCALAR>>{field.input_data()};
        if (input.valid()) {
            const auto value = input.value_view();
            values[index] = Scalar<>::from(value);
        }
    }
}

void write_row(const Out<TSF<COLLECT_RESULT>> &output, const FrameCollectLayout &layout,
               std::span<const std::optional<Scalar<>>> values, std::pmr::memory_resource &memory) {
    if (layout.key_fields.empty()) {
        static_cast<void>(output.add(values));
        return;
    }

    auto key = std::pmr::vector<KeyValue>{&memory};
    key.reserve(layout.key_fields.size());
    for (const auto index : layout.key_fields)
        key.push_back(key_value(values[index]));

    const auto existing = output.find_key(key);
    if (!existing) {
        static_cast<void>(output.add(values));
        return;
    }

    auto patch = std::pmr::vector<std::pair<util::symbol, std::optional<Scalar<>>>>{&memory};
    const auto &schema = output.schema();
    patch.reserve(layout.data_fields.size());
    for (const auto index : layout.data_fields)
        patch.emplace_back(schema.field(index).name, values[index]);
    if (!patch.empty())
        output.set(*existing, patch);
}

template <typename Input>
void collect_event(const Input &value, const FrameCollectLayout &layout, const Out<TSF<COLLECT_RESULT>> &output,
                   ScratchPad &scratch_pad) {
    if (!value.valid() || !value.modified())
        return;

    auto memory = details::ScratchResource{scratch_pad};
    auto values = std::pmr::vector<std::optional<Scalar<>>>{&memory};
    values.resize(layout.source_fields.size());
    read_row(value, layout, values);
    write_row(output, layout, values, memory);
}

template <typename Input> struct CollectNode {
    In<Input, optional> value;
    Scalar<Opaque<FrameCollectLayout>> layout;
    Out<TSF<COLLECT_RESULT>> output;

    void evaluate(EvaluationContext *context) const { collect_event(value, layout.value(), output, context->scratch()); }
};

template <typename Input> struct CollectResetNode {
    In<Input, optional> value;
    In<operators::SIGNAL, optional> reset;
    Scalar<Opaque<FrameCollectLayout>> layout;
    Out<TSF<COLLECT_RESULT>> output;

    void evaluate(EvaluationContext *context) const {
        if (reset.valid() && reset.modified())
            output.clear();
        collect_event(value, layout.value(), output, context->scratch());
    }
};

const auto collect_bundle_node = node<CollectNode<TS<Bundle<COLLECT_ROW>, INPUT_G>>>();
const auto collect_bundle_reset_node = node<CollectResetNode<TS<Bundle<COLLECT_ROW>, INPUT_G>>>();
const auto collect_tsb_node = node<CollectNode<TSB<COLLECT_ROW, INPUT_G>>>();
const auto collect_tsb_reset_node = node<CollectResetNode<TSB<COLLECT_ROW, INPUT_G>>>();

struct collection_overloads {
    overload<operators::len_> len_tsf{[](In<TSF<SCHEMA>> value, Out<TS<i64>> output) {
        output.set(static_cast<i64>(value.size()));
    }};
    overload<operators::len_> len_tsc{[](In<TSC<SCALAR>> value, Out<TS<i64>> output) {
        output.set(static_cast<i64>(value.size()));
    }};
    overload<operators::is_empty> is_empty_tsf{[](In<TSF<SCHEMA>> value, Out<TS<bool>> output) {
        output.set(value.size() == 0);
    }};
    overload<operators::is_empty> is_empty_tsc{[](In<TSC<SCALAR>> value, Out<TS<bool>> output) {
        output.set(value.size() == 0);
    }};
};

RequirementResult require_frame_output(const WiringArguments &arguments) {
    const auto *frame = requested_frame_type(arguments);
    if (frame == nullptr || !frame->guarantee().is_resolved() ||
        frame->guarantee().value() != TimeSeriesGuarantee::ordinary)
        return reject("frame collect requires an explicit ordinary TSF output type");
    return accept;
}

} // namespace

void details::register_collection_operators() {
    register_overloads<collection_overloads>();

    operators::collect.overload(graph<hg::OUT>(
        "name"_n = "frame_collect_bundle_row",
        require = require_frame_output,
        [](const WiringArguments &arguments, wp<TS<Bundle<COLLECT_ROW>, INPUT_G>, "value"_n> value)
            -> wp<hg::OUT> {
            const auto *requested = requested_frame_schema(arguments);
            const auto &target = requested == nullptr ? inferred_frame_schema(value, false) : *requested;
            auto layout = make_layout(value, target, false);
            const auto result = collect_bundle_node[
                type<schema_type<COLLECT_RESULT>> = target](
                    value, ScalarValue<Opaque<FrameCollectLayout>>{std::move(layout)});
            return wp<hg::OUT>{result};
        }));

    operators::collect.overload(graph<hg::OUT>(
        "name"_n = "frame_collect_bundle_row_with_reset",
        require = require_frame_output,
        [](const WiringArguments &arguments, wp<TS<Bundle<COLLECT_ROW>, INPUT_G>, "value"_n> value,
           wp<operators::SIGNAL, "reset"_n> reset) -> wp<hg::OUT> {
            const auto *requested = requested_frame_schema(arguments);
            const auto &target = requested == nullptr ? inferred_frame_schema(value, false) : *requested;
            auto layout = make_layout(value, target, false);
            const auto result = collect_bundle_reset_node[
                type<schema_type<COLLECT_RESULT>> = target](
                    value, reset, ScalarValue<Opaque<FrameCollectLayout>>{std::move(layout)});
            return wp<hg::OUT>{result};
        }));

    operators::collect.overload(graph<hg::OUT>(
        "name"_n = "frame_collect_tsb_row",
        require = require_frame_output,
        [](const WiringArguments &arguments, wp<TSB<COLLECT_ROW, INPUT_G>, "value"_n> value)
            -> wp<hg::OUT> {
            const auto *requested = requested_frame_schema(arguments);
            const auto &target = requested == nullptr ? inferred_frame_schema(value, true) : *requested;
            auto layout = make_layout(value, target, true);
            const auto result = collect_tsb_node[
                type<schema_type<COLLECT_RESULT>> = target](
                    value, ScalarValue<Opaque<FrameCollectLayout>>{std::move(layout)});
            return wp<hg::OUT>{result};
        }));

    operators::collect.overload(graph<hg::OUT>(
        "name"_n = "frame_collect_tsb_row_with_reset",
        require = require_frame_output,
        [](const WiringArguments &arguments, wp<TSB<COLLECT_ROW, INPUT_G>, "value"_n> value,
           wp<operators::SIGNAL, "reset"_n> reset) -> wp<hg::OUT> {
            const auto *requested = requested_frame_schema(arguments);
            const auto &target = requested == nullptr ? inferred_frame_schema(value, true) : *requested;
            auto layout = make_layout(value, target, true);
            const auto result = collect_tsb_reset_node[
                type<schema_type<COLLECT_RESULT>> = target](
                    value, reset, ScalarValue<Opaque<FrameCollectLayout>>{std::move(layout)});
            return wp<hg::OUT>{result};
        }));

}
} // namespace hg::frame
