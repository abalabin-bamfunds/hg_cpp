#include "registration.hpp"

#include <hg/graph.hpp>
#include <hg/library/operators.hpp>
#include <hg/node.hpp>
#include <hg/overload.hpp>
#include <hg/scalar/bundle/scalar.hpp>
#include <hg/scalar/bundle/value.hpp>
#include <hg/scalar/list/scalar.hpp>
#include <hg/scalar/set/scalar.hpp>
#include <hg/scalar/dict/scalar.hpp>
#include <hg/scalar/dict/scalar_type.hpp>
#include <hg/scalar/value.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/tsb/tsb_input.hpp>
#include <hg/time_series/tsb/tsb_output.hpp>
#include <hg/time_series/tss/tss_input.hpp>
#include <hg/time_series/tsd/tsd_input.hpp>
#include <hg/time_series/tsd/tsd_output.hpp>
#include <hg/time_series/tsl/tsl.hpp>
#include <hg/time_series/tsl/tsl_type.hpp>
#include <hg/type/time_series_dict_type.hpp>
#include <hg/type/time_series_reference_type.hpp>
#include <hg/type/time_series_value_type.hpp>
#include <hg/util/hash_set.hpp>
#include <hg/util/scope_exit.hpp>

#include <array>
#include <cstddef>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

namespace hg::operators::details {
namespace {

using namespace hg::literals;

inline constexpr auto G = guarantee_variable<"CONVERSION_G">;
inline constexpr auto DICT_INPUT_G = guarantee_variable<"CONVERSION_DICT_INPUT_G">;
inline constexpr auto DICT_OUTPUT_G = guarantee_variable<"CONVERSION_DICT_OUTPUT_G">;
inline constexpr auto DICT_OUTPUT_ITEM_G = guarantee_variable<"CONVERSION_DICT_OUTPUT_ITEM_G">;
using KEY = ScalarVariable<"CONVERSION_KEY", Hashable>;
using SIZE_DECLARATION = std::remove_cv_t<decltype(SIZE)>;
template <template <typename, auto...> typename Field>
using COMBINE_SCHEMA = BundleSchemaVariableDeclaration<"COMBINE_SCHEMA", Field>;
enum class BundleConversionDirection { bundle_to_tsb, tsb_to_bundle };

template <template <typename, auto...> typename Field>
using SCALAR_SCHEMA = BundleSchemaVariableDeclaration<"CONVERSION_SCALAR_SCHEMA", Field>;
template <template <typename, auto...> typename Field>
using SERIES_SCHEMA = BundleSchemaVariableDeclaration<"CONVERSION_SERIES_SCHEMA", Field>;

inline constexpr auto combine_tsl_graph =
    [](wp<TSL<TS_T, SIZE, G>, "values"_n, var_args, optional> values) { return values.as<OUT>(); };

inline constexpr auto combine_tsb_graph =
    [](wp<TSB<COMBINE_SCHEMA, G>, "values"_n, var_kwargs, optional> values) { return values.as<OUT>(); };

struct DictToTsdNode {
    In<TS<Dict<KEY, SCALAR>, DICT_INPUT_G>> value;
    Out<TSD<KEY, TS<SCALAR, DICT_OUTPUT_ITEM_G>, DICT_OUTPUT_G>> output;

    void evaluate() const {
        const auto values = value.value_view();
        if (!output.valid()) {
            output.clear();
        }

        output.for_each_key([&](const auto &existing) {
            if (!values.contains(existing)) {
                output.erase(existing);
            }
        });
        values.for_each([&](const auto &key, const auto &item) { output[key].set_value(item); });
    }
};

WiringPoint wire_dict_to_tsd(WiringPoint input, const TimeSeriesDictionaryType &output_type) {
    const auto &source = type_cast<TimeSeriesValueType>(input.type().dereferenced_type());
    const auto &dictionary = type_cast<DictScalarType>(source.value_type());
    const auto &output_item = type_cast<TimeSeriesValueType>(output_type.value_type());

    auto type_map = TypeMap{};
    type_map.set(::hg::details::scalar_variable_instance<KEY>(), &dictionary.key_type());
    type_map.set(::hg::details::scalar_variable_instance<SCALAR>(), &dictionary.mapped_type());
    type_map.set(::hg::details::guarantee_variable_instance<DICT_OUTPUT_ITEM_G>(),
                 *output_item.guarantee().value());
    type_map.set(::hg::details::guarantee_variable_instance<DICT_OUTPUT_G>(), *output_type.guarantee().value());

    static const auto converter = node<DictToTsdNode>();
    const auto arguments = std::array{WiringArgument{input}};
    auto &wiring = WiringContext::current().wiring();
    return *wiring.invoke(converter, arguments, &type_map);
}

struct conversion_overloads {
    static const TimeSeriesType *requested_result(const WiringArguments &arguments) {
        const auto *mapping = arguments.type_map().find(::hg::details::type_parameter<CONVERT_RESULT>());
        const auto *requested_mapping = mapping == nullptr ? nullptr : std::get_if<const Type *>(mapping);
        return requested_mapping == nullptr || *requested_mapping == nullptr
                   ? nullptr
                   : type_cast<TimeSeriesType>(*requested_mapping);
    }

    static RequirementResult require_combine_tsl(const WiringArguments &arguments) {
        const auto &requested = *arguments.resolved_output_type();
        const auto &captured = TSL<TS_T, SIZE, G>::type().resolve(arguments.type_map());
        if (!requested.accepts(captured)) {
            return reject("combine requires a compatible explicit TSL result type");
        }
        return accept;
    }

    static RequirementResult require_combine_tsb(const WiringArguments &arguments) {
        const auto &requested = *arguments.resolved_output_type();
        const auto &captured = TSB<COMBINE_SCHEMA, G>::type().resolve(arguments.type_map());
        if (!requested.accepts(captured)) {
            return reject("combine requires a compatible explicit TSB result type");
        }
        return accept;
    }

    static RequirementResult require_convert_result(const WiringArguments &arguments) {
        const auto *requested = requested_result(arguments);
        if (requested == nullptr || !requested->accepts(*arguments.resolved_output_type())) {
            return reject("convert requires a compatible explicit time-series result type");
        }
        return accept;
    }

    static TimeSeriesGuarantee dict_input_guarantee(const WiringArguments &arguments) {
        const auto &input = type_cast<TimeSeriesType>(arguments.resolved_type("value")).dereferenced_type();
        return *input.guarantee().value();
    }

    static const TimeSeriesDictionaryType *requested_dict_result(const WiringArguments &arguments) {
        const auto *requested = requested_result(arguments);
        return requested == nullptr ? nullptr : type_cast<TimeSeriesDictionaryType>(requested);
    }

    static RequirementResult require_convert_dict_result(const WiringArguments &arguments) {
        const auto result = require_convert_result(arguments);
        if (!result.accepted()) {
            return result;
        }

        const auto *requested = requested_dict_result(arguments);
        if (requested == nullptr) {
            return reject("convert requires a compatible explicit TSD result type");
        }
        const auto input_guarantee = dict_input_guarantee(arguments);
        const auto &input = type_cast<TimeSeriesValueType>(
            type_cast<TimeSeriesType>(arguments.resolved_type("value")).dereferenced_type());
        const auto &dictionary = type_cast<DictScalarType>(input.value_type());
        const auto output_guarantee = requested->guarantee().value().value_or(TimeSeriesGuarantee::ordinary);
        const auto item_guarantee = requested->value_type().guarantee().value().value_or(
            TimeSeriesGuarantee::ordinary);
        constexpr auto strongest_guarantee_provided_by_input = TimeSeriesGuarantee::deduplicated;
        if ((output_guarantee > strongest_guarantee_provided_by_input &&
             !satisfies(input_guarantee, output_guarantee)) ||
            (item_guarantee > strongest_guarantee_provided_by_input && !satisfies(input_guarantee, item_guarantee))) {
            return reject("convert requires a source guarantee for final or const dictionary outputs");
        }
        if ((output_guarantee == TimeSeriesGuarantee::deduplicated &&
             input_guarantee < TimeSeriesGuarantee::deduplicated && !dictionary.supports_equality()) ||
            (item_guarantee == TimeSeriesGuarantee::deduplicated &&
             input_guarantee < TimeSeriesGuarantee::deduplicated && !dictionary.mapped_type().supports_equality())) {
            return reject("convert requires equality support to produce deduplicated dictionary outputs");
        }
        return accept;
    }

    static RequirementResult require_matching_bundle_fields(const ResolvedHierarchicalScalarType &scalar_schema,
                                                            const TimeSeriesBundleType &series_schema,
                                                            BundleConversionDirection direction) {
        const auto scalar_fields = scalar_schema.fields();
        const auto series_fields = series_schema.schema().fields();
        if (scalar_fields.size() != series_fields.size()) {
            return reject("convert between Bundle and TSB requires matching field names");
        }

        for (const auto &scalar_field : scalar_fields) {
            const auto series_field = std::ranges::find(series_fields, scalar_field.name, &SchemaField::name);
            if (series_field == series_fields.end()) {
                return reject("convert between Bundle and TSB requires matching field names");
            }

            const auto *series_value = type_cast<TimeSeriesValueType>(series_field->type);
            if (series_value == nullptr) {
                return reject("convert between Bundle and TSB requires compatible scalar-valued fields");
            }
            const auto &scalar_value = type_cast<ScalarType>(*scalar_field.type);

            const auto &source_type = direction == BundleConversionDirection::bundle_to_tsb
                                          ? static_cast<const Type &>(scalar_value)
                                          : static_cast<const Type &>(series_value->value_type());
            const auto &destination_type = direction == BundleConversionDirection::bundle_to_tsb
                                               ? static_cast<const Type &>(series_value->value_type())
                                               : static_cast<const Type &>(scalar_value);
            if (!destination_type.accepts(source_type)) {
                return reject("convert between Bundle and TSB requires compatible scalar-valued fields");
            }
        }
        return accept;
    }

    // Copy a scalar list into a TSL snapshot.
    struct convert_list_to_tsl_impl {
        In<TS<List<SCALAR>, G>> value;
        Out<TSL<TS<SCALAR, G>, SIZE, G>> output;

        static std::size_t resolve(SIZE_DECLARATION, const WiringArguments &arguments) {
            const auto *requested = requested_result(arguments);
            const auto *list = requested == nullptr ? nullptr : type_cast<TimeSeriesListType>(&requested->target_type());
            return list == nullptr ? std::dynamic_extent : list->item_count();
        }

        static RequirementResult require(const WiringArguments &arguments) {
            const auto result = require_convert_result(arguments);
            if (!result.accepted()) {
                return result;
            }

            const auto *requested = requested_result(arguments);
            const auto *list =
                requested == nullptr ? nullptr : type_cast<TimeSeriesListType>(&requested->target_type());
            if (list == nullptr || list->item_count() == std::dynamic_extent) {
                return reject("convert requires a fixed TSL result");
            }
            return accept;
        }

        void evaluate() const {
            const auto values = value.value_view();
            if (values.size() != output.size()) {
                throw std::invalid_argument{"convert input list size does not match the fixed TSL result size"};
            }
            for (auto index = std::size_t{}; index < values.size(); ++index) {
                output[index].set_value(values[index]);
            }
        }
    };

    overload<convert, convert_list_to_tsl_impl> convert_list_to_tsl;

    // Copy a fixed TSL snapshot into a scalar list.
    struct convert_tsl_to_list_impl {
        In<TSL<TS<SCALAR, G>, SIZE, G>, InputValidity::all_valid> value;
        Out<TS<List<SCALAR>, G>> output;

        static RequirementResult require(const WiringArguments &arguments) {
            const auto result = require_convert_result(arguments);
            if (!result.accepted()) {
                return result;
            }

            const auto &source = type_cast<TimeSeriesType>(arguments.resolved_type("value"));
            const auto *list = type_cast<TimeSeriesListType>(&source.target_type());
            if (list == nullptr || list->item_count() == std::dynamic_extent) {
                return reject("convert requires a fixed TSL input");
            }
            return accept;
        }

        void evaluate() const {
            auto items = std::views::iota(std::size_t{}, value.size()) |
                         std::views::transform([&](std::size_t index) { return value[index].value_view(); });
            output.set(items);
        }
    };

    overload<convert, convert_tsl_to_list_impl> convert_tsl_to_list;

    // Copy a TSS snapshot into a scalar set.
    struct convert_tss_to_set_impl {
        In<TSS<KEY, G>> value;
        Out<TS<Set<KEY>, G>> output;

        static RequirementResult require(const WiringArguments &arguments) {
            return require_convert_result(arguments);
        }

        void evaluate(EvaluationContext *context) const {
            auto memory = context->runtime_graph().allocation();
            auto items = std::pmr::vector<Scalar<KEY>>{&memory.memory_resource()};
            items.reserve(value.size());
            value.for_each([&](const auto &item) { items.push_back(item); });
            output.set(items);
        }
    };

    overload<convert, convert_tss_to_set_impl> convert_tss_to_set;

    // Copy a TSD snapshot into a scalar dictionary.
    struct convert_tsd_to_dict_impl {
        In<TSD<KEY, TS<SCALAR, G>, G>, InputValidity::all_valid> value;
        Out<TS<Dict<KEY, SCALAR>, G>> output;

        static RequirementResult require(const WiringArguments &arguments) {
            return require_convert_result(arguments);
        }

        void evaluate(EvaluationContext *context) const {
            auto memory = context->runtime_graph().allocation();
            auto entries = std::pmr::vector<std::pair<Scalar<KEY>, Scalar<SCALAR>>>{&memory.memory_resource()};
            entries.reserve(value.size());
            value.for_each_key_value([&](const auto &key, const auto &item) {
                entries.emplace_back(key, item.value_view());
            });
            output.set(entries);
        }
    };

    overload<convert, convert_tsd_to_dict_impl> convert_tsd_to_dict;

    // Copy scalar collection members into a TSS snapshot.
    struct convert_list_to_tss_impl {
        In<TS<List<KEY>, G>> value;
        Out<TSS<KEY, G>> output;

        static RequirementResult require(const WiringArguments &arguments) {
            return require_convert_result(arguments);
        }

        void evaluate(EvaluationContext *context) const {
            const auto values = value.value_view();
            if (!output.valid()) {
                output.clear();
            }

            auto memory = context->runtime_graph().allocation();
            auto current = util::hash_set<Scalar<KEY>, ScalarHash, ScalarEqual>{};
            auto release = util::scope_exit{[&]() noexcept { current.release(memory); }};
            for (auto index = std::size_t{}; index < values.size(); ++index) {
                current.insert(values[index], memory);
            }

            output.for_each([&](const auto &existing) {
                if (!current.contains(existing)) {
                    output.erase(existing);
                }
            });
            for (auto index = std::size_t{}; index < values.size(); ++index) {
                output.insert(values[index]);
            }
        }
    };

    overload<convert, convert_list_to_tss_impl> convert_list_to_tss;

    struct convert_set_to_tss_impl {
        In<TS<Set<KEY>, G>> value;
        Out<TSS<KEY, G>> output;

        static RequirementResult require(const WiringArguments &arguments) {
            return require_convert_result(arguments);
        }

        void evaluate() const {
            const auto values = value.value_view();
            if (!output.valid()) {
                output.clear();
            }
            output.for_each([&](const auto &existing) {
                if (!values.contains(existing)) {
                    output.erase(existing);
                }
            });
            values.for_each([&](const auto &item) { output.insert(item); });
        }
    };

    overload<convert, convert_set_to_tss_impl> convert_set_to_tss;

    overload<convert> convert_dict_to_tsd{graph<CONVERT_RESULT>(
        require = require_convert_dict_result,
        [](const WiringArguments &arguments, wp<TS<Dict<KEY, SCALAR>, DICT_INPUT_G>, "value"_n> value)
            -> wp<CONVERT_RESULT> {
            const auto &requested = type_cast<TimeSeriesDictionaryType>(*arguments.resolved_output_type());
            const auto &source = type_cast<TimeSeriesType>(arguments.resolved_type("value")).dereferenced_type();
            const auto source_guarantee = *source.guarantee().value();
            const auto &requested_item = type_cast<TimeSeriesValueType>(requested.value_type());
            const auto &output_item = time_series_value_type(
                requested_item.value_type(), strongest(source_guarantee, *requested_item.guarantee().value()));
            const auto &output = time_series_dictionary_type(
                requested.key_type(), output_item, strongest(source_guarantee, *requested.guarantee().value()));
            return wp<CONVERT_RESULT>{wire_dict_to_tsd(value, output)};
        })};

    // Copy scalar Bundle fields into TSB fields using a wiring-time field-index map.
    struct convert_bundle_to_tsb_impl {
        In<TS<Bundle<SCALAR_SCHEMA>, G>> value;
        Scalar<List<i64>> field_mapping;
        Out<TSB<SERIES_SCHEMA, G>> output;

        void evaluate() const {
            const auto fields = value.value_view();
            for (auto series_index = std::size_t{}; series_index < output.size(); ++series_index) {
                const auto scalar_index = static_cast<std::size_t>(field_mapping[series_index].value());
                auto field = output[series_index];
                if (!fields.present(scalar_index)) {
                    field.invalidate();
                    continue;
                }
                field.apply(literal::ScalarLiteral(fields[scalar_index]));
            }
        }
    };

    static const SchemaType *bundle_to_tsb_schema(const WiringArguments &arguments) {
        const auto *requested = requested_result(arguments);
        if (requested == nullptr) {
            return nullptr;
        }

        return requested->target_type()
            .visit([](const TimeSeriesBundleType *bundle) { return &bundle->schema_type(); }, ddv::noop)
            .value_or(nullptr);
    }

    static RequirementResult require_bundle_to_tsb(const WiringArguments &arguments) {
        const auto result = require_convert_result(arguments);
        if (!result.accepted()) {
            return result;
        }

        const auto &source_type = type_cast<TimeSeriesType>(arguments.resolved_type("value"));
        const auto &source_value = type_cast<TimeSeriesValueType>(source_type.target_type());
        const auto &source_schema = static_cast<const ResolvedHierarchicalScalarType &>(
            type_cast<HierarchicalScalarType>(source_value.value_type()));
        const auto &resolved_schema =
            type_cast<TimeSeriesBundleType>(arguments.resolved_output_type()->target_type());
        return require_matching_bundle_fields(source_schema, resolved_schema,
                                              BundleConversionDirection::bundle_to_tsb);
    }

    overload<convert> convert_bundle_to_tsb{graph<CONVERT_RESULT>(
        resolve<schema_type<SERIES_SCHEMA>> = bundle_to_tsb_schema,
        require = require_bundle_to_tsb,
        [](const WiringArguments &arguments, wp<TS<Bundle<SCALAR_SCHEMA>, G>, "value"_n> value)
            -> wp<TSB<SERIES_SCHEMA, G>> {
            static const auto copy_fields = node<convert_bundle_to_tsb_impl>();

            const auto &source_type = type_cast<TimeSeriesType>(arguments.resolved_type("value"));
            const auto &source_value = type_cast<TimeSeriesValueType>(source_type.target_type());
            const auto &source_schema = static_cast<const ResolvedHierarchicalScalarType &>(
                type_cast<HierarchicalScalarType>(source_value.value_type()));
            const auto &series_schema =
                type_cast<TimeSeriesBundleType>(arguments.resolved_output_type()->target_type()).schema();

            auto field_indices = std::vector<i64>{};
            field_indices.reserve(series_schema.fields().size());
            for (const auto &series_field : series_schema.fields()) {
                const auto source_field = std::ranges::find(source_schema.fields(), series_field.name,
                                                            &SchemaField::name);
                field_indices.push_back(static_cast<i64>(
                    std::distance(source_schema.fields().begin(), source_field)));
            }

            return copy_fields(arguments.type_map(), value, ScalarValue<List<i64>>{field_indices});
        })};

    // Copy same-named scalar-valued TSB fields into a scalar Bundle.
    struct convert_tsb_to_bundle_impl {
        In<TSB<SERIES_SCHEMA, G>, InputValidity::all_valid> value;
        Scalar<List<i64>> field_mapping;
        Out<TS<Bundle<SCALAR_SCHEMA>, G>> output;

        static RequirementResult require(const WiringArguments &arguments) {
            const auto result = require_convert_result(arguments);
            if (!result.accepted()) {
                return result;
            }

            const auto &source_type = type_cast<TimeSeriesType>(arguments.resolved_type("value"));
            const auto &source_schema = type_cast<TimeSeriesBundleType>(source_type.target_type());
            const auto &result_value =
                type_cast<TimeSeriesValueType>(arguments.resolved_output_type()->target_type());
            const auto &result_schema = static_cast<const ResolvedHierarchicalScalarType &>(
                type_cast<HierarchicalScalarType>(result_value.value_type()));
            return require_matching_bundle_fields(result_schema, source_schema,
                                                  BundleConversionDirection::tsb_to_bundle);
        }

        void evaluate() const {
            const auto &scalar_runtime =
                static_cast<const TimeSeriesValueRuntimeType &>(output.runtime_type()).scalar_runtime_type();
            const auto &scalar_type = static_cast<const ResolvedHierarchicalScalarType &>(scalar_runtime.type());
            const auto &schema = static_cast<const Schema &>(scalar_type.schema_type());

            struct Construction {
                const In<TSB<SERIES_SCHEMA, G>, InputValidity::all_valid> *value;
                Scalar<List<i64>> field_mapping;
            } construction{&value, field_mapping};
            const auto construct_field = [](void *context, std::size_t index, const ScalarRuntimeType &runtime_type,
                                            void *destination, allocator &memory) {
                const auto &input = *static_cast<const Construction *>(context);
                const auto source_index = static_cast<std::size_t>(input.field_mapping[index].value());
                const auto field = In<TS<SCALAR>>{(*input.value)[source_index].input_data()};
                runtime_type.construct_from_input(destination, hg::details::scalar_data(field.value_view()), memory);
                return true;
            };

            auto bundle = hg::details::HierarchicalScalarValueFactory::make(
                schema, ScalarFieldConstruction{&construction, +construct_field});
            output.set_value(std::move(bundle));
        }
    };

    static const SchemaType *tsb_to_bundle_schema(const WiringArguments &arguments) {
        const auto *requested = requested_result(arguments);
        if (requested == nullptr) {
            return nullptr;
        }

        return requested->target_type()
            .visit([](const TimeSeriesValueType *value) -> const SchemaType * {
                const auto *schema = type_cast<HierarchicalScalarType>(&value->value_type());
                return schema == nullptr ? nullptr : &schema->schema_type();
            },
                  ddv::noop)
            .value_or(nullptr);
    }

    overload<convert> convert_tsb_to_bundle{graph<CONVERT_RESULT>(
        resolve<schema_type<SCALAR_SCHEMA>> = tsb_to_bundle_schema,
        require = convert_tsb_to_bundle_impl::require,
        [](const WiringArguments &arguments, wp<TSB<SERIES_SCHEMA, G>, "value"_n> value)
            -> wp<TS<Bundle<SCALAR_SCHEMA>, G>> {
            static const auto convert = node<convert_tsb_to_bundle_impl>();

            const auto &source_type = type_cast<TimeSeriesType>(arguments.resolved_type("value"));
            const auto &source_schema = type_cast<TimeSeriesBundleType>(source_type.target_type());
            const auto &result_value =
                type_cast<TimeSeriesValueType>(arguments.resolved_output_type()->target_type());
            const auto &result_type = type_cast<HierarchicalScalarType>(result_value.value_type());
            const auto &result_schema = static_cast<const Schema &>(result_type.schema_type());

            auto field_indices = std::vector<i64>{};
            field_indices.reserve(result_schema.field_count());
            for (const auto &field : result_schema.fields()) {
                field_indices.push_back(static_cast<i64>(*source_schema.find_item_index(field.name)));
            }

            return convert(arguments.type_map(), value, ScalarValue<List<i64>>{field_indices});
        })};

    overload<combine> combine_tsl{graph<OUT>(
        require = require_combine_tsl,
        combine_tsl_graph)};

    overload<combine> combine_tsb{graph<OUT>(
        require = require_combine_tsb,
        combine_tsb_graph)};
};

} // namespace

void register_conversion_operators() { register_overloads<conversion_overloads>(); }

} // namespace hg::operators::details
