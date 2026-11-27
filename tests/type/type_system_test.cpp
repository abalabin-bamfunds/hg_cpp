#include <hg/scalar/dict/scalar_type.hpp>
#include <hg/scalar/list/scalar_type.hpp>
#include <hg/scalar/opaque.hpp>
#include <hg/scalar/set/scalar_type.hpp>
#include <hg/scalar/tuple/scalar_type.hpp>
#include <hg/scalar/value.hpp>
#include <hg/graph/wiring_parameter.hpp>
#include <hg/graph/graph_argument.hpp>
#include <hg/graph/wiring_arguments.hpp>
#include <hg/node.hpp>
#include <hg/scalar/bundle/scalar_type.hpp>
#include <hg/time_series/time_series_type.hpp>
#include <hg/time_series/tsd/tsd_type.hpp>
#include <hg/time_series/tsl/tsl_type.hpp>
#include <hg/time_series/tss/tss_type.hpp>
#include <hg/type/scalar_type.hpp>
#include <hg/type/schema.hpp>
#include <hg/type/signature.hpp>
#include <hg/type/time_series_bundle_type.hpp>
#include <hg/type/time_series_dict_type.hpp>
#include <hg/type/time_series_list_type.hpp>
#include <hg/type/time_series_reference_type.hpp>
#include <hg/type/type_resolution_error.hpp>
#include <hg/type/time_series_value_type.hpp>
#include <hg/type/time_series_variable.hpp>
#include <hg/type/guarantee_variable_instance.hpp>
#include <hg/type/guarantee_parameter.hpp>
#include <hg/type/scalar_variable.hpp>
#include <hg/type/size_parameter.hpp>
#include <hg/type/size_variable.hpp>
#include <hg/type/type_of.hpp>
#include <hg/type/type_registry.hpp>
#include <hg/type/type_variable.hpp>
#include <hg/type/variable_registry.hpp>
#include <hg/type/window_period.hpp>
#include <hg/util/static_storage.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <concepts>
#include <ranges>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

using namespace hg;

namespace {

template <template <typename, auto...> typename Field>
using SIGNATURE_SCHEMA = BundleSchemaVariableDeclaration<"SIGNATURE_SCHEMA", Field>;

class ChildTypeExtension final : public ScalarType {
  public:
    VISITOR_SUPPORT()

    bool is_resolved() const noexcept override { return true; }
    const Type &resolve(const TypeMap &) const override { return *this; }
    void add_child(const Type &type) { children_.push_back(&type); }
    void for_each_child_type(void *context, ChildVisitor visitor) const override {
        for (const auto *child : children_) {
            visitor(context, *child);
        }
    }

  private:
    std::vector<const Type *> children_;
};

static_assert(std::derived_from<GenericTimeSeriesValueType, TimeSeriesValueType>);
static_assert(
    !std::constructible_from<TypeVariableType<ScalarType>, util::symbol, std::vector<const TimeSeriesType *>>);
static_assert(type_cast_target<hg::Type>);
static_assert(type_cast_target<ScalarType>);
static_assert(type_cast_target<TimeSeriesListType>);
static_assert(type_cast_target<TypeScalarType>);
static_assert(!type_cast_target<SchemaType>);
static_assert(!type_cast_target<GenericTimeSeriesVariableType>);

} // namespace

TEST_CASE("signature parameter views preserve order and constness", "[type_system][feature:type-system]") {
    using ScalarParameterReference =
        std::ranges::range_reference_t<decltype(std::declval<const Signature &>().scalar_parameters())>;
    using TimeSeriesParameterReference =
        std::ranges::range_reference_t<decltype(std::declval<const Signature &>().time_series_parameters())>;
    using ResolvedScalarParameterReference =
        std::ranges::range_reference_t<decltype(std::declval<const ResolvedSignature &>().scalar_parameters())>;
    using ResolvedTimeSeriesParameterReference =
        std::ranges::range_reference_t<decltype(std::declval<const ResolvedSignature &>().time_series_parameters())>;
    static_assert(std::same_as<ScalarParameterReference, const Parameter &>);
    static_assert(std::same_as<TimeSeriesParameterReference, const Parameter &>);
    static_assert(std::same_as<ResolvedScalarParameterReference, const ResolvedParameter &>);
    static_assert(std::same_as<ResolvedTimeSeriesParameterReference, const ResolvedParameter &>);

    const auto &scalar_type = cpp_scalar_type<i64>();
    const auto &time_series_type = TS<i64>::type();
    const auto signature = Signature{
        util::symbol{"filtered"},
        {{util::symbol{"scalar_1"}, &scalar_type}, {util::symbol{"time_series_1"}, &time_series_type},
         {util::symbol{"scalar_2"}, &scalar_type}, {util::symbol{"time_series_2"}, &time_series_type}}};
    auto scalar_parameters = signature.scalar_parameters();
    auto time_series_parameters = signature.time_series_parameters();

    auto scalar_names = std::vector<std::string_view>{};
    for (const auto &parameter : scalar_parameters) {
        scalar_names.push_back(parameter.name.text());
    }
    auto time_series_names = std::vector<std::string_view>{};
    for (const auto &parameter : time_series_parameters) {
        time_series_names.push_back(parameter.name.text());
    }

    CHECK((scalar_names == std::vector<std::string_view>{"scalar_1", "scalar_2"}));
    CHECK((time_series_names == std::vector<std::string_view>{"time_series_1", "time_series_2"}));
    CHECK(&*scalar_parameters.begin() == &signature.parameters()[0]);
    CHECK(&*time_series_parameters.begin() == &signature.parameters()[1]);

    const auto argument_types = std::array<const Type *, 4>{&scalar_type, &time_series_type,
                                                            &scalar_type, &time_series_type};
    const auto resolved = signature.resolve(argument_types);
    auto resolved_scalar_names = std::vector<std::string_view>{};
    for (const auto &parameter : resolved.scalar_parameters()) {
        resolved_scalar_names.push_back(parameter.name.text());
    }
    auto resolved_time_series_names = std::vector<std::string_view>{};
    for (const auto &parameter : resolved.time_series_parameters()) {
        resolved_time_series_names.push_back(parameter.name.text());
    }

    CHECK(resolved_scalar_names == scalar_names);
    CHECK(resolved_time_series_names == time_series_names);
    CHECK(&*resolved.scalar_parameters().begin() == &resolved.parameters[0]);
    CHECK(&*resolved.time_series_parameters().begin() == &resolved.parameters[1]);
}

TEST_CASE("a non-reference time series is its own target type", "[type_system][feature:type-system]") {
    const auto &value = TS<float>::type();

    CHECK(&value.target_type() == &value);
}

TEST_CASE("a time series reference exposes its target type",
          "[type_system][reference][feature:type-system]") {
    const auto &target = TS<float>::type();

    CHECK(&REF<TS<float>>::type().target_type() == &target);
}

TEST_CASE("a time-series variable alias keeps the requested guarantee",
          "[type_system][feature:type-system][declaration:generic]") {
    using SOURCE = TimeSeriesVariable<"GUARANTEE_ALIAS_SOURCE">;
    using TARGET = TimeSeriesVariable<"GUARANTEE_ALIAS_TARGET">;
    using SOURCE_FINAL = SOURCE::with<TimeSeriesGuarantee::final>;
    using TARGET_ORDINARY = TARGET::with<TimeSeriesGuarantee::ordinary>;
    using TARGET_FINAL = TARGET::with<TimeSeriesGuarantee::final>;

    const auto &source = details::TimeSeriesVariableInstance<SOURCE>::get();
    const auto &target_ordinary = details::TimeSeriesVariableInstance<TARGET_ORDINARY>::get();
    const auto &target_final = details::TimeSeriesVariableInstance<TARGET_FINAL>::get();

    auto type_map = TypeMap{};
    type_map.set(source, static_cast<const Type *>(&target_ordinary));

    const auto &resolved = details::TimeSeriesVariableInstance<SOURCE_FINAL>::get().resolve(type_map);
    CHECK(&resolved == &target_final);
    CHECK(&target_final == &details::TimeSeriesVariableInstance<TARGET_FINAL>::get());
}

TEST_CASE("a semantic type cast preserves const", "[type_system][feature:type-system]") {
    const hg::Type *type = &TS<float>::type();

    static_assert(std::same_as<decltype(type_cast<TimeSeriesValueType>(type)), const TimeSeriesValueType *>);
    CHECK(type_cast<TimeSeriesValueType>(type) == type);
}

TEST_CASE("signature resolution preserves unbound variables and applies type mappings",
          "[type_system][feature:type-system][declaration:generic]") {
    using SERIES = TimeSeriesVariable<"SIGNATURE_SERIES">;
    using OTHER = TimeSeriesVariable<"SIGNATURE_OTHER">;
    constexpr auto GUARANTEE = guarantee_variable<"SIGNATURE_GUARANTEE">;
    using SERIES_WITH_GUARANTEE = SERIES::with<GUARANTEE>;
    using OTHER_WITH_GUARANTEE = OTHER::with<GUARANTEE>;

    const auto &series_variable = details::TimeSeriesVariableInstance<SERIES>::get();
    const auto &other_variable = details::TimeSeriesVariableInstance<OTHER>::get();
    const auto &guarantee_variable = details::guarantee_variable_instance<GUARANTEE>();
    const auto &series = details::time_series_variable_instance<SERIES_WITH_GUARANTEE>();

    auto parameter = Parameter{util::symbol{"series"}, &series};
    parameter.activity = passive;
    parameter.validity = optional;
    parameter.accepts_absent_scalar = true;
    parameter.dynamic_activity = true;
    parameter.valid_items = true;
    auto resolver_calls = 0;
    const auto signature = Signature{
        util::symbol{"resolve_signature"}, {parameter}, series,
        {VariableResolver{&guarantee_variable, [&](const TypeMap &) {
             ++resolver_calls;
             return TypeMapValue{TimeSeriesGuarantee::ordinary};
         }}}};
    const auto defaults = std::array{WiringParameter{"series", ScalarValue<i64>{7}}};
    const auto defaulted_signature = signature.with_defaults(defaults);

    auto input_map = TypeMap{};
    const auto resolved = defaulted_signature.resolve(input_map);
    CHECK(resolved.parameter(0).type == &series);
    CHECK(resolved.output() == &series);
    CHECK(resolved.parameter(0).activity == passive);
    CHECK(resolved.parameter(0).validity == optional);
    CHECK(resolved.parameter(0).accepts_absent_scalar);
    CHECK(resolved.parameter(0).dynamic_activity);
    CHECK(resolved.parameter(0).valid_items);
    REQUIRE(resolved.default_argument(0) != nullptr);
    CHECK(resolved.default_argument(0)->scalar().equals(ScalarValue<i64>{7}));
    CHECK(resolver_calls == 0);
    CHECK(input_map.find(series_variable) == nullptr);
    CHECK(input_map.find(guarantee_variable) == nullptr);

    auto first_map = TypeMap{};
    first_map.set(series_variable, static_cast<const Type *>(&other_variable));
    const auto partially_resolved = signature.resolve(first_map);
    CHECK(partially_resolved.parameter(0).type == &details::time_series_variable_instance<OTHER_WITH_GUARANTEE>());

    auto second_map = TypeMap{};
    second_map.set(other_variable, &TS<i64>::type());
    second_map.set(guarantee_variable, TimeSeriesGuarantee::final);
    const auto fully_resolved = partially_resolved.resolve(second_map);
    CHECK(fully_resolved.parameter(0).type == &TS<i64, TimeSeriesGuarantee::final>::type());
    CHECK(fully_resolved.output() == &TS<i64, TimeSeriesGuarantee::final>::type());

    auto completion_map = TypeMap{};
    completion_map.set(series_variable, &TS<i64>::type());
    const auto completed = resolved.complete_resolution(completion_map);
    CHECK(completed.parameters.front().type == &TS<i64>::type());
    CHECK(resolver_calls == 1);
}

TEST_CASE("size and window period variables preserve identity mappings",
          "[type_system][feature:type-system][declaration:generic]") {
    static const auto size = util::static_storage<SizeVariable>{util::symbol{"PRESERVED_SIZE"}};
    static const auto guarantee = util::static_storage<GuaranteeVariable>{util::symbol{"PRESERVED_GUARANTEE"}};
    static const auto period = util::static_storage<WindowPeriodVariable>{util::symbol{"PRESERVED_PERIOD"}};
    auto type_map = TypeMap{};
    type_map.set(size.get(), VariableAlias{&size.get()});
    type_map.set(guarantee.get(), VariableAlias{&guarantee.get()});
    type_map.set(period.get(), VariableAlias{&period.get()});

    const auto resolved_size = SizeParameter{size.get()}.resolve(type_map);
    CHECK_FALSE(resolved_size.is_resolved());
    CHECK(resolved_size.variable() == &size.get());

    const auto resolved_guarantee = GuaranteeParameter{guarantee.get()}.resolve(type_map);
    CHECK_FALSE(resolved_guarantee.is_resolved());
    CHECK(resolved_guarantee.variable() == &guarantee.get());

    const auto resolved_period = WindowPeriodParameter{period.get()}.resolve(type_map);
    CHECK_FALSE(resolved_period.is_resolved());
    CHECK(resolved_period.variable() == &period.get());
}

TEST_CASE("semantic types cast through their visitor categories", "[type_system][feature:type-system]") {
    static auto value =
        util::static_storage<GenericTimeSeriesValueType>{hg::float_type(), TimeSeriesGuarantee::ordinary};
    [[maybe_unused]] static const auto &value_registration = TypeRegistry::register_static(value.get());
    hg::Type &type = value.get();

    CHECK(type_cast<hg::Type>(&type) == &type);
    CHECK(type_cast<TimeSeriesType>(&type) == &value.get());
    CHECK(type_cast<TimeSeriesValueType>(&type) == &value.get());
    CHECK(type_cast<TimeSeriesListType>(&type) == nullptr);
    CHECK(&type_cast<TimeSeriesValueType>(type) == &value.get());
    CHECK_THROWS_AS(type_cast<TimeSeriesListType>(type), std::bad_cast);
}

TEST_CASE("evaluation time has a scalar graph type", "[type_system][feature:type-system]") {
    CHECK(&cpp_scalar_type<EvaluationTime>() == &evaluation_time_type());
    CHECK(&cpp_scalar_type<List<EvaluationTime>>() == &list_scalar_type(evaluation_time_type()));
}

TEST_CASE("time series value declarations require canonical integer types",
          "[feature:type-system][series:value][scalar:integer][declaration:concrete]") {
    STATIC_CHECK_FALSE(details::supported_time_series<TS<int>>);
    STATIC_CHECK_FALSE(details::supported_time_series<TS<List<int>>>);
    STATIC_CHECK(details::supported_time_series<TS<i64>>);
}

TEST_CASE("scalar graph types report equality and hashing", "[type_system][feature:type-system]") {
    CHECK(int64_type().supports_equality());
    CHECK(int64_type().supports_hash());
    CHECK(list_scalar_type(int64_type()).supports_equality());
    CHECK(list_scalar_type(int64_type()).supports_hash());

    const auto &opaque = cpp_scalar_type<Opaque<int>>();
    CHECK_FALSE(opaque.supports_equality());
    CHECK_FALSE(opaque.supports_hash());
}

TEST_CASE("built-in scalar types do not report value covariance", "[feature:type-system][scalar:i64]") {
    CHECK_FALSE(hg::int64_type().supports_value_covariance());
}

TEST_CASE("collection scalar types do not report value covariance", "[feature:type-system][scalar:list]") {
    CHECK_FALSE(hg::cpp_scalar_type<hg::List<hg::i64>>().supports_value_covariance());
}

TEST_CASE("a generic time-series type retains its guarantee variable",
          "[type_system][feature:type-system][declaration:generic]") {
    const ScalarType &float_type = hg::float_type();

    using FLOAT_WITH_VARIABLE_GUARANTEE = TS<float, guarantee_variable<"G">>;
    const auto &ts_float = FLOAT_WITH_VARIABLE_GUARANTEE::type();

    REQUIRE_FALSE(ts_float.is_resolved());
    CHECK(&ts_float.value_type() == &float_type);
    CHECK(ts_float.guarantee().variable() == &details::guarantee_variable_instance<guarantee_variable<"G">>());
}

TEST_CASE("guarantee variable declarations retain their minimum guarantee",
          "[type_system][feature:type-system][declaration:generic][guarantee:deduplicated][guarantee:final]"
          "[guarantee:const]") {
    using UNCONSTRAINED = decltype(guarantee_variable<"MINIMUM_G">);
    using ORDINARY = decltype(guarantee_variable<"MINIMUM_G", TimeSeriesGuarantee::ordinary>);
    using DEDUPLICATED = decltype(guarantee_variable<"MINIMUM_G", TimeSeriesGuarantee::deduplicated>);

    const auto &unconstrained = details::guarantee_variable_instance<UNCONSTRAINED>();
    const auto &ordinary = details::guarantee_variable_instance<ORDINARY>();
    const auto &deduplicated = details::guarantee_variable_instance<DEDUPLICATED>();

    CHECK(unconstrained.minimum() == std::nullopt);
    CHECK(ordinary.minimum() == TimeSeriesGuarantee::ordinary);
    CHECK(deduplicated.minimum() == TimeSeriesGuarantee::deduplicated);
    CHECK(&unconstrained != &ordinary);
    CHECK(&unconstrained != &deduplicated);
    CHECK(&ordinary != &deduplicated);

    for (auto supplied : {TimeSeriesGuarantee::ordinary, TimeSeriesGuarantee::deduplicated, TimeSeriesGuarantee::final,
                          TimeSeriesGuarantee::const_}) {
        auto type_map = TypeMap{};
        REQUIRE(unconstrained.match(supplied, type_map));
        CHECK(unconstrained.resolve(type_map) == supplied);
    }

    const auto check_minimum = []<TimeSeriesGuarantee Minimum>(auto declaration) {
        const auto &variable = details::guarantee_variable_instance<decltype(declaration)>();
        CHECK(variable.minimum() == Minimum);

        for (auto supplied : {TimeSeriesGuarantee::ordinary, TimeSeriesGuarantee::deduplicated,
                              TimeSeriesGuarantee::final, TimeSeriesGuarantee::const_}) {
            auto type_map = TypeMap{};
            const auto accepted = satisfies(supplied, Minimum);
            CHECK(variable.match(supplied, type_map) == accepted);
            if (accepted) {
                CHECK(variable.resolve(type_map) == supplied);
            }
        }
    };

    check_minimum.template operator()<TimeSeriesGuarantee::ordinary>(
        guarantee_variable<"ORDINARY_MINIMUM_G", TimeSeriesGuarantee::ordinary>);
    check_minimum.template operator()<TimeSeriesGuarantee::deduplicated>(
        guarantee_variable<"DEDUPLICATED_MINIMUM_G", TimeSeriesGuarantee::deduplicated>);
    check_minimum.template operator()<TimeSeriesGuarantee::final>(
        guarantee_variable<"FINAL_MINIMUM_G", TimeSeriesGuarantee::final>);
    check_minimum.template operator()<TimeSeriesGuarantee::const_>(
        guarantee_variable<"CONST_MINIMUM_G", TimeSeriesGuarantee::const_>);
}

TEST_CASE("a constrained guarantee variable resolves to the weakest accepted supplied guarantee",
          "[type_system][feature:type-system][declaration:generic][guarantee:deduplicated]"
          "[guarantee:final][guarantee:const]") {
    using DEDUPLICATED = TS<i64, guarantee_variable<"REPEATED_MINIMUM_G", TimeSeriesGuarantee::deduplicated>>;
    const auto &generic = DEDUPLICATED::type();

    for (auto supplied : {TimeSeriesGuarantee::deduplicated, TimeSeriesGuarantee::final, TimeSeriesGuarantee::const_}) {
        auto type_map = TypeMap{};
        const auto &concrete = TS<i64>::type().with_guarantee(supplied);

        REQUIRE(generic.match(concrete, type_map));
        CHECK(&generic.resolve(type_map) == &concrete);
    }

    auto type_map = TypeMap{};
    CHECK_FALSE(generic.match(TS<i64>::type(), type_map));

    type_map = TypeMap{};
    REQUIRE(generic.match(TS<i64, TimeSeriesGuarantee::const_>::type(), type_map));
    REQUIRE(generic.match(TS<i64, TimeSeriesGuarantee::final>::type(), type_map));
    CHECK(&generic.resolve(type_map) == &TS<i64, TimeSeriesGuarantee::final>::type());
}

TEST_CASE("generic C++ declarations expose their semantic types",
          "[type_system][feature:type-system][declaration:generic]") {
    struct SignatureScope {};

    const auto &value = TS<SCALAR>::type();
    const auto &parameter = details::time_series_type_for<SignatureScope, 0, TimeSeriesTypeRole::input, TS<SCALAR>>(
        TimeSeriesGuarantee::ordinary);
    const auto &time_series = TS_T::type();
    auto integer_bindings = TypeMap{};
    auto float_bindings = TypeMap{};

    STATIC_CHECK(std::same_as<decltype(value), const TimeSeriesValueType &>);
    CHECK_FALSE(value.is_resolved());
    CHECK_FALSE(time_series.is_resolved());
    CHECK(&value.value_type() == &static_cast<const TimeSeriesValueType &>(parameter).value_type());

    REQUIRE(value.match(TS<i64>::type(), integer_bindings));
    REQUIRE(value.match(TS<float>::type(), float_bindings));
    CHECK(&value.resolve(integer_bindings) == &TS<i64>::type());
    CHECK(&value.resolve(float_bindings) == &TS<float>::type());
}

TEST_CASE("type compatibility can be checked without retaining a type map",
          "[type_system][feature:type-system][declaration:generic]") {
    CHECK(TS<SCALAR>::type().accepts(TS<i64>::type()));
    CHECK_FALSE(TS<i64>::type().accepts(TS<float>::type()));
}

TEST_CASE("generic composite types match supplied type variables",
          "[feature:type-system][series:generic][scalar:list][declaration:generic]") {
    using PARAMETER = ScalarVariable<"COMPOSITE_PARAMETER", Hashable>;
    using SUPPLIED = ScalarVariable<"COMPOSITE_SUPPLIED", Hashable>;
    using PARAMETER_VALUE = TimeSeriesVariable<"COMPOSITE_VALUE">;
    using SUPPLIED_VALUE = TimeSeriesVariable<"COMPOSITE_SUPPLIED_VALUE">;

    const auto &parameter_list = cpp_scalar_type<List<List<PARAMETER>>>();
    const auto &supplied_list = cpp_scalar_type<List<List<SUPPLIED>>>();
    auto scalar_map = TypeMap{};
    REQUIRE(parameter_list.match(supplied_list, scalar_map));
    CHECK(std::get<const Type *>(*scalar_map.find(PARAMETER::type())) == &SUPPLIED::type());
    const auto &partial_list = parameter_list.resolve(scalar_map);
    CHECK(&partial_list == &supplied_list);
    CHECK_FALSE(partial_list.is_resolved());
    CHECK(&partial_list == &parameter_list.resolve(scalar_map));

    const auto &parameter_time_series = TS<PARAMETER>::type();
    const auto &supplied_time_series = TS<SUPPLIED>::type();
    auto time_series_map = TypeMap{};
    REQUIRE(parameter_time_series.match(supplied_time_series, time_series_map));
    CHECK(std::get<const Type *>(*time_series_map.find(PARAMETER::type())) == &SUPPLIED::type());
    const auto &partial_time_series = parameter_time_series.resolve(time_series_map);
    CHECK(&partial_time_series == &supplied_time_series);
    CHECK_FALSE(partial_time_series.is_resolved());
    CHECK(&partial_time_series == &parameter_time_series.resolve(time_series_map));

    const auto &parameter_set = TSS<PARAMETER>::type();
    const auto &supplied_set = TSS<SUPPLIED>::type();
    auto set_map = TypeMap{};
    REQUIRE(parameter_set.match(supplied_set, set_map));
    CHECK(std::get<const Type *>(*set_map.find(PARAMETER::type())) == &SUPPLIED::type());
    const auto &partial_set = parameter_set.resolve(set_map);
    CHECK(&partial_set == &supplied_set);
    CHECK_FALSE(partial_set.is_resolved());
    CHECK(&partial_set == &parameter_set.resolve(set_map));

    using UNCONSTRAINED = ScalarVariable<"COMPOSITE_UNCONSTRAINED">;
    const auto &constrained_set = TSS<PARAMETER>::type();
    const auto &unconstrained_set = TSS<UNCONSTRAINED>::type();
    auto constraint_map = TypeMap{};
    CHECK_FALSE(constrained_set.match(unconstrained_set, constraint_map));
    CHECK(constraint_map.find(PARAMETER::type()) == nullptr);

    const auto &parameter_dictionary = TSD<PARAMETER, PARAMETER_VALUE>::type();
    const auto &supplied_dictionary = TSD<SUPPLIED, SUPPLIED_VALUE>::type();
    auto dictionary_map = TypeMap{};
    REQUIRE(parameter_dictionary.match(supplied_dictionary, dictionary_map));
    CHECK(std::get<const Type *>(*dictionary_map.find(PARAMETER::type())) == &SUPPLIED::type());
    const auto &parameter_value_variable = details::TimeSeriesVariableInstance<PARAMETER_VALUE>::get();
    const auto &supplied_value_variable = details::TimeSeriesVariableInstance<SUPPLIED_VALUE>::get();
    CHECK(std::get<const Type *>(*dictionary_map.find(parameter_value_variable)) == &supplied_value_variable);
    const auto &partial_dictionary = parameter_dictionary.resolve(dictionary_map);
    CHECK(&partial_dictionary == &supplied_dictionary);
    CHECK_FALSE(partial_dictionary.is_resolved());
    CHECK(&partial_dictionary == &parameter_dictionary.resolve(dictionary_map));

    const auto &parameter_scalar_dictionary = cpp_scalar_type<Dict<PARAMETER, List<PARAMETER>>>();
    const auto &supplied_scalar_dictionary = cpp_scalar_type<Dict<SUPPLIED, List<SUPPLIED>>>();
    auto scalar_dictionary_map = TypeMap{};
    REQUIRE(parameter_scalar_dictionary.match(supplied_scalar_dictionary, scalar_dictionary_map));
    const auto &partial_scalar_dictionary = parameter_scalar_dictionary.resolve(scalar_dictionary_map);
    CHECK(&partial_scalar_dictionary == &supplied_scalar_dictionary);
    CHECK_FALSE(partial_scalar_dictionary.is_resolved());
    CHECK(&partial_scalar_dictionary == &parameter_scalar_dictionary.resolve(scalar_dictionary_map));

    const auto &parameter_tuple = cpp_scalar_type<Tuple<PARAMETER, List<PARAMETER>>>();
    const auto &supplied_tuple = cpp_scalar_type<Tuple<SUPPLIED, List<SUPPLIED>>>();
    auto tuple_map = TypeMap{};
    REQUIRE(parameter_tuple.match(supplied_tuple, tuple_map));
    const auto &partial_tuple = parameter_tuple.resolve(tuple_map);
    CHECK(&partial_tuple == &supplied_tuple);
    CHECK_FALSE(partial_tuple.is_resolved());
    CHECK(&partial_tuple == &parameter_tuple.resolve(tuple_map));

    const auto &parameter_list_series = TSL<TS<PARAMETER>, 2>::type();
    const auto &supplied_list_series = TSL<TS<SUPPLIED>, 2>::type();
    auto list_series_map = TypeMap{};
    REQUIRE(parameter_list_series.match(supplied_list_series, list_series_map));
    CHECK(std::get<const Type *>(*list_series_map.find(PARAMETER::type())) == &SUPPLIED::type());
    const auto &partial_list_series = parameter_list_series.resolve(list_series_map);
    CHECK(&partial_list_series == &supplied_list_series);
    CHECK_FALSE(partial_list_series.is_resolved());
    CHECK(&partial_list_series == &parameter_list_series.resolve(list_series_map));
}

TEST_CASE("partial composite resolution preserves signature resolvers and observed reads",
          "[feature:type-system][declaration:generic]") {
    using PARAMETER = ScalarVariable<"PARTIAL_RESOLVE_PARAMETER">;
    using ITEM = ScalarVariable<"PARTIAL_RESOLVE_ITEM">;
    using DEPENDENCY = ScalarVariable<"PARTIAL_RESOLVE_DEPENDENCY">;

    auto resolver_calls = 0;
    auto expected_dependency_type = static_cast<const Type *>(&float_type());
    auto resolver_saw_expected_dependency = false;
    auto resolvers = std::vector<VariableResolver>{};
    resolvers.emplace_back(&ITEM::type(), [&](const TypeMap &type_map) -> TypeMapValue {
        ++resolver_calls;
        const auto *mapping = type_map.find(DEPENDENCY::type());
        CHECK(mapping != nullptr);
        const auto *dependency_type = mapping == nullptr ? nullptr : std::get_if<const Type *>(mapping);
        resolver_saw_expected_dependency =
            dependency_type != nullptr && *dependency_type == expected_dependency_type;
        return static_cast<const Type *>(&int64_type());
    });
    const auto signature = Signature{util::symbol{"partial_composite"},
                                     {{util::symbol{"value"}, &PARAMETER::type()},
                                      {util::symbol{"other"}, &PARAMETER::type()}},
                                     std::move(resolvers)};

    auto type_map = TypeMap{};
    type_map.set(PARAMETER::type(), &cpp_scalar_type<List<ITEM>>());
    type_map.set(DEPENDENCY::type(), &float_type());
    auto observed_type_variables = std::vector<const Variable *>{};
    const auto resolved = signature.complete_resolution(type_map, nullptr, {}, &observed_type_variables);

    CHECK(resolved.parameters[0].type == &cpp_scalar_type<List<i64>>());
    CHECK(resolved.parameters[1].type == &cpp_scalar_type<List<i64>>());
    CHECK(resolver_calls == 1);
    CHECK(resolver_saw_expected_dependency);
    CHECK(type_map.find(ITEM::type()) != nullptr);
    CHECK(std::ranges::contains(observed_type_variables, &DEPENDENCY::type()));

    resolver_calls = 0;
    expected_dependency_type = &double_type();
    resolver_saw_expected_dependency = false;
    auto seed_type_map = TypeMap{};
    seed_type_map.set(PARAMETER::type(), &cpp_scalar_type<List<ITEM>>());
    seed_type_map.set(DEPENDENCY::type(), &float_type());
    auto identity_type_map = seed_type_map.with_identity_defaults();
    auto trial_type_map = identity_type_map.overlay();
    trial_type_map.set(DEPENDENCY::type(), &double_type());
    const auto trial_resolved = signature.complete_resolution(trial_type_map);

    CHECK(trial_resolved.parameters[0].type == &cpp_scalar_type<List<i64>>());
    CHECK(trial_resolved.parameters[1].type == &cpp_scalar_type<List<i64>>());
    CHECK(resolver_calls == 1);
    CHECK(resolver_saw_expected_dependency);
    CHECK(trial_type_map.find(ITEM::type()) != nullptr);
    CHECK(seed_type_map.find(ITEM::type()) == nullptr);
}

TEST_CASE("generic collection factories share descriptors across declarations",
          "[feature:type-system][scalar:list][scalar:dict][declaration:generic]") {
    using PARAMETER = ScalarVariable<"FACTORY_PARAMETER", Hashable>;
    using SUPPLIED = ScalarVariable<"FACTORY_SUPPLIED", Hashable>;

    const auto &parameter_list = cpp_scalar_type<List<PARAMETER>>();
    CHECK(&parameter_list == &list_scalar_type(PARAMETER::type()));
    CHECK(&parameter_list != &cpp_scalar_type<List<SUPPLIED>>());

    auto type_map = TypeMap{};
    const auto &supplied_list = cpp_scalar_type<List<SUPPLIED>>();
    REQUIRE(parameter_list.match(supplied_list, type_map));
    CHECK(&parameter_list.resolve(type_map) == &supplied_list);

    const auto &parameter_dictionary = cpp_scalar_type<Dict<PARAMETER, List<PARAMETER>>>();
    const auto &supplied_dictionary = cpp_scalar_type<Dict<SUPPLIED, List<SUPPLIED>>>();
    auto dictionary_map = TypeMap{};
    REQUIRE(parameter_dictionary.match(supplied_dictionary, dictionary_map));
    CHECK(&parameter_dictionary.resolve(dictionary_map) == &supplied_dictionary);

    const auto &concrete_list = cpp_scalar_type<List<i64>>();
    CHECK(&concrete_list == &list_scalar_type(int64_type()));
    CHECK(concrete_list.is_resolved());
}

TEST_CASE("schema list arguments resolve to the supplied request descriptor",
          "[feature:type-system][schema:generic][scalar:list][declaration:generic]") {
    using PARAMETER = ScalarVariable<"REQUEST_PARAMETER", Hashable>;
    using SUPPLIED = ScalarVariable<"REQUEST_SUPPLIED", Hashable>;

    const auto primary = new_runtime_schema_id();
    const auto &parameter_list = cpp_scalar_type<List<PARAMETER>>();
    const auto &supplied_list = cpp_scalar_type<List<SUPPLIED>>();
    const auto parameter_identity = TemplateSchemaIdentity{primary, {&parameter_list}};
    const auto supplied_identity = TemplateSchemaIdentity{primary, {&supplied_list}};
    const auto parameter_fields = std::array{SchemaField{util::symbol{"payload"}, &parameter_list}};
    const auto supplied_fields = std::array{SchemaField{util::symbol{"payload"}, &supplied_list}};
    const auto &parameter_request = schema(util::symbol{"Request"}, parameter_identity, nullptr, parameter_fields);
    const auto &supplied_request = schema(util::symbol{"Request"}, supplied_identity, nullptr, supplied_fields);
    auto type_map = TypeMap{};

    REQUIRE(parameter_request.match(supplied_request, type_map));
    CHECK(&parameter_request.resolve(type_map) == &supplied_request);
}

TEST_CASE("generic composite matching rolls back conflicting aliases",
          "[feature:type-system][scalar:dict][declaration:generic]") {
    using PARAMETER = ScalarVariable<"ROLLBACK_PARAMETER", Hashable>;
    using FIRST_SUPPLIED = ScalarVariable<"ROLLBACK_FIRST", Hashable>;
    using SECOND_SUPPLIED = ScalarVariable<"ROLLBACK_SECOND">;

    const auto &parameter = cpp_scalar_type<Dict<PARAMETER, List<PARAMETER>>>();
    const auto &supplied = cpp_scalar_type<Dict<FIRST_SUPPLIED, List<SECOND_SUPPLIED>>>();
    auto type_map = TypeMap{};

    CHECK_FALSE(parameter.match(supplied, type_map));
    CHECK(type_map.find(PARAMETER::type()) == nullptr);
}

TEST_CASE("signature matching checks names and repeated generic variables without resolution",
          "[feature:type-system][declaration:generic]") {
    using PARAMETER = ScalarVariable<"SIGNATURE_PARAMETER">;
    using SUPPLIED = ScalarVariable<"SIGNATURE_SUPPLIED">;
    using OTHER_SUPPLIED = ScalarVariable<"SIGNATURE_OTHER_SUPPLIED">;

    const auto parameter = Signature{util::symbol{"generic"}, {{util::symbol{"value"}, &PARAMETER::type()}},
                                     TS<PARAMETER>::type()};
    const auto supplied = Signature{util::symbol{"supplied"}, {{util::symbol{"value"}, &SUPPLIED::type()}},
                                    TS<SUPPLIED>::type()};
    auto type_map = TypeMap{};

    REQUIRE(parameter.match(supplied, type_map));
    CHECK(std::get<const Type *>(*type_map.find(PARAMETER::type())) == &SUPPLIED::type());

    const auto independent = Signature{util::symbol{"independent"}, {{util::symbol{"value"}, &SUPPLIED::type()}},
                                       TS<OTHER_SUPPLIED>::type()};
    auto independent_map = TypeMap{};
    CHECK_FALSE(parameter.match(independent, independent_map));
    CHECK(independent_map.find(PARAMETER::type()) == nullptr);

    const auto wrong_name = Signature{util::symbol{"wrong_name"}, {{util::symbol{"other"}, &SUPPLIED::type()}},
                                      TS<SUPPLIED>::type()};
    CHECK_FALSE(parameter.match(wrong_name, independent_map));
}

TEST_CASE("signature completion rejects generic aliases as unresolved types",
          "[feature:type-system][declaration:generic]") {
    using PARAMETER = ScalarVariable<"COMPLETION_PARAMETER">;
    using SUPPLIED = ScalarVariable<"COMPLETION_SUPPLIED">;

    const auto &scalar = PARAMETER::type();
    auto scalar_map = TypeMap{};
    REQUIRE(scalar.match(SUPPLIED::type(), scalar_map));
    const auto scalar_signature = Signature{util::symbol{"scalar"}, {{util::symbol{"value"}, &scalar}}};
    CHECK_THROWS_AS(scalar_signature.complete_resolution(scalar_map), TypeResolutionError);

    const auto &time_series = TS<PARAMETER>::type();
    auto time_series_map = TypeMap{};
    REQUIRE(time_series.match(TS<SUPPLIED>::type(), time_series_map));
    const auto time_series_signature =
        Signature{util::symbol{"time_series"}, {{util::symbol{"value"}, &time_series}}};
    CHECK_THROWS_AS(time_series_signature.complete_resolution(time_series_map), TypeResolutionError);

    const auto &list = cpp_scalar_type<List<PARAMETER>>();
    auto list_map = TypeMap{};
    REQUIRE(list.match(cpp_scalar_type<List<SUPPLIED>>(), list_map));
    const auto list_signature = Signature{util::symbol{"list"}, {{util::symbol{"value"}, &list}}};
    CHECK_THROWS_AS(list_signature.complete_resolution(list_map), TypeResolutionError);

    const auto &tuple = cpp_scalar_type<Tuple<PARAMETER, List<PARAMETER>>>();
    auto tuple_map = TypeMap{};
    REQUIRE(tuple.match(cpp_scalar_type<Tuple<SUPPLIED, List<SUPPLIED>>>(), tuple_map));
    const auto tuple_signature = Signature{util::symbol{"tuple"}, {{util::symbol{"value"}, &tuple}}};
    CHECK_THROWS_AS(tuple_signature.complete_resolution(tuple_map), TypeResolutionError);

    const auto &nested_time_series = TS<List<PARAMETER>>::type();
    auto nested_map = TypeMap{};
    REQUIRE(nested_time_series.match(TS<List<SUPPLIED>>::type(), nested_map));
    const auto nested_signature =
        Signature{util::symbol{"nested"}, {{util::symbol{"value"}, &nested_time_series}}};
    CHECK_THROWS_AS(nested_signature.complete_resolution(nested_map), TypeResolutionError);

    const auto output_signature = Signature{util::symbol{"output"}, {}, nested_time_series};
    CHECK_THROWS_AS(output_signature.complete_resolution(nested_map), TypeResolutionError);

    const auto &reference = REF<TS<PARAMETER>>::type();
    auto reference_map = TypeMap{};
    REQUIRE(reference.match(REF<TS<SUPPLIED>>::type(), reference_map));
    const auto reference_signature = Signature{util::symbol{"reference"}, {{util::symbol{"value"}, &reference}}};
    CHECK_THROWS_AS(reference_signature.complete_resolution(reference_map), TypeResolutionError);
}

TEST_CASE("compatible time-series types have a common weakest guarantee",
          "[type_system][feature:type-system][guarantee:ordinary][guarantee:final]"
          "[guarantee:const]") {
    const auto &ordinary = TS<i64>::type();
    const auto &final = TS<i64, TimeSeriesGuarantee::final>::type();
    const auto &constant = TS<i64, TimeSeriesGuarantee::const_>::type();

    CHECK(final.accepts(constant));
    CHECK_FALSE(constant.accepts(final));

    CHECK(final.common_type(ordinary) == &ordinary);
    CHECK(final.common_type(constant) == &final);
    CHECK(ordinary.common_type(TS<float>::type()) == nullptr);
    CHECK(TS<SCALAR>::type().common_type(ordinary) == nullptr);
    CHECK(ordinary.common_type(TS<SCALAR>::type()) == nullptr);
}

TEST_CASE("an ordinary time-series input accepts final and const values",
          "[type_system][feature:type-system][series:value][guarantee:ordinary][guarantee:final]"
          "[guarantee:const]") {
    struct InputScope {};

    const auto &ordinary_input =
        details::time_series_type_for<InputScope, 0, TimeSeriesTypeRole::input, TS<i64, TimeSeriesGuarantee::ordinary>>(
            TimeSeriesGuarantee::ordinary);

    CHECK(ordinary_input.accepts(TS<i64, TimeSeriesGuarantee::final>::type()));
    CHECK(ordinary_input.accepts(TS<i64, TimeSeriesGuarantee::const_>::type()));
}

TEST_CASE("a resolved ordinary time-series value accepts stronger guarantees",
          "[type_system][feature:type-system][series:value][guarantee:ordinary][guarantee:const]") {
    const auto &ordinary = TS<i64>::type();
    const auto &final = TS<i64, TimeSeriesGuarantee::final>::type();

    CHECK(ordinary.accepts(final));
    CHECK(ordinary.accepts(TS<i64, TimeSeriesGuarantee::const_>::type()));
    CHECK_FALSE(final.accepts(ordinary));
}

TEST_CASE("an omitted time-series variable guarantee preserves the supplied guarantee",
          "[type_system][feature:type-system][declaration:generic][series:value][guarantee:final]") {
    const auto identity = node([](In<TS_T>, Out<TS_T>) {});
    const auto arguments = std::array<const hg::Type *, 1>{&TS<i64, TimeSeriesGuarantee::final>::type()};

    const auto resolved = identity.signature().resolve(arguments);

    CHECK(resolved.parameters[0].type == &TS<i64, TimeSeriesGuarantee::final>::type());
    CHECK(resolved.output == &TS<i64, TimeSeriesGuarantee::final>::type());
}

TEST_CASE("a time series variable and its guarantee resolve independently",
          "[type_system][feature:type-system][declaration:generic][guarantee:ordinary][guarantee:final]") {
    using LEFT = TimeSeriesVariable<"Left">;
    using RIGHT = TimeSeriesVariable<"Right">;
    using LEFT_WITH_GUARANTEE = LEFT::with<guarantee_variable<"G">>;
    using RIGHT_WITH_GUARANTEE = RIGHT::with<guarantee_variable<"G">>;
    const auto &generic_left = LEFT_WITH_GUARANTEE::type();
    const auto &generic_right = RIGHT_WITH_GUARANTEE::type();
    const auto &list = TSL<TS<float, TimeSeriesGuarantee::ordinary>, 2, TimeSeriesGuarantee::final>::type();
    const auto &value = TS<i64>::type();
    auto type_map = TypeMap{};

    REQUIRE(generic_left.match(list, type_map));
    REQUIRE(generic_right.match(value, type_map));

    CHECK(&generic_left.resolve(type_map) == &TSL<TS<float, TimeSeriesGuarantee::final>, 2>::type());
    CHECK(&generic_right.resolve(type_map) == &value);
}

TEST_CASE("a deduplicated value time series requires equality",
          "[type_system][feature:type-system][series:value][scalar:opaque][guarantee:deduplicated]") {
    const auto &opaque = cpp_scalar_type<Opaque<int>>();
    CHECK_THROWS_AS(time_series_value_type(opaque, TimeSeriesGuarantee::deduplicated), TypeResolutionError);

    const auto &final_type = time_series_value_type(opaque, TimeSeriesGuarantee::final);
    CHECK(&final_type.value_type() == &opaque);
    CHECK(final_type.guarantee().value() == TimeSeriesGuarantee::final);

    const auto &const_type = time_series_value_type(opaque, TimeSeriesGuarantee::const_);
    CHECK(&const_type.value_type() == &opaque);
    CHECK(const_type.guarantee().value() == TimeSeriesGuarantee::const_);
}

TEST_CASE("a time series variable ignores the guarantees captured separately",
          "[type_system][feature:type-system][declaration:generic][guarantee:deduplicated]"
          "[guarantee:final]") {
    using VARIABLE_WITH_GUARANTEE = TS_T::with<guarantee_variable<"G">>;
    const auto &generic = VARIABLE_WITH_GUARANTEE::type();
    const auto &final = TS<float, TimeSeriesGuarantee::final>::type();
    const auto &deduplicated = TS<float, TimeSeriesGuarantee::deduplicated>::type();
    auto type_map = TypeMap{};

    REQUIRE(generic.match(final, type_map));
    REQUIRE(generic.match(deduplicated, type_map));

    CHECK(&generic.resolve(type_map) == &deduplicated);
}

TEST_CASE("resolved time-series value types are reused", "[type_system][feature:type-system][guarantee:final]") {
    const auto &ts_final = TS<float, TimeSeriesGuarantee::final>::type();

    CHECK(&ts_final == &TS<float, TimeSeriesGuarantee::final>::type());
}

TEST_CASE("signature resolution uses reference target types",
          "[type_system][reference][feature:type-system][binding:reference-to-value]") {
    const auto &target = TS<i64>::type();
    const auto &reference = REF<TS<i64>>::type();
    const auto value_input = Signature{util::symbol{"value_input"}, {{util::symbol{"value"}, &target}}};
    const auto reference_input = Signature{util::symbol{"reference_input"}, {{util::symbol{"value"}, &reference}}};
    const auto arguments = std::array<const hg::Type *, 1>{&reference};

    CHECK(value_input.resolve(arguments).parameters[0].type == &target);
    CHECK(reference_input.resolve(arguments).parameters[0].type == &reference);
}

TEST_CASE("signature mismatches report the signature, parameter, expected type, and supplied type",
          "[type_system][feature:type-system]") {
    const auto signature = Signature{util::symbol{"consume"}, {{util::symbol{"value"}, &TS<i64>::type()}}};
    const auto arguments = std::array<const Type *, 1>{&TS<string>::type()};

    try {
        static_cast<void>(signature.match_arguments(arguments));
        FAIL("expected a signature argument mismatch");
    } catch (const TypeResolutionError &error) {
        CHECK(error.code() == TypeResolutionErrorCode::mismatch);
        CHECK(error.subject().text() == "value");
        CHECK(error.expected() == &TS<i64>::type());
        CHECK(error.supplied() == &TS<string>::type());
        const auto message = std::string{error.what()};
        CHECK(message.contains("signature 'consume'"));
        CHECK(message.contains("parameter 'value'"));
        CHECK(message.contains("expected TS<i64>"));
        CHECK(message.contains("supplied TS<string>"));
    }
}

TEST_CASE("a resolved parameter constrains a generic argument",
          "[type_system][feature:type-system][declaration:generic]") {
    const auto signature = Signature{util::symbol{"fixed"}, {{util::symbol{"value"}, &TS<float>::type()}}};
    const auto arguments = std::array<const hg::Type *, 1>{&TS_T::type()};

    const auto resolution = signature.resolve_with_type_map(arguments);

    CHECK(resolution.signature.parameters[0].type == &TS<float>::type());
    CHECK(&TS_T::type().resolve(resolution.type_map) == &TS<float>::type());
}

TEST_CASE("resolved arguments constrain a shared parameter before generic arguments",
          "[type_system][feature:type-system][declaration:generic]") {
    const auto signature =
        Signature{util::symbol{"same"}, {{util::symbol{"lhs"}, &TS_T::type()}, {util::symbol{"rhs"}, &TS_T::type()}}};
    const auto arguments = std::array<const hg::Type *, 2>{&TS_T::type(), &TS<float>::type()};

    const auto resolution = signature.resolve_with_type_map(arguments);

    CHECK(resolution.signature.parameters[0].type == &TS<float>::type());
    CHECK(resolution.signature.parameters[1].type == &TS<float>::type());
}

TEST_CASE("signature resolution rejects mutually unconstrained argument and parameter variables",
          "[type_system][feature:type-system][declaration:generic]") {
    using PARAMETER = TimeSeriesVariable<"PARAMETER">::with<TimeSeriesGuarantee::ordinary>;
    using ARGUMENT = TimeSeriesVariable<"ARGUMENT">::with<TimeSeriesGuarantee::ordinary>;
    const auto &parameter = PARAMETER::type();
    const auto &argument = ARGUMENT::type();
    const auto signature = Signature{util::symbol{"unconstrained"}, {{util::symbol{"value"}, &parameter}}};
    const auto arguments = std::array<const hg::Type *, 1>{&argument};

    CHECK_THROWS_AS(signature.resolve(arguments), TypeResolutionError);
}

namespace {

[[nodiscard]] bool is_value_type(const hg::Type *type, const ScalarType &value_type, TimeSeriesGuarantee guarantee) {
    const auto *time_series = type_cast<TimeSeriesValueType>(type);

    return time_series != nullptr && &time_series->value_type() == &value_type &&
           time_series->guarantee().value() == guarantee;
}

} // namespace

TEST_CASE("a signature resolves scalar parameters", "[type_system][feature:type-system]") {
    const ScalarType &float_type = hg::float_type();

    using TS_FLOAT = TS<float, guarantee_variable<"G">>;
    using LHS = Union<"Lhs", float, TS_FLOAT>;
    using RHS = Union<"Rhs", float, TS_FLOAT>;
    const auto &ts_float = TS_FLOAT::type();
    const auto *guarantee = ts_float.guarantee().variable();
    const auto &lhs_type = LHS::type();
    const auto &rhs_type = RHS::type();

    const Signature add{util::symbol{"add"},
                        {{util::symbol{"lhs"}, &lhs_type}, {util::symbol{"rhs"}, &rhs_type}},
                        ts_float,
                        {{guarantee, [](const TypeMap &) -> TypeMapValue { return TimeSeriesGuarantee::const_; }}}};

    const std::array<const hg::Type *, 2> scalar_arguments{&float_type, &float_type};
    const auto scalar_add = add.resolve(scalar_arguments);

    CHECK(scalar_add.parameters[0].type->is_scalar());
    CHECK(scalar_add.parameters[1].type->is_scalar());
    CHECK(is_value_type(scalar_add.output, float_type, TimeSeriesGuarantee::const_));
}

TEST_CASE("a signature resolves scalar and time-series parameters", "[type_system][feature:type-system]") {
    const ScalarType &float_type = hg::float_type();

    using TS_FLOAT = TS<float, guarantee_variable<"G">>;
    using LHS = Union<"Lhs", float, TS_FLOAT>;
    using RHS = Union<"Rhs", float, TS_FLOAT>;
    const auto &ts_float = TS_FLOAT::type();
    const auto &lhs_type = LHS::type();
    const auto &rhs_type = RHS::type();
    const Signature add{
        util::symbol{"add"}, {{util::symbol{"lhs"}, &lhs_type}, {util::symbol{"rhs"}, &rhs_type}}, ts_float};

    const auto &ts_final = TS<float, TimeSeriesGuarantee::final>::type();
    const std::array<const hg::Type *, 2> mixed_arguments{&float_type, &ts_final};
    const auto mixed_add = add.resolve(mixed_arguments);

    CHECK(mixed_add.parameters[0].type->is_scalar());
    CHECK(mixed_add.parameters[1].type->is_time_series());
    CHECK(mixed_add.parameters[1].type == &ts_final);
    CHECK(is_value_type(mixed_add.output, float_type, TimeSeriesGuarantee::final));
}

TEST_CASE("a shared guarantee variable resolves to the weakest input guarantee",
          "[type_system][feature:type-system][declaration:generic][guarantee:deduplicated]"
          "[guarantee:final]") {
    const ScalarType &float_type = hg::float_type();

    using TS_FLOAT = TS<float, guarantee_variable<"G">>;
    using LHS = Union<"Lhs", TS_FLOAT>;
    using RHS = Union<"Rhs", TS_FLOAT>;
    const auto &ts_float = TS_FLOAT::type();
    const auto &lhs_type = LHS::type();
    const auto &rhs_type = RHS::type();
    const Signature add{
        util::symbol{"add"}, {{util::symbol{"lhs"}, &lhs_type}, {util::symbol{"rhs"}, &rhs_type}}, ts_float};

    const auto &ts_final = TS<float, TimeSeriesGuarantee::final>::type();
    const auto &ts_deduplicated = TS<float, TimeSeriesGuarantee::deduplicated>::type();
    const std::array<const hg::Type *, 2> series_arguments{&ts_final, &ts_deduplicated};
    const auto series_add = add.resolve(series_arguments);

    CHECK(series_add.parameters[0].type->is_time_series());
    CHECK(series_add.parameters[1].type->is_time_series());
    CHECK(is_value_type(series_add.output, float_type, TimeSeriesGuarantee::deduplicated));
}

TEST_CASE("a guarantee variable enforces its lower bound",
          "[type_system][feature:type-system][declaration:generic][guarantee:ordinary]"
          "[guarantee:deduplicated][guarantee:final]") {
    const ScalarType &float_type = hg::float_type();

    static const auto stable_guarantee =
        util::static_storage<GuaranteeVariable>{util::symbol{"Stable"}, TimeSeriesGuarantee::deduplicated};
    [[maybe_unused]] static const auto &stable_guarantee_registration =
        VariableRegistry::register_static(stable_guarantee.get());
    static const auto stable_ts_float =
        util::static_storage<GenericTimeSeriesValueType>{float_type, stable_guarantee.get()};
    [[maybe_unused]] static const auto &stable_ts_float_registration =
        TypeRegistry::register_static(stable_ts_float.get());
    static const auto stable_type = util::static_storage<TypeVariableType<hg::Type>>{
        util::symbol{"StableType"}, std::vector<const hg::Type *>{&stable_ts_float.get()}};
    [[maybe_unused]] static const auto &stable_type_registration = TypeRegistry::register_static(stable_type.get());
    const Signature stable_input{
        util::symbol{"stable_input"}, {{util::symbol{"value"}, &stable_type.get()}}, stable_ts_float.get()};

    const auto &ts_ordinary = TS<float>::type();
    const std::array<const hg::Type *, 1> weak_argument{&ts_ordinary};

    try {
        static_cast<void>(stable_input.resolve(weak_argument));
        FAIL("ordinary guarantee satisfied a deduplicated lower bound");
    } catch (const TypeResolutionError &error) {
        CHECK(error.code() == TypeResolutionErrorCode::mismatch);
        CHECK(error.subject().text() == "value");
    }

    const auto &ts_final = TS<float, TimeSeriesGuarantee::final>::type();
    const std::array<const hg::Type *, 1> stable_argument{&ts_final};
    const auto resolved_stable_input = stable_input.resolve(stable_argument);
    CHECK(is_value_type(resolved_stable_input.output, float_type, TimeSeriesGuarantee::final));
}

TEST_CASE("repeated use of a type variable requires one resolved type",
          "[type_system][feature:type-system][declaration:generic]") {
    const ScalarType &float_type = hg::float_type();
    const auto &ts_final = TS<float, TimeSeriesGuarantee::final>::type();
    const auto &ts_ordinary = TS<float>::type();

    static const auto same_type = util::static_storage<TypeVariableType<hg::Type>>{util::symbol{"Same"}};
    [[maybe_unused]] static const auto &same_type_registration = TypeRegistry::register_static(same_type.get());
    const Signature same_inputs{util::symbol{"same_inputs"},
                                {{util::symbol{"first"}, &same_type.get()}, {util::symbol{"second"}, &same_type.get()}},
                                ts_ordinary};
    const std::array<const hg::Type *, 2> different_arguments{&float_type, &ts_final};

    try {
        static_cast<void>(same_inputs.resolve(different_arguments));
        FAIL("one type variable resolved to different argument types");
    } catch (const TypeResolutionError &error) {
        CHECK(error.code() == TypeResolutionErrorCode::mismatch);
        CHECK(error.subject().text() == "second");
    }
}

TEST_CASE("a type parameter maps a time-series type variable",
          "[type_system][feature:type-system][declaration:generic]") {
    const auto &ts_final = TS<float, TimeSeriesGuarantee::final>::type();

    const auto &selected_type = TS_T::type();
    static const auto type_parameter = util::static_storage<GenericTypeScalarType>{selected_type};
    [[maybe_unused]] static const auto &type_parameter_registration =
        TypeRegistry::register_static(type_parameter.get());
    const Signature select_type{
        util::symbol{"select_type"}, {{util::symbol{"type"}, &type_parameter.get()}}, selected_type};
    const TypeScalarType &final_type_argument = type_of(ts_final);
    const std::array<const hg::Type *, 1> final_type_arguments{&final_type_argument};
    const auto selected_final = select_type.resolve(final_type_arguments);

    CHECK(selected_final.parameters[0].type->is_scalar());
    CHECK(selected_final.parameters[0].type == &final_type_argument);
    CHECK(selected_final.output == &ts_final);
}

TEST_CASE("AUTO_RESOLVE is accepted only by type parameters", "[type_system][feature:type-system]") {
    const auto auto_resolve = std::array<const Type *, 1>{&auto_resolve_type()};
    const auto &type_parameter = type_of(cpp_scalar_type<i64>());
    const Signature type_signature{util::symbol{"type_value"}, {{util::symbol{"type"}, &type_parameter}}};

    CHECK_NOTHROW(type_signature.resolve(auto_resolve));

    const Signature concrete_signature{util::symbol{"scalar_value"},
                                       {{util::symbol{"value"}, &cpp_scalar_type<i64>()}}};
    CHECK_THROWS_AS(concrete_signature.resolve(auto_resolve), TypeResolutionError);

    using VALUE = ScalarVariable<"AUTO_RESOLVE_VALUE">;
    const Signature generic_signature{util::symbol{"generic_scalar"},
                                      {{util::symbol{"value"}, &cpp_scalar_type<VALUE>()}}};
    CHECK_THROWS_AS(generic_signature.resolve(auto_resolve), TypeResolutionError);
}

TEST_CASE("AUTO_RESOLVE uses type mappings from later signature parameters",
          "[type_system][feature:type-system][declaration:generic]") {
    using VALUE = ScalarVariable<"AUTO_RESOLVE_ORDER_VALUE">;
    const auto &scalar_variable = cpp_scalar_type<VALUE>();
    const auto &type_parameter = type_of(scalar_variable);
    const auto &series_parameter = TS<VALUE>::type();
    const Signature signature{util::symbol{"infer_type_first"},
                              {{util::symbol{"type"}, &type_parameter},
                               {util::symbol{"value"}, &series_parameter}},
                              series_parameter};
    const auto arguments = std::array<const Type *, 2>{&auto_resolve_type(), &TS<float>::type()};

    const auto resolved = signature.resolve(arguments);
    const auto *resolved_type = type_cast<TypeScalarType>(resolved.parameters[0].type);
    REQUIRE(resolved_type != nullptr);
    CHECK(&resolved_type->type() == &cpp_scalar_type<float>());
    CHECK(resolved.output == &TS<float>::type());
}

TEST_CASE("type values resolve output-only variables and use an initial type map",
          "[type_system][feature:type-system][declaration:generic]") {
    using VALUE = ScalarVariable<"TYPE_VALUE_OUTPUT_ONLY">;
    const auto &scalar_variable = cpp_scalar_type<VALUE>();
    const auto &variable = details::scalar_variable_instance<VALUE>();
    const auto &type_parameter = type_of(scalar_variable);
    const auto &output = TS<VALUE>::type();
    const Signature signature{util::symbol{"output_only_type"}, {{util::symbol{"type"}, &type_parameter}}, output};
    const auto explicit_arguments = std::array<const Type *, 1>{&type_of(cpp_scalar_type<double>())};

    const auto explicit_resolution = signature.resolve(explicit_arguments);
    CHECK(explicit_resolution.output == &TS<double>::type());

    auto initial_type_map = TypeMap{};
    initial_type_map.set(static_cast<const Variable &>(variable), &cpp_scalar_type<float>());
    const auto auto_arguments = std::array<const Type *, 1>{&auto_resolve_type()};
    const auto seeded_resolution = signature.resolve_with_type_map(auto_arguments, initial_type_map);
    CHECK(seeded_resolution.signature.output == &TS<float>::type());

    CHECK_THROWS_AS(signature.resolve(auto_arguments), TypeResolutionError);
    CHECK_THROWS_AS(signature.resolve(std::span<const Type *const>{}), TypeResolutionError);
}

TEST_CASE("an explicit type value conflicts with a different time-series input",
          "[type_system][feature:type-system][declaration:generic]") {
    using VALUE = ScalarVariable<"TYPE_VALUE_CONFLICT">;
    const auto &type_parameter = type_of(cpp_scalar_type<VALUE>());
    const auto &series_parameter = TS<VALUE>::type();
    const Signature signature{util::symbol{"conflicting_type"},
                              {{util::symbol{"type"}, &type_parameter},
                               {util::symbol{"value"}, &series_parameter}},
                              series_parameter};
    const auto arguments = std::array<const Type *, 2>{&type_of(cpp_scalar_type<float>()), &TS<double>::type()};

    CHECK_THROWS_AS(signature.resolve(arguments), TypeResolutionError);
}

TEST_CASE("a type parameter maps a nested guarantee variable",
          "[type_system][feature:type-system][declaration:generic]") {
    const ScalarType &float_type = hg::float_type();
    const auto &ts_deduplicated = TS<float, TimeSeriesGuarantee::deduplicated>::type();

    using SELECTED_TS_FLOAT = TS<float, guarantee_variable<"SelectedGuarantee">>;
    const auto &selected_ts_float = SELECTED_TS_FLOAT::type();
    static const auto constrained_type_parameter = util::static_storage<GenericTypeScalarType>{selected_ts_float};
    [[maybe_unused]] static const auto &constrained_type_parameter_registration =
        TypeRegistry::register_static(constrained_type_parameter.get());
    const Signature select_guarantee{util::symbol{"select_guarantee"},
                                     {{util::symbol{"type"}, &constrained_type_parameter.get()}},
                                     selected_ts_float};
    const TypeScalarType &deduplicated_type_argument = type_of(ts_deduplicated);
    const std::array<const hg::Type *, 1> deduplicated_type_arguments{&deduplicated_type_argument};
    const auto selected_deduplicated = select_guarantee.resolve(deduplicated_type_arguments);

    CHECK(is_value_type(selected_deduplicated.output, float_type, TimeSeriesGuarantee::deduplicated));
}

TEST_CASE("a time-series type parameter rejects a scalar type", "[type_system][feature:type-system]") {
    const ScalarType &float_type = hg::float_type();
    using SELECTED_TS_FLOAT = TS<float, guarantee_variable<"SelectedGuarantee">>;
    const auto &selected_ts_float = SELECTED_TS_FLOAT::type();
    static const auto constrained_type_parameter = util::static_storage<GenericTypeScalarType>{selected_ts_float};
    [[maybe_unused]] static const auto &constrained_type_parameter_registration =
        TypeRegistry::register_static(constrained_type_parameter.get());
    const Signature select_guarantee{util::symbol{"select_guarantee"},
                                     {{util::symbol{"type"}, &constrained_type_parameter.get()}},
                                     selected_ts_float};

    const TypeScalarType &scalar_type_argument = type_of(float_type);
    const std::array<const hg::Type *, 1> scalar_type_arguments{&scalar_type_argument};

    try {
        static_cast<void>(select_guarantee.resolve(scalar_type_arguments));
        FAIL("a scalar type satisfied a time-series type parameter");
    } catch (const TypeResolutionError &error) {
        CHECK(error.code() == TypeResolutionErrorCode::mismatch);
        CHECK(error.subject().text() == "type");
    }
}

TEST_CASE("a generic scalar list resolves its item type", "[type_system][feature:type-system][declaration:generic]") {
    using ITEM = ScalarVariable<"Item">;
    const auto &generic_list = cpp_scalar_type<List<ITEM>>();
    const auto &float_list = list_scalar_type(hg::float_type());
    auto type_map = TypeMap{};

    REQUIRE(generic_list.match(float_list, type_map));
    CHECK(&generic_list.resolve(type_map) == &float_list);
}

TEST_CASE("generic set and dictionary types resolve their components",
          "[type_system][feature:type-system][declaration:generic]") {
    using KEY = ScalarVariable<"Key">;
    using VALUE = ScalarVariable<"Value">;
    const auto &generic_set = cpp_scalar_type<Set<KEY>>();
    const auto &generic_dict = cpp_scalar_type<Dict<KEY, VALUE>>();
    const auto &resolved_set = set_scalar_type(string_type());
    const auto &resolved_dict = dict_scalar_type(string_type(), int64_type());

    auto set_bindings = TypeMap{};
    REQUIRE(generic_set.match(resolved_set, set_bindings));
    CHECK(&generic_set.resolve(set_bindings) == &resolved_set);

    auto dict_bindings = TypeMap{};
    REQUIRE(generic_dict.match(resolved_dict, dict_bindings));
    CHECK(&generic_dict.resolve(dict_bindings) == &resolved_dict);
}

TEST_CASE("set items and dictionary keys require hashing", "[type_system][scalar][collection][feature:type-system]") {
    const auto &opaque = cpp_scalar_type<Opaque<int>>();

    CHECK_THROWS_AS(set_scalar_type(opaque), std::invalid_argument);
    CHECK_THROWS_AS(dict_scalar_type(opaque, int64_type()), std::invalid_argument);
}

TEST_CASE("generic hash containers preserve unresolved scalar variables",
          "[type_system][feature:type-system][declaration:generic]") {
    using KEY = ScalarVariable<"DEFERRED_HASH_KEY">;
    using VALUE = ScalarVariable<"DEFERRED_HASH_VALUE">;

    const auto &key_variable = KEY::type();
    const auto &value_variable = VALUE::type();
    const auto &generic_scalar_set = cpp_scalar_type<Set<KEY>>();
    const auto &generic_scalar_dict = cpp_scalar_type<Dict<KEY, VALUE>>();
    const auto &generic_time_series_set = TSS<KEY>::type();
    const auto &generic_time_series_dict = TSD<KEY, TS<VALUE>>::type();

    auto partial_type_map = TypeMap{};
    key_variable.map_to_self(partial_type_map);
    value_variable.map_to_self(partial_type_map);

    const auto &partial_scalar_set = type_cast<SetScalarType>(generic_scalar_set.resolve(partial_type_map));
    const auto &partial_scalar_dict = type_cast<DictScalarType>(generic_scalar_dict.resolve(partial_type_map));
    const auto &partial_time_series_set =
        type_cast<TimeSeriesSetType>(generic_time_series_set.resolve(partial_type_map));
    const auto &partial_time_series_dict =
        type_cast<TimeSeriesDictionaryType>(generic_time_series_dict.resolve(partial_type_map));

    CHECK_FALSE(partial_scalar_set.is_resolved());
    CHECK_FALSE(partial_scalar_dict.is_resolved());
    CHECK_FALSE(partial_time_series_set.is_resolved());
    CHECK_FALSE(partial_time_series_dict.is_resolved());
    CHECK(&partial_scalar_set.item_type() == &key_variable);
    CHECK(&partial_scalar_dict.key_type() == &key_variable);
    CHECK(&partial_time_series_set.item_type() == &key_variable);
    CHECK(&partial_time_series_dict.key_type() == &key_variable);

    const auto &opaque = cpp_scalar_type<Opaque<int>>();
    auto invalid_type_map = TypeMap{};
    invalid_type_map.set(key_variable, &opaque);
    invalid_type_map.set(value_variable, &float_type());

    CHECK_THROWS_AS(generic_scalar_set.resolve(invalid_type_map), TypeResolutionError);
    CHECK_THROWS_AS(generic_scalar_dict.resolve(invalid_type_map), TypeResolutionError);
    CHECK_THROWS_AS(generic_time_series_set.resolve(invalid_type_map), TypeResolutionError);
    CHECK_THROWS_AS(generic_time_series_dict.resolve(invalid_type_map), TypeResolutionError);
}

TEST_CASE("a signature cannot use one schema variable in scalar and time-series schema roles",
          "[type_system][feature:type-system][schema]") {
    const auto &schema_variable = schema_type<SIGNATURE_SCHEMA>::type();
    const auto &scalar_bundle = hierarchical_scalar_type(schema_variable);
    const auto &time_series_bundle = generic_time_series_bundle_type(
        schema_variable, GuaranteeParameter{TimeSeriesGuarantee::ordinary});

    CHECK_THROWS_AS((Signature{util::symbol{"mixed_schema_roles"},
                               {{util::symbol{"scalar"}, &scalar_bundle}}, time_series_bundle}),
                    std::invalid_argument);

    const auto &scalar_list = list_scalar_type(scalar_bundle);
    CHECK_THROWS_AS((Signature{util::symbol{"nested_mixed_schema_roles"},
                               {{util::symbol{"scalar"}, &scalar_list}}, time_series_bundle}),
                    std::invalid_argument);

    const auto scalar_signature = Signature{util::symbol{"scalar_schema_only"},
                                            {{util::symbol{"scalar"}, &scalar_bundle}}, TS<i64>::type()};
    const auto time_series_signature = Signature{util::symbol{"time_series_schema_only"},
                                                 {{util::symbol{"series"}, &time_series_bundle}}, TS<i64>::type()};
    CHECK(scalar_signature.parameter_count() == 1);
    CHECK(time_series_signature.parameter_count() == 1);
}

TEST_CASE("schema role validation follows extension children and nested graph signatures",
          "[type_system][feature:type-system][schema]") {
    const auto &schema_variable = schema_type<SIGNATURE_SCHEMA>::type();
    const auto &scalar_bundle = hierarchical_scalar_type(schema_variable);
    const auto &time_series_bundle = generic_time_series_bundle_type(
        schema_variable, GuaranteeParameter{TimeSeriesGuarantee::ordinary});

    auto extension = ChildTypeExtension{};
    extension.add_child(scalar_bundle);
    extension.add_child(extension);
    CHECK_THROWS_AS((Signature{util::symbol{"extension_child_schema_role"},
                               {{util::symbol{"extension"}, &extension}}, time_series_bundle}),
                    std::invalid_argument);

    const std::array<const Type *, 1> nested_parameters{&time_series_bundle};
    const auto &nested_graph = graph_argument_type(nested_parameters, &TS<i64>::type());
    CHECK_THROWS_AS((Signature{util::symbol{"nested_graph_schema_role"},
                               {{util::symbol{"graph"}, &nested_graph},
                                {util::symbol{"scalar"}, &scalar_bundle}},
                               TS<i64>::type()}),
                    std::invalid_argument);

    const auto &graph_with_nested_output =
        graph_argument_type(std::span<const Type *const>{}, &time_series_bundle);
    CHECK_THROWS_AS((Signature{util::symbol{"nested_graph_output_schema_role"},
                               {{util::symbol{"graph"}, &graph_with_nested_output},
                                {util::symbol{"scalar"}, &scalar_bundle}},
                               TS<i64>::type()}),
                    std::invalid_argument);

    const auto &bounded_series = TypeRegistry::instance().register_owned(
        std::make_unique<TypeVariableType<TimeSeriesType>>(
            util::symbol{"SERIES"}, std::vector<const TimeSeriesType *>{&time_series_bundle}));
    CHECK_THROWS_AS((Signature{util::symbol{"type_variable_bound_schema_role"},
                               {{util::symbol{"scalar"}, &scalar_bundle},
                                {util::symbol{"series"}, &bounded_series}},
                               TS<i64>::type()}),
                    std::invalid_argument);
}

TEST_CASE("schema arguments do not inherit their containing bundle's role",
          "[type_system][feature:type-system][schema]") {
    const auto &schema_variable = schema_type<SIGNATURE_SCHEMA>::type();
    const auto &scalar_bundle = hierarchical_scalar_type(schema_variable);
    const auto &time_series_bundle = generic_time_series_bundle_type(
        schema_variable, GuaranteeParameter{TimeSeriesGuarantee::ordinary});

    const auto template_identity = TemplateSchemaIdentity{new_runtime_schema_id(), {&schema_variable}};
    const auto no_fields = std::array<SchemaField, 0>{};
    const auto &generic_schema = schema(util::symbol{"SchemaTypeArgument"}, template_identity, nullptr, no_fields);
    const auto &bundle_of_generic_schema =
        generic_time_series_bundle_type(generic_schema, GuaranteeParameter{TimeSeriesGuarantee::ordinary});
    const auto schema_argument_only = Signature{util::symbol{"schema_argument_has_no_role"},
                                                {{util::symbol{"scalar"}, &scalar_bundle}},
                                                bundle_of_generic_schema};
    CHECK(schema_argument_only.parameter_count() == 1);

    const auto &nested_scalar_value = generic_time_series_value_type(
        scalar_bundle, GuaranteeParameter{TimeSeriesGuarantee::ordinary});
    const auto nested_fields = std::array{SchemaField{util::symbol{"value"}, &nested_scalar_value}};
    const auto &outer_schema = schema(util::symbol{"OuterTimeSeriesSchema"}, new_runtime_schema_id(), nullptr,
                                      nested_fields);
    const auto &outer_time_series_bundle = generic_time_series_bundle_type(
        outer_schema, GuaranteeParameter{TimeSeriesGuarantee::ordinary});
    CHECK_THROWS_AS((Signature{util::symbol{"nested_owner_roles"},
                               {{util::symbol{"outer"}, &outer_time_series_bundle}}, time_series_bundle}),
                    std::invalid_argument);
}

TEST_CASE("schema role identity is independent of variable names and can be shared by projections",
          "[type_system][feature:type-system][schema]") {
    const auto make_schema_variable = [](util::symbol name,
                                        const TypeVariableType<SchemaType> *schema_role_identity = nullptr)
        -> const TypeVariableType<SchemaType> & {
        if (schema_role_identity == nullptr) {
            return TypeRegistry::instance().register_owned(std::make_unique<TypeVariableType<SchemaType>>(name));
        }
        return TypeRegistry::instance().register_owned(std::make_unique<TypeVariableType<SchemaType>>(
            name, std::vector<const SchemaType *>{}, std::vector<TypeVariableType<SchemaType>::Constraint>{},
            *schema_role_identity));
    };

    const auto &role_root = make_schema_variable(util::symbol{"shared_identity"});
    const auto &scalar_projection = make_schema_variable(util::symbol{"scalar_projection"}, &role_root);
    const auto &time_series_projection = make_schema_variable(util::symbol{"time_series_projection"}, &role_root);
    CHECK(&scalar_projection.schema_role_identity() == &time_series_projection.schema_role_identity());

    auto type_map = TypeMap{};
    scalar_projection.map_to_self(type_map);
    CHECK(type_map.find(scalar_projection) != nullptr);
    CHECK(type_map.find(time_series_projection) == nullptr);

    const auto &scalar_bundle = hierarchical_scalar_type(scalar_projection);
    const auto &time_series_bundle = generic_time_series_bundle_type(
        time_series_projection, GuaranteeParameter{TimeSeriesGuarantee::ordinary});
    CHECK_THROWS_AS((Signature{util::symbol{"shared_schema_identity"},
                               {{util::symbol{"scalar"}, &scalar_bundle}}, time_series_bundle}),
                    std::invalid_argument);

    const auto &same_named_variable = make_schema_variable(util::symbol{"SCHEMA"});
    const auto &other_named_variable = make_schema_variable(util::symbol{"SCHEMA"});
    const auto &other_scalar_bundle = hierarchical_scalar_type(same_named_variable);
    const auto &other_time_series_bundle = generic_time_series_bundle_type(
        other_named_variable, GuaranteeParameter{TimeSeriesGuarantee::ordinary});
    const auto separate_identities = Signature{util::symbol{"same_name_different_identity"},
                                               {{util::symbol{"scalar"}, &other_scalar_bundle}},
                                               other_time_series_bundle};
    CHECK(separate_identities.parameter_count() == 1);
}

TEST_CASE("schema projection chains preserve the ordinary scalar variable identity",
          "[type_system][feature:type-system][schema]") {
    const auto &scalar_variable = TypeRegistry::instance().register_owned(
        std::make_unique<TypeVariableType<ScalarType>>(util::symbol{"VALUE"}));
    const auto &first_projection = TypeRegistry::instance().register_owned(
        std::make_unique<TypeVariableType<SchemaType>>(
            util::symbol{"VALUE_SCALAR_SCHEMA"}, std::vector<const SchemaType *>{},
            std::vector<TypeVariableType<SchemaType>::Constraint>{}, scalar_variable));
    const auto &second_projection = TypeRegistry::instance().register_owned(
        std::make_unique<TypeVariableType<SchemaType>>(
            util::symbol{"VALUE_TIME_SERIES_SCHEMA"}, std::vector<const SchemaType *>{},
            std::vector<TypeVariableType<SchemaType>::Constraint>{}, first_projection));

    CHECK(&first_projection.schema_role_identity() == &scalar_variable);
    CHECK(&second_projection.schema_role_identity() == &scalar_variable);

    auto type_map = TypeMap{};
    scalar_variable.map_to_self(type_map);
    first_projection.map_to_self(type_map);
    CHECK(type_map.find(scalar_variable) != nullptr);
    CHECK(type_map.find(first_projection) != nullptr);

    const auto &scalar_value = generic_time_series_value_type(
        scalar_variable, GuaranteeParameter{TimeSeriesGuarantee::ordinary});
    const auto &time_series_bundle = generic_time_series_bundle_type(
        second_projection, GuaranteeParameter{TimeSeriesGuarantee::ordinary});
    CHECK_THROWS_AS((Signature{util::symbol{"ordinary_scalar_first"},
                               {{util::symbol{"value"}, &scalar_value},
                                {util::symbol{"series"}, &time_series_bundle}},
                               TS<i64>::type()}),
                    std::invalid_argument);
    CHECK_THROWS_AS((Signature{util::symbol{"schema_first"},
                               {{util::symbol{"series"}, &time_series_bundle},
                                {util::symbol{"value"}, &scalar_value}},
                               TS<i64>::type()}),
                    std::invalid_argument);
}

TEST_CASE("inferred and added signature outputs participate in schema role validation",
          "[type_system][feature:type-system][schema]") {
    using OUTPUT = TimeSeriesVariable<"SCHEMA_ROLE_OUTPUT">;
    const auto &schema_variable = schema_type<SIGNATURE_SCHEMA>::type();
    const auto &scalar_bundle = hierarchical_scalar_type(schema_variable);
    const auto &time_series_bundle = generic_time_series_bundle_type(
        schema_variable, GuaranteeParameter{TimeSeriesGuarantee::ordinary});

    const auto &inferred_output = details::time_series_variable_instance<OUTPUT>();
    const auto inferred_signature = Signature{util::symbol{"inferred_schema_role"},
                                              {{util::symbol{"scalar"}, &scalar_bundle}}, inferred_output};
    auto type_map = TypeMap{};
    CHECK_THROWS_AS(inferred_signature.complete_inferred_output(type_map, time_series_bundle), TypeResolutionError);

    const auto scalar_signature = Signature{util::symbol{"added_schema_role"},
                                            {{util::symbol{"scalar"}, &scalar_bundle}}, TS<i64>::type()};
    CHECK_THROWS_AS(scalar_signature.with_output(time_series_bundle), std::invalid_argument);
}

TEST_CASE("graph output inference completes a partial output declaration",
          "[type_system][feature:type-system][declaration:generic]") {
    using OUTPUT = TimeSeriesVariable<"PARTIAL_GRAPH_OUTPUT">;

    const auto &schema_variable = schema_type<SIGNATURE_SCHEMA>::type();
    const auto &partial_output = generic_time_series_bundle_type(
        schema_variable, GuaranteeParameter{TimeSeriesGuarantee::ordinary});
    const auto &output_variable = details::TimeSeriesVariableInstance<OUTPUT>::get();
    const auto signature = Signature{util::symbol{"partial_graph_output"}, {}, output_variable};
    const auto no_arguments = std::span<const details::WiringArgumentDescriptor>{};
    auto seed_type_map = TypeMap{};
    seed_type_map.set(output_variable, &partial_output);

    auto strict_matches = signature.match_wiring_arguments({}, &seed_type_map);
    REQUIRE(strict_matches.size() == 1);
    const auto strict_arguments = WiringArguments{signature, seed_type_map, no_arguments};
    CHECK_THROWS_AS(signature.complete_wiring_match(std::move(strict_matches.front()), strict_arguments),
                    TypeResolutionError);

    auto matches = signature.match_wiring_arguments({}, &seed_type_map);
    REQUIRE(matches.size() == 1);
    const auto arguments = WiringArguments{signature, seed_type_map, no_arguments};
    auto completed = signature.complete_wiring_match(std::move(matches.front()), arguments, {}, nullptr, true);
    CHECK(completed.resolution.infer_output);
    CHECK(completed.resolution.signature.output == nullptr);

    const auto no_fields = std::array<SchemaField, 0>{};
    const auto &actual_schema = schema(util::symbol{"PartialGraphOutputActual"}, new_runtime_schema_id(), nullptr,
                                       no_fields);
    const auto &actual_output = generic_time_series_bundle_type(
        actual_schema, GuaranteeParameter{TimeSeriesGuarantee::ordinary});
    auto completed_type_map = std::move(completed.resolution.type_map);
    const auto resolved = signature.complete_inferred_output(completed_type_map, actual_output, &arguments);
    REQUIRE(resolved.output != nullptr);
    CHECK(resolved.output->is_resolved());
    CHECK(resolved.output->accepts(actual_output));

    auto incompatible_type_map = seed_type_map.copy();
    CHECK_THROWS_AS(signature.complete_inferred_output(incompatible_type_map, TS<i64>::type(), &arguments),
                    TypeResolutionError);
}
