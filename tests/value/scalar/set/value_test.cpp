#include <hg/scalar/bundle/value.hpp>
#include <hg/scalar/set/type.hpp>
#include <hg/scalar/value.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <forward_list>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace hg;

static_assert(noexcept(scalar_source_value<Set<i64>>(std::declval<const Set<i64> &>())));

namespace {

template <template <typename, auto...> typename Field> struct SetItem {
    Field<i64> value;
};

} // namespace

TEST_CASE("a scalar set owns its unique items", "[value][scalar][set][scalar:set][feature:scalar-collection]") {
    const auto items = std::vector<i64>{3, 1, 3, 2};
    const auto value = ScalarValue<Set<i64>>{items};
    const auto set = value.view();

    CHECK(set.size() == 3);
    CHECK(set.contains(1));
    CHECK(set.contains(2));
    CHECK(set.contains(3));
    CHECK_FALSE(set.contains(4));

    auto sum = i64{};
    set.for_each([&](const auto item) { sum += item.value(); });
    CHECK(sum == 6);
}

TEST_CASE("a scalar set accepts its exact non-canonical item type",
          "[value][scalar][set][scalar:set][feature:scalar-collection]") {
    const auto value = ScalarValue<Set<int>>{std::vector{1, 2}};
    const auto set = value.view();

    CHECK(set.contains(1));
    CHECK_FALSE(set.contains(3));
}

TEST_CASE("scalar set construction checks chrono duration items",
          "[value][scalar][set][scalar:set][scalar:timedelta][feature:scalar-collection]") {
    const auto maximum = std::numeric_limits<i64>::max();
    const auto sized_items = std::array{std::chrono::seconds{1}, std::chrono::seconds{maximum}};
    CHECK_THROWS_AS((ScalarValue<Set<timedelta_t>>{sized_items}), std::overflow_error);

    const auto unsized_items = std::forward_list{std::chrono::seconds{1}, std::chrono::seconds{maximum}};
    CHECK_THROWS_AS((ScalarValue<Set<timedelta_t>>{unsized_items}), std::overflow_error);
}

TEST_CASE("scalar set equality is independent of insertion order",
          "[value][scalar][set][scalar:set][feature:scalar-collection]") {
    const auto first = ScalarValue<Set<i64>>{std::vector<i64>{1, 2, 3}};
    const auto second = ScalarValue<Set<i64>>{std::vector<i64>{3, 1, 2}};
    const auto different = ScalarValue<Set<i64>>{std::vector<i64>{1, 2, 4}};

    CHECK(first == second);
    CHECK_FALSE(first == different);
    CHECK(first.view().hash() == second.view().hash());
}

TEST_CASE("a scalar set owns variable-size items",
          "[value][scalar][set][scalar:set][feature:scalar-collection][storage:variable]") {
    auto source = std::string{"first"};
    const auto value = ScalarValue<Set<string>>{std::vector<std::string_view>{source, "second"}};

    source.assign("changed");

    const auto set = value.view();
    CHECK(set.contains("first"));
    CHECK(set.contains("second"));
    CHECK_FALSE(set.contains("changed"));
}

TEST_CASE("copying a borrowed string set retains its item storage",
          "[value][scalar][set][scalar:string][feature:scalar-storage][storage:variable]") {
    const auto copy = [] {
        const auto source = ScalarValue<Set<string>>{std::vector<std::string_view>{"first", "second"}};
        return ScalarValue<Set<string>>{source.view().value()};
    }();

    REQUIRE(copy.view().contains("first"));
    CHECK(copy.view().contains("second"));
}

TEST_CASE("a scalar set owns and compares hierarchical items",
          "[value][scalar][set][scalar:set][scalar:hierarchical][feature:scalar-collection]") {
    auto allocator = hg::allocator{};
    const auto one = bundle<SetItem>(allocator, i64{1});
    const auto another_one = bundle<SetItem>(allocator, i64{1});
    const auto two = bundle<SetItem>(allocator, i64{2});
    const auto first_items = std::array<Scalar<Bundle<SetItem>>, 3>{one.view(), another_one.view(), two.view()};
    const auto second_items = std::array<Scalar<Bundle<SetItem>>, 2>{two.view(), one.view()};
    const auto first = ScalarValue<Set<Bundle<SetItem>>>{first_items};
    const auto second = ScalarValue<Set<Bundle<SetItem>>>{second_items};

    CHECK(first.view().size() == 2);
    CHECK(first.view().contains(one.view()));
    CHECK(first.view().contains(two.view()));
    CHECK(first == second);
}

TEST_CASE("a generic scalar set exposes its declared comparison operations",
          "[value][scalar][set][scalar:set][generic][declaration:generic][feature:scalar-collection]"
          "[scalar:generic]") {
    using ITEM = ScalarVariable<"ITEM", EqualityComparable, Hashable>;

    const auto first = ScalarValue<Set<i64>>{std::vector<i64>{1, 2}};
    const auto second = ScalarValue<Set<i64>>{std::vector<i64>{2, 1}};
    const auto left = Scalar<Set<ITEM>>::from(first);
    const auto right = Scalar<Set<ITEM>>::from(second);

    CHECK(left == right);
    CHECK(left == second);
    CHECK(second == left);
    CHECK(left.hash() == right.hash());
}
