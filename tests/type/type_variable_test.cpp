#include <hg/time_series/time_series_type.hpp>
#include <hg/scalar/list/scalar_type.hpp>
#include <hg/time_series/tsd/tsd_type.hpp>
#include <hg/type/time_series_reference_type.hpp>
#include <hg/type/scalar_variable.hpp>
#include <hg/type/signature.hpp>
#include <hg/type/type_variable.hpp>
#include <hg/type/time_series_variable.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>

using namespace hg;

namespace {

using KEY = ScalarVariable<"KEY", Hashable>;
using KEY_ARGUMENT = Union<"key", KEY, TS<KEY>>;
using LEFT_KEY_ARGUMENT = Union<"left_key", KEY, TS<KEY>>;
using RIGHT_KEY_ARGUMENT = Union<"right_key", KEY, TS<KEY>>;

bool accepts_reference_series(const TimeSeriesType &type) noexcept { return type.contains_reference(); }

TEST_CASE("a union type variable matches each alternative",
          "[feature:type-system][declaration:generic][series:value]") {
    auto scalar_type_map = TypeMap{};
    auto time_series_type_map = TypeMap{};

    REQUIRE(KEY_ARGUMENT::type().match(int64_type(), scalar_type_map));
    CHECK(&KEY::type().resolve(scalar_type_map) == &int64_type());
    CHECK(&KEY_ARGUMENT::type().resolve(scalar_type_map) == &int64_type());

    REQUIRE(KEY_ARGUMENT::type().match(TS<float>::type(), time_series_type_map));
    CHECK(&KEY::type().resolve(time_series_type_map) == &float_type());
    CHECK(&KEY_ARGUMENT::type().resolve(time_series_type_map) == &TS<float>::type());
}

TEST_CASE("explicit type binding validates seeded alternatives and retains its exact reference type",
          "[feature:type-system][declaration:generic][series:reference]") {
    using TARGET = TimeSeriesVariable<"EXPLICIT_BINDING_TARGET">;
    using CANDIDATE = TypeVariable<"EXPLICIT_BINDING_CANDIDATE", TARGET, TS<i64>>;
    using SuppliedReference = REF<TS<i64, TimeSeriesGuarantee::final>, TimeSeriesGuarantee::deduplicated>;
    using IncompatibleReference = REF<TS<double, TimeSeriesGuarantee::final>, TimeSeriesGuarantee::deduplicated>;

    auto type_map = TypeMap{};
    REQUIRE(type_map.bind_type_argument(TARGET::type(), TS<i64, TimeSeriesGuarantee::final>::type()));

    const auto before_incompatible = type_map.copy();
    CHECK_FALSE(type_map.bind_type_argument(CANDIDATE::type(), IncompatibleReference::type()));
    CHECK(type_map.has_same_mappings(before_incompatible));

    REQUIRE(type_map.bind_type_argument(CANDIDATE::type(), SuppliedReference::type()));
    CHECK(std::get<const Type *>(*type_map.find(CANDIDATE::type())) == &SuppliedReference::type());
    CHECK(&TARGET::type().resolve(type_map) == &TS<i64, TimeSeriesGuarantee::final>::type());
}

TEST_CASE("constrained type variables match every alternative of a supplied variable",
          "[feature:type-system][declaration:generic]") {
    const auto expected = TypeVariableType<ScalarType>{
        util::symbol{"EXPECTED"}, {&string_type(), &int64_type(), &double_type()}};
    const auto supplied = TypeVariableType<ScalarType>{
        util::symbol{"SUPPLIED"}, {&double_type(), &string_type(), &int64_type()}};
    auto type_map = TypeMap{};

    REQUIRE(expected.match(supplied, type_map));
    CHECK(std::get<const Type *>(*type_map.find(expected)) == &supplied);
}

TEST_CASE("constrained type variable matching accepts subsets directionally",
          "[feature:type-system][declaration:generic]") {
    const auto expected = TypeVariableType<ScalarType>{util::symbol{"EXPECTED"}, {&int64_type(), &double_type()}};
    const auto supplied = TypeVariableType<ScalarType>{util::symbol{"SUPPLIED"}, {&int64_type()}};
    const auto reverse_expected = TypeVariableType<ScalarType>{util::symbol{"REVERSE_EXPECTED"}, {&int64_type()}};
    const auto reverse_supplied =
        TypeVariableType<ScalarType>{util::symbol{"REVERSE_SUPPLIED"}, {&int64_type(), &double_type()}};
    auto type_map = TypeMap{};
    auto reverse_type_map = TypeMap{};

    REQUIRE(expected.match(supplied, type_map));
    CHECK(std::get<const Type *>(*type_map.find(expected)) == &supplied);
    CHECK_FALSE(reverse_expected.match(reverse_supplied, reverse_type_map));
    CHECK(reverse_type_map.find(reverse_expected) == nullptr);
}

TEST_CASE("constrained type variable matching rejects partial and disjoint overlap without changing the map",
          "[feature:type-system][declaration:generic]") {
    const auto expected = TypeVariableType<ScalarType>{util::symbol{"EXPECTED"}, {&int64_type(), &double_type()}};
    const auto partial = TypeVariableType<ScalarType>{util::symbol{"PARTIAL"}, {&int64_type(), &string_type()}};
    const auto disjoint = TypeVariableType<ScalarType>{util::symbol{"DISJOINT"}, {&string_type()}};
    auto type_map = TypeMap{};
    type_map.set(KEY::type(), &int64_type());
    const auto original_type_map = type_map.copy();

    CHECK_FALSE(expected.match(partial, type_map));
    CHECK(type_map.has_same_mappings(original_type_map));
    CHECK_FALSE(expected.match(disjoint, type_map));
    CHECK(type_map.has_same_mappings(original_type_map));
}

TEST_CASE("constrained type variable matching evaluates expected constraints on supplied alternatives",
          "[feature:type-system][declaration:generic]") {
    const auto accepts_resolved = +[](const ScalarType &type) noexcept { return type.is_resolved(); };
    const auto expected = TypeVariableType<ScalarType>{
        util::symbol{"EXPECTED"}, {}, {accepts_resolved}};
    const auto supplied = TypeVariableType<ScalarType>{util::symbol{"SUPPLIED"}, {&int64_type(), &string_type()}};
    auto type_map = TypeMap{};

    REQUIRE(expected.match(supplied, type_map));
    CHECK(std::get<const Type *>(*type_map.find(expected)) == &supplied);
}

TEST_CASE("constrained type variable alternatives use independent trial maps",
          "[feature:type-system][declaration:generic][scalar:list]") {
    using ITEM = ScalarVariable<"ITEM">;

    const auto expected_list = &cpp_scalar_type<List<ITEM>>();
    const auto supplied_integer_list = &cpp_scalar_type<List<i64>>();
    const auto supplied_double_list = &cpp_scalar_type<List<double>>();
    const auto expected = TypeVariableType<ScalarType>{util::symbol{"EXPECTED"}, {expected_list}};
    const auto supplied =
        TypeVariableType<ScalarType>{util::symbol{"SUPPLIED"}, {supplied_integer_list, supplied_double_list}};
    auto type_map = TypeMap{};

    REQUIRE(expected.match(supplied, type_map));
    CHECK(std::get<const Type *>(*type_map.find(expected)) == &supplied);
    CHECK(type_map.find(ITEM::type()) == nullptr);
}

TEST_CASE("constrained time-series variables preserve reference matching semantics",
          "[feature:type-system][declaration:generic][feature:reference]") {
    const auto expected = TypeVariableType<Type>{util::symbol{"EXPECTED"}, {&TS<i64>::type()}};
    const auto supplied = TypeVariableType<Type>{util::symbol{"SUPPLIED"}, {&REF<TS<i64>>::type()}};
    auto type_map = TypeMap{};

    REQUIRE(expected.match(supplied, type_map));
    CHECK(std::get<const Type *>(*type_map.find(expected)) == &supplied);
}

TEST_CASE("constrained time-series variable matching preserves reference-target overlays",
          "[feature:type-system][declaration:generic][feature:reference]") {
    const auto expected = TypeVariableType<TimeSeriesType>{
        util::symbol{"EXPECTED"}, {}, {&accepts_reference_series}};
    const auto supplied = TypeVariableType<TimeSeriesType>{
        util::symbol{"SUPPLIED"}, {&TSD<i64, REF<TS<i64>>>::type()}};
    auto base_type_map = TypeMap{};
    auto reference_target_map = base_type_map.reference_target_overlay();

    REQUIRE(expected.match(supplied, reference_target_map));
    CHECK(std::get<const Type *>(*reference_target_map.find(expected)) == &supplied);
}

TEST_CASE("constrained type variable aliases preserve compatible existing mappings",
          "[feature:type-system][declaration:generic]") {
    const auto expected = TypeVariableType<ScalarType>{util::symbol{"EXPECTED"}, {&int64_type(), &double_type()}};
    const auto supplied = TypeVariableType<ScalarType>{util::symbol{"SUPPLIED"}, {&int64_type()}};
    auto alias_map = TypeMap{};
    alias_map.set(expected, &supplied);

    REQUIRE(expected.match(supplied, alias_map));
    CHECK(std::get<const Type *>(*alias_map.find(expected)) == &supplied);

    auto concrete_map = TypeMap{};
    concrete_map.set(supplied, &int64_type());
    REQUIRE(expected.match(supplied, concrete_map));
    CHECK(std::get<const Type *>(*concrete_map.find(expected)) == &supplied);
    CHECK(std::get<const Type *>(*concrete_map.find(supplied)) == &int64_type());

    auto conflicting_map = TypeMap{};
    conflicting_map.set(expected, &string_type());
    const auto original_map = conflicting_map.copy();
    CHECK_FALSE(expected.match(supplied, conflicting_map));
    CHECK(conflicting_map.has_same_mappings(original_map));

    const auto incompatible = TypeVariableType<ScalarType>{util::symbol{"INCOMPATIBLE"}, {&string_type()}};
    auto incompatible_alias_map = TypeMap{};
    incompatible_alias_map.set(expected, &incompatible);
    const auto original_incompatible_alias_map = incompatible_alias_map.copy();
    CHECK_FALSE(expected.match(incompatible, incompatible_alias_map));
    CHECK(incompatible_alias_map.has_same_mappings(original_incompatible_alias_map));
}

TEST_CASE("reference transparency applies before union matching",
          "[feature:type-system][declaration:generic][feature:reference][binding:reference-to-value]") {
    auto type_map = TypeMap{};

    REQUIRE(KEY_ARGUMENT::type().match(REF<TS<i64>>::type(), type_map));
    CHECK(&KEY::type().resolve(type_map) == &int64_type());
    CHECK(&KEY_ARGUMENT::type().resolve(type_map) == &TS<i64>::type());
}

TEST_CASE("a seeded union mapping resolves variables in its selected alternative",
          "[feature:type-system][declaration:generic][series:value]") {
    auto type_map = TypeMap{};
    type_map.set(KEY_ARGUMENT::type(), &TS<double>::type());

    REQUIRE(KEY_ARGUMENT::type().match(TS<double>::type(), type_map));
    CHECK(&KEY::type().resolve(type_map) == &double_type());
}

TEST_CASE("repeated union declarations select one concrete type",
          "[feature:type-system][declaration:generic][series:value]") {
    const auto signature =
        Signature{util::symbol{"same"},
                  {{util::symbol{"left"}, &KEY_ARGUMENT::type()}, {util::symbol{"right"}, &KEY_ARGUMENT::type()}}};
    const auto arguments = std::array<const hg::Type *, 2>{&int64_type(), &TS<i64>::type()};

    CHECK_THROWS_AS(signature.resolve(arguments), TypeResolutionError);
}

TEST_CASE("named unions bind outer types independently and share inner variables",
          "[feature:type-system][declaration:generic][series:value]") {
    const auto signature = Signature{
        util::symbol{"independent"},
        {{util::symbol{"left"}, &LEFT_KEY_ARGUMENT::type()}, {util::symbol{"right"}, &RIGHT_KEY_ARGUMENT::type()}}};
    const auto arguments = std::array<const hg::Type *, 2>{&int64_type(), &TS<i64>::type()};
    const auto resolution = signature.resolve_with_type_map(arguments);

    CHECK(&KEY::type().resolve(resolution.type_map) == &int64_type());
    CHECK(&LEFT_KEY_ARGUMENT::type().resolve(resolution.type_map) == &int64_type());
    CHECK(&RIGHT_KEY_ARGUMENT::type().resolve(resolution.type_map) == &TS<i64>::type());
}

TEST_CASE("named unions still reject conflicting shared inner mappings",
          "[feature:type-system][declaration:generic][series:value]") {
    const auto signature = Signature{
        util::symbol{"conflicting"},
        {{util::symbol{"left"}, &LEFT_KEY_ARGUMENT::type()}, {util::symbol{"right"}, &RIGHT_KEY_ARGUMENT::type()}}};
    const auto arguments = std::array<const hg::Type *, 2>{&int64_type(), &TS<float>::type()};

    CHECK_THROWS_AS(signature.resolve(arguments), TypeResolutionError);
}

TEST_CASE("compatible overlapping union alternatives combine their mappings",
          "[feature:type-system][declaration:generic]") {
    using NUMBER = ScalarVariable<"NUMBER">;
    using INTEGER = TypeVariable<"INTEGER", NUMBER, i64>;

    auto type_map = TypeMap{};

    REQUIRE(INTEGER::type().match(int64_type(), type_map));
    CHECK(&NUMBER::type().resolve(type_map) == &int64_type());
}

TEST_CASE("type map comparison includes effective overlay mappings",
          "[feature:type-system][declaration:generic]") {
    using VALUE = ScalarVariable<"VALUE">;

    auto base = TypeMap{};
    base.set(KEY::type(), &int64_type());

    auto overlay = base.overlay();
    overlay.set(VALUE::type(), &float_type());
    auto equivalent = overlay.copy();

    CHECK(overlay.has_same_mappings(equivalent));

    equivalent.set(KEY::type(), &double_type());
    CHECK_FALSE(overlay.has_same_mappings(equivalent));
}

} // namespace
