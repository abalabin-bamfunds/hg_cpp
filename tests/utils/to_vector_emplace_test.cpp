#include <hg/util/to_vector_emplace.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <memory>
#include <ranges>
#include <tuple>
#include <utility>
#include <vector>

namespace {

struct PairValue {
    static inline auto copies = 0;
    static inline auto moves = 0;

    PairValue(int first, int second) : first{first}, second{second} {}
    PairValue(const PairValue &other) : first{other.first}, second{other.second} { ++copies; }
    PairValue(PairValue &&other) noexcept : first{other.first}, second{other.second} { ++moves; }

    int first;
    int second;
};

struct TupleValue {
    TupleValue(int key, std::unique_ptr<int> value) : key{key}, value{std::move(value)} {}

    int key;
    std::unique_ptr<int> value;
};

TEST_CASE("to_vector_emplace expands pair arguments directly", "[coverage-exempt]") {
    const auto source = std::array{std::pair{1, 2}, std::pair{3, 4}};
    PairValue::copies = 0;
    PairValue::moves = 0;

    const auto values = hg::util::to_vector_emplace<PairValue>(source);

    REQUIRE(values.size() == source.size());
    CHECK(values.capacity() >= source.size());
    CHECK(values[0].first == 1);
    CHECK(values[0].second == 2);
    CHECK(values[1].first == 3);
    CHECK(values[1].second == 4);
    CHECK(PairValue::copies == 0);
    CHECK(PairValue::moves == 0);
}

TEST_CASE("to_vector_emplace expands tuple arguments from a sized range", "[coverage-exempt]") {
    auto source = std::views::iota(0, 3) | std::views::transform([](int value) {
                      return std::tuple{value, std::make_unique<int>(value * 10)};
                  });

    auto values = hg::util::to_vector_emplace<TupleValue>(source);

    REQUIRE(values.size() == 3);
    CHECK(values[0].key == 0);
    CHECK(*values[0].value == 0);
    CHECK(values[1].key == 1);
    CHECK(*values[1].value == 10);
    CHECK(values[2].key == 2);
    CHECK(*values[2].value == 20);
}

TEST_CASE("to_vector_emplace accepts filtered input ranges with explicit capacity", "[coverage-exempt]") {
    auto source = std::views::iota(0, 12) | std::views::filter([](int value) { return value % 3 == 0; }) |
                  std::views::transform([](int value) { return std::tuple{value}; });
    static_assert(!std::ranges::sized_range<decltype(source)>);

    const auto values = hg::util::to_vector_emplace<int>(source, 4);
    const auto expected = std::vector{0, 3, 6, 9};

    CHECK(values == expected);
    CHECK(values.capacity() >= 4);
}

TEST_CASE("to_vector_emplace handles an empty sized range", "[coverage-exempt]") {
    const auto source = std::array<std::pair<int, int>, 0>{};

    const auto values = hg::util::to_vector_emplace<PairValue>(source);

    CHECK(values.empty());
    CHECK(values.capacity() == 0);
}

} // namespace
