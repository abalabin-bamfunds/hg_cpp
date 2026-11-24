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

TEST_CASE("mapped running sums reset one key while its sibling continues",
          "[feature:map][feature:operator][series:tsd][series:value][scalar:i64]"
          "[shape:nested][transition:update][transition:invalidation]") {
    const auto sum =
        graph([](wp<TS<i64>> value, wp<TS<bool>> reset) { return operators::sums(value, "reset"_n = reset); });

    const auto copy_sums =
        node([](In<TSD<i64, TS<i64>>> input, Out<TSD<i64, TS<i64>>> output) { output.copy_tick(input); });

    const auto tested = [&](wp<TSD<i64, TS<i64>>> values, wp<TSD<i64, TS<bool>>> resets) {
        return copy_sums(map(sum, values, resets));
    };

    CHECK(run_graph(tested, {{{1, 1}, {2, 10}}, {{1, 2}, {2, 1}}, {{1, 3}, {2, 1}}, {{2, 1}}, {{1, 4}, {2, 1}}},
                    {literal::SKIP, literal::SKIP, {{1, false}}, {{1, true}}, literal::SKIP})
              .equals({{{1, 1}, {2, 10}},
                       {{1, 3}, {2, 11}},
                       {{1, 3}, {2, 12}},
                       {{1, literal::INVALID}, {2, 13}},
                       {{1, 4}, {2, 14}}}));
}

TEST_CASE("mapped collectors clear one key before collecting simultaneous data",
          "[feature:map][feature:collection-change][series:tsd][series:value]"
          "[scalar:list][shape:nested][transition:update]") {
    const auto collect_values = graph([](wp<TS<i64>> value, wp<TS<bool>> reset) {
        return operators::collect[type<TS<List<i64>>>](value, "reset"_n = reset);
    });

    const auto copy_lists =
        node([](In<TSD<i64, TS<List<i64>>>> input, Out<TSD<i64, TS<List<i64>>>> output) { output.copy_tick(input); });

    const auto tested = [&](wp<TSD<i64, TS<i64>>> values, wp<TSD<i64, TS<bool>>> resets) {
        return copy_lists(map(collect_values, values, resets));
    };

    CHECK(run_graph(tested, {{{1, 1}, {2, 10}}, {{1, 2}, {2, 11}}, {{1, 3}, {2, 12}}, {{2, 13}}, {{1, 4}}, {{1, 5}}},
                    {literal::SKIP, literal::SKIP, {{1, false}}, {{1, true}}, literal::SKIP, {{1, literal::INVALID}}})
              .equals({{{1, {1}}, {2, {10}}},
                       {{1, {1, 2}}, {2, {10, 11}}},
                       {{1, {3}}, {2, {10, 11, 12}}},
                       {{1, {}}, {2, {10, 11, 12, 13}}},
                       {{1, {4}}},
                       {{1, {4, 5}}}}));
}

TEST_CASE("mapped running sums restart when an invalid value returns",
          "[feature:map][feature:operator][feature:invalidation][series:tsd][series:value]"
          "[shape:nested][transition:invalidation][transition:revalidation]") {
    const auto sum = graph([](wp<TS<i64>> value) { return operators::sums(value); });

    const auto copy_sums =
        node([](In<TSD<i64, TS<i64>>> input, Out<TSD<i64, TS<i64>>> output) { output.copy_tick(input); });

    const auto tested = [&](wp<TSD<i64, TS<i64>>> values) { return copy_sums(map(sum, values)); };

    CHECK(run_graph(tested, {{{1, 2}, {2, 10}}, {{1, 3}, {2, 1}}, {{1, literal::INVALID}}, {{1, 5}, {2, 1}}})
              .equals({{{1, 2}, {2, 10}}, {{1, 5}, {2, 11}}, {{1, literal::INVALID}}, {{1, 5}, {2, 12}}}));
}

TEST_CASE("mapped collectors preserve history across source invalidation",
          "[feature:map][feature:collection-change][feature:invalidation][series:tsd][series:value]"
          "[scalar:list][shape:nested][transition:invalidation][transition:revalidation]") {
    const auto collect_values = graph([](wp<TS<i64>> value) { return operators::collect[type<TS<List<i64>>>](value); });

    const auto copy_lists =
        node([](In<TSD<i64, TS<List<i64>>>> input, Out<TSD<i64, TS<List<i64>>>> output) { output.copy_tick(input); });

    const auto tested = [&](wp<TSD<i64, TS<i64>>> values) { return copy_lists(map(collect_values, values)); };

    CHECK(run_graph(tested, {{{1, 2}, {2, 10}}, {{1, 3}, {2, 1}}, {{1, literal::INVALID}}, {{1, 5}, {2, 1}}})
              .equals({{{1, {2}}, {2, {10}}},
                       {{1, {2, 3}}, {2, {10, 1}}},
                       literal::SKIP,
                       {{1, {2, 3, 5}}, {2, {10, 1, 1}}}}));
}

TEST_CASE("mapped running sums start fresh when a removed key is recreated",
          "[feature:map][feature:operator][series:tsd][series:value][scalar:i64]"
          "[shape:nested][transition:removal][transition:addition]") {
    const auto sum = graph([](wp<TS<i64>> value) { return operators::sums(value); });

    const auto copy_sums =
        node([](In<TSD<i64, TS<i64>>> input, Out<TSD<i64, TS<i64>>> output) { output.copy_tick(input); });

    const auto tested = [&](wp<TSD<i64, TS<i64>>> values) { return copy_sums(map(sum, values)); };

    CHECK(run_graph(tested, {{{1, 2}, {2, 10}}, {{1, 3}, {2, 1}}, {{1, literal::REMOVE}}, {{1, 5}, {2, 1}}})
              .equals({{{1, 2}, {2, 10}}, {{1, 5}, {2, 11}}, {{1, literal::REMOVE}}, {{1, 5}, {2, 12}}}));
}

TEST_CASE("switching mapped running sums creates fresh state for each selected branch",
          "[feature:map][feature:switch][feature:operator][series:tsd][series:value]"
          "[scalar:i64][shape:doubly-nested][transition:update][transition:restart]") {
    const auto sum = graph([](wp<TS<i64>> value) { return operators::sums(value); });

    const auto select_sum = graph([&](wp<TS<bool>> select_first, wp<TS<i64>> first, wp<TS<i64>> second) {
        return switch_(select_first,
                       cases{case_(true, [&](auto value, auto) { return sum(value); }),
                             case_(false, [&](auto, auto value) { return sum(value); })},
                       first, second);
    });

    const auto copy_sums =
        node([](In<TSD<i64, TS<i64>>> input, Out<TSD<i64, TS<i64>>> output) { output.copy_tick(input); });

    const auto tested = [&](wp<TSD<i64, TS<bool>>> selection, wp<TSD<i64, TS<i64>>> first,
                            wp<TSD<i64, TS<i64>>> second) {
        return copy_sums(map(select_sum, selection, first, second));
    };

    CHECK(run_graph(tested, {{{1, true}}, {{1, false}}, literal::SKIP, {{1, true}}},
                    {{{1, 2}}, {{1, 3}}, literal::SKIP, {{1, 5}}}, {{{1, 10}}, {{1, 1}}, {{1, 2}}, literal::SKIP})
              .equals({{{1, 2}}, {{1, 1}}, {{1, 3}}, {{1, 5}}}));
}
