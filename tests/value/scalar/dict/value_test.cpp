#include <hg/scalar/dict/type.hpp>
#include <hg/scalar/list/type.hpp>
#include <hg/scalar/value.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <forward_list>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace hg;

static_assert(noexcept(scalar_source_value<Dict<i64, i64>>(std::declval<const Dict<i64, i64> &>())));

TEST_CASE("a scalar dictionary owns and exposes its entries",
          "[value][scalar][dict][scalar:dict][feature:scalar-collection]") {
    const auto items = std::vector<std::pair<std::string_view, i64>>{{"one", 1}, {"two", 2}};
    const auto value = ScalarValue<Dict<string, i64>>{items};
    const auto dict = value.view();

    CHECK(dict.size() == 2);
    CHECK(dict.contains("one"));
    CHECK(dict.at("two").value() == 2);
    CHECK_THROWS_AS(dict.at("three"), std::out_of_range);

    auto sum = i64{};
    dict.for_each([&](const auto, const auto item) { sum += item.value(); });
    CHECK(sum == 3);
}

TEST_CASE("a scalar dictionary range keeps the first value for duplicate keys",
          "[value][scalar][dict][scalar:dict][feature:scalar-collection]") {
    const auto entries = std::array{std::pair{i64{1}, i64{10}}, std::pair{i64{1}, i64{20}},
                                    std::pair{i64{2}, i64{30}}};
    const auto value = ScalarValue<Dict<i64, i64>>{entries};

    REQUIRE(value.view().size() == 2);
    CHECK(value.view().at(1).value() == 10);
    CHECK(value.view().at(2).value() == 30);
}

TEST_CASE("a scalar dictionary finds mapped values with one lookup",
          "[value][scalar][dict][scalar:dict][feature:scalar-collection]") {
    const auto value = ScalarValue<Dict<i64, i64>>{std::vector<std::pair<i64, i64>>{{1, 10}, {2, 20}}};
    const auto dict = value.view();

    const auto found = dict.find(2);
    REQUIRE(found.has_value());
    CHECK(found->value() == 20);
    CHECK_FALSE(dict.find(3).has_value());

    const auto key = ScalarValue{1};
    const auto found_by_scalar = dict.find(key.view());
    REQUIRE(found_by_scalar.has_value());
    CHECK(found_by_scalar->value() == 10);
}

TEST_CASE("a scalar dictionary cursor fills caller-owned batches",
          "[value][scalar][dict][scalar:dict][feature:scalar-collection]") {
    const auto value =
        ScalarValue<Dict<i64, i64>>{std::vector<std::pair<i64, i64>>{{1, 1}, {2, 2}, {3, 3}, {4, 4}, {5, 5}}};
    const auto dict = value.view();
    auto cursor = dict.make_cursor();
    auto buffer = std::array<ScalarDictRuntimeType::BatchEntry, 2>{};
    auto entry_count = std::size_t{};
    auto batch_count = std::size_t{};
    auto key_sum = i64{};
    auto mapped_sum = i64{};

    while (const auto count = cursor->next_batch(buffer)) {
        ++batch_count;
        entry_count += count;
        for (const auto &entry : std::span{buffer}.first(count)) {
            key_sum += Scalar<i64>::from(dict.runtime_type().key_runtime_type(), entry.key).value();
            mapped_sum += Scalar<i64>::from(dict.runtime_type().mapped_runtime_type(), entry.mapped).value();
        }
    }

    CHECK(entry_count == 5);
    CHECK(batch_count == 3);
    CHECK(key_sum == 15);
    CHECK(mapped_sum == 15);
    CHECK(cursor->next_batch(buffer) == 0);
}

TEST_CASE("a scalar dictionary accepts its exact non-canonical key type",
          "[value][scalar][dict][scalar:dict][feature:scalar-collection]") {
    const auto value = ScalarValue<Dict<int, int>>{std::vector<std::pair<int, int>>{{1, 2}}};
    const auto dict = value.view();

    CHECK(dict.contains(1));
    CHECK(*dict.at(1) == 2);
}

TEST_CASE("scalar dictionary construction checks chrono duration keys and values",
          "[value][scalar][dict][scalar:dict][scalar:timedelta][feature:scalar-collection]") {
    const auto maximum = std::numeric_limits<i64>::max();
    using Seconds = std::chrono::seconds;

    const auto sized_keys = std::array{std::pair{Seconds{1}, i64{1}}, std::pair{Seconds{maximum}, i64{2}}};
    CHECK_THROWS_AS((ScalarValue<Dict<timedelta_t, i64>>{sized_keys}), std::overflow_error);

    const auto sized_values = std::array{std::pair{i64{1}, Seconds{1}}, std::pair{i64{2}, Seconds{maximum}}};
    CHECK_THROWS_AS((ScalarValue<Dict<i64, timedelta_t>>{sized_values}), std::overflow_error);

    const auto unsized_keys =
        std::forward_list{std::pair{Seconds{1}, i64{1}}, std::pair{Seconds{maximum}, i64{2}}};
    CHECK_THROWS_AS((ScalarValue<Dict<timedelta_t, i64>>{unsized_keys}), std::overflow_error);

    const auto unsized_values =
        std::forward_list{std::pair{i64{1}, Seconds{1}}, std::pair{i64{2}, Seconds{maximum}}};
    CHECK_THROWS_AS((ScalarValue<Dict<i64, timedelta_t>>{unsized_values}), std::overflow_error);

    const auto converted = ScalarValue<Dict<timedelta_t, timedelta_t>>{
        std::array{std::pair{Seconds{2}, Seconds{3}}}};
    CHECK(converted.view().at(timedelta_t{2'000'000}).value() == timedelta_t{3'000'000});
}

TEST_CASE("scalar dictionary equality is independent of insertion order",
          "[value][scalar][dict][scalar:dict][feature:scalar-collection]") {
    using Entry = std::pair<i64, std::string_view>;
    using Value = ScalarValue<Dict<i64, string>>;

    const auto first = Value{std::vector<Entry>{{1, "one"}, {2, "two"}}};
    const auto second = Value{std::vector<Entry>{{2, "two"}, {1, "one"}}};
    const auto different = Value{std::vector<Entry>{{1, "one"}, {2, "changed"}}};

    CHECK(first == second);
    CHECK_FALSE(first == different);
    CHECK(first.view().hash() == second.view().hash());
}

TEST_CASE("date dictionary keys support lookup, equality, and hashing",
          "[feature:scalar-collection][scalar:date][scalar:dict]") {
    const auto leap_day = date_t{std::chrono::year{2024} / std::chrono::February / std::chrono::day{29}};
    const auto previous_day = leap_day - std::chrono::days{1};
    using Entry = std::pair<date_t, i64>;
    using Value = ScalarValue<Dict<date_t, i64>>;

    const auto first = Value{std::array{Entry{leap_day, 29}, Entry{previous_day, 28}}};
    const auto same = Value{std::array{Entry{previous_day, 28}, Entry{leap_day, 29}}};
    const auto different = Value{std::array{Entry{leap_day, 28}, Entry{previous_day, 29}}};

    CHECK(first.view().contains(leap_day));
    CHECK(first.view().at(leap_day).value() == 29);
    CHECK(first == same);
    CHECK_FALSE(first == different);
    CHECK(first.hash() == same.hash());
}

TEST_CASE("a scalar dictionary owns variable-size keys and values",
          "[value][scalar][dict][scalar:dict][feature:scalar-collection][storage:variable]") {
    auto key = std::string{"key"};
    auto item = std::string{"value"};
    const auto value =
        ScalarValue<Dict<string, string>>{std::vector<std::pair<std::string_view, std::string_view>>{{key, item}}};

    key.assign("changed key");
    item.assign("changed value");

    const auto dict = value.view();
    CHECK(dict.contains("key"));
    CHECK(dict.at("key").value() == "value");
}

TEST_CASE("copying a borrowed string dictionary retains its item storage",
          "[value][scalar][dict][scalar:string][feature:scalar-storage][storage:variable]") {
    const auto copy = [] {
        const auto source = ScalarValue<Dict<string, string>>{
            std::vector<std::pair<std::string_view, std::string_view>>{{"key", "value"}}};
        return ScalarValue<Dict<string, string>>{source.view().value()};
    }();

    CHECK(copy.view().at("key").value() == "value");
}

TEST_CASE("a scalar dictionary owns nested collection values",
          "[value][scalar][dict][scalar:dict][feature:scalar-collection]") {
    const auto first = ScalarValue<List<i64>>{std::vector<i64>{1, 2}};
    const auto second = ScalarValue<List<i64>>{std::vector<i64>{3}};
    const auto items =
        std::vector<std::pair<std::string_view, Scalar<List<i64>>>>{{"first", first.view()}, {"second", second.view()}};

    const auto value = ScalarValue<Dict<string, List<i64>>>{items};
    const auto dict = value.view();

    REQUIRE(dict.at("first").size() == 2);
    CHECK(dict.at("first")[1].value() == 2);
    CHECK(dict.at("second")[0].value() == 3);
}

TEST_CASE("a generic scalar dictionary exposes its declared comparison operations",
          "[value][scalar][dict][scalar:dict][generic][declaration:generic][feature:scalar-collection]"
          "[scalar:generic]") {
    using ITEM = ScalarVariable<"ITEM", EqualityComparable, Hashable>;
    using Entry = std::pair<i64, i64>;

    const auto first = ScalarValue<Dict<i64, i64>>{std::vector<Entry>{{1, 2}, {3, 4}}};
    const auto second = ScalarValue<Dict<i64, i64>>{std::vector<Entry>{{3, 4}, {1, 2}}};
    const auto left = Scalar<Dict<ITEM, ITEM>>::from(first);
    const auto right = Scalar<Dict<ITEM, ITEM>>::from(second);

    CHECK(left == right);
    CHECK(left == second);
    CHECK(second == left);
    CHECK(left.hash() == right.hash());
}
