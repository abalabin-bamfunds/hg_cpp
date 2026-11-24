#include <hg/time_series/tsw/tsw_type.hpp>
#include <hg/type/scalar_type.hpp>
#include <hg/type/size_variable_instance.hpp>
#include <hg/type/type_map.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <limits>
#include <type_traits>

using namespace hg;

static_assert(std::is_same_v<TSW<i64, 10, 2>, TSW<i64, std::uint8_t{10}, std::int64_t{2}>>);
static_assert(std::is_same_v<TSW<i64, 10, 2>, TSW<i64, WindowPeriod{10}, WindowPeriod{2}>>);
static_assert(std::is_same_v<TSW<i64, std::chrono::seconds{10}, std::chrono::milliseconds{2}>,
                             TSW<i64, std::chrono::milliseconds{10'000}, std::chrono::microseconds{2'000}>>);
static_assert(std::is_same_v<TSW<i64, SIZE>, TSW<i64, SIZE, SIZE>>);
static_assert(!std::is_same_v<TSW<i64, PERIOD>, TSW<i64, MIN_PERIOD>>);
static_assert(std::is_same_v<decltype(TSW<i64, 10>::period), const WindowPeriod>);
static_assert(std::is_same_v<typename decltype(WindowPeriodArgument{PERIOD})::source_type,
                             WindowPeriodVariableDeclaration<"PERIOD">>);
static_assert(std::is_same_v<typename decltype(WindowPeriodArgument{SIZE})::source_type,
                             SizeVariableDeclaration<"SIZE">>);

TEST_CASE("window periods normalize signed duration counts before range checks",
          "[feature:type-system][series:tsw][scalar:timedelta]") {
    const auto negative_microsecond = WindowPeriod{std::chrono::duration<std::int32_t, std::micro>{-1}};
    const auto negative_narrow_microsecond = WindowPeriod{std::chrono::duration<std::int16_t, std::micro>{-1}};
    const auto negative_millisecond = WindowPeriod{std::chrono::duration<std::int32_t, std::milli>{-1}};
    const auto minimum_microsecond = WindowPeriod{std::chrono::microseconds{std::numeric_limits<std::int64_t>::min()}};
    const auto exact_nanoseconds = WindowPeriod{std::chrono::duration<std::int32_t, std::nano>{1'000}};

    CHECK(negative_microsecond.is_duration());
    CHECK(negative_microsecond.value == -1);
    CHECK(negative_narrow_microsecond.value == -1);
    CHECK(negative_millisecond.value == -1'000);
    CHECK(minimum_microsecond.value == std::numeric_limits<std::int64_t>::min());
    CHECK(exact_nanoseconds.value == 1);
    CHECK_THROWS_AS((WindowPeriod{std::chrono::duration<std::int32_t, std::nano>{1'001}}), std::out_of_range);
}

TEST_CASE("generic TSW periods bind concrete counts, durations, and SIZE",
          "[feature:type-system][series:tsw][declaration:generic]") {
    using GenericWindow = TSW<i64, PERIOD, MIN_PERIOD>;
    const auto &generic = GenericWindow::type();
    auto count_map = TypeMap{};
    const auto &count_window = TSW<i64, WindowPeriod{5}, WindowPeriod{2}>::type();

    REQUIRE(generic.match(count_window, count_map));
    CHECK(&generic.resolve(count_map) == &count_window);
    CHECK(static_cast<WindowPeriod>(PERIOD).variable().resolve(count_map) == WindowPeriod{5});
    CHECK(static_cast<WindowPeriod>(MIN_PERIOD).variable().resolve(count_map) == WindowPeriod{2});

    auto duration_map = TypeMap{};
    constexpr auto duration_period = std::chrono::microseconds{5};
    constexpr auto duration_minimum = std::chrono::microseconds{2};
    const auto &duration_window = TSW<i64, WindowPeriod{duration_period}, WindowPeriod{duration_minimum}>::type();
    REQUIRE(generic.match(duration_window, duration_map));
    CHECK(&generic.resolve(duration_map) == &duration_window);

    using SizeWindow = TSW<i64, SIZE, SIZE>;
    const auto &generic_size = SizeWindow::type();
    auto size_map = TypeMap{};
    const auto &fixed_window = TSW<i64, WindowPeriod{5}, WindowPeriod{5}>::type();
    REQUIRE(generic_size.match(fixed_window, size_map));
    CHECK(details::size_variable_instance<SIZE>().resolve(size_map) == 5);

    auto duration_size_map = TypeMap{};
    const auto &duration_size_window =
        TSW<i64, WindowPeriod{std::chrono::microseconds{5}}, WindowPeriod{std::chrono::microseconds{5}}>::type();
    CHECK_FALSE(generic_size.match(duration_size_window, duration_size_map));
}

TEST_CASE("resolved TSW periods enforce positive bounds and matching units",
          "[feature:type-system][series:tsw][scalar:timedelta]") {
    const auto &item_type = int64_type();
    constexpr auto ordinary = TimeSeriesGuarantee::ordinary;

    CHECK_NOTHROW(time_series_window_type(item_type, WindowPeriod{3}, WindowPeriod{1}, ordinary));
    CHECK_NOTHROW(time_series_window_type(item_type, WindowPeriod{std::chrono::microseconds{3}},
                                         WindowPeriod{std::chrono::microseconds{0}}, ordinary));
    CHECK_THROWS_AS(time_series_window_type(item_type, WindowPeriod{0}, WindowPeriod{0}, ordinary),
                    std::invalid_argument);
    CHECK_THROWS_AS(time_series_window_type(item_type, WindowPeriod{3}, WindowPeriod{0}, ordinary),
                    std::invalid_argument);
    CHECK_THROWS_AS(time_series_window_type(item_type, WindowPeriod{3}, WindowPeriod{4}, ordinary),
                    std::invalid_argument);
    CHECK_THROWS_AS(time_series_window_type(item_type, WindowPeriod{3},
                                            WindowPeriod{std::chrono::microseconds{2}}, ordinary),
                    std::invalid_argument);
    CHECK_THROWS_AS(time_series_window_type(item_type, WindowPeriod{std::chrono::microseconds{3}},
                                            WindowPeriod{std::chrono::microseconds{4}}, ordinary),
                    std::invalid_argument);
}
