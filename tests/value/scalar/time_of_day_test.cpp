#include <hg/scalar/value.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <stdexcept>

using namespace hg;
using namespace std::chrono_literals;

TEST_CASE("time of day stores checked microseconds since midnight",
          "[feature:scalar-api][feature:scalar-storage][scalar:time-of-day][storage:inline]") {
    const auto morning = time_of_day_t{9h + 30min + 12s + 345678us};
    STATIC_CHECK(sizeof(time_of_day_t) == sizeof(i64));
    STATIC_CHECK(details::inline_scalar_value<time_of_day_t>);
    CHECK(morning.time_since_midnight() == 9h + 30min + 12s + 345678us);
    CHECK(time_of_day_t{0us} < morning);
    CHECK(time_of_day_t{23h + 59min + 59s + 999999us} > morning);
    CHECK_THROWS_AS(time_of_day_t{-1us}, std::out_of_range);
    CHECK_THROWS_AS(time_of_day_t{24h}, std::out_of_range);
    CHECK_THROWS_AS(time_of_day_t{std::chrono::hours{i64{1} << 62}}, std::out_of_range);
}

TEST_CASE("time of day has a native scalar identity and hash",
          "[feature:scalar-api][feature:scalar-storage][scalar:time-of-day]") {
    const auto value = ScalarValue{time_of_day_t{12h + 34min + 56s + 123456us}};
    const auto equivalent = ScalarValue{time_of_day_t{std::chrono::microseconds{45'296'123'456}}};

    CHECK(&value.runtime_type().type() == &time_of_day_type());
    CHECK(value == equivalent);
    CHECK(value.hash() == equivalent.hash());
    CHECK(time_of_day_type().format_name() == "time_of_day_t");
}

TEST_CASE("time of day values can be used as scalar set keys",
          "[feature:scalar-api][feature:scalar-storage][scalar:time-of-day][scalar:set]") {
    const auto morning = time_of_day_t{9h + 30min};
    const auto evening = time_of_day_t{18h};
    auto memory = allocator{};
    const auto values = ScalarValue<Set<time_of_day_t>>{std::array{morning, evening}, memory};

    CHECK(values.view().contains(morning));
    CHECK(values.view().contains(evening));
    CHECK_FALSE(values.view().contains(time_of_day_t{12h}));
}
