#include <hg/graph.hpp>
#include <hg/library.hpp>
#include <hg/map.hpp>
#include <hg/nested.hpp>
#include <hg/node.hpp>
#include <hg/operators.hpp>
#include <hg/run_graph.hpp>
#include <hg/switch.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace hg;
using namespace hg::literals;

TEST_CASE("mapped emit queues drain independently while a sibling receives new values",
          "[feature:operator][feature:map][feature:timed-scheduling][series:tsd][scalar:list]"
          "[shape:nested][transition:update]") {
    const auto emit = graph([](wp<TS<List<i64>>> values) { return operators::emit(values); });

    const auto materialize =
        node([](In<TSD<i64, TS<i64>>> values, Out<TSD<i64, TS<i64>>> output) { output.copy_tick(values); });

    const auto tested = [&](wp<TSD<i64, TS<List<i64>>>> values) { return materialize(map(emit, values)); };

    CHECK(run_graph(tested, {{{1, {1, 2, 3}}, {2, {10}}}, {{2, {20, 21}}}})
              .equals({{{1, 1}, {2, 10}}, {{1, 2}, {2, 20}}, {{1, 3}, {2, 21}}}));
}

TEST_CASE("removing a mapped key cancels its pending emits before the key is recreated",
          "[feature:operator][feature:map][feature:timed-scheduling][feature:lifecycle]"
          "[series:tsd][scalar:list][transition:stop][transition:restart][transition:removal][transition:addition]") {
    const auto emit = graph([](wp<TS<List<i64>>> values) { return operators::emit(values); });

    const auto materialize =
        node([](In<TSD<i64, TS<i64>>> values, Out<TSD<i64, TS<i64>>> output) { output.copy_tick(values); });

    const auto tested = [&](wp<TSD<i64, TS<List<i64>>>> values) { return materialize(map(emit, values)); };

    CHECK(run_graph(tested, {{{1, {1, 2, 3}}, {2, {10, 11, 12, 13}}}, {{1, literal::REMOVE}}, {{1, {9, 10}}}})
              .equals({{{1, 1}, {2, 10}}, {{1, literal::REMOVE}, {2, 11}}, {{1, 9}, {2, 12}}, {{1, 10}, {2, 13}}}));
}

TEST_CASE("switch replacement discards the old branch queue",
          "[feature:operator][feature:switch][feature:timed-scheduling][feature:lifecycle]"
          "[series:value][scalar:list][shape:nested][transition:stop][transition:restart]") {
    const auto emit = graph([](wp<TS<List<i64>>> values) { return operators::emit(values); });

    const auto tested = [&](wp<TS<bool>> select_first, wp<TS<List<i64>>> values) {
        return switch_(select_first, cases{case_(true, emit), case_(false, emit)}, values);
    };

    CHECK(
        run_graph(tested, {true, false, false}, {{1, 2, 3}, {10, 11, 12}, literal::SKIP}).equals<i64>({1, 10, 11, 12}));
}

TEST_CASE("a nested emitter keeps queued snapshots when its selected source changes",
          "[feature:operator][feature:switch][feature:nested-graph][feature:timed-scheduling]"
          "[series:value][scalar:list][shape:doubly-nested][transition:update]") {
    const auto emit_selected = graph([](wp<TS<bool>> select_first, wp<TS<List<i64>>> first, wp<TS<List<i64>>> second) {
        const auto selected = switch_(select_first,
                                      cases{case_(true, [](auto left, auto) { return left; }),
                                            case_(false, [](auto, auto right) { return right; })},
                                      first, second);
        return operators::emit(selected);
    });

    const auto tested = [&](wp<TS<bool>> run, wp<TS<bool>> select_first, wp<TS<List<i64>>> first,
                            wp<TS<List<i64>>> second) {
        return nested(emit_selected, run, select_first, first, second);
    };

    CHECK(run_graph(tested, {true, true, true, true, true}, {true, false, false, false, false},
                    {{1, 2}, {100, 200}, literal::SKIP, literal::SKIP, literal::SKIP},
                    {{10, 20}, literal::SKIP, {30}, literal::SKIP, literal::SKIP})
              .equals<i64>({1, 2, 10, 20, 30}));
}

TEST_CASE("mapped emit drains queued values across source invalidation and revalidation",
          "[feature:operator][feature:map][feature:timed-scheduling][feature:validity]"
          "[series:tsd][scalar:list][transition:invalidation][transition:revalidation][transition:update]") {
    const auto emit = graph([](wp<TS<List<i64>>> values) { return operators::emit(values); });

    const auto materialize =
        node([](In<TSD<i64, TS<i64>>> values, Out<TSD<i64, TS<i64>>> output) { output.copy_tick(values); });

    const auto tested = [&](wp<TSD<i64, TS<List<i64>>>> values) { return materialize(map(emit, values)); };

    CHECK(run_graph(tested, {{{1, {1, 2, 3}}}, {{1, literal::INVALID}}, {{1, {9, 10}}}})
              .equals({{{1, 1}}, {{1, 2}}, {{1, 3}}, {{1, 9}}, {{1, 10}}}));
}

TEST_CASE("a restarted nested emitter samples list changes made while stopped",
          "[feature:operator][feature:nested-graph][feature:timed-scheduling][feature:lifecycle]"
          "[series:value][scalar:list][transition:stop][transition:restart]") {
    const auto emit = graph([](wp<TS<List<i64>>> values) { return operators::emit(values); });

    const auto tested = [&](wp<TS<bool>> run, wp<TS<List<i64>>> values) { return nested(emit, run, values); };

    CHECK(run_graph(tested, {true, false, true, true}, {{1, 2, 3}, {9, 10}, literal::SKIP, literal::SKIP})
              .equals({1, literal::INVALID, 9, 10}));
}

TEST_CASE("mapped emit queues modified fixed-list fields independently",
          "[feature:operator][feature:map][feature:timed-scheduling][series:tsd][series:fixed-tsl]"
          "[shape:nested][transition:update]") {
    const auto emit_fields = graph([](wp<TSL<TS<i64>, 2>> values) { return operators::emit(values); });

    const auto materialize =
        node([](In<TSD<i64, TS<i64>>> values, Out<TSD<i64, TS<i64>>> output) { output.copy_tick(values); });

    const auto tested = [&](wp<TSD<i64, TSL<TS<i64>, 2>>> values) { return materialize(map(emit_fields, values)); };

    CHECK(run_graph(tested, {{{1, {{0, 1}, {1, 10}}}, {2, {{0, 5}, {1, 50}}}}, {{1, {{0, 2}}}, {2, {{1, 60}}}}})
              .equals({{{1, 1}, {2, 5}}, {{1, 10}, {2, 50}}, {{1, 2}, {2, 60}}}));
}
