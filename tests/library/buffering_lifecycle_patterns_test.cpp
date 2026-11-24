#include <hg/library.hpp>
#include <hg/map.hpp>
#include <hg/nested.hpp>
#include <hg/node.hpp>
#include <hg/run_graph.hpp>
#include <hg/switch.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>

using namespace hg;
using namespace hg::literals;

TEST_CASE("mapped gates keep independent queues for each key",
          "[feature:operator][feature:map][feature:nested-graph][feature:timed-scheduling]"
          "[series:tsd][scalar:i64][shape:doubly-nested][transition:update]") {
    const auto gated =
        graph([](wp<TS<bool>> condition, wp<TS<i64>> value) { return operators::gate(condition, value); });

    const auto materialize =
        node([](In<TSD<i64, TS<i64>>> values, Out<TSD<i64, TS<i64>>> output) { output.copy_tick(values); });

    const auto tested = [&](wp<TSD<i64, TS<bool>>> condition, wp<TSD<i64, TS<i64>>> values) {
        return materialize(map(gated, condition, values));
    };

    CHECK(run_graph(tested, {{{1, false}, {2, false}}, {{1, true}}, {{2, true}}},
                    {{{1, 10}, {2, 100}}, {{1, 11}, {2, 101}}, {{1, 12}, {2, 102}}})
              .equals({{{1, literal::INVALID}, {2, literal::INVALID}},
                       {{1, 10}},
                       {{1, 11}, {2, 100}},
                       {{1, 12}, {2, 101}},
                       {{2, 102}}}));
}

TEST_CASE("a mapped gate reset clears only its queue while a sibling drains",
          "[feature:operator][feature:map][feature:nested-graph][feature:timed-scheduling]"
          "[feature:collection-change][feature:invalidation][series:tsd][scalar:i64]"
          "[shape:doubly-nested][transition:update][transition:invalidation]") {
    const auto gated = graph([](wp<TS<bool>> condition, wp<TSD<i64, TS<i64>>> value, wp<TS<bool>> reset) {
        return operators::gate(condition, value, "reset"_n = reset);
    });

    const auto materialize = node([](In<TSD<i64, TSD<i64, TS<i64>>>> values, Out<TSD<i64, TSD<i64, TS<i64>>>> output) {
        output.copy_tick(values);
    });

    const auto tested = [&](wp<TSD<i64, TS<bool>>> condition, wp<TSD<i64, TSD<i64, TS<i64>>>> values,
                            wp<TSD<i64, TS<bool>>> reset) { return materialize(map(gated, condition, values, reset)); };

    CHECK(run_graph(tested, {{{1, false}, {2, false}}, {{1, true}, {2, true}}, literal::SKIP, literal::SKIP},
                    {{{1, {{10, 1}}}, {2, {{20, 10}}}},
                     {{1, {{10, 2}}}, {2, {{20, 20}}}},
                     {{1, {{10, 3}}}, {2, literal::INVALID}},
                     {{2, {{20, 30}}}}},
                    {literal::SKIP, literal::SKIP, {{1, false}}})
              .equals({{{1, literal::INVALID}, {2, literal::INVALID}},
                       {{1, {{10, 1}}}, {2, {{20, 10}}}},
                       {{1, {{10, 3}}}, {2, {{20, 20}}}},
                       {{2, literal::INVALID}},
                       {{2, {{20, 30}}}}}));
}

TEST_CASE("removing a mapped gate branch cancels its drain before recreation",
          "[feature:operator][feature:map][feature:nested-graph][feature:timed-scheduling]"
          "[series:tsd][scalar:i64][shape:doubly-nested][transition:removal][transition:restart]") {
    const auto gated =
        graph([](wp<TS<bool>> condition, wp<TS<i64>> value) { return operators::gate(condition, value); });

    const auto materialize =
        node([](In<TSD<i64, TS<i64>>> values, Out<TSD<i64, TS<i64>>> output) { output.copy_tick(values); });

    const auto tested = [&](wp<TSD<i64, TS<bool>>> condition, wp<TSD<i64, TS<i64>>> values) {
        return materialize(map(gated, condition, values));
    };

    CHECK(run_graph(tested, {{{1, false}, {2, false}}, {{1, true}, {2, true}}, {{1, literal::REMOVE}}, {{1, true}}},
                    {{{1, 10}, {2, 20}}, {{1, 11}, {2, 21}}, {{1, literal::REMOVE}, {2, 22}}, {{1, 13}}})
              .equals({{{1, literal::INVALID}, {2, literal::INVALID}},
                       {{1, 10}, {2, 20}},
                       {{1, literal::REMOVE}, {2, 21}},
                       {{1, 13}, {2, 22}}}));
}

TEST_CASE("switching gate branches discards queued owning values from the stopped branch",
          "[feature:operator][feature:switch][feature:nested-graph][feature:timed-scheduling]"
          "[series:value][scalar:string][transition:stop][transition:restart]") {
    const auto first_gate = graph(
        [](wp<TS<bool>> condition, wp<TS<string>> first, wp<TS<string>>) { return operators::gate(condition, first); });

    const auto second_gate = graph([](wp<TS<bool>> condition, wp<TS<string>>, wp<TS<string>> second) {
        return operators::gate(condition, second);
    });

    const auto tested = [&](wp<TS<bool>> select_second, wp<TS<bool>> condition, wp<TS<string>> first,
                            wp<TS<string>> second) {
        return switch_(select_second, cases{case_(false, first_gate), case_(true, second_gate)}, condition, first,
                       second);
    };

    CHECK(run_graph(tested, {false, true, true}, {false, false, true}, {"retired queue", "unused", "unused"},
                    {"unused", "new queue", "new value"})
              .equals({literal::SKIP, literal::SKIP, "new queue", "new value"}));
}

TEST_CASE("batch timers for mapped keys expire independently",
          "[feature:operator][feature:map][feature:nested-graph][feature:timed-scheduling]"
          "[series:tsd][scalar:list][scalar:i64][shape:doubly-nested][transition:update]") {
    const auto batched = graph([](wp<TS<bool>> condition, wp<TS<i64>> value) {
        return operators::batch(condition, value, std::chrono::microseconds{2});
    });

    const auto materialize =
        node([](In<TSD<i64, TS<List<i64>>>> values, Out<TSD<i64, TS<List<i64>>>> output) { output.copy_tick(values); });

    const auto tested = [&](wp<TSD<i64, TS<bool>>> condition, wp<TSD<i64, TS<i64>>> values) {
        return materialize(map(batched, condition, values));
    };

    CHECK(run_graph(tested, {{{1, true}, {2, false}}, {{2, true}}},
                    {{{1, 1}, {2, 10}}, {{1, 2}, {2, 20}}, {{1, 3}, {2, 30}}, {{2, 31}}})
              .equals(
                  {{{1, {1}}, {2, literal::INVALID}}, {{2, {10, 20}}}, literal::SKIP, {{1, {2, 3}}}, {{2, {30, 31}}}}));
}

TEST_CASE("removing a mapped batch branch cancels its timer and preserves a sibling batch",
          "[feature:operator][feature:map][feature:nested-graph][feature:timed-scheduling]"
          "[series:tsd][scalar:list][scalar:i64][shape:doubly-nested][transition:removal]") {
    const auto batched = graph([](wp<TS<bool>> condition, wp<TS<i64>> value) {
        return operators::batch(condition, value, std::chrono::microseconds{2});
    });

    const auto materialize =
        node([](In<TSD<i64, TS<List<i64>>>> values, Out<TSD<i64, TS<List<i64>>>> output) { output.copy_tick(values); });

    const auto tested = [&](wp<TSD<i64, TS<bool>>> condition, wp<TSD<i64, TS<i64>>> values) {
        return materialize(map(batched, condition, values));
    };

    CHECK(
        run_graph(tested, {{{1, true}, {2, true}}, literal::SKIP, literal::SKIP, {{1, literal::REMOVE}}, {{1, true}}},
                  {{{1, 1}, {2, 10}}, {{1, 2}, {2, 20}}, literal::SKIP, {{1, literal::REMOVE}}, {{1, 4}}})
            .equals(
                {{{1, {1}}, {2, {10}}}, literal::SKIP, literal::SKIP, {{1, literal::REMOVE}, {2, {20}}}, {{1, {4}}}}));
}

TEST_CASE("a mapped batch reopens with its queued values while its sibling timer expires",
          "[feature:operator][feature:map][feature:nested-graph][feature:timed-scheduling]"
          "[series:tsd][scalar:list][scalar:i64][shape:doubly-nested][transition:update]") {
    const auto batched = graph([](wp<TS<bool>> condition, wp<TS<i64>> value) {
        return operators::batch(condition, value, std::chrono::microseconds{2});
    });

    const auto materialize =
        node([](In<TSD<i64, TS<List<i64>>>> values, Out<TSD<i64, TS<List<i64>>>> output) { output.copy_tick(values); });

    const auto tested = [&](wp<TSD<i64, TS<bool>>> condition, wp<TSD<i64, TS<i64>>> values) {
        return materialize(map(batched, condition, values));
    };

    CHECK(run_graph(tested, {{{1, true}, {2, true}}, {{1, false}}, {{1, false}}, {{1, true}}},
                    {{{1, 1}, {2, 10}}, {{1, 2}, {2, 11}}, {{1, 3}, {2, 12}}, {{1, 4}}})
              .equals({{{1, {1}}, {2, {10}}}, literal::SKIP, literal::SKIP, {{1, {2, 3, 4}}, {2, {11, 12}}}}));
}

TEST_CASE("a restarted nested batch discards queued values from the stopped instance",
          "[feature:operator][feature:nested-graph][feature:timed-scheduling][series:value]"
          "[scalar:list][scalar:i64][transition:stop][transition:restart]") {
    const auto batched = graph([](wp<TS<bool>> condition, wp<TS<i64>> value) {
        return operators::batch(condition, value, std::chrono::microseconds{2});
    });

    const auto tested = [&](wp<TS<bool>> run, wp<TS<bool>> condition, wp<TS<i64>> value) {
        return nested(batched, run, condition, value);
    };

    CHECK(run_graph(tested, {true, true, false, true, true}, {true, true, false, false, true}, {1, 2, 3, 4, 5})
              .equals({{1}, literal::SKIP, literal::INVALID, literal::SKIP, {4, 5}}));
}
