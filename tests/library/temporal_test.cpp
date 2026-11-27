#include <hg/graph.hpp>
#include <hg/library.hpp>
#include <hg/run_graph.hpp>
#include <hg/testing/test_wiring.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>

using namespace hg;
using namespace hg::literals;
using namespace hg::util::literals;
using namespace std::chrono_literals;

namespace {

date_time_t date_time(int year, unsigned month, unsigned day) {
    return std::chrono::time_point_cast<timedelta_t>(
        std::chrono::sys_days{std::chrono::year{year} / std::chrono::month{month} / std::chrono::day{day}});
}

date_t date(int year, unsigned month, unsigned day) {
    return std::chrono::sys_days{std::chrono::year{year} / std::chrono::month{month} / std::chrono::day{day}};
}

} // namespace

TEST_CASE("date_time fields extract calendar and clock components",
          "[feature:operator][series:value][scalar:evaluation-time]") {
    const auto year = [](wp<TS<date_time_t>> value) {
        return operators::getattr(value, "year"_sym).as<TS<i64>>();
    };
    const auto month = [](wp<TS<date_time_t>> value) {
        return operators::getattr(value, "month"_sym).as<TS<i64>>();
    };
    const auto day = [](wp<TS<date_time_t>> value) {
        return operators::getattr(value, "day"_sym).as<TS<i64>>();
    };
    const auto hour = [](wp<TS<date_time_t>> value) {
        return operators::getattr(value, "hour"_sym).as<TS<i64>>();
    };
    const auto minute = [](wp<TS<date_time_t>> value) {
        return operators::getattr(value, "minute"_sym).as<TS<i64>>();
    };
    const auto second = [](wp<TS<date_time_t>> value) {
        return operators::getattr(value, "second"_sym).as<TS<i64>>();
    };
    const auto microsecond = [](wp<TS<date_time_t>> value) {
        return operators::getattr(value, "microsecond"_sym).as<TS<i64>>();
    };
    const auto weekday = [](wp<TS<date_time_t>> value) {
        return operators::getattr(value, "weekday"_sym).as<TS<i64>>();
    };
    const auto isoweekday = [](wp<TS<date_time_t>> value) {
        return operators::getattr(value, "isoweekday"_sym).as<TS<i64>>();
    };

    const auto leap_day = date_time(2024, 2, 29) + std::chrono::hours{23} + std::chrono::minutes{58} +
                          std::chrono::seconds{57} + std::chrono::microseconds{123456};
    const auto timestamps = std::array{leap_day, date_time_t{timedelta_t{-1}}};

    CHECK(hg::run_graph(year, timestamps).equals<i64>({2024, 1969}));
    CHECK(hg::run_graph(month, timestamps).equals<i64>({2, 12}));
    CHECK(hg::run_graph(day, timestamps).equals<i64>({29, 31}));
    CHECK(hg::run_graph(hour, timestamps).equals<i64>({23, 23}));
    CHECK(hg::run_graph(minute, timestamps).equals<i64>({58, 59}));
    CHECK(hg::run_graph(second, timestamps).equals<i64>({57, 59}));
    CHECK(hg::run_graph(microsecond, timestamps).equals<i64>({123456, 999999}));
    CHECK(hg::run_graph(weekday, timestamps).equals<i64>({3, 2}));
    CHECK(hg::run_graph(isoweekday, timestamps).equals<i64>({4, 3}));
    CHECK(hg::run_graph(year, {leap_day, literal::INVALID, date_time(1969, 12, 31)})
              .equals<i64>({2024, std::nullopt, 1969}));
}

TEST_CASE("time of day fields and temporal conversions use clock components",
          "[feature:operator][series:value][scalar:time-of-day]") {
    const auto hour = [](wp<TS<time_of_day_t>> value) {
        return operators::getattr(value, "hour"_sym).as<TS<i64>>();
    };
    const auto minute = [](wp<TS<time_of_day_t>> value) {
        return operators::getattr(value, "minute"_sym).as<TS<i64>>();
    };
    const auto second = [](wp<TS<time_of_day_t>> value) {
        return operators::getattr(value, "second"_sym).as<TS<i64>>();
    };
    const auto microsecond = [](wp<TS<time_of_day_t>> value) {
        return operators::getattr(value, "microsecond"_sym).as<TS<i64>>();
    };
    const auto as_text = [](wp<TS<time_of_day_t>> value) {
        return operators::convert[type<TS<string>>](value);
    };
    const auto as_time = [](wp<TS<string>> value) {
        return operators::convert[type<TS<time_of_day_t>>](value);
    };
    const auto as_symbol = [](wp<TS<time_of_day_t>> value) {
        return operators::convert[type<TS<symbol>>](value);
    };
    const auto from_symbol = [](wp<TS<symbol>> value) {
        return operators::convert[type<TS<time_of_day_t>>](value);
    };
    const auto from_timestamp = [](wp<TS<date_time_t>> value) {
        return operators::convert[type<TS<time_of_day_t>>](value);
    };
    const auto clock = std::array{time_of_day_t{12h + 34min + 56s + 123456us}, time_of_day_t{0us}};

    CHECK(hg::run_graph(hour, clock).equals<i64>({12, 0}));
    CHECK(hg::run_graph(minute, clock).equals<i64>({34, 0}));
    CHECK(hg::run_graph(second, clock).equals<i64>({56, 0}));
    CHECK(hg::run_graph(microsecond, clock).equals<i64>({123456, 0}));
    CHECK(hg::run_graph(as_text, clock).equals<string>({"12:34:56.123456", "00:00:00"}));
    CHECK(hg::run_graph(as_time, std::array{std::string{"12:34:56.123456"}, std::string{"00:00:00"}})
              .equals<time_of_day_t>({clock[0], clock[1]}));
    CHECK(hg::run_graph(as_symbol, clock).equals<symbol>({symbol{"12:34:56.123456"}, symbol{"00:00:00"}}));
    CHECK(hg::run_graph(from_symbol,
                        std::array{symbol{"12:34:56.123456"}, symbol{"00:00:00"}})
              .equals<time_of_day_t>({clock[0], clock[1]}));
    CHECK(hg::run_graph(from_timestamp,
                        std::array{date_time_t{timedelta_t{-1}},
                                   date_time_t{timedelta_t{45'296'123'456}}})
              .equals<time_of_day_t>({time_of_day_t{23h + 59min + 59s + 999999us}, clock[0]}));
    CHECK_THROWS_AS(hg::run_graph(as_time, std::array{std::string{"24:00:00"}}), std::invalid_argument);
}

TEST_CASE("time of day values support variadic minimum and maximum",
          "[feature:operator][series:value][scalar:time-of-day]") {
    const auto early = time_of_day_t{8h + 15min};
    const auto middle = time_of_day_t{12h + 30min};
    const auto late = time_of_day_t{18h + 45min};
    const auto minimum = [&] { return operators::min_(middle, late, early); };
    const auto maximum = [&] { return operators::max_(middle, late, early); };

    CHECK(hg::run_graph(minimum).equals<time_of_day_t>({early}));
    CHECK(hg::run_graph(maximum).equals<time_of_day_t>({late}));

    const auto set_minimum = [](wp<TSS<time_of_day_t>> values) { return operators::min_(values); };
    const auto set_maximum = [](wp<TSS<time_of_day_t>> values) { return operators::max_(values); };

    CHECK(hg::run_graph(set_minimum, {{early, late}}).equals<time_of_day_t>({early}));
    CHECK(hg::run_graph(set_maximum, {{early, late}}).equals<time_of_day_t>({late}));
    CHECK(hg::run_graph(set_minimum, {{early, late}, {literal::REMOVED(early)}})
              .equals<time_of_day_t>({early, late}));
}

TEST_CASE("date fields expose calendar components and weekday conventions",
          "[feature:operator][series:value][scalar:date]") {
    const auto year = [](wp<TS<date_t>> value) { return operators::getattr(value, "year"_sym).as<TS<i64>>(); };
    const auto month = [](wp<TS<date_t>> value) { return operators::getattr(value, "month"_sym).as<TS<i64>>(); };
    const auto day = [](wp<TS<date_t>> value) { return operators::getattr(value, "day"_sym).as<TS<i64>>(); };
    const auto weekday = [](wp<TS<date_t>> value) {
        return operators::getattr(value, "weekday"_sym).as<TS<i64>>();
    };
    const auto isoweekday = [](wp<TS<date_t>> value) {
        return operators::getattr(value, "isoweekday"_sym).as<TS<i64>>();
    };
    const auto dates = std::array{date(2024, 2, 29), date(1969, 12, 31)};

    CHECK(hg::run_graph(year, dates).equals<i64>({2024, 1969}));
    CHECK(hg::run_graph(month, dates).equals<i64>({2, 12}));
    CHECK(hg::run_graph(day, dates).equals<i64>({29, 31}));
    CHECK(hg::run_graph(weekday, dates).equals<i64>({3, 2}));
    CHECK(hg::run_graph(isoweekday, dates).equals<i64>({4, 3}));
    CHECK(hg::run_graph(year, {dates[0], literal::INVALID, dates[1]}).equals<i64>({2024, std::nullopt, 1969}));
}

TEST_CASE("date calendar fields check chrono bounds and weekday fields handle extreme day counts",
          "[feature:operator][series:value][scalar:date]") {
    const auto year = [](wp<TS<date_t>> value) { return operators::getattr(value, "year"_sym).as<TS<i64>>(); };
    const auto weekday = [](wp<TS<date_t>> value) {
        return operators::getattr(value, "weekday"_sym).as<TS<i64>>();
    };
    const auto isoweekday = [](wp<TS<date_t>> value) {
        return operators::getattr(value, "isoweekday"_sym).as<TS<i64>>();
    };
    const auto extremes = std::array{date_t::min(), date_t::max()};

    CHECK_THROWS_AS(hg::run_graph(year, {extremes[0]}), std::out_of_range);
    CHECK_THROWS_AS(hg::run_graph(year, {extremes[1]}), std::out_of_range);

    CHECK(hg::run_graph(weekday, extremes).equals<i64>({2, 3}));
    CHECK(hg::run_graph(isoweekday, extremes).equals<i64>({3, 4}));
}

TEST_CASE("date conversion parses ISO dates and keeps date and date_time distinct",
          "[feature:operator][series:value][scalar:date][scalar:evaluation-time][scalar:string][scalar:symbol]") {
    const auto parse_date = [](wp<TS<string>> value) {
        return operators::convert[type<TS<date_t>>](value);
    };
    const auto parse_date_time = [](wp<TS<string>> value) {
        return operators::convert[type<TS<date_time_t>>](value);
    };
    const auto parse_date_symbol = [](wp<TS<symbol>> value) {
        return operators::convert[type<TS<date_t>>](value);
    };
    const auto parse_date_time_symbol = [](wp<TS<symbol>> value) {
        return operators::convert[type<TS<date_time_t>>](value);
    };
    const auto date_to_time = [](wp<TS<date_t>> value) {
        return operators::convert[type<TS<date_time_t>>](value);
    };
    const auto date_to_string = [](wp<TS<date_t>> value) {
        return operators::convert[type<TS<string>>](value);
    };
    const auto date_to_symbol = [](wp<TS<date_t>> value) {
        return operators::convert[type<TS<symbol>>](value);
    };
    const auto strings = std::array{std::string{"2024-02-29"}, std::string{"1969-12-31"}};
    const auto symbols = std::array{symbol{"2024-02-29"}, symbol{"1969-12-31"}};
    const auto dates = std::array{date(2024, 2, 29), date(1969, 12, 31)};

    CHECK(hg::run_graph(parse_date, strings).equals<date_t>({dates[0], dates[1]}));
    CHECK(hg::run_graph(parse_date_symbol, symbols).equals<date_t>({dates[0], dates[1]}));
    CHECK(hg::run_graph(parse_date_time, strings).equals<date_time_t>(
        {date_time(2024, 2, 29), date_time(1969, 12, 31)}));
    CHECK(hg::run_graph(parse_date_time_symbol, symbols).equals<date_time_t>(
        {date_time(2024, 2, 29), date_time(1969, 12, 31)}));
    CHECK(hg::run_graph(date_to_time, dates).equals<date_time_t>(
        {date_time(2024, 2, 29), date_time(1969, 12, 31)}));
    CHECK(hg::run_graph(date_to_string, dates).equals<string>({"2024-02-29", "1969-12-31"}));
    CHECK(hg::run_graph(date_to_symbol, dates).equals<symbol>({symbol{"2024-02-29"}, symbol{"1969-12-31"}}));
    CHECK_THROWS_AS(hg::run_graph(parse_date, {std::string{"2023-02-29"}}), std::invalid_argument);
    CHECK_THROWS_AS(hg::run_graph(parse_date, {std::string{"2024-2-09"}}), std::invalid_argument);
    CHECK_THROWS_AS(hg::run_graph(parse_date_symbol, {symbol{"2023-02-29"}}), std::invalid_argument);
    CHECK_THROWS_AS(hg::run_graph(parse_date_symbol, {symbol{}}), std::invalid_argument);
    CHECK_THROWS_AS(hg::run_graph(parse_date_time_symbol, {symbol{}}), std::invalid_argument);
}

TEST_CASE("date to timestamp conversion rejects dates outside the timestamp range",
          "[feature:operator][series:value][scalar:date][scalar:evaluation-time]") {
    const auto date_to_time = [](wp<TS<date_t>> value) {
        return operators::convert[type<TS<date_time_t>>](value);
    };
    constexpr auto microseconds_per_day = i64{86'400'000'000};
    const auto first_out_of_range_day = date_t{std::chrono::days{
        std::numeric_limits<i64>::max() / microseconds_per_day + 1}};

    CHECK_THROWS_AS(hg::run_graph(date_to_time, {first_out_of_range_day}), std::overflow_error);
}

TEST_CASE("ISO timestamp conversion normalizes UTC offsets and fractional seconds",
          "[feature:operator][series:value][scalar:evaluation-time][scalar:string]") {
    const auto parse = [](wp<TS<string>> value) {
        return operators::convert[type<TS<date_time_t>>](value);
    };
    const auto strings = std::array{
        std::string{"2024-03-01T00:30:00.125+01:00"},
        std::string{"1969-12-31 23:59:59.999999Z"},
        std::string{"2024-02-29T23:59:59.5-00:01"},
    };

    CHECK(hg::run_graph(parse, strings).equals<date_time_t>(
        {date_time(2024, 2, 29) + std::chrono::hours{23} + std::chrono::minutes{30} +
             std::chrono::milliseconds{125},
         date_time(1970, 1, 1) - std::chrono::microseconds{1},
         date_time(2024, 3, 1) + std::chrono::minutes{1} - std::chrono::milliseconds{500}}));
    CHECK_THROWS_AS(hg::run_graph(parse, {std::string{"2024-01-01T12:00:00.1234567Z"}}),
                    std::invalid_argument);
    CHECK_THROWS_AS(hg::run_graph(parse, {std::string{"2024-01-01T12:00"}}), std::invalid_argument);
    CHECK_THROWS_AS(hg::run_graph(parse, {std::string{"2024-01-01T12:00:00+24:00"}}),
                    std::invalid_argument);
}

TEST_CASE("date arithmetic floors durations for addition and subtraction",
          "[feature:operator][series:value][scalar:date][scalar:timedelta]") {
    const auto plus_duration = [](wp<TS<date_t>> value, wp<TS<timedelta_t>> duration) { return value + duration; };
    const auto duration_plus_date = [](wp<TS<timedelta_t>> duration, wp<TS<date_t>> value) {
        return duration + value;
    };
    const auto minus_duration = [](wp<TS<date_t>> value, wp<TS<timedelta_t>> duration) { return value - duration; };
    const auto date_difference = [](wp<TS<date_t>> lhs, wp<TS<date_t>> rhs) { return lhs - rhs; };
    const auto start = date(2024, 3, 1);
    const auto durations = std::array{timedelta_t{std::chrono::hours{23}}, timedelta_t{-1},
                                      timedelta_t{std::chrono::days{1} - std::chrono::microseconds{1}}};

    CHECK(hg::run_graph(plus_duration, std::array{start, start, start}, durations)
              .equals<date_t>({start, date(2024, 2, 29), start}));
    CHECK(hg::run_graph(duration_plus_date, durations, std::array{start, start, start})
              .equals<date_t>({start, date(2024, 2, 29), start}));
    CHECK(hg::run_graph(minus_duration, {start}, {timedelta_t{-1}}).equals<date_t>({date(2024, 3, 2)}));
    CHECK(hg::run_graph(date_difference, {date(2024, 3, 1)}, {date(2024, 2, 29)})
              .equals<timedelta_t>({std::chrono::days{1}}));
    CHECK_THROWS_AS(hg::run_graph(date_difference, {date_t{std::chrono::days::max()}},
                                  {date_t{std::chrono::days::min()}}),
                    std::overflow_error);
}

TEST_CASE("chrono duration literals canonicalize in graph-first scalar inputs",
          "[feature:operator][feature:scalar-api][scalar:evaluation-time][scalar:timedelta]") {
    const auto add_seconds = [](wp<TS<date_time_t>> value) { return value + 10s; };
    const auto add_milliseconds = [](wp<TS<date_time_t>> value) { return value + 10ms; };
    const auto add_day = [](wp<TS<date_t>> value) { return value + 24h; };
    const auto constant_duration = [] { return operators::const_(10s); };
    const auto start = MIN_DT;

    CHECK(hg::run_graph(add_seconds, {start}).equals<date_time_t>({start + 10s}));
    CHECK(hg::run_graph(add_milliseconds, {start}).equals<date_time_t>({start + 10ms}));
    CHECK(hg::run_graph(add_day, {date(2024, 3, 1)}).equals<date_t>({date(2024, 3, 2)}));
    CHECK(hg::run_graph(constant_duration).equals<timedelta_t>({timedelta_t{10s}}));
    testing::test_wiring([] {
        const auto value = WiringContext::current().wiring().borrowed_input(TS<i64>::type());
        CHECK(&operators::to_window(value, 10ms).type() ==
              &operators::to_window(value, timedelta_t{10'000}).type());
    });
}

TEST_CASE("date arithmetic checks the date_t limits",
          "[feature:operator][series:value][scalar:date][scalar:timedelta]") {
    const auto plus_duration = [](wp<TS<date_t>> value, wp<TS<timedelta_t>> duration) { return value + duration; };
    const auto minus_duration = [](wp<TS<date_t>> value, wp<TS<timedelta_t>> duration) { return value - duration; };
    const auto minimum = date_t::min();
    const auto maximum = date_t::max();
    const auto one_day = timedelta_t{std::chrono::days{1}};

    CHECK(hg::run_graph(plus_duration, {minimum}, {one_day})
              .equals<date_t>({date_t{minimum.time_since_epoch() + std::chrono::days{1}}}));
    CHECK(hg::run_graph(minus_duration, {maximum}, {one_day})
              .equals<date_t>({date_t{maximum.time_since_epoch() - std::chrono::days{1}}}));
    CHECK_THROWS_AS(hg::run_graph(plus_duration, {minimum}, {timedelta_t{-1}}), std::overflow_error);
    CHECK_THROWS_AS(hg::run_graph(minus_duration, {maximum}, {timedelta_t{-1}}), std::overflow_error);
}

TEST_CASE("combine constructs dates and durations from named components",
          "[feature:operator][series:value][scalar:date][scalar:timedelta]") {
    const auto combine_date = [](wp<TS<i64>> year, wp<TS<i64>> month, wp<TS<i64>> day) {
        return operators::combine[type<TS<date_t>>]("year"_n = year, "month"_n = month, "day"_n = day);
    };
    const auto combine_date_scalar = [] {
        return operators::combine[type<TS<date_t>>]("year"_n = 2024, "month"_n = 2, "day"_n = 29);
    };
    const auto combine_duration = [](wp<TS<i64>> days, wp<TS<i64>> milliseconds) {
        return operators::combine[type<TS<timedelta_t>>]("days"_n = days, "milliseconds"_n = milliseconds);
    };

    CHECK(hg::run_graph(combine_date, {2024, 2023}, {2, 3}, {29, 1})
              .equals<date_t>({date(2024, 2, 29), date(2023, 3, 1)}));
    CHECK(hg::run_graph(combine_date_scalar).equals<date_t>({date(2024, 2, 29)}));
    CHECK_THROWS_AS(hg::run_graph(combine_date, {2023}, {2}, {29}), std::invalid_argument);
    CHECK(hg::run_graph(combine_duration, {1, 2}, {3, -4})
              .equals<timedelta_t>({std::chrono::days{1} + std::chrono::milliseconds{3},
                                    std::chrono::days{2} - std::chrono::milliseconds{4}}));
}

TEST_CASE("duration combine gates required inputs and treats invalid optional inputs as zero",
          "[feature:operator][series:value][scalar:timedelta]") {
    const auto combine_duration = [](wp<TS<i64>> days, wp<TS<i64>, optional> seconds) {
        return operators::combine[type<TS<timedelta_t>>]("days"_n = days, "seconds"_n = opt(seconds));
    };

    CHECK(hg::run_graph(combine_duration, {1, literal::INVALID, 2}, {literal::INVALID, 3, literal::INVALID})
              .equals<timedelta_t>({std::chrono::days{1}, std::nullopt, std::chrono::days{2}}));
    const auto combine_optional_only = [](wp<TS<i64>, optional> seconds) {
        return operators::combine[type<TS<timedelta_t>>]("seconds"_n = opt(seconds));
    };
    CHECK(hg::run_graph(combine_optional_only, {literal::INVALID, 2})
              .equals<timedelta_t>({std::nullopt, std::chrono::seconds{2}}));
}

TEST_CASE("duration combine accepts empty, scalar, and mixed components",
          "[feature:operator][series:value][scalar:timedelta]") {
    const auto empty = [] { return operators::combine[type<TS<timedelta_t>>](); };
    const auto scalar_components = [] {
        return operators::combine[type<TS<timedelta_t>>]("days"_n = 2, "seconds"_n = -3);
    };
    const auto mixed_components = [](wp<TS<i64>> hours) {
        return operators::combine[type<TS<timedelta_t>>]("days"_n = 1, "hours"_n = hours,
                                                          "microseconds"_n = 7);
    };

    CHECK(hg::run_graph(empty).equals<timedelta_t>({timedelta_t{}}));
    CHECK(hg::run_graph(scalar_components).equals<timedelta_t>(
        {std::chrono::days{2} - std::chrono::seconds{3}}));
    CHECK(hg::run_graph(mixed_components, {2, -1}).equals<timedelta_t>(
        {std::chrono::days{1} + std::chrono::hours{2} + std::chrono::microseconds{7},
         std::chrono::days{1} - std::chrono::hours{1} + std::chrono::microseconds{7}}));
}

TEST_CASE("duration combine rejects unknown component names and non-integer types",
          "[feature:operator][feature:wiring][series:value][scalar:timedelta]") {
    const auto unknown_name = [] {
        return operators::combine[type<TS<timedelta_t>>]("fortnights"_n = 2);
    };
    const auto floating_scalar = [] {
        return operators::combine[type<TS<timedelta_t>>]("seconds"_n = 1.5);
    };
    const auto string_series = [](wp<TS<string>> value) {
        return operators::combine[type<TS<timedelta_t>>]("seconds"_n = value);
    };

    CHECK_THROWS_AS(hg::run_graph(unknown_name), WiringError);
    CHECK_THROWS_AS(hg::run_graph(floating_scalar), WiringError);
    CHECK_THROWS_AS(hg::run_graph(string_series, {"invalid"}), WiringError);
}

TEST_CASE("duration combine propagates required guarantees and makes optional output ordinary",
          "[feature:operator][feature:wiring][series:value][scalar:timedelta]") {
    const auto final_source = node([](Out<TS<i64, TimeSeriesGuarantee::final>> output) { output.set(1); });
    const auto constant_source = node([](Out<TS<i64, TimeSeriesGuarantee::const_>> output) { output.set(1); });
    const auto optional_final_source = node([](Out<TS<i64, TimeSeriesGuarantee::final>> output) { output.set(1); });

    testing::test_wiring([&] {
        const auto final_result = operators::combine[type<TS<timedelta_t>>]("days"_n = final_source());
        const auto constant_result = operators::combine[type<TS<timedelta_t>>]("days"_n = constant_source());
        const auto optional_result = operators::combine[type<TS<timedelta_t>>](
            "days"_n = opt(optional_final_source()));

        CHECK(&final_result.type() == &TS<timedelta_t, TimeSeriesGuarantee::final>::type());
        CHECK(&constant_result.type() == &TS<timedelta_t, TimeSeriesGuarantee::const_>::type());
        CHECK(&optional_result.type() == &TS<timedelta_t>::type());
    });
}

TEST_CASE("duration combine rejects scaled and accumulated overflow",
          "[feature:operator][series:value][scalar:timedelta]") {
    constexpr auto microseconds_per_day = i64{86'400'000'000};
    constexpr auto maximum = std::numeric_limits<i64>::max();
    constexpr auto days = maximum / microseconds_per_day;
    constexpr auto day_remainder = maximum - days * microseconds_per_day;
    constexpr auto microseconds = day_remainder + 1;

    const auto scaled_component = [=] {
        return operators::combine[type<TS<timedelta_t>>]("days"_n = days + 1);
    };
    const auto accumulated_components = [=] {
        return operators::combine[type<TS<timedelta_t>>]("days"_n = days, "microseconds"_n = microseconds);
    };
    const auto accumulated_series = [](wp<TS<i64>> day_values, wp<TS<i64>> microsecond_values) {
        return operators::combine[type<TS<timedelta_t>>]("days"_n = day_values,
                                                          "microseconds"_n = microsecond_values);
    };
    const auto day_values = std::array{days};
    const auto microsecond_values = std::array{microseconds};

    CHECK_THROWS_AS(hg::run_graph(scaled_component), WiringError);
    CHECK_THROWS_AS(hg::run_graph(accumulated_components), WiringError);
    CHECK_THROWS_AS(hg::run_graph(accumulated_series, day_values, microsecond_values), std::overflow_error);
}

TEST_CASE("date_time calendar fields reject years outside the chrono calendar range",
          "[feature:operator][feature:wiring][series:value][scalar:evaluation-time]") {
    const auto year = [](wp<TS<date_time_t>> value) {
        return operators::getattr(value, "year"_sym).as<TS<i64>>();
    };
    const auto outside_calendar = date_time_t{timedelta_t{std::numeric_limits<i64>::max()}};

    CHECK_THROWS_AS(hg::run_graph(year, {outside_calendar}), std::out_of_range);
}

TEST_CASE("date_time clock fields are safe at the i64 microsecond limits",
          "[feature:operator][series:value][scalar:evaluation-time]") {
    const auto hour = [](wp<TS<date_time_t>> value) {
        return operators::getattr(value, "hour"_sym).as<TS<i64>>();
    };
    const auto minute = [](wp<TS<date_time_t>> value) {
        return operators::getattr(value, "minute"_sym).as<TS<i64>>();
    };
    const auto second = [](wp<TS<date_time_t>> value) {
        return operators::getattr(value, "second"_sym).as<TS<i64>>();
    };
    const auto microsecond = [](wp<TS<date_time_t>> value) {
        return operators::getattr(value, "microsecond"_sym).as<TS<i64>>();
    };
    const auto timestamps = std::array{date_time_t{timedelta_t::min()}, date_time_t{timedelta_t::max()}};

    CHECK(hg::run_graph(hour, timestamps).equals<i64>({19, 4}));
    CHECK(hg::run_graph(minute, timestamps).equals<i64>({59, 0}));
    CHECK(hg::run_graph(second, timestamps).equals<i64>({5, 54}));
    CHECK(hg::run_graph(microsecond, timestamps).equals<i64>({224'192, 775'807}));
}

TEST_CASE("timedelta fields use normalized components for negative values",
          "[feature:operator][series:value][scalar:timedelta]") {
    const auto days = [](wp<TS<timedelta_t>> value) {
        return operators::getattr(value, "days"_sym).as<TS<i64>>();
    };
    const auto seconds = [](wp<TS<timedelta_t>> value) {
        return operators::getattr(value, "seconds"_sym).as<TS<i64>>();
    };
    const auto microseconds = [](wp<TS<timedelta_t>> value) {
        return operators::getattr(value, "microseconds"_sym).as<TS<i64>>();
    };
    const auto total_seconds = [](wp<TS<timedelta_t>> value) {
        return operators::getattr(value, "total_seconds"_sym).as<TS<double>>();
    };

    const auto durations = std::array{timedelta_t{-1}, timedelta_t{}, timedelta_t{86'400'000'001}};

    CHECK(hg::run_graph(days, durations).equals<i64>({-1, 0, 1}));
    CHECK(hg::run_graph(seconds, durations).equals<i64>({86'399, 0, 0}));
    CHECK(hg::run_graph(microseconds, durations).equals<i64>({999'999, 0, 1}));
    CHECK(hg::run_graph(total_seconds, durations).equals<double>({-0.000001, 0.0, 86'400.000001}));
}

TEST_CASE("timedelta fields handle the full i64 microsecond range",
          "[feature:operator][series:value][scalar:timedelta]") {
    const auto days = [](wp<TS<timedelta_t>> value) {
        return operators::getattr(value, "days"_sym).as<TS<i64>>();
    };
    const auto seconds = [](wp<TS<timedelta_t>> value) {
        return operators::getattr(value, "seconds"_sym).as<TS<i64>>();
    };
    const auto microseconds = [](wp<TS<timedelta_t>> value) {
        return operators::getattr(value, "microseconds"_sym).as<TS<i64>>();
    };

    constexpr auto minimum = std::numeric_limits<i64>::min();
    constexpr auto maximum = std::numeric_limits<i64>::max();
    const auto values = std::array{timedelta_t{minimum}, timedelta_t{maximum}};
    CHECK(hg::run_graph(days, values).equals<i64>({-106'751'992, 106'751'991}));
    CHECK(hg::run_graph(seconds, values).equals<i64>({71'945, 14'454}));
    CHECK(hg::run_graph(microseconds, values).equals<i64>({224'192, 775'807}));
}

TEST_CASE("date_time and timedelta getattr reject unknown fields during wiring",
          "[feature:operator][feature:wiring][scalar:evaluation-time][scalar:timedelta]") {
    const auto unknown_date_time_field = [](wp<TS<date_time_t>> value) {
        return operators::getattr(value, "timezone"_sym).as<TS<i64>>();
    };
    const auto unknown_timedelta_field = [](wp<TS<timedelta_t>> value) {
        return operators::getattr(value, "weeks"_sym).as<TS<i64>>();
    };

    CHECK_THROWS_AS(hg::run_graph(unknown_date_time_field, {date_time(2024, 1, 1)}), WiringError);
    CHECK_THROWS_AS(hg::run_graph(unknown_timedelta_field, {timedelta_t{86'400'000'000}}), WiringError);
}
