#include <hg/graph.hpp>
#include <hg/library.hpp>
#include <hg/map.hpp>
#include <hg/nested.hpp>
#include <hg/node.hpp>
#include <hg/run_graph.hpp>
#include <hg/switch.hpp>
#include <hg/time_series/tsd/tsd_type.hpp>
#include <hg/time_series/tsl/tsl.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace hg;
using namespace hg::literals;

TEST_CASE("mapped duration take selects events before the interval ends",
          "[feature:map][feature:operator][series:tsd]"
          "[shape:nested][transition:first-tick][transition:update]") {
    const auto take_value = [](wp<TS<i64>> value) { return operators::take(value, timedelta_t{2}); };

    const auto capture = node([](In<TSD<i64, TS<i64>>> values, Out<TSD<i64, TS<i64>>> output) {
        output.copy_tick(values);
    });

    const auto tested = [&](wp<TSD<i64, TS<i64>>> values) { return capture(map(take_value, values)); };

    CHECK(run_graph(tested, {{{1, 10}, {2, 20}}, {{1, 11}, {2, 21}}, {{1, 12}, {2, 22}}})
              .equals({{{1, 10}, {2, 20}}, {{1, 11}, {2, 21}}, literal::SKIP}));
}

TEST_CASE("mapped duration windows start at each key's first valid tick",
          "[feature:map][feature:operator][series:tsd]"
          "[shape:nested][transition:first-tick][transition:update]") {
    const auto take_value = [](wp<TS<i64>> value) { return operators::take(value, timedelta_t{2}); };

    const auto drop_value = [](wp<TS<i64>> value) { return operators::drop(value, timedelta_t{2}); };

    const auto capture = node([](In<TSD<i64, TS<i64>>> values, Out<TSD<i64, TS<i64>>> output) {
        output.copy_tick(values);
    });

    const auto take_each = [&](wp<TSD<i64, TS<i64>>> values) { return capture(map(take_value, values)); };

    const auto drop_each = [&](wp<TSD<i64, TS<i64>>> values) { return capture(map(drop_value, values)); };

    CHECK(run_graph(take_each, {{{1, 10}}, {{2, 20}}, {{1, 11}, {2, 21}}, {{1, 12}, {2, 22}}})
              .equals({{{1, 10}}, {{2, 20}}, {{2, 21}}, literal::SKIP}));
    CHECK(run_graph(drop_each, {{{1, 10}}, {{2, 20}}, {{1, 11}, {2, 21}}, {{1, 12}, {2, 22}}})
              .equals({{{1, literal::INVALID}}, {{2, literal::INVALID}}, {{1, 11}}, {{1, 12}, {2, 22}}}));
}

TEST_CASE("mapped duration drop waits for a tick and samples a nested collection",
          "[feature:map][feature:operator][series:tsd]"
          "[shape:doubly-nested][transition:first-tick][transition:update]") {
    const auto drop_values = [](wp<TSD<i64, TS<i64>>> values) {
        return operators::drop(values, timedelta_t{2});
    };

    const auto capture = node([](In<TSD<i64, TSD<i64, TS<i64>>>> values,
                                 Out<TSD<i64, TSD<i64, TS<i64>>>> output) { output.copy_tick(values); });

    const auto tested = [&](wp<TSD<i64, TSD<i64, TS<i64>>>> values) {
        return capture(map(drop_values, values));
    };

    CHECK(run_graph(tested,
                    {{{1, {{10, 1}, {20, 10}}}},
                     {{1, {{10, 2}, {20, literal::REMOVE}, {30, 30}}}},
                     literal::SKIP,
                     {{1, {{30, 31}}}}})
              .equals({{{1, literal::INVALID}},
                       literal::SKIP,
                       literal::SKIP,
                       {{1, {{10, 2}, {30, 31}}}}}));
}

TEST_CASE("mapped duration take keeps its origin through invalidation",
          "[feature:map][feature:operator][series:tsd][validity:optional]"
          "[shape:nested][transition:first-tick][transition:invalidation][transition:revalidation]") {
    const auto take_value = [](wp<TS<i64>> value) { return operators::take(value, timedelta_t{2}); };

    const auto capture = node([](In<TSD<i64, TS<i64>>> values, Out<TSD<i64, TS<i64>>> output) {
        output.copy_tick(values);
    });

    const auto tested = [&](wp<TSD<i64, TS<i64>>> values) { return capture(map(take_value, values)); };

    CHECK(run_graph(tested, {{{1, 10}}, {{1, literal::INVALID}}, {{1, 20}}, {{1, 30}}})
              .equals({{{1, 10}}, {{1, literal::INVALID}}, literal::SKIP, literal::SKIP}));
}

TEST_CASE("mapped duration take restarts only a recreated key interval",
          "[feature:map][feature:operator][feature:lifecycle][series:tsd]"
          "[shape:nested][transition:removal][transition:addition][transition:update]") {
    const auto take_value = [](wp<TS<i64>> value) { return operators::take(value, timedelta_t{3}); };

    const auto capture = node([](In<TSD<i64, TS<i64>>> values, Out<TSD<i64, TS<i64>>> output) {
        output.copy_tick(values);
    });

    const auto tested = [&](wp<TSD<i64, TS<i64>>> values) { return capture(map(take_value, values)); };

    CHECK(run_graph(tested,
                    {{{1, 10}, {2, 20}},
                     {{1, literal::REMOVE}, {2, 21}},
                     {{1, 11}, {2, 22}},
                     {{1, 12}, {2, 23}},
                     {{1, 13}, {2, 24}},
                     {{1, 14}}})
              .equals({{{1, 10}, {2, 20}},
                       {{1, literal::REMOVE}, {2, 21}},
                       {{1, 11}, {2, 22}},
                       {{1, 12}},
                       {{1, 13}},
                       literal::SKIP}));
}

TEST_CASE("switch replacement starts a new mapped duration interval",
          "[feature:map][feature:switch][feature:operator]"
          "[series:tsd][shape:nested][transition:update][transition:stop]") {
    const auto select_duration = [](wp<TS<i64>> value, wp<TS<bool>> take) {
        return switch_(take,
                       cases{case_(true, [](auto input) { return operators::take(input, timedelta_t{2}); }),
                             case_(false, [](auto input) { return operators::drop(input, timedelta_t{2}); })},
                       value);
    };

    const auto capture = node([](In<TSD<i64, TS<i64>>> values, Out<TSD<i64, TS<i64>>> output) {
        output.copy_tick(values);
    });

    const auto tested = [&](wp<TSD<i64, TS<i64>>> values, wp<TSD<i64, TS<bool>>> take) {
        return capture(map(select_duration, values, take));
    };

    CHECK(run_graph(tested,
                    {{{1, 10}}, {{1, 11}}, {{1, 12}}, {{1, 13}}},
                    {{{1, true}}, {{1, false}}, {{1, false}}, {{1, false}}})
              .equals({{{1, 10}}, {{1, literal::INVALID}}, literal::SKIP, {{1, 13}}}));
}

TEST_CASE("a restarted nested duration drop samples the current free list",
          "[feature:nested-graph][feature:operator][series:fixed-tsl]"
          "[shape:nested][transition:stop][transition:restart][transition:update]") {
    const auto drop_values = graph([](wp<TS<i64>> first, wp<TS<i64>> second) {
        return operators::drop(tsl(first, second), timedelta_t{2});
    });

    const auto tested = [&](wp<TS<bool>> run, wp<TS<i64>> first, wp<TS<i64>> second) {
        return nested(drop_values, run, first, second);
    };

    const auto actual = run_graph(tested,
                                  {true, true, false, false, true, true, true, true},
                                  {10, 20, literal::SKIP, 30, literal::SKIP, 31, literal::SKIP, literal::SKIP},
                                  {100, literal::SKIP, 200, 300, literal::SKIP, literal::SKIP, literal::SKIP, 400});
    CHECK(actual.equals({literal::SKIP,
                         literal::SKIP,
                         literal::SKIP,
                         literal::SKIP,
                         literal::SKIP,
                         literal::SKIP,
                         literal::SKIP,
                         {{0, 31}, {1, 400}}}));
}
