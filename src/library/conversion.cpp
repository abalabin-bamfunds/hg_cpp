#include "registration.hpp"

#include <hg/graph.hpp>
#include <hg/graph/details/dispatch_cast.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/library/operators.hpp>
#include <hg/node.hpp>
#include <hg/overload.hpp>
#include <hg/scalar/bundle/scalar.hpp>
#include <hg/scalar/bundle/value.hpp>
#include <hg/scalar/enum/runtime_type.hpp>
#include <hg/scalar/list/scalar.hpp>
#include <hg/scalar/list/scalar_type.hpp>
#include <hg/scalar/opaque.hpp>
#include <hg/scalar/set/scalar.hpp>
#include <hg/scalar/dict/scalar.hpp>
#include <hg/scalar/dict/scalar_type.hpp>
#include <hg/scalar/value.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/tsb/tsb_input.hpp>
#include <hg/time_series/tsb/tsb_output.hpp>
#include <hg/time_series/tsb/details/wiring.hpp>
#include <hg/time_series/tss/tss_input.hpp>
#include <hg/time_series/tss/tss_output.hpp>
#include <hg/type/time_series_set_type.hpp>
#include <hg/time_series/tsd/tsd_input.hpp>
#include <hg/time_series/tsd/tsd_output.hpp>
#include <hg/time_series/tsl/tsl.hpp>
#include <hg/time_series/tsl/tsl_type.hpp>
#include <hg/type/time_series_dict_type.hpp>
#include <hg/type/time_series_reference_type.hpp>
#include <hg/type/time_series_value_type.hpp>
#include <hg/type/time_series_list_type.hpp>
#include <hg/util/hash_set.hpp>
#include <hg/util/scope_exit.hpp>

#include <array>
#include <cstddef>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace hg::operators::details {
namespace {

using namespace hg::literals;

inline constexpr auto G = guarantee_variable<"CONVERSION_G">;
inline constexpr auto DOWNCAST_OUTPUT_G = guarantee_variable<"DOWNCAST_OUTPUT_G">;
inline constexpr auto DICT_INPUT_G = guarantee_variable<"CONVERSION_DICT_INPUT_G">;
inline constexpr auto DICT_OUTPUT_G = guarantee_variable<"CONVERSION_DICT_OUTPUT_G">;
inline constexpr auto DICT_OUTPUT_ITEM_G = guarantee_variable<"CONVERSION_DICT_OUTPUT_ITEM_G">;
using KEY = ScalarVariable<"CONVERSION_KEY", Hashable>;
using SIZE_DECLARATION = std::remove_cv_t<decltype(SIZE)>;
template <template <typename, auto...> typename Field>
using COMBINE_SCHEMA = BundleSchemaVariableDeclaration<"COMBINE_SCHEMA", Field>;
template <template <typename, auto...> typename Field>
using COMBINE_INPUT_SCHEMA = BundleSchemaVariableDeclaration<"COMBINE_INPUT_SCHEMA", Field>;
template <template <typename, auto...> typename Field>
using COMBINE_COLUMNS_INPUT_SCHEMA = BundleSchemaVariableDeclaration<"COMBINE_COLUMNS_INPUT_SCHEMA", Field>;
template <template <typename, auto...> typename Field>
using COMBINE_COLUMNS_OUTPUT_SCHEMA = BundleSchemaVariableDeclaration<"COMBINE_COLUMNS_OUTPUT_SCHEMA", Field>;
using COMBINE_COLUMNS_KEY = ScalarVariable<"COMBINE_COLUMNS_KEY", Hashable>;
enum class BundleConversionDirection { bundle_to_tsb, tsb_to_bundle };

template <template <typename, auto...> typename Field>
using SCALAR_SCHEMA = BundleSchemaVariableDeclaration<"CONVERSION_SCALAR_SCHEMA", Field>;
template <template <typename, auto...> typename Field>
using SERIES_SCHEMA = BundleSchemaVariableDeclaration<"CONVERSION_SERIES_SCHEMA", Field>;

inline constexpr auto combine_tsl_graph =
    [](wp<TSL<TS_T, SIZE, G>, "values"_n, var_args, optional> values) { return values.as<OUT>(); };

inline constexpr auto combine_tsb_graph = [](const WiringArguments &arguments,
                                             wp<TSB<COMBINE_SCHEMA, G>, "values"_n, var_kwargs, optional> values)
    -> wp<OUT> {
    const auto &output_type = type_cast<TimeSeriesBundleType>(arguments.resolved_output_type()->target_type());
    const auto &input_type = type_cast<TimeSeriesBundleType>(values.type().target_type());
    if (input_type.item_count() == output_type.item_count()) {
        return static_cast<WiringPoint>(values).as<OUT>();
    }

    auto fields = std::vector<WiringArgument>{};
    fields.reserve(output_type.item_count());

    for (auto index = std::size_t{}; index < output_type.item_count(); ++index) {
        const auto name = output_type.item_name(index);
        const auto input_index = input_type.find_item_index(name);
        auto argument = input_index
                            ? hg::details::time_series_bundle_argument(values, *input_index)
                            : WiringArgument{operators::nothing[hg::type<TS_T> = output_type.item_type(index)]()};
        argument.set_name(name);
        argument.clear_variadic_capture_mode();
        fields.push_back(std::move(argument));
    }

    return wp<OUT>{hg::details::make_free_time_series_bundle(fields, output_type)};
};

struct combine_columns_impl {
    In<TSB<COMBINE_COLUMNS_INPUT_SCHEMA>, optional> columns;
    Out<TSD<COMBINE_COLUMNS_KEY, TSB<COMBINE_COLUMNS_OUTPUT_SCHEMA>>> output;

    In<TSD<COMBINE_COLUMNS_KEY, REF<TS_T>>> column(std::size_t index) const {
        return In<TSD<COMBINE_COLUMNS_KEY, REF<TS_T>>>{columns.input_data().item(static_cast<item_id_t>(index))};
    }

    bool contains_key(const Scalar<COMBINE_COLUMNS_KEY> &key) const {
        for (auto index = std::size_t{}; index < columns.size(); ++index) {
            const auto values = column(index);
            if (values.valid() && values.contains(key)) {
                return true;
            }
        }

        return false;
    }

    void update_field(const auto &field, const Scalar<COMBINE_COLUMNS_KEY> &key, std::size_t index) const {
        const auto values = column(index);
        field.visit([&](Out<REF<TS_T>> *typed_field) {
            if (!values.valid() || !values.contains(key)) {
                typed_field->invalidate();
                return;
            }

            typed_field->copy(values[key]);
        }, ddv::noop);
    }

    void reconcile(const Scalar<COMBINE_COLUMNS_KEY> &key) const {
        if (!contains_key(key)) {
            output.erase(key);
            return;
        }

        auto row = output[key];
        for (auto index = std::size_t{}; index < columns.size(); ++index) {
            update_field(row[index], key, index);
        }
    }

    void remove_column_key(const Scalar<COMBINE_COLUMNS_KEY> &key, std::size_t index) const {
        if (!contains_key(key)) {
            output.erase(key);
            return;
        }

        update_field(output[key][index], key, index);
    }

    void evaluate() const {
        if (!columns.valid()) {
            output.invalidate();
            return;
        }

        auto full_reconcile = !output.valid() || columns.became_valid();
        for (auto index = std::size_t{}; index < columns.size(); ++index) {
            const auto values = column(index);
            full_reconcile |= values.became_valid() || values.became_invalid() || values.has_item_id_remapping();
        }

        if (!output.valid()) {
            output.clear();
        }

        if (full_reconcile) {
            output.for_each_key([&](const auto &key) {
                reconcile(key);
            });
            for (auto index = std::size_t{}; index < columns.size(); ++index) {
                const auto values = column(index);
                if (!values.valid()) {
                    continue;
                }
                values.for_each_key([&](const auto &key) {
                    if (!output.contains(key)) {
                        reconcile(key);
                    }
                });
            }
            return;
        }

        for (auto index = std::size_t{}; index < columns.size(); ++index) {
            const auto values = column(index);
            if (!values.modified()) {
                continue;
            }

            values.for_each_modified([&](const auto &key) {
                if (!output.contains(key)) {
                    reconcile(key);
                    return;
                }

                update_field(output[key][index], key, index);
            });
            values.for_each_removed([&](const auto &key) { remove_column_key(key, index); });
        }
    }
};

inline constexpr auto combine_tsl_mixed_graph =
    [](wp<TSB<COMBINE_SCHEMA>, "values"_n, var_args, optional> values) -> wp<OUT> {
    auto items = std::vector<WiringPoint>{};
    items.reserve(values.size());
    for (auto index = std::size_t{}; index < values.size(); ++index) {
        const auto argument = values[index];
        if (argument.is_scalar()) {
            items.push_back(static_cast<WiringPoint>(operators::const_(argument)));
        } else {
            items.push_back(argument.time_series());
        }
    }
    const auto result = tsl(std::span<const WiringPoint>{items});
    return result.as<OUT>();
};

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
    // Cast.
    overload<cast> cast_impl{graph<OUT>(
        [](const WiringArguments &arguments, wp<TS_T, optional, valid_items> value) -> wp<OUT> {
            const auto *target_type = arguments.resolved_output_type();
            if (target_type == nullptr || !target_type->is_resolved()) {
                throw WiringError{"cast requires a resolved target type"};
            }
            return wp<OUT>{hg::details::wiring_cast(value, *target_type)};
        })};

    struct downcast_ts_checked {
        In<TS<SCALAR, G>, optional> value;
        Scalar<Opaque<const ScalarType *>> target_type;
        State<const ScalarType *> last_concrete_type;
        State<bool> last_type_matches;
        Out<TS<SCALAR, DOWNCAST_OUTPUT_G>> output;

        static TimeSeriesGuarantee resolve(decltype(DOWNCAST_OUTPUT_G), const WiringArguments &arguments) {
            const auto &value_type = type_cast<TimeSeriesType>(arguments.resolved_type("value"));
            return weakest(*value_type.guarantee().value(), TimeSeriesGuarantee::final);
        }

        bool accepts(const ScalarType &concrete_type) const {
            if (*last_concrete_type != &concrete_type) {
                *last_concrete_type = &concrete_type;
                *last_type_matches = target_type.value()->accepts(concrete_type);
            }
            return *last_type_matches;
        }

        void evaluate() const {
            if (!value.valid()) {
                output.invalidate();
                return;
            }

            const auto next = value.value_view();
            if (!accepts(next.concrete_type())) {
                output.invalidate();
                return;
            }
            output.copy(value);
        }
    };

    overload<downcast> downcast_impl{graph<OUT>(
        [](const WiringArguments &arguments, wp<TS_T, optional, valid_items> value, bool unchecked) -> wp<OUT> {
            const auto &source_type = value.type();
            const auto *target_type = arguments.resolved_output_type();
            if (target_type == nullptr || !target_type->is_resolved()) {
                throw WiringError{"downcast requires a resolved target type"};
            }
            if (target_type->accepts(source_type)) {
                return wp<OUT>{hg::details::wiring_cast(value, *target_type)};
            }

            const auto *source_reference = type_cast<TimeSeriesReferenceType>(&source_type);
            const auto *target_reference = type_cast<TimeSeriesReferenceType>(target_type);
            const auto &source_series_type =
                source_reference == nullptr ? source_type : source_reference->target_type();
            const auto *source_value_type = type_cast<TimeSeriesValueType>(&source_series_type);
            const auto *target_value_type = type_cast<TimeSeriesValueType>(
                target_reference == nullptr ? target_type : &target_reference->target_type());
            if (source_value_type == nullptr || target_value_type == nullptr) {
                throw WiringError{"downcast supports only scalar TS and REF<TS> forms"};
            }

            const auto &target_scalar = target_value_type->value_type();
            const auto source_value_point = source_reference == nullptr
                                                ? static_cast<WiringPoint>(value)
                                                : hg::details::wiring_cast(
                                                      value, source_reference->dereferenced_type());

            if (unchecked) {
                const auto source_for_dispatch = [&] {
                    if (target_reference == nullptr) {
                        return source_value_point;
                    }
                    if (source_reference != nullptr) {
                        return static_cast<WiringPoint>(value);
                    }
                    return hg::details::wiring_cast(
                        value, time_series_reference_type(source_series_type, TimeSeriesGuarantee::const_));
                }();
                const auto &source_dispatch_type = source_for_dispatch.type();
                const auto &source_dispatch_series =
                    target_reference == nullptr
                        ? source_dispatch_type
                        : type_cast<TimeSeriesReferenceType>(source_dispatch_type).target_type();
                const auto &target_dispatch_series = time_series_value_type(
                    target_scalar, source_dispatch_series.guarantee().value().value());
                const auto &target_dispatch_type =
                    target_reference == nullptr
                        ? static_cast<const TimeSeriesType &>(target_dispatch_series)
                        : static_cast<const TimeSeriesType &>(time_series_reference_type(
                              target_dispatch_series, source_dispatch_type.guarantee().value().value()));
                const auto narrowed = hg::details::dispatch_cast(source_for_dispatch, target_dispatch_type);
                return wp<OUT>{hg::details::wiring_cast(narrowed, *target_type)};
            }

            if (target_reference != nullptr) {
                throw WiringError{"checked downcast produces a TS value; use unchecked=True for REF<TS> output"};
            }

            static const auto value_implementation = node<downcast_ts_checked>();
            const auto checked = value_implementation(
                "value"_n = source_value_point,
                "target_type"_n = ScalarValue<Opaque<const ScalarType *>>{&target_scalar});
            const auto &target_dispatch_type =
                time_series_value_type(target_scalar, checked.type().guarantee().value().value());
            const auto narrowed = hg::details::dispatch_cast(checked, target_dispatch_type);
            return wp<OUT>{hg::details::wiring_cast(narrowed, *target_type)};
        })};

    struct combine_columns_graph {
        wp<TSB<COMBINE_SCHEMA>, "columns"_n> columns;

        static const TimeSeriesBundleType *columns_type(const WiringArguments &arguments) {
            const auto *time_series = type_cast<TimeSeriesType>(&arguments.resolved_type("columns"));
            return time_series == nullptr ? nullptr
                                          : type_cast<TimeSeriesBundleType>(&time_series->dereferenced_type());
        }

        static RequirementResult require(const WiringArguments &arguments) {
            const auto *source = columns_type(arguments);
            if (source == nullptr || source->item_count() == 0) {
                return reject("combine requires a non-empty TSB of TSD columns");
            }

            const ScalarType *key_type = nullptr;
            for (auto index = std::size_t{}; index < source->item_count(); ++index) {
                const auto *dictionary = type_cast<TimeSeriesDictionaryType>(&source->item_type(index).dereferenced_type());
                if (dictionary == nullptr) {
                    return reject("combine requires every TSB field to be a TSD");
                }
                if (key_type == nullptr) {
                    key_type = &dictionary->key_type();
                } else if (key_type != &dictionary->key_type()) {
                    return reject("combine requires every TSD column to have the same key type");
                }
            }

            return accept;
        }

        static const TimeSeriesType *resolve(OUT, const WiringArguments &arguments) {
            if (!require(arguments).accepted()) {
                return nullptr;
            }
            const auto *source = columns_type(arguments);

            const auto &key_type =
                type_cast<TimeSeriesDictionaryType>(source->item_type(0).dereferenced_type()).key_type();
            auto fields = std::vector<SchemaField>{};
            fields.reserve(source->item_count());
            for (auto index = std::size_t{}; index < source->item_count(); ++index) {
                const auto &dictionary =
                    type_cast<TimeSeriesDictionaryType>(source->item_type(index).dereferenced_type());
                const auto &reference = time_series_reference_type(
                    dictionary.value_type().dereferenced_type(), TimeSeriesGuarantee::ordinary);
                fields.push_back({source->item_name(index), &reference.dereferenced_type(),
                                  source->schema().field(index).optional});
            }

            const auto &row = TimeSeriesBundleType::from_fields(fields);
            return &time_series_dictionary_type(key_type, row, TimeSeriesGuarantee::ordinary);
        }

        wp<OUT> wire() const {
            const auto &source = type_cast<TimeSeriesBundleType>(columns.type().dereferenced_type());
            const auto &key_type = type_cast<TimeSeriesDictionaryType>(source.item_type(0).dereferenced_type()).key_type();
            auto input_fields = std::vector<SchemaField>{};
            auto output_fields = std::vector<SchemaField>{};
            auto field_arguments = std::vector<WiringArgument>{};
            input_fields.reserve(source.item_count());
            output_fields.reserve(source.item_count());
            field_arguments.reserve(source.item_count());

            for (auto index = std::size_t{}; index < source.item_count(); ++index) {
                const auto &field = source.schema().field(index);
                const auto &dictionary = type_cast<TimeSeriesDictionaryType>(source.item_type(index).dereferenced_type());
                const auto &item_type = dictionary.value_type().dereferenced_type();
                const auto &reference_type = time_series_reference_type(item_type, TimeSeriesGuarantee::ordinary);
                const auto &reference_dictionary =
                    time_series_dictionary_type(key_type, reference_type, TimeSeriesGuarantee::ordinary);

                input_fields.push_back({field.name, &reference_dictionary, field.optional});
                output_fields.push_back({field.name, &reference_type, field.optional});

                auto argument = hg::details::time_series_bundle_argument(static_cast<WiringPoint>(columns), index);
                argument.replace_time_series(argument.time_series().as(reference_dictionary));
                argument.set_resolution_type(reference_dictionary);
                argument.set_name(field.name);
                field_arguments.push_back(std::move(argument));
            }

            const auto &input_bundle = TimeSeriesBundleType::from_fields(input_fields);
            const auto &output_bundle = TimeSeriesBundleType::from_fields(output_fields);
            const auto columns_with_references =
                hg::details::make_free_time_series_bundle(std::span<const WiringArgument>{field_arguments},
                                                          input_bundle);

            static const auto implementation = node<combine_columns_impl>();
            return wp<OUT>{implementation[
                type<schema_type<COMBINE_COLUMNS_INPUT_SCHEMA>> = input_bundle.schema_type(),
                type<schema_type<COMBINE_COLUMNS_OUTPUT_SCHEMA>> = output_bundle.schema_type(),
                type<COMBINE_COLUMNS_KEY> = key_type]("columns"_n = columns_with_references)};
        }
    };

    static const TimeSeriesType *requested_result(const WiringArguments &arguments) {
        const auto *mapping = arguments.type_map().find(::hg::details::type_parameter<CONVERT_RESULT>());
        const auto *requested_mapping = mapping == nullptr ? nullptr : std::get_if<const Type *>(mapping);
        return requested_mapping == nullptr || *requested_mapping == nullptr
                   ? nullptr
                   : type_cast<TimeSeriesType>(*requested_mapping);
    }

    static const TimeSeriesType *requested_combine_result(const WiringArguments &arguments) {
        const auto *mapping = arguments.type_map().find(::hg::details::type_parameter<OUT>());
        const auto *requested_mapping = mapping == nullptr ? nullptr : std::get_if<const Type *>(mapping);
        return requested_mapping == nullptr || *requested_mapping == nullptr
                   ? nullptr
                   : type_cast<TimeSeriesType>(*requested_mapping);
    }

    static const SchemaType &infer_combine_capture_schema(
        const WiringArguments &arguments, const auto &target_scalar_type) {
        auto fields = std::vector<SchemaField>{};
        fields.reserve(arguments.size());
        for (auto index = std::size_t{}; index < arguments.size(); ++index) {
            const auto &original = arguments.original_type(index);
            if (const auto *series = type_cast<TimeSeriesType>(&original)) {
                fields.push_back({arguments.argument_name(index), series});
                continue;
            }

            const auto *original_scalar = type_cast<ScalarType>(&original);
            const auto *scalar = target_scalar_type(index);
            if (scalar == nullptr) {
                scalar = original_scalar;
            }
            if (scalar == nullptr) {
                throw WiringError{"combine requires scalar or scalar time-series arguments"};
            }
            const auto guarantee = arguments.present(index) ? TimeSeriesGuarantee::const_
                                                             : TimeSeriesGuarantee::final;
            fields.push_back({arguments.argument_name(index), &time_series_value_type(*scalar, guarantee)});
        }
        return TimeSeriesBundleType::from_fields(fields).schema_type();
    }

    static RequirementResult require_combine_tsl(const WiringArguments &arguments) {
        const auto *requested_result = requested_combine_result(arguments);
        if (requested_result == nullptr ||
            type_cast<TimeSeriesListType>(&requested_result->target_type()) == nullptr) {
            return reject("combine requires a compatible explicit TSL result type");
        }

        const auto &requested = *arguments.resolved_output_type();
        const auto &captured = TSL<TS_T, SIZE, G>::type().resolve(arguments.type_map());
        if (!requested.accepts(captured)) {
            return reject("combine requires a compatible explicit TSL result type");
        }
        return accept;
    }

    static RequirementResult require_combine_tsl_mixed(const WiringArguments &arguments) {
        const auto *requested_result = requested_combine_result(arguments);
        const auto *requested_list =
            requested_result == nullptr ? nullptr : type_cast<TimeSeriesListType>(&requested_result->target_type());
        if (requested_list == nullptr) {
            return reject("combine requires a compatible fixed TSL result type");
        }
        if (type_cast<TimeSeriesValueType>(&requested_list->item_type()) == nullptr) {
            return reject("combine requires scalar-valued TSL items");
        }

        const auto &requested = *arguments.resolved_output_type();
        const auto &resolved_list = type_cast<TimeSeriesListType>(requested.target_type());
        const auto &captured =
            type_cast<TimeSeriesBundleType>(TSB<COMBINE_SCHEMA>::type().resolve(arguments.type_map()));
        if (resolved_list.item_count() == std::dynamic_extent ||
            resolved_list.item_count() != captured.item_count()) {
            return reject("combine requires a compatible fixed TSL result type");
        }
        const auto &requested_value = type_cast<TimeSeriesValueType>(resolved_list.item_type());

        auto item_types = std::vector<const TimeSeriesType *>{};
        item_types.reserve(captured.item_count());
        for (auto index = std::size_t{}; index < captured.item_count(); ++index) {
            const auto &series = captured.item_type(index).dereferenced_type();
            const auto *value = type_cast<TimeSeriesValueType>(&series);
            if (value == nullptr || &value->value_type() != &requested_value.value_type()) {
                return reject("combine requires arguments with the exact TSL item type");
            }
            item_types.push_back(&series);
        }
        auto has_scalar = false;
        for (auto index = std::size_t{}; index < arguments.size(); ++index) {
            has_scalar |= type_cast<ScalarType>(&arguments.original_type(index)) != nullptr;
        }
        if (!has_scalar) {
            return reject("combine requires at least one scalar argument");
        }
        const auto &candidate = TimeSeriesListType::from_items(item_types, TimeSeriesGuarantee::ordinary);
        if (!requested.accepts(candidate)) {
            return reject("combine requires a compatible explicit TSL result type");
        }
        return accept;
    }

    static RequirementResult require_combine_list(const WiringArguments &arguments) {
        const auto *requested_result = requested_combine_result(arguments);
        const auto *requested_output_value =
            requested_result == nullptr ? nullptr : type_cast<TimeSeriesValueType>(&requested_result->target_type());
        const auto *requested_output_list = requested_output_value == nullptr
                                               ? nullptr
                                               : type_cast<ListScalarType>(&requested_output_value->value_type());
        if (requested_output_list == nullptr) {
            return reject("combine requires an explicit scalar List result type");
        }

        const auto &requested = *arguments.resolved_output_type();
        const auto &requested_value = type_cast<TimeSeriesValueType>(requested.target_type());
        const auto &requested_list = type_cast<ListScalarType>(requested_value.value_type());
        const auto &captured =
            type_cast<TimeSeriesBundleType>(TSB<COMBINE_SCHEMA>::type().resolve(arguments.type_map()));
        if (captured.item_count() != arguments.size()) {
            return reject("combine requires scalar or scalar time-series arguments");
        }
        for (auto index = std::size_t{}; index < captured.item_count(); ++index) {
            const auto *value = type_cast<TimeSeriesValueType>(&captured.item_type(index).dereferenced_type());
            const auto *scalar_type = value == nullptr ? nullptr : &value->value_type();
            if (scalar_type == nullptr || scalar_type != &requested_list.item_type()) {
                return reject("combine requires arguments with the exact result item type");
            }
        }
        return accept;
    }

    static RequirementResult require_combine_tss(const WiringArguments &arguments) {
        const auto *requested_result = requested_combine_result(arguments);
        const auto *requested_set = requested_result == nullptr
                                       ? nullptr
                                       : type_cast<TimeSeriesSetType>(&requested_result->target_type());
        if (requested_set == nullptr) {
            return reject("combine requires an explicit TSS result type");
        }

        const auto &requested = *arguments.resolved_output_type();
        const auto &resolved_set = type_cast<TimeSeriesSetType>(requested.target_type());
        const auto &captured =
            type_cast<TimeSeriesBundleType>(TSB<COMBINE_SCHEMA>::type().resolve(arguments.type_map()));
        for (auto index = std::size_t{}; index < captured.item_count(); ++index) {
            const auto *value = type_cast<TimeSeriesValueType>(&captured.item_type(index).dereferenced_type());
            const auto *item_type = value == nullptr ? nullptr : &value->value_type();
            if (item_type == nullptr || item_type != &resolved_set.item_type()) {
                return reject("combine requires arguments with the exact TSS item type");
            }
        }

        const auto &candidate = time_series_set_type(resolved_set.item_type(), TimeSeriesGuarantee::ordinary);
        if (!requested.accepts(candidate)) {
            return reject("combine requires a TSS guarantee supported by its inputs");
        }
        return accept;
    }

    static const ResolvedHierarchicalScalarType *requested_combine_bundle_schema(const WiringArguments &arguments) {
        const auto *requested = requested_combine_result(arguments);
        const auto *value = requested == nullptr ? nullptr : type_cast<TimeSeriesValueType>(&requested->target_type());
        const auto *schema = value == nullptr ? nullptr : type_cast<HierarchicalScalarType>(&value->value_type());
        return schema == nullptr
                   ? nullptr
                   : &static_cast<const ResolvedHierarchicalScalarType &>(schema->resolve(arguments.type_map()));
    }

    static RequirementResult require_combine_bundle(const WiringArguments &arguments) {
        const auto *schema = requested_combine_bundle_schema(arguments);
        if (schema == nullptr) {
            return reject("combine requires an explicit scalar Bundle result type");
        }

        const auto &requested = *arguments.resolved_output_type();
        if (!satisfies(TimeSeriesGuarantee::ordinary,
                       requested.guarantee().value().value_or(TimeSeriesGuarantee::ordinary))) {
            return reject("combine requires a Bundle guarantee supported by its inputs");
        }

        auto supplied = std::vector<bool>(schema->fields().size());
        const auto &captured =
            type_cast<TimeSeriesBundleType>(TSB<COMBINE_SCHEMA>::type().resolve(arguments.type_map()));
        for (auto index = std::size_t{}; index < arguments.size(); ++index) {
            const auto name = arguments.argument_name(index);
            const auto field = std::ranges::find(schema->fields(), name, &SchemaField::name);
            if (field == schema->fields().end()) {
                return reject("combine received a field that is absent from the scalar Bundle schema");
            }
            const auto field_index = static_cast<std::size_t>(std::distance(schema->fields().begin(), field));
            supplied[field_index] = true;

            const auto &series = captured.item_type(index).dereferenced_type();
            const auto *value = type_cast<TimeSeriesValueType>(&series);
            const auto *item_type = value == nullptr ? nullptr : &value->value_type();
            if (item_type == nullptr || !field->type->accepts(*item_type)) {
                return reject("combine requires compatible scalar Bundle field types");
            }
        }

        for (auto index = std::size_t{}; index < schema->fields().size(); ++index) {
            if (!schema->fields()[index].optional && !supplied[index]) {
                return reject("combine requires every required scalar Bundle field");
            }
        }
        return accept;
    }

    static RequirementResult require_combine_tsb(const WiringArguments &arguments) {
        const auto *requested_result = requested_combine_result(arguments);
        if (requested_result == nullptr ||
            type_cast<TimeSeriesBundleType>(&requested_result->target_type()) == nullptr) {
            const auto received = requested_result == nullptr ? std::string{"an unspecified type"}
                                                              : std::string{requested_result->format_name()};
            return reject("combine requires a TSB result type, received " + received);
        }

        const auto &requested = *arguments.resolved_output_type();
        const auto &requested_bundle = type_cast<TimeSeriesBundleType>(requested.target_type());

        const auto &captured = TSB<COMBINE_SCHEMA, G>::type().resolve(arguments.type_map());
        const auto &captured_bundle = type_cast<TimeSeriesBundleType>(captured);

        for (auto index = std::size_t{}; index < captured_bundle.item_count(); ++index) {
            if (!requested_bundle.find_item_index(captured_bundle.item_name(index))) {
                return reject("combine received unknown TSB field '" +
                              std::string{captured_bundle.item_name(index).text()} + "'");
            }
        }

        if (requested.accepts(captured)) {
            return accept;
        }

        for (auto index = std::size_t{}; index < requested_bundle.item_count(); ++index) {
            const auto name = requested_bundle.item_name(index);
            const auto input_index = captured_bundle.find_item_index(name);
            if (!input_index) {
                const auto &nothing_type =
                    requested_bundle.item_type(index).with_guarantee(TimeSeriesGuarantee::final);
                if (!requested_bundle.item_type(index).accepts(nothing_type)) {
                    return reject("combine cannot fill TSB field '" + std::string{name.text()} +
                                  "' with nothing under its requested guarantee");
                }
                continue;
            }

            const auto &expected = requested_bundle.item_type(index);
            const auto &supplied = captured_bundle.item_type(*input_index);
            if (!expected.accepts(supplied)) {
                return reject("combine field '" + std::string{name.text()} + "': expected " +
                              std::string{expected.format_name()} + ", received " +
                              std::string{supplied.format_name()});
            }
        }

        const auto &captured_root = requested_bundle.with_guarantee(captured_bundle.guarantee());
        if (!requested.accepts(captured_root)) {
            return reject("combine requires a TSB guarantee supported by its inputs");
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

    struct convert_enum_to_i64_impl {
        In<TS<ENUM, G>> value;
        Out<TS<i64, G>> output;

        static RequirementResult require(const WiringArguments &arguments) { return require_convert_result(arguments); }

        void evaluate() const {
            if (!value.valid()) {
                output.invalidate();
                return;
            }

            const auto source = value.value_view();
            const auto &type = source.type();
            const auto bits = source.value_bits();
            if (type.underlying_is_signed()) {
                output.set(type.signed_value(bits));
                return;
            }
            if (bits > static_cast<std::uint64_t>(std::numeric_limits<i64>::max())) {
                throw std::overflow_error{"enum value does not fit i64"};
            }
            output.set(static_cast<i64>(bits));
        }
    };

    overload<convert, convert_enum_to_i64_impl> convert_enum_to_i64;

    struct convert_i64_to_enum_impl {
        In<TS<i64, G>> value;
        Out<TS<ENUM, G>> output;

        static RequirementResult require(const WiringArguments &arguments) {
            const auto result = require_convert_result(arguments);
            if (!result.accepted()) {
                return result;
            }

            const auto *output_type = arguments.resolved_output_type();
            const auto *value_type = output_type == nullptr
                                         ? nullptr
                                         : type_cast<TimeSeriesValueType>(&output_type->dereferenced_type());
            if (value_type == nullptr || !hg::details::is_enum_scalar(value_type->value_type())) {
                return reject("convert requires an enum result type for i64-to-enum conversion");
            }
            return accept;
        }

        static const ScalarType *resolve(ENUM, const WiringArguments &arguments) {
            const auto *requested = requested_result(arguments);
            if (requested == nullptr) {
                return nullptr;
            }

            const auto *value_type = type_cast<TimeSeriesValueType>(&requested->dereferenced_type());
            if (value_type == nullptr || !hg::details::is_enum_scalar(value_type->value_type())) {
                return nullptr;
            }
            return &value_type->value_type();
        }

        struct Construction {
            std::uint64_t bits;

            static void construct(void *context, const ScalarRuntimeType &runtime_type, void *destination,
                                  allocator &memory) {
                const auto bits = static_cast<const Construction *>(context)->bits;
                static_cast<const EnumScalarRuntimeType &>(runtime_type).construct_from_bits(destination, bits, memory);
            }
        };

        void evaluate() const {
            if (!value.valid()) {
                output.invalidate();
                return;
            }

            const auto input = value.value();
            const auto &time_series_runtime =
                static_cast<const TimeSeriesValueRuntimeType &>(output.runtime_type());
            const auto &runtime_type =
                static_cast<const EnumScalarRuntimeType &>(time_series_runtime.scalar_runtime_type());
            const auto &type = runtime_type.type();
            if (!type.accepts_integer(input)) {
                throw std::overflow_error{"i64 value does not fit the enum underlying type"};
            }

            auto construction = Construction{type.normalize_value_bits(static_cast<std::uint64_t>(input))};
            output.set_value(ScalarValue<>::from_construction(
                runtime_type, {&construction, &Construction::construct}));
        }
    };

    overload<convert, convert_i64_to_enum_impl> convert_i64_to_enum;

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

    // Copy the occupied items of a TSL snapshot into a scalar list.
    struct convert_tsl_to_list_impl {
        In<TSL<TS<SCALAR, G>, SIZE, G>, InputValidity::all_valid> value;
        Out<TS<List<SCALAR>, G>> output;

        static RequirementResult require(const WiringArguments &arguments) {
            return require_convert_result(arguments);
        }

        void evaluate() const {
            if (!value.is_sparse()) {
                auto items = std::views::iota(std::size_t{}, value.size()) |
                             std::views::transform([&](std::size_t index) { return value[index].value_view(); });
                output.set(items);
                return;
            }

            auto items = std::vector<Scalar<SCALAR>>{};
            items.reserve(value.size());
            value.for_each_value([&](const auto item) { items.push_back(item.value_view()); });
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

        void evaluate() const {
            output.set([&](auto emit) { value.for_each(emit); });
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

        void evaluate() const {
            output.set([&](auto emit) {
                value.for_each_key_value([&](const auto &key, const auto &item) { emit(key, item.value_view()); });
            });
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

            auto memory = context->scratch().memory_resource();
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
            for (const auto &value : current) {
                output.insert(value);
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
            const auto mapping = field_mapping.value();
            for (auto series_index = std::size_t{}; series_index < output.size(); ++series_index) {
                const auto scalar_index = static_cast<std::size_t>(mapping[series_index]);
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
        Scalar<Opaque<const Schema *>> schema;
        Out<TS<Bundle<SCALAR_SCHEMA>, G>> output;

        static RequirementResult require(const WiringArguments &arguments) {
            const auto result = require_convert_result(arguments);
            if (!result.accepted()) {
                return result;
            }

            const auto &source_type = type_cast<TimeSeriesType>(arguments.resolved_type("value"));
            const auto &source_schema = type_cast<TimeSeriesBundleType>(source_type.reference_free_type());
            const auto &result_value =
                type_cast<TimeSeriesValueType>(arguments.resolved_output_type()->target_type());
            const auto &result_schema = static_cast<const ResolvedHierarchicalScalarType &>(
                type_cast<HierarchicalScalarType>(result_value.value_type()));
            return require_matching_bundle_fields(result_schema, source_schema,
                                                  BundleConversionDirection::tsb_to_bundle);
        }

        void evaluate() const {
            const auto mapping = field_mapping.value();
            auto provider = [&](std::size_t index) -> std::optional<Scalar<>> {
                const auto source_index = static_cast<std::size_t>(mapping[index]);
                const auto field = In<TS<SCALAR>>{value[source_index].input_data()};
                const auto view = field.value_view();
                return Scalar<>::from(view);
            };
            output.set_value(hg::bundle(*schema.value(), provider));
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
            const auto &source_schema = type_cast<TimeSeriesBundleType>(source_type.reference_free_type());
            const auto &result_value =
                type_cast<TimeSeriesValueType>(arguments.resolved_output_type()->target_type());
            const auto &result_type = type_cast<HierarchicalScalarType>(result_value.value_type());
            const auto &result_schema = static_cast<const Schema &>(result_type.schema_type());

            auto field_indices = std::vector<i64>{};
            field_indices.reserve(result_schema.field_count());
            for (const auto &field : result_schema.fields()) {
                field_indices.push_back(static_cast<i64>(*source_schema.find_item_index(field.name)));
            }

            auto type_map = arguments.type_map().copy();
            type_map.set(::hg::details::type_parameter<schema_type<SERIES_SCHEMA>>(),
                         static_cast<const Type *>(&source_schema.schema_type()));
            auto input = WiringArgument{"value"_n = value};
            input.set_resolution_type(source_schema);
            return convert(
                type_map, input, ScalarValue<List<i64>>{field_indices},
                ScalarValue<Opaque<const Schema *>>{&result_schema});
        })};

    // Copy collection members into the other scalar collection shape.
    struct convert_list_to_set_impl {
        In<TS<List<KEY>, G>> value;
        Out<TS<Set<KEY>, G>> output;

        static RequirementResult require(const WiringArguments &arguments) {
            return require_convert_result(arguments);
        }

        void evaluate() const {
            const auto values = value.value_view();
            auto items = std::views::iota(std::size_t{}, values.size()) |
                         std::views::transform([&](std::size_t index) { return values[index]; });
            output.set(items);
        }
    };

    overload<convert, convert_list_to_set_impl> convert_list_to_set;

    struct convert_set_to_list_impl {
        In<TS<Set<KEY>, G>> value;
        Out<TS<List<KEY>, G>> output;

        static RequirementResult require(const WiringArguments &arguments) {
            return require_convert_result(arguments);
        }

        void evaluate(EvaluationContext *context) const {
            const auto values = value.value_view();
            auto memory = context->scratch().memory_resource();
            auto items = std::pmr::vector<Scalar<KEY>>{&memory};
            items.reserve(values.size());
            values.for_each([&](const auto &item) { items.push_back(item); });
            output.set(items);
        }
    };

    overload<convert, convert_set_to_list_impl> convert_set_to_list;

    struct convert_tss_to_list_impl {
        In<TSS<KEY, G>> value;
        Out<TS<List<KEY>, G>> output;

        static RequirementResult require(const WiringArguments &arguments) {
            return require_convert_result(arguments);
        }

        void evaluate(EvaluationContext *context) const {
            auto memory = context->scratch().memory_resource();
            auto items = std::pmr::vector<Scalar<KEY>>{&memory};
            items.reserve(value.size());
            value.for_each([&](const auto &item) { items.push_back(item); });
            output.set(items);
        }
    };

    overload<convert, convert_tss_to_list_impl> convert_tss_to_list;

    // Wrap one input value as the only scalar collection item.
    struct convert_value_to_list_impl {
        In<TS<SCALAR, G>> value;
        Out<TS<List<SCALAR>, G>> output;

        static RequirementResult require(const WiringArguments &arguments) {
            return require_convert_result(arguments);
        }

        void evaluate() const {
            const auto item = value.value_view();
            output.set(std::array{item});
        }
    };

    overload<convert, convert_value_to_list_impl> convert_value_to_list;

    struct convert_value_to_set_impl {
        In<TS<KEY, G>> value;
        Out<TS<Set<KEY>, G>> output;

        static RequirementResult require(const WiringArguments &arguments) {
            return require_convert_result(arguments);
        }

        void evaluate() const {
            const auto item = value.value_view();
            output.set(std::array{item});
        }
    };

    overload<convert, convert_value_to_set_impl> convert_value_to_set;

    struct convert_value_to_tss_impl {
        In<TS<KEY, G>> value;
        Out<TSS<KEY, G>> output;

        static RequirementResult require(const WiringArguments &arguments) {
            return require_convert_result(arguments);
        }

        void evaluate() const {
            const auto item = value.value_view();
            if (output.valid() && output.size() == 1 && output.contains(item)) {
                return;
            }

            output.clear();
            output.insert(item);
        }
    };

    overload<convert, convert_value_to_tss_impl> convert_value_to_tss;

    overload<combine> combine_columns{graph<combine_columns_graph>()};

    overload<combine> combine_tsl{graph<OUT>(
        require = require_combine_tsl,
        combine_tsl_graph)};

    overload<combine> combine_tsl_mixed{graph<OUT>(
        infer<schema_type<COMBINE_SCHEMA>> = [](const WiringArguments &arguments) -> const SchemaType & {
            const auto *requested = requested_combine_result(arguments);
            const auto *requested_list =
                requested == nullptr ? nullptr : type_cast<TimeSeriesListType>(&requested->target_type());
            const auto *requested_value = requested_list == nullptr
                                              ? nullptr
                                              : type_cast<TimeSeriesValueType>(
                                                    &requested_list->item_type().dereferenced_type());
            return infer_combine_capture_schema(arguments, [&](std::size_t) {
                return requested_value == nullptr ? nullptr
                                                  : &requested_value->value_type();
            });
        },
        require = require_combine_tsl_mixed,
        combine_tsl_mixed_graph)};

    struct combine_list_optional_impl {
        In<TSL<TS<SCALAR, G>, SIZE, G>, optional> values;
        Scalar<List<byte>> required_inputs;
        Out<TS<List<SCALAR>>> output;

        void evaluate() const {
            const auto required = required_inputs.value();
            for (auto index = std::size_t{}; index < values.size(); ++index) {
                if (!values[index].valid() && required[index] == byte{1}) {
                    output.invalidate();
                    return;
                }
            }

            auto items = std::views::iota(std::size_t{}, values.size()) |
                         std::views::filter([&](std::size_t index) { return values[index].valid(); }) |
                         std::views::transform([&](std::size_t index) { return values[index].value_view(); });
            output.set(items);
        }
    };

    overload<combine> combine_list{graph<OUT>(
        infer<schema_type<COMBINE_SCHEMA>> = [](const WiringArguments &arguments) -> const SchemaType & {
            const auto *requested = requested_combine_result(arguments);
            const auto *requested_value =
                requested == nullptr ? nullptr : type_cast<TimeSeriesValueType>(&requested->target_type());
            const auto *requested_list = requested_value == nullptr
                                             ? nullptr
                                             : type_cast<ListScalarType>(&requested_value->value_type());
            return infer_combine_capture_schema(arguments, [&](std::size_t) {
                return requested_list == nullptr ? nullptr : &requested_list->item_type();
            });
        },
        require = require_combine_list,
        [](const WiringArguments &arguments,
           wp<TSB<COMBINE_SCHEMA>, "values"_n, var_args, optional> values) -> wp<OUT> {
            auto points = std::vector<WiringPoint>{};
            auto required_inputs = std::vector<byte>{};
            points.reserve(values.size());
            required_inputs.reserve(values.size());
            auto all_required = true;
            for (auto index = std::size_t{}; index < values.size(); ++index) {
                const auto argument = values[index];
                if (argument.is_scalar()) {
                    points.push_back(static_cast<WiringPoint>(operators::const_(argument)));
                } else {
                    points.push_back(argument.time_series());
                }
                const auto required = !argument.requires_optional();
                required_inputs.push_back(required ? byte{1} : byte{0});
                all_required &= required;
            }

            auto candidates = WiringPoint{};
            if (points.empty()) {
                const auto &result =
                    type_cast<TimeSeriesValueType>(arguments.resolved_output_type()->target_type());
                const auto &list = type_cast<ListScalarType>(result.value_type());
                candidates = tsl(time_series_value_type(list.item_type(), TimeSeriesGuarantee::ordinary));
            } else {
                candidates = tsl(std::span<const WiringPoint>{points});
            }

            if (all_required) {
                auto conversion_type_map = TypeMap{};
                conversion_type_map.set(::hg::details::type_parameter<CONVERT_RESULT>(),
                                        static_cast<const Type *>(arguments.resolved_output_type()));
                return wp<OUT>{operators::convert(static_cast<const TypeMap &>(conversion_type_map), candidates)};
            }

            if (arguments.resolved_output_type()->guarantee().value().value_or(TimeSeriesGuarantee::ordinary) !=
                TimeSeriesGuarantee::ordinary) {
                throw WiringError{"combine optional arguments require an ordinary List result"};
            }

            static const auto implementation = node<combine_list_optional_impl>();
            return wp<OUT>{implementation("values"_n = candidates,
                                           "required_inputs"_n = ScalarValue<List<byte>>{required_inputs})};
        })};

    struct combine_tss_impl {
        In<TSL<TS<KEY, G>, SIZE, G>, optional> values;
        Scalar<List<byte>> required_inputs;
        Out<TSS<KEY, G>> output;

        void evaluate(EvaluationContext *context) const {
            const auto required = required_inputs.value();
            for (auto index = std::size_t{}; index < values.size(); ++index) {
                if (!values[index].valid() && required[index] == byte{1}) {
                    output.invalidate();
                    return;
                }
            }

            if (!output.valid()) {
                output.clear();
            }

            auto memory = context->scratch().memory_resource();
            auto current = util::hash_set<Scalar<KEY>, ScalarHash, ScalarEqual>{};
            auto release = util::scope_exit{[&]() noexcept { current.release(memory); }};
            for (auto index = std::size_t{}; index < values.size(); ++index) {
                const auto value = values[index];
                if (!value.valid()) {
                    continue;
                }
                current.insert(value.value_view(), memory);
            }

            output.for_each([&](const auto &existing) {
                if (!current.contains(existing)) {
                    output.erase(existing);
                }
            });
            for (const auto &value : current) {
                output.insert(value);
            }
        }
    };

    overload<combine> combine_tss{graph<OUT>(
        infer<schema_type<COMBINE_SCHEMA>> = [](const WiringArguments &arguments) -> const SchemaType & {
            const auto *requested = requested_combine_result(arguments);
            const auto *requested_set =
                requested == nullptr ? nullptr : type_cast<TimeSeriesSetType>(&requested->target_type());
            const auto *requested_item = requested_set == nullptr
                                             ? nullptr
                                             : type_cast<ScalarType>(&requested_set->item_type());
            return infer_combine_capture_schema(arguments, [&](std::size_t) {
                return requested_item;
            });
        },
        require = require_combine_tss,
        [](const WiringArguments &arguments,
           wp<TSB<COMBINE_SCHEMA>, "values"_n, var_args, optional> values) -> wp<OUT> {
            const auto &requested = *arguments.resolved_output_type();
            const auto &requested_set = type_cast<TimeSeriesSetType>(requested.target_type());
            auto points = std::vector<WiringPoint>{};
            auto required_inputs = std::vector<byte>{};
            points.reserve(values.size());
            required_inputs.reserve(values.size());
            for (auto index = std::size_t{}; index < values.size(); ++index) {
                const auto argument = values[index];
                if (argument.is_scalar()) {
                    points.push_back(static_cast<WiringPoint>(operators::const_(argument)));
                } else {
                    points.push_back(argument.time_series());
                }
                const auto required = !argument.requires_optional();
                required_inputs.push_back(required ? byte{1} : byte{0});
            }

            const auto candidates = points.empty()
                                        ? tsl(time_series_value_type(requested_set.item_type(),
                                                                     TimeSeriesGuarantee::ordinary))
                                        : tsl(std::span<const WiringPoint>{points});
            static const auto implementation = node<combine_tss_impl>();
            return wp<OUT>{implementation("values"_n = candidates,
                                           "required_inputs"_n = ScalarValue<List<byte>>{required_inputs})};
        })};

    struct combine_bundle_impl {
        In<TSB<COMBINE_INPUT_SCHEMA, G>, optional> values;
        Scalar<List<i64>> field_mapping;
        Scalar<List<byte>> required_inputs;
        Scalar<Opaque<const Schema *>> schema;
        Out<TS<Bundle<SCALAR_SCHEMA>, G>> output;

        void evaluate() const {
            const auto required = required_inputs.value();
            for (auto index = std::size_t{}; index < values.size(); ++index) {
                if (!values[index].valid() && required[index] == byte{1}) {
                    output.invalidate();
                    return;
                }
            }

            const auto mapping = field_mapping.value();
            auto provider = [&](std::size_t index) -> std::optional<Scalar<>> {
                const auto input_index = mapping[index];
                if (input_index < 0 || !values[static_cast<std::size_t>(input_index)].valid()) {
                    return std::nullopt;
                }
                const auto input = In<TS<SCALAR>>{values[static_cast<std::size_t>(input_index)].input_data()};
                const auto view = input.value_view();
                return Scalar<>::from(view);
            };
            output.set_value(bundle(*schema.value(), provider));
        }
    };

    overload<combine> combine_bundle{graph<OUT>(
        infer<schema_type<COMBINE_SCHEMA>> = [](const WiringArguments &arguments) -> const SchemaType & {
            const auto *schema = requested_combine_bundle_schema(arguments);
            return infer_combine_capture_schema(arguments, [&](std::size_t index) -> const ScalarType * {
                if (schema == nullptr) {
                    return nullptr;
                }
                const auto name = arguments.argument_name(index);
                const auto field = std::ranges::find(schema->fields(), name, &SchemaField::name);
                return field == schema->fields().end() ? nullptr
                                                       : type_cast<ScalarType>(field->type);
            });
        },
        require = require_combine_bundle,
        [](const WiringArguments &arguments,
           wp<TSB<COMBINE_SCHEMA>, "values"_n, var_kwargs, optional> values) -> wp<OUT> {
            const auto *resolved_schema = requested_combine_bundle_schema(arguments);
            const auto &schema = static_cast<const Schema &>(resolved_schema->schema_type());
            auto field_mapping = std::vector<i64>(schema.fields().size(), -1);
            auto required_inputs = std::vector<byte>{};
            required_inputs.reserve(values.size());
            for (auto input_index = std::size_t{}; input_index < values.size(); ++input_index) {
                const auto argument = values[input_index];
                const auto field = std::ranges::find(schema.fields(), arguments.argument_name(input_index),
                                                     &SchemaField::name);
                const auto field_index = static_cast<std::size_t>(std::distance(schema.fields().begin(), field));
                if (argument.requires_optional() && !field->optional) {
                    throw WiringError{"combine cannot mark a required scalar Bundle field optional"};
                }
                field_mapping[field_index] = static_cast<i64>(input_index);
                required_inputs.push_back(argument.requires_optional() ? byte{0} : byte{1});
            }

            const auto &input_type = type_cast<TimeSeriesBundleType>(values.type().reference_free_type());
            const auto output_guarantee = *arguments.resolved_output_type()->guarantee().value();
            static const auto implementation = node<combine_bundle_impl>();
            return wp<OUT>{implementation[
                G = output_guarantee,
                type<schema_type<COMBINE_INPUT_SCHEMA>> = input_type.schema_type(),
                type<schema_type<SCALAR_SCHEMA>> = resolved_schema->schema_type()](
                "values"_n = values,
                "field_mapping"_n = ScalarValue<List<i64>>{field_mapping},
                "required_inputs"_n = ScalarValue<List<byte>>{required_inputs},
                "schema"_n = ScalarValue<Opaque<const Schema *>>{&schema})};
        })};

    overload<combine> combine_tsb{graph<OUT>(
        infer<schema_type<COMBINE_SCHEMA>> = [](const WiringArguments &arguments) -> const SchemaType & {
            const auto *requested = requested_combine_result(arguments);
            const auto *requested_bundle =
                requested == nullptr ? nullptr : type_cast<TimeSeriesBundleType>(&requested->target_type());
            return infer_combine_capture_schema(arguments, [&](std::size_t index) -> const ScalarType * {
                if (requested_bundle == nullptr) {
                    return nullptr;
                }
                const auto field_index = requested_bundle->find_item_index(arguments.argument_name(index));
                if (!field_index) {
                    return nullptr;
                }
                const auto *value =
                    type_cast<TimeSeriesValueType>(&requested_bundle->item_type(*field_index).dereferenced_type());
                return value == nullptr ? nullptr : &value->value_type();
            });
        },
        require = require_combine_tsb,
        combine_tsb_graph)};
};

} // namespace

void register_conversion_operators() { register_overloads<conversion_overloads>(); }

} // namespace hg::operators::details
