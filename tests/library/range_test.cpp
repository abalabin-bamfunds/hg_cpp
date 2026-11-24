#include <hg/graph.hpp>
#include <hg/library.hpp>
#include <hg/run_graph.hpp>
#include <hg/testing/test_wiring.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <limits>
#include <optional>
#include <string_view>

using namespace hg;
using namespace hg::literals;
using namespace hg::util::literals;

TEST_CASE("in_range applies each endpoint mode to time-series values",
          "[feature:operator][series:value][transition:update]") {
    const auto classify = [](wp<TS<i64>> value, symbol closed) {
        return operators::in_range(value, i64{1}, i64{3}, closed);
    };
    const auto values = std::array<i64, 5>{0, 1, 2, 3, 4};

    CHECK(hg::run_graph(classify, values, operators::RangeClosed::BOTH)
              .equals<bool>({false, true, true, true, false}));
    CHECK(hg::run_graph(classify, values, operators::RangeClosed::LEFT)
              .equals<bool>({false, true, true, false, false}));
    CHECK(hg::run_graph(classify, values, operators::RangeClosed::RIGHT)
              .equals<bool>({false, false, true, true, false}));
    CHECK(hg::run_graph(classify, values, operators::RangeClosed::NEITHER)
              .equals<bool>({false, false, true, false, false}));

    const auto named_left = [](wp<TS<i64>> value) {
        return operators::in_range(value, i64{1}, i64{3}, "closed"_n = "left"_sym);
    };
    CHECK(hg::run_graph(named_left, values).equals<bool>({false, true, true, false, false}));

    const auto default_closed = [](wp<TS<i64>> value) { return operators::in_range(value, i64{1}, i64{3}); };
    CHECK(hg::run_graph(default_closed, values).equals<bool>({false, true, true, true, false}));
}

TEST_CASE("in_range accepts scalar inputs and rejects equal or reversed open intervals",
          "[feature:operator][scalar:i64]") {
    CHECK(hg::run_graph([] { return operators::in_range(i64{2}, i64{1}, i64{3}); }).equals<bool>({true}));
    CHECK(hg::run_graph([] {
              return operators::in_range(i64{2}, i64{2}, i64{2}, operators::RangeClosed::NEITHER);
          })
              .equals<bool>({false}));
    CHECK(hg::run_graph([] { return operators::in_range(i64{2}, i64{2}, i64{2}); }).equals<bool>({true}));
    CHECK(hg::run_graph([] {
              return operators::in_range(i64{2}, i64{2}, i64{2}, operators::RangeClosed::LEFT);
          })
              .equals<bool>({false}));
    CHECK(hg::run_graph([] {
              return operators::in_range(i64{2}, i64{2}, i64{2}, operators::RangeClosed::RIGHT);
          })
              .equals<bool>({false}));
    CHECK(hg::run_graph([] { return operators::in_range(i64{2}, i64{3}, i64{1}); }).equals<bool>({false}));
}

TEST_CASE("in_range accepts scalar values with time-series bounds",
          "[feature:operator][scalar:i64][series:value][transition:update]") {
    const auto classify = [](wp<TS<i64>> lower, wp<TS<i64>> upper) {
        return operators::in_range(i64{2}, lower, upper);
    };

    CHECK(hg::run_graph(classify, {1, 2, 3}, {3}).equals<bool>({true, true, false}));
}

TEST_CASE("in_range recomputes when a bound changes and propagates invalidity",
          "[feature:operator][feature:validity][transition:update][transition:invalidation]"
          "[transition:revalidation]") {
    const auto classify = [](wp<TS<i64>> value, wp<TS<i64>> lower, wp<TS<i64>> upper) {
        return operators::in_range(value, lower, upper);
    };

    CHECK(hg::run_graph(classify, {2}, {1, 3, literal::INVALID, 0}, {4})
              .equals<bool>({true, false, std::nullopt, true}));
}

TEST_CASE("in_range compares builtin ordered scalar types",
          "[feature:operator][series:value][scalar:floating-point][scalar:string][scalar:symbol]"
          "[scalar:evaluation-time][scalar:timedelta]") {
    const auto double_range = [](wp<TS<double>> value) {
        return operators::in_range(value, 0.0, 2.0, operators::RangeClosed::BOTH);
    };
    CHECK(hg::run_graph(double_range,
                        {std::numeric_limits<double>::quiet_NaN(), 0.0, 1.0, 2.0, 3.0})
              .equals<bool>({false, true, true, true, false}));

    const auto string_range = [](wp<TS<string>> value) {
        return operators::in_range(value, std::string_view{"a"}, std::string_view{"z"});
    };
    CHECK(hg::run_graph(string_range, {"a", "m", "z", "zz"}).equals<bool>({true, true, true, false}));

    const auto symbol_range = [](wp<TS<symbol>> value) {
        return operators::in_range(value, symbol{"a"}, symbol{"z"});
    };
    CHECK(hg::run_graph(symbol_range, {symbol{"a"}, symbol{"m"}, symbol{"z"}, symbol{"zz"}})
              .equals<bool>({true, true, true, false}));

    const auto date_time_range = [](wp<TS<date_time_t>> value) {
        return operators::in_range(value, MIN_DT + timedelta_t{1}, MIN_DT + timedelta_t{3});
    };
    CHECK(hg::run_graph(date_time_range, {MIN_DT, MIN_DT + timedelta_t{1}, MIN_DT + timedelta_t{3},
                                          MIN_DT + timedelta_t{4}})
              .equals<bool>({false, true, true, false}));

    const auto duration_range = [](wp<TS<timedelta_t>> value) {
        return operators::in_range(value, timedelta_t{1}, timedelta_t{3});
    };
    CHECK(hg::run_graph(duration_range, {timedelta_t{}, timedelta_t{1}, timedelta_t{3}, timedelta_t{4}})
              .equals<bool>({false, true, true, false}));
}

TEST_CASE("in_range propagates the weakest input guarantee",
          "[feature:operator][feature:wiring][guarantee:const][guarantee:final]") {
    testing::test_wiring([] {
        auto &wiring = WiringContext::current().wiring();
        const auto &constant = wiring.borrowed_input(TS<i64, TimeSeriesGuarantee::const_>::type());
        const auto &deduplicated = wiring.borrowed_input(TS<i64, TimeSeriesGuarantee::deduplicated>::type());
        const auto &final = wiring.borrowed_input(TS<i64, TimeSeriesGuarantee::final>::type());
        const auto &ordinary = wiring.borrowed_input(TS<i64>::type());

        CHECK(&operators::in_range(constant, constant, constant).type() ==
              &TS<bool, TimeSeriesGuarantee::const_>::type());
        CHECK(&operators::in_range(final, i64{1}, i64{3}).type() == &TS<bool, TimeSeriesGuarantee::final>::type());
        CHECK(&operators::in_range(constant, final, constant).type() ==
              &TS<bool, TimeSeriesGuarantee::final>::type());
        CHECK(&operators::in_range(deduplicated, deduplicated, deduplicated).type() ==
              &TS<bool, TimeSeriesGuarantee::deduplicated>::type());
        CHECK(&operators::in_range(constant, final, ordinary).type() == &TS<bool>::type());
    });
}

TEST_CASE("in_range requires one of the named closure symbols",
          "[feature:operator][feature:wiring]") {
    CHECK_THROWS_AS(hg::run_graph([] {
                        return operators::in_range(i64{2}, i64{1}, i64{3}, symbol{"center"});
                    }),
                    WiringError);
    CHECK_THROWS_AS(hg::run_graph([] { return operators::in_range(i64{2}, i64{1}, i64{3}, symbol{}); }),
                    WiringError);

    testing::test_wiring([] {
        auto &wiring = WiringContext::current().wiring();
        const auto &value = wiring.borrowed_input(TS<i64>::type());
        const auto &closed = wiring.borrowed_input(TS<symbol>::type());
        CHECK_THROWS_AS(operators::in_range(value, i64{1}, i64{3}, closed), WiringError);
        CHECK_THROWS_AS(operators::in_range(value, i64{1}, i64{3}, true), WiringError);
    });
}
