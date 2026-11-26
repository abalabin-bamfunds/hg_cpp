#include "registration.hpp"

#include <hg/graph.hpp>
#include <hg/graph/details/normalized_wiring_arguments.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/wiring_error.hpp>
#include <hg/library/operators.hpp>
#include <hg/overload.hpp>
#include <hg/scalar/bundle/value.hpp>
#include <hg/scalar/bundle/scalar_type.hpp>
#include <hg/scalar/struct/scalar_type.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/tsb/details/wiring.hpp>
#include <hg/type/time_series_bundle_type.hpp>
#include <hg/type/time_series_value_type.hpp>

#include <ranges>
#include <optional>
#include <string>
#include <vector>

namespace hg::operators::details {
namespace {

using namespace hg::literals;

inline constexpr auto G = guarantee_variable<"COPY_WITH_G">;

template <template <typename, auto...> typename Field>
using COPY_WITH_SCALAR_SCHEMA = BundleSchemaVariableDeclaration<"COPY_WITH_SCALAR_SCHEMA", Field>;

template <template <typename, auto...> typename Field>
using COPY_WITH_SCHEMA = BundleSchemaVariableDeclaration<"COPY_WITH_SCHEMA", Field>;

template <template <typename, auto...> typename Field>
using COPY_WITH_REPLACEMENTS = BundleSchemaVariableDeclaration<"COPY_WITH_REPLACEMENTS", Field>;

struct copy_with_overloads {
    overload<copy_with> copy_with_tsb{graph<OUT>(
        infer<schema_type<COPY_WITH_REPLACEMENTS>> = [](const WiringArguments &arguments) -> const SchemaType & {
            const auto &source_type = type_cast<TimeSeriesType>(arguments.resolved_type("source"));
            const auto &source_bundle = type_cast<TimeSeriesBundleType>(source_type.reference_free_type());
            const auto &replacement_bundle = type_cast<TimeSeriesBundleType>(
                source_bundle.with_guarantee_limit(TimeSeriesGuarantee::ordinary));
            auto fields = std::vector<SchemaField>{};
            fields.reserve(arguments.size() - 1);
            for (auto index = std::size_t{1}; index < arguments.size(); ++index) {
                const auto name = arguments.argument_name(index);
                const auto field_index = source_bundle.find_item_index(name);
                if (!field_index) {
                    throw WiringError{"copy_with received unknown TSB field " + std::string{name.text()}};
                }
                fields.push_back({name, &replacement_bundle.item_type(*field_index)});
            }
            return TimeSeriesBundleType::from_fields(fields).schema_type();
        },
        [](wp<TSB<COPY_WITH_SCHEMA>, "source"_n> source,
           wp<TSB<COPY_WITH_REPLACEMENTS>, "replacements"_n, var_kwargs> replacements) -> wp<OUT> {
            const auto &source_type = type_cast<TimeSeriesBundleType>(source.type().target_type());
            const auto &output_type = type_cast<TimeSeriesBundleType>(
                source_type.with_guarantee_limit(TimeSeriesGuarantee::ordinary));
            auto replacement_arguments = std::vector<WiringArgument>{};
            hg::details::append_wiring_arguments(replacement_arguments, kwargs(replacements));
            if (replacement_arguments.empty()) {
                return source.as<OUT>();
            }

            auto replacements_by_field = std::vector<std::optional<std::size_t>>(source_type.item_count());
            for (auto replacement_index = std::size_t{}; replacement_index < replacement_arguments.size();
                 ++replacement_index) {
                const auto &argument = replacement_arguments[replacement_index];
                const auto name = argument.name();
                const auto field = source_type.find_item_index(*name);
                replacements_by_field[*field] = replacement_index;
            }

            auto fields = std::vector<WiringArgument>{};
            fields.reserve(source_type.item_count());
            for (auto index = std::size_t{}; index < source_type.item_count(); ++index) {
                auto argument = replacements_by_field[index]
                                    ? std::move(replacement_arguments[*replacements_by_field[index]])
                                    : hg::details::time_series_bundle_argument(static_cast<WiringPoint>(source), index);
                argument.set_name(source_type.item_name(index));
                argument.clear_variadic_capture_mode();
                fields.push_back(std::move(argument));
            }

            return wp<OUT>{hg::details::make_free_time_series_bundle(fields, output_type)};
        })};

    struct copy_with_bundle_impl {
        In<TS<Bundle<COPY_WITH_SCALAR_SCHEMA>, G>> value;
        In<TSB<COPY_WITH_REPLACEMENTS>, hg::all_valid> replacements;
        Scalar<List<i64>> field_mapping;
        Out<TS<Bundle<COPY_WITH_SCALAR_SCHEMA>, G>> output;

        void evaluate() const {
            const auto source = value.value_view();
            const auto mapping = field_mapping.value();
            auto provider = [&](std::size_t index) -> std::optional<Scalar<>> {
                if (index < mapping.size() && mapping[index] >= i64{0}) {
                    const auto replacement = In<TS<SCALAR>>{
                        replacements[static_cast<std::size_t>(mapping[index])].input_data()};
                    const auto replacement_view = replacement.value_view();
                    return Scalar<>::from(replacement_view);
                }
                if (!source.present(index)) {
                    return std::nullopt;
                }
                const auto field = source[index];
                return Scalar<>::from(field);
            };
            output.set_value(bundle(source.type().schema(), provider));
        }
    };

    overload<copy_with> copy_with_bundle{graph<OUT>(
        infer<schema_type<COPY_WITH_REPLACEMENTS>> = [](const WiringArguments &arguments) -> const SchemaType & {
            const auto &source_type =
                type_cast<TimeSeriesType>(arguments.resolved_type("source")).dereferenced_type();
            const auto &source_value_type = type_cast<TimeSeriesValueType>(source_type.reference_free_type());
            const auto &source_bundle = static_cast<const ResolvedHierarchicalScalarType &>(
                type_cast<HierarchicalScalarType>(source_value_type.value_type()));
            auto fields = std::vector<SchemaField>{};
            fields.reserve(arguments.size() - 1);
            for (auto index = std::size_t{1}; index < arguments.size(); ++index) {
                const auto name = arguments.argument_name(index);
                const auto field = std::ranges::find(source_bundle.fields(), name, &SchemaField::name);
                if (field == source_bundle.fields().end()) {
                    throw WiringError{"copy_with received unknown scalar Bundle field " +
                                      std::string{name.text()}};
                }
                fields.push_back({name, &time_series_value_type(static_cast<const ScalarType &>(*field->type),
                                                                TimeSeriesGuarantee::ordinary)});
            }
            return TimeSeriesBundleType::from_fields(fields).schema_type();
        },
        resolve<OUT> = [](const WiringArguments &arguments) -> const TimeSeriesType & {
            const auto &source_type =
                type_cast<TimeSeriesType>(arguments.resolved_type("source")).dereferenced_type();
            const auto &source_value_type = type_cast<TimeSeriesValueType>(source_type.reference_free_type());
            const auto &source_bundle = static_cast<const ResolvedHierarchicalScalarType &>(
                type_cast<HierarchicalScalarType>(source_value_type.value_type()));
            auto output_guarantee = source_type.guarantee().value().value_or(TimeSeriesGuarantee::ordinary);
            for (auto index = std::size_t{1}; index < arguments.size(); ++index) {
                const auto &replacement_type = arguments.original_type(index);
                const auto *replacement_series_type = type_cast<TimeSeriesType>(&replacement_type);
                const auto replacement_guarantee = replacement_series_type == nullptr
                                                        ? TimeSeriesGuarantee::const_
                                                        : replacement_series_type->dereferenced_type()
                                                              .guarantee()
                                                              .value()
                                                              .value_or(TimeSeriesGuarantee::ordinary);
                output_guarantee = weakest(output_guarantee, replacement_guarantee);
            }
            return time_series_value_type(source_bundle, output_guarantee);
        },
        [](const WiringArguments &arguments, wp<TS<Bundle<COPY_WITH_SCALAR_SCHEMA>, G>, "source"_n> source,
           wp<TSB<COPY_WITH_REPLACEMENTS>, "replacements"_n, var_kwargs> replacements) -> wp<OUT> {
            const auto &source_type = type_cast<TimeSeriesType>(source.type()).dereferenced_type();
            const auto &source_value_type = type_cast<TimeSeriesValueType>(source_type.reference_free_type());
            const auto &source_scalar_type = source_value_type.value_type();

            auto replacement_arguments = std::vector<WiringArgument>{};
            hg::details::append_wiring_arguments(replacement_arguments, kwargs(replacements));
            if (replacement_arguments.empty()) {
                return source.as<OUT>();
            }

            const auto &source_bundle = static_cast<const ResolvedHierarchicalScalarType &>(
                type_cast<HierarchicalScalarType>(source_scalar_type));
            auto field_mapping = std::vector<i64>(source_bundle.field_count(), i64{-1});
            for (auto replacement_index = std::size_t{}; replacement_index < replacement_arguments.size();
                 ++replacement_index) {
                const auto &argument = replacement_arguments[replacement_index];
                const auto name = argument.name();
                const auto field = std::ranges::find(source_bundle.fields(), *name, &SchemaField::name);
                const auto field_index = static_cast<std::size_t>(field - source_bundle.fields().begin());
                field_mapping[field_index] = i64{static_cast<std::int64_t>(replacement_index)};
            }
            const auto output_guarantee =
                arguments.resolved_output_type()->guarantee().value().value_or(TimeSeriesGuarantee::ordinary);
            static const auto implementation = node<copy_with_bundle_impl>();
            return wp<OUT>{implementation[
                G = output_guarantee](
                "value"_n = source,
                "replacements"_n = replacements,
                "field_mapping"_n = ScalarValue<List<i64>>{field_mapping})};
        })};

    struct copy_with_struct_impl {
        In<TS<STRUCT, G>> value;
        In<TSB<COPY_WITH_REPLACEMENTS>, hg::all_valid> replacements;
        Scalar<List<i64>> field_mapping;
        Out<TS<STRUCT, G>> output;

        void evaluate() const {
            const auto source_view = value.value_view();
            const auto source = Scalar<STRUCT>::from(source_view);
            const auto mapping = field_mapping.value();
            auto provider = [&](std::size_t index) -> std::optional<Scalar<>> {
                if (mapping[index] < i64{0}) {
                    return std::nullopt;
                }
                const auto replacement =
                    In<TS<SCALAR>>{replacements[static_cast<std::size_t>(mapping[index])].input_data()};
                const auto replacement_view = replacement.value_view();
                return Scalar<>::from(replacement_view);
            };
            output.set_value(source.copy_with(provider));
        }
    };

    overload<copy_with> copy_with_struct{graph<OUT>(
        infer<schema_type<COPY_WITH_REPLACEMENTS>> = [](const WiringArguments &arguments) -> const SchemaType & {
            const auto &source_type =
                type_cast<TimeSeriesType>(arguments.resolved_type("source")).dereferenced_type();
            const auto &source_value_type = type_cast<TimeSeriesValueType>(source_type.reference_free_type());
            const auto &source_struct = type_cast<StructScalarType>(source_value_type.value_type());
            auto fields = std::vector<SchemaField>{};
            fields.reserve(arguments.size() - 1);
            for (auto index = std::size_t{1}; index < arguments.size(); ++index) {
                const auto name = arguments.argument_name(index);
                const auto field = std::ranges::find(source_struct.fields(), name, &StructScalarField::name);
                if (field == source_struct.fields().end()) {
                    throw WiringError{"copy_with received unknown native compound field " +
                                      std::string{name.text()}};
                }
                fields.push_back({name, &time_series_value_type(*field->type, TimeSeriesGuarantee::ordinary)});
            }
            return TimeSeriesBundleType::from_fields(fields).schema_type();
        },
        resolve<OUT> = [](const WiringArguments &arguments) -> const TimeSeriesType & {
            const auto &source_type =
                type_cast<TimeSeriesType>(arguments.resolved_type("source")).dereferenced_type();
            const auto &source_value_type = type_cast<TimeSeriesValueType>(source_type.reference_free_type());
            const auto &source_struct = type_cast<StructScalarType>(source_value_type.value_type());
            auto output_guarantee = source_type.guarantee().value().value_or(TimeSeriesGuarantee::ordinary);
            for (auto index = std::size_t{1}; index < arguments.size(); ++index) {
                const auto &replacement_type = arguments.original_type(index);
                const auto *replacement_series_type = type_cast<TimeSeriesType>(&replacement_type);
                const auto replacement_guarantee = replacement_series_type == nullptr
                                                        ? TimeSeriesGuarantee::const_
                                                        : replacement_series_type->dereferenced_type()
                                                              .guarantee()
                                                              .value()
                                                              .value_or(TimeSeriesGuarantee::ordinary);
                output_guarantee = weakest(output_guarantee, replacement_guarantee);
            }
            return time_series_value_type(source_struct, output_guarantee);
        },
        [](const WiringArguments &arguments, wp<TS<STRUCT, G>, "source"_n> source,
           wp<TSB<COPY_WITH_REPLACEMENTS>, "replacements"_n, var_kwargs> replacements) -> wp<OUT> {
            const auto &source_type = type_cast<TimeSeriesType>(source.type()).dereferenced_type();
            const auto &source_struct = type_cast<StructScalarType>(
                type_cast<TimeSeriesValueType>(source_type.reference_free_type()).value_type());
            auto replacement_arguments = std::vector<WiringArgument>{};
            hg::details::append_wiring_arguments(replacement_arguments, kwargs(replacements));
            if (replacement_arguments.empty()) {
                return source.as<OUT>();
            }

            auto field_mapping = std::vector<i64>(source_struct.field_count(), i64{-1});
            for (auto replacement_index = std::size_t{}; replacement_index < replacement_arguments.size();
                 ++replacement_index) {
                const auto &argument = replacement_arguments[replacement_index];
                const auto name = argument.name();
                const auto field = std::ranges::find(source_struct.fields(), *name, &StructScalarField::name);
                const auto field_index = static_cast<std::size_t>(field - source_struct.fields().begin());
                field_mapping[field_index] = i64{static_cast<std::int64_t>(replacement_index)};
            }
            const auto output_guarantee =
                arguments.resolved_output_type()->guarantee().value().value_or(TimeSeriesGuarantee::ordinary);
            static const auto implementation = node<copy_with_struct_impl>();
            return wp<OUT>{implementation[G = output_guarantee](
                "value"_n = source,
                "replacements"_n = replacements,
                "field_mapping"_n = ScalarValue<List<i64>>{field_mapping})};
        })};
};

} // namespace

void register_copy_with_operators() { register_overloads<copy_with_overloads>(); }

} // namespace hg::operators::details
