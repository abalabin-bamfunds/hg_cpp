#include <hg/graph.hpp>
#include <hg/library.hpp>
#include <hg/run_graph.hpp>
#include <hg/testing/test_wiring.hpp>
#include <hg/time_series/tsd/tsd_type.hpp>
#include <hg/time_series/tsw/tsw_type.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>

using namespace hg;
using namespace hg::literals;

TEST_CASE("to_window builds count windows and defaults the minimum to the period",
          "[feature:operator][series:tsw][scalar:i64][transition:update]") {
    const auto sum = [](wp<TS<i64>> value) { return operators::sum_(operators::to_window(value, i64{3})); };
    const auto full_minimum = [](wp<TS<i64>> value) {
        return operators::min_(operators::to_window(value, i64{3}));
    };
    const auto maximum = [](wp<TS<i64>> value) { return operators::max_(operators::to_window(value, i64{3})); };
    const auto minimum = [](wp<TS<i64>> value) {
        return operators::min_(operators::to_window(value, i64{3}, i64{2}));
    };

    CHECK(run_graph(sum, {10, 20, 30, 40}).equals<i64>({10, 30, 60, 90}));
    CHECK(run_graph(full_minimum, {10, 20, 30, 5}).equals<i64>({std::nullopt, std::nullopt, 10, 5}));
    CHECK(run_graph(maximum, {10, 20, 30, 5}).equals<i64>({std::nullopt, std::nullopt, 30, 30}));
    CHECK(run_graph(minimum, {10, 20, 30, 5}).equals<i64>({std::nullopt, 10, 10, 5}));
}

TEST_CASE("count windows retain duplicate observations and ignore invalid source ticks",
          "[feature:operator][series:tsw][transition:update][transition:invalidation]") {
    const auto sum = [](wp<TS<i64>> value) { return operators::sum_(operators::to_window(value, i64{2})); };

    CHECK(run_graph(sum, {10, 10, literal::INVALID, 20, 30})
              .equals<i64>({10, 20, std::nullopt, 30, 50}));
}

TEST_CASE("to_window reset clears before applying a same-cycle value",
          "[feature:operator][series:tsw][transition:update][transition:invalidation]") {
    const auto sum = [](wp<TS<i64>> value, wp<TS<bool>> reset) {
        return operators::sum_(operators::to_window(value, i64{3}, i64{2}, "reset"_n = reset));
    };

    CHECK(run_graph(sum, {10, 20, 30, 40}, {literal::SKIP, false, literal::SKIP, literal::INVALID})
              .equals<i64>({10, 20, 50, 40}));
}

TEST_CASE("duration windows expire during source silence and retain completed warmup",
          "[feature:operator][feature:timed-scheduling][series:tsw][transition:invalidation]") {
    const auto mean = [](wp<TS<i64>> value) {
        return operators::mean(operators::to_window(value, std::chrono::microseconds{3},
                                                    std::chrono::microseconds{1}));
    };

    CHECK(run_graph(mean, {10, literal::INVALID, literal::SKIP, literal::SKIP, 20})
              .equals<double>({std::nullopt, 10.0, std::nullopt, std::nullopt, 20.0, std::nullopt,
                               std::nullopt, std::nullopt}));
}

TEST_CASE("duration window minimum defaults to the period",
          "[feature:operator][feature:timed-scheduling][series:tsw]") {
    const auto mean = [](wp<TS<i64>> value) {
        return operators::mean(operators::to_window(value, std::chrono::microseconds{2}));
    };

    CHECK(run_graph(mean, {10, 20, literal::SKIP})
              .equals<double>({std::nullopt, std::nullopt, 20.0, std::nullopt}));
}

TEST_CASE("duration window timers stop with a nested graph branch",
          "[feature:operator][feature:timed-scheduling][feature:nested-graph][series:tsw][transition:stop]") {
    const auto window_sum = [](wp<TS<i64>> value) {
        return operators::sum_(operators::to_window(value, std::chrono::microseconds{2}));
    };
    const auto fallback = [](wp<TS<i64>>) { return operators::const_(i64{0}); };
    const auto selected = [&](wp<TS<i64>> selector, wp<TS<i64>> value) {
        return switch_(selector, cases{case_(i64{1}, window_sum), case_(i64{0}, fallback)}, value);
    };

    CHECK(run_graph(selected, {1, 0}, {10, 20}).equals<i64>({10, 0}));
}

TEST_CASE("duration window timers stop independently for removed mapped branches",
          "[feature:operator][feature:timed-scheduling][feature:map][series:tsd][series:tsw][transition:stop]") {
    const auto mapped_windows = [](wp<TSD<i64, TS<i64>>> values) {
        const auto mapped = map([](wp<TS<i64>> value) {
            return operators::sum_(operators::to_window(value, std::chrono::microseconds{3}));
        }, values);
        return operators::sum_("values"_n = mapped);
    };

    CHECK(run_graph(mapped_windows, {{{1, 10}}, {{2, 20}}, {{1, literal::REMOVE}}, literal::SKIP, literal::SKIP})
              .equals<i64>({10, 30, 20, std::nullopt, 0}));
}

TEST_CASE("to_window rejects invalid count and duration periods",
          "[feature:operator][feature:wiring][series:tsw]") {
    testing::test_wiring([] {
        const auto value = WiringContext::current().wiring().borrowed_input(TS<i64>::type());
        CHECK_THROWS_AS(operators::to_window(value, i64{0}), WiringError);
        CHECK_THROWS_AS(operators::to_window(value, i64{3}, i64{0}), WiringError);
        CHECK_THROWS_AS(operators::to_window(value, std::chrono::microseconds{0}), WiringError);
        CHECK_THROWS_AS(operators::to_window(value, std::chrono::microseconds{2},
                                            std::chrono::microseconds{3}),
                        WiringError);
    });
}
