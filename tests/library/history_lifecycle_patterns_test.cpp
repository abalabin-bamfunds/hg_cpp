#include <hg/graph.hpp>
#include <hg/library.hpp>
#include <hg/map.hpp>
#include <hg/node.hpp>
#include <hg/operators.hpp>
#include <hg/run_graph.hpp>
#include <hg/switch.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace hg;
using namespace hg::literals;

TEST_CASE("mapped lag keeps separate histories for sparse keys",
          "[feature:operator][feature:state][feature:map][series:tsd][series:value]"
          "[scalar:i64][shape:nested][transition:first-tick][transition:update]") {
    const auto lag_two = [](wp<TS<i64>> value) { return operators::lag(value, 2); };

    const auto materialize =
        node([](In<TSD<i64, TS<i64>>> input, Out<TSD<i64, TS<i64>>> output) { output.copy_tick(input); });

    const auto tested = [&](wp<TSD<i64, TS<i64>>> values) { return materialize(map(lag_two, values)); };

    const auto actual =
        run_graph(tested, {{{1, 10}, {2, 100}}, {{1, 11}}, {{2, 101}}, {{1, 12}}, {{2, 102}}, {{1, 13}, {2, 103}}});
    CHECK(actual.equals({{{1, literal::INVALID}, {2, literal::INVALID}},
                         literal::SKIP,
                         literal::SKIP,
                         {{1, 10}},
                         {{2, 100}},
                         {{1, 11}, {2, 101}}}));
}

TEST_CASE("mapped lag retains source invalidation as an event",
          "[feature:operator][feature:state][feature:map][feature:invalidation]"
          "[series:tsd][series:value][scalar:i64][shape:nested][validity:optional]"
          "[transition:update][transition:invalidation][transition:revalidation]") {
    const auto lag_two = [](wp<TS<i64>> value) { return operators::lag(value, 2); };

    const auto materialize =
        node([](In<TSD<i64, TS<i64>>> input, Out<TSD<i64, TS<i64>>> output) { output.copy_tick(input); });

    const auto tested = [&](wp<TSD<i64, TS<i64>>> values) { return materialize(map(lag_two, values)); };

    const auto actual = run_graph(tested, {{{1, 10}, {2, 100}},
                                           {{1, 20}, {2, 200}},
                                           {{1, literal::INVALID}, {2, 300}},
                                           {{1, 40}, {2, 400}},
                                           {{1, 50}, {2, 500}},
                                           {{1, 60}, {2, 600}}});
    CHECK(actual.equals({{{1, literal::INVALID}, {2, literal::INVALID}},
                         literal::SKIP,
                         {{1, 10}, {2, 100}},
                         {{1, 20}, {2, 200}},
                         {{1, literal::INVALID}, {2, 300}},
                         {{1, 40}, {2, 400}}}));
}

TEST_CASE("removing a mapped lag key discards its history while its sibling advances",
          "[feature:operator][feature:state][feature:map][feature:lifecycle]"
          "[series:tsd][series:value][scalar:i64][shape:nested]"
          "[transition:removal][transition:addition][transition:restart][transition:update]") {
    const auto lag = [](wp<TS<i64>> value) { return operators::lag(value); };

    const auto materialize =
        node([](In<TSD<i64, TS<i64>>> input, Out<TSD<i64, TS<i64>>> output) { output.copy_tick(input); });

    const auto tested = [&](wp<TSD<i64, TS<i64>>> values) { return materialize(map(lag, values)); };

    CHECK(run_graph(tested, {{{1, 10}, {2, 100}},
                             {{1, 11}, {2, 101}},
                             {{1, literal::REMOVE}},
                             {{1, 50}, {2, 102}},
                             {{1, 51}, {2, 103}}})
              .equals({{{1, literal::INVALID}, {2, literal::INVALID}},
                       {{1, 10}, {2, 100}},
                       {{1, literal::REMOVE}},
                       {{1, literal::INVALID}, {2, 101}},
                       {{1, 50}, {2, 102}}}));
}

TEST_CASE("switching a lag branch creates fresh event history",
          "[feature:operator][feature:state][feature:switch][series:value][scalar:i64]"
          "[transition:update][transition:restart]") {
    const auto lag = [](wp<TS<i64>> value) { return operators::lag(value); };

    const auto select_lag = [&](wp<TS<bool>> select_first, wp<TS<i64>> first, wp<TS<i64>> second) {
        return switch_(select_first,
                       cases{case_(true, [&](auto value, auto) { return lag(value); }),
                             case_(false, [&](auto, auto value) { return lag(value); })},
                       first, second);
    };

    CHECK(run_graph(select_lag, {true, false, false, true, true}, {10, 20, 30, 40, 50}, {100, 110, 120, 130, 140})
              .equals({literal::SKIP, literal::SKIP, 110, literal::INVALID, 40}));
}

TEST_CASE("mapped lag retains owning list snapshots across sparse input updates",
          "[feature:operator][feature:state][feature:map][series:tsd][series:value]"
          "[scalar:list][shape:nested][transition:first-tick][transition:update]") {
    const auto lag = [](wp<TS<List<i64>>> value) { return operators::lag(value); };

    const auto materialize =
        node([](In<TSD<i64, TS<List<i64>>>> input, Out<TSD<i64, TS<List<i64>>>> output) { output.copy_tick(input); });

    const auto tested = [&](wp<TSD<i64, TS<List<i64>>>> values) { return materialize(map(lag, values)); };

    CHECK(run_graph(tested, {{{1, {1, 2}}, {2, {10}}}, {{1, {3, 4}}}, {{2, {11}}}, {{1, {5}}, {2, {12}}}})
              .equals({{{1, literal::INVALID}, {2, literal::INVALID}},
                       {{1, {1, 2}}},
                       {{2, {10}}},
                       {{1, {3, 4}}, {2, {11}}}}));
}

TEST_CASE("mapped diff establishes a baseline and resets it per key after invalidation",
          "[feature:operator][feature:state][feature:map][feature:invalidation]"
          "[series:tsd][series:value][scalar:i64][shape:nested][transition:first-tick]"
          "[transition:update][transition:invalidation][transition:revalidation]") {
    const auto diff = [](wp<TS<i64>> value) { return operators::diff(value); };

    const auto materialize =
        node([](In<TSD<i64, TS<i64>>> input, Out<TSD<i64, TS<i64>>> output) { output.copy_tick(input); });

    const auto tested = [&](wp<TSD<i64, TS<i64>>> values) { return materialize(map(diff, values)); };

    const auto actual = run_graph(tested, {{{1, 10}, {2, 100}},
                                           {{1, 13}, {2, 105}},
                                           {{1, literal::INVALID}},
                                           {{1, 20}, {2, 110}},
                                           {{1, 24}, {2, literal::INVALID}},
                                           {{2, 7}}});
    CHECK(actual.equals({{{1, literal::INVALID}, {2, literal::INVALID}},
                         {{1, 3}, {2, 5}},
                         {{1, literal::INVALID}},
                         {{2, 5}},
                         {{1, 4}, {2, literal::INVALID}},
                         literal::SKIP}));
}

TEST_CASE("mapped switch warmup restarts without delaying a ready EWMA sibling",
          "[feature:operator][feature:state][feature:map][feature:switch]"
          "[feature:invalidation][series:tsd][series:value][scalar:floating-point][shape:nested]"
          "[transition:first-tick][transition:update][transition:restart]"
          "[transition:invalidation][transition:revalidation]") {
    const auto ewma = [](wp<TS<double>> value) { return operators::ewma(value, 0.5, 2); };

    const auto select_ewma = graph([&](wp<TS<bool>> select_first, wp<TS<double>> first, wp<TS<double>> second) {
        return switch_(select_first,
                       cases{case_(true, [&](auto value, auto) { return ewma(value); }),
                             case_(false, [&](auto, auto value) { return ewma(value); })},
                       first, second);
    });

    const auto materialize =
        node([](In<TSD<i64, TS<double>>> input, Out<TSD<i64, TS<double>>> output) { output.copy_tick(input); });

    const auto tested = [&](wp<TSD<i64, TS<bool>>> selected, wp<TSD<i64, TS<double>>> first,
                            wp<TSD<i64, TS<double>>> second) {
        return materialize(map(select_ewma, selected, first, second));
    };

    const auto actual = run_graph(tested,
                                  {{{1, true}, {2, false}},
                                   {{1, true}},
                                   {{1, false}, {2, false}},
                                   {{1, false}, {2, false}},
                                   {{1, false}},
                                   literal::SKIP,
                                   literal::SKIP,
                                   literal::SKIP,
                                   literal::SKIP},
                                  {{{1, 0.0}},
                                   {{1, 2.0}},
                                   literal::SKIP,
                                   literal::SKIP,
                                   literal::SKIP,
                                   literal::SKIP,
                                   literal::SKIP,
                                   literal::SKIP,
                                   literal::SKIP},
                                  {{{2, 100.0}},
                                   {{2, 104.0}},
                                   {{1, 10.0}, {2, 108.0}},
                                   {{1, 20.0}, {2, 112.0}},
                                   {{1, 30.0}},
                                   {{1, literal::INVALID}},
                                   {{1, 100.0}},
                                   {{1, 104.0}},
                                   {{1, 108.0}}});
    CHECK(actual.equals({{{1, literal::INVALID}, {2, literal::INVALID}},
                         literal::SKIP,
                         {{2, 105.0}},
                         {{2, 108.5}},
                         {{1, 22.5}},
                         {{1, literal::INVALID}},
                         literal::SKIP,
                         literal::SKIP,
                         {{1, 105.0}}}));
}

TEST_CASE("mapped lag samples each retargeted value reference",
          "[feature:operator][feature:state][feature:map][feature:reference]"
          "[series:tsd][series:value][series:reference][scalar:i64][binding:reference-to-value]"
          "[shape:nested][transition:update]") {
    const auto lag_selected = [](wp<TS<bool>> select_first, wp<TS<i64>> first, wp<TS<i64>> second) {
        return operators::lag(operators::if_then_else(select_first, first, second));
    };

    const auto materialize =
        node([](In<TSD<i64, TS<i64>>> input, Out<TSD<i64, TS<i64>>> output) { output.copy_tick(input); });

    const auto tested = [&](wp<TSD<i64, TS<bool>>> select_first, wp<TSD<i64, TS<i64>>> first,
                            wp<TSD<i64, TS<i64>>> second) {
        return materialize(map(lag_selected, select_first, first, second));
    };

    const auto actual = run_graph(tested, {{{1, false}, {2, true}}, {{1, true}, {2, false}}, {{1, false}, {2, false}}},
                                  {{{1, 10}, {2, 200}}, {{1, 11}, {2, 201}}, {{1, 12}, {2, 202}}},
                                  {{{1, 100}, {2, 20}}, {{1, 101}, {2, 21}}, {{1, 102}, {2, 22}}});
    CHECK(actual.equals({{{1, literal::INVALID}, {2, literal::INVALID}}, {{1, 100}, {2, 200}}, {{1, 11}, {2, 21}}}));
}
