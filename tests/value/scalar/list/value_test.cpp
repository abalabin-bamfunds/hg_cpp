#include <hg/literal/time_series_literal.hpp>
#include <hg/scalar/literal.hpp>
#include <hg/scalar/list/scalar_type.hpp>
#include <hg/scalar/list/type.hpp>
#include <hg/scalar/value.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace hg;

static_assert(noexcept(scalar_source_value<List<i64>>(std::declval<const List<i64> &>())));

TEST_CASE("a scalar list owns its items", "[value][scalar][list][scalar:list][feature:scalar-collection]") {
    auto source = std::vector{1.0F, 2.0F};
    auto value = ScalarValue<List<float>>{source};

    source[0] = 3.0F;

    const auto list = value.view();
    REQUIRE(list.size() == 2);
    CHECK(list[0].value() == 1.0F);
    CHECK(list[1].value() == 2.0F);
    const auto &type = dynamic_cast<const ListScalarType &>(value.view().type());
    CHECK(&type.item_type() == &float_type());
}

TEST_CASE("a scalar list owns variable-size items",
          "[value][scalar][list][scalar:list][feature:scalar-collection][storage:variable]") {
    auto source_text = std::string{"first"};
    const auto source = std::vector<std::string_view>{source_text, "second"};
    const auto value = ScalarValue<List<string>>{source};

    source_text.assign("changed");

    const auto list = value.view();
    REQUIRE(list.size() == 2);
    CHECK(list[0].value() == "first");
    CHECK(list[1].value() == "second");
}

TEST_CASE("a std::array source canonicalizes to an owning scalar list",
          "[feature:scalar-api][feature:scalar-collection][scalar:list][storage:variable]") {
    auto numbers = std::array{1, 2};
    auto integer_value = ScalarValue{numbers};
    STATIC_CHECK(std::same_as<decltype(integer_value), ScalarValue<List<i64>>>);
    numbers[0] = 9;

    const auto integers = integer_value.view();
    REQUIRE(integers.size() == 2);
    CHECK(integers[0].value() == 1);
    CHECK(integers[1].value() == 2);

    auto source_text = std::string{"first"};
    const auto texts = std::array<std::string_view, 2>{source_text, "second"};
    const auto string_value = ScalarValue{texts};
    source_text.assign("changed");

    STATIC_CHECK(std::same_as<decltype(string_value), const ScalarValue<List<string>>>);
    const auto strings = string_value.view();
    REQUIRE(strings.size() == 2);
    CHECK(strings[0].value() == "first");
    CHECK(strings[1].value() == "second");

    const auto empty_value = ScalarValue{std::array<int, 0>{}};
    CHECK(empty_value.view().empty());
}

TEST_CASE("a scalar list canonicalizes chrono duration items",
          "[feature:scalar-api][feature:scalar-collection][scalar:list][scalar:timedelta]") {
    const auto source = std::array{std::chrono::seconds{2}, std::chrono::seconds{3}};
    const auto value = ScalarValue{source};

    STATIC_CHECK(std::same_as<decltype(value), const ScalarValue<List<timedelta_t>>>);
    const auto items = value.view();
    REQUIRE(items.size() == 2);
    CHECK(items[0].value() == timedelta_t{2'000'000});
    CHECK(items[1].value() == timedelta_t{3'000'000});

    const auto overflowing = std::array{std::chrono::seconds{std::numeric_limits<i64>::max()}};
    CHECK_THROWS_AS((ScalarValue{overflowing}), std::overflow_error);
}

TEST_CASE("a scalar list can contain scalar lists", "[value][scalar][list][scalar:list][feature:scalar-collection]") {
    const auto first = std::vector{1.0F, 2.0F};
    const auto second = std::vector{3.0F};
    const auto first_value = ScalarValue<List<float>>{first};
    const auto second_value = ScalarValue<List<float>>{second};
    const auto source = std::vector{first_value.view(), second_value.view()};
    const auto value = ScalarValue<List<List<float>>>{source};

    const auto list = value.view();
    REQUIRE(list.size() == 2);
    CHECK(list[0] == first_value.view());
    CHECK(list[1] == second_value.view());
}

TEST_CASE("scalar list construction rejects time-series markers",
          "[value][scalar][list][scalar:list][feature:scalar-collection]") {
    CHECK_THROWS_AS((ScalarValue<List<i64>>::from_literal(literal::TimeSeriesLiteral{1, literal::INVALID})),
                    std::invalid_argument);
}

TEST_CASE("a scalar list can contain evaluation times",
          "[value][scalar][list][scalar:list][feature:scalar-collection][scalar:evaluation-time]") {
    const auto source = std::vector{MIN_DT + std::chrono::microseconds{2}, MIN_DT + std::chrono::microseconds{5}};
    const auto value = ScalarValue<List<EvaluationTime>>{source};
    const auto equal = ScalarValue<List<EvaluationTime>>{source};

    const auto list = value.view();
    REQUIRE(list.size() == 2);
    CHECK(list[0].value() == source[0]);
    CHECK(list[1].value() == source[1]);
    CHECK(value == equal);
    CHECK(value.view().hash() == equal.view().hash());
}

TEST_CASE("a generic scalar list exposes its declared comparison operations",
          "[value][scalar][list][scalar:list][generic][declaration:generic][feature:scalar-collection]"
          "[scalar:generic]") {
    using ITEM = ScalarVariable<"ITEM", EqualityComparable, Hashable>;

    const auto first = ScalarValue<List<i64>>{std::vector<i64>{1, 2}};
    const auto second = ScalarValue<List<i64>>{std::vector<i64>{1, 2}};
    const auto left = Scalar<List<ITEM>>::from(first);
    const auto right = Scalar<List<ITEM>>::from(second);

    CHECK(left == right);
    CHECK(left == second);
    CHECK(second == left);
    CHECK(left.hash() == right.hash());
}

namespace scalar_list_equality_test {

struct Item {
    hg::i64 value;
    static inline auto equality_calls = std::size_t{};
};

using Scalar = hg::Opaque<Item>;

} // namespace scalar_list_equality_test

namespace hg {

template <> struct scalar_storage_traits<scalar_list_equality_test::Scalar> {
    using stored_type = scalar_list_equality_test::Item;
    using value_type = const stored_type &;

    static constexpr bool supports_equality = true;
    static constexpr bool supports_hash = false;
    static constexpr bool supports_alternative_layouts = false;
    static constexpr bool uses_shared_handle = false;
    static constexpr bool uses_variable_memory = false;
    static constexpr bool requires_finalization = false;
    static constexpr bool assign_uses_memory_resource = false;

    static value_type read(const stored_type &value) noexcept { return value; }
    static bool equals(value_type left, value_type right) noexcept {
        ++stored_type::equality_calls;
        return left.value == right.value;
    }
    static void construct(stored_type *destination, value_type value, allocator &) {
        std::construct_at(destination, value);
    }
    static void copy_construct(stored_type *destination, const stored_type &source, allocator &) {
        std::construct_at(destination, source);
    }
    static void destroy(stored_type *value, allocator &) noexcept { std::destroy_at(value); }
};

} // namespace hg

TEST_CASE("same-runtime scalar list equality preserves custom item equality",
          "[value][scalar][list][scalar:list][scalar:opaque][feature:scalar-collection]") {
    using Item = scalar_list_equality_test::Item;
    using ItemScalar = scalar_list_equality_test::Scalar;

    const auto items = std::array{Item{1}, Item{2}, Item{3}};
    const auto left = ScalarValue<List<ItemScalar>>{items};
    const auto right = ScalarValue<List<ItemScalar>>{items};
    REQUIRE(&left.runtime_type() == &right.runtime_type());

    Item::equality_calls = 0;
    CHECK(left.view().equals(right.view()));
    CHECK(Item::equality_calls == items.size());
}

TEST_CASE("scalar list equality supports alternate runtime representations",
          "[value][scalar][list][scalar:list][feature:scalar-collection]") {
    const auto source = ScalarValue<List<i64>>{std::array<i64, 3>{3, 5, 8}};
    const auto &composed_runtime = details::resolve_composed_list_scalar_runtime_type(cpp_scalar_type<List<i64>>());
    REQUIRE(&source.runtime_type() != &composed_runtime);
    const auto make_composed = [&](const ScalarValue<List<i64>> &value) {
        auto source_data = details::scalar_data(value);
        return ScalarValue<>::from_construction(
            composed_runtime,
            {std::addressof(source_data),
             [](void *context, const ScalarRuntimeType &runtime_type, void *destination, allocator &memory) {
                 runtime_type.construct_from_input(destination, *static_cast<const ScalarData *>(context), memory);
             }});
    };

    const auto different = ScalarValue<List<i64>>{std::array<i64, 3>{3, 5, 9}};
    const auto composed = make_composed(source);
    const auto different_composed = make_composed(different);
    CHECK(source.view().equals(composed.view()));
    CHECK(composed.view().equals(source.view()));
    CHECK_FALSE(source.view().equals(different.view()));
    CHECK_FALSE(source.view().equals(different_composed.view()));
    CHECK_FALSE(different_composed.view().equals(source.view()));
}

TEST_CASE("same-runtime scalar list equality handles empty, unequal-length and edge differences",
          "[value][scalar][list][scalar:list][feature:scalar-collection]") {
    const auto empty = ScalarValue<List<i64>>{std::vector<i64>{}};
    const auto other_empty = ScalarValue<List<i64>>{std::vector<i64>{}};
    const auto single = ScalarValue<List<i64>>{std::array<i64, 1>{3}};
    const auto values = ScalarValue<List<i64>>{std::array<i64, 3>{3, 5, 8}};
    const auto first_difference = ScalarValue<List<i64>>{std::array<i64, 3>{4, 5, 8}};
    const auto last_difference = ScalarValue<List<i64>>{std::array<i64, 3>{3, 5, 9}};

    CHECK(empty.view().equals(other_empty.view()));
    CHECK_FALSE(empty.view().equals(single.view()));
    CHECK_FALSE(single.view().equals(empty.view()));
    CHECK_FALSE(values.view().equals(first_difference.view()));
    CHECK_FALSE(values.view().equals(last_difference.view()));
}

TEST_CASE("same-runtime scalar list equality compares equal and late-different multi-block lists",
          "[value][scalar][list][scalar:list][feature:scalar-collection][storage:variable]") {
    for (const auto count : {std::size_t{128}, std::size_t{1024}}) {
        auto items = std::vector<i64>(count);
        for (auto index = std::size_t{}; index < count; ++index) {
            items[index] = static_cast<i64>(index * 3 + 1);
        }
        auto different_items = items;
        different_items.back() += 1;

        const auto left = ScalarValue<List<i64>>{items};
        const auto equal = ScalarValue<List<i64>>{items};
        const auto different = ScalarValue<List<i64>>{different_items};

        CHECK(left.view().equals(equal.view()));
        CHECK_FALSE(left.view().equals(different.view()));
    }
}

TEST_CASE("same-storage scalar list equality still evaluates NaN items",
          "[value][scalar][list][scalar:list][scalar:floating-point][feature:scalar-collection]") {
    const auto value = ScalarValue<List<double>>{std::array{std::numeric_limits<double>::quiet_NaN()}};

    CHECK_FALSE(value.view().equals(value.view()));
}
