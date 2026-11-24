#include <hg/graph.hpp>
#include <hg/library.hpp>
#include <hg/map.hpp>
#include <hg/node.hpp>
#include <hg/operators.hpp>
#include <hg/reduce.hpp>
#include <hg/run_graph.hpp>
#include <hg/switch.hpp>
#include <hg/time_series/tsd/tsd_type.hpp>
#include <hg/time_series/tss/tss_type.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace hg;
using namespace hg::literals;

namespace {

const auto increment = node([](i64 value) { return value + 1; });

const auto add_values = node([](i64 left, i64 right) { return left + right; });

const auto sum_values = graph([](wp<TS<i64>> left, wp<TS<i64>> right) { return add_values(left, right); });

const auto increment_leaf_values = graph([](wp<TSD<i64, TS<i64>>> values) { return map(increment, values); });

const auto increment_middle_values = graph([](wp<TSD<i64, TSD<i64, TS<i64>>>> values) {
    return map(increment_leaf_values, values);
});

const auto sum_leaf_values = graph([](wp<TSD<i64, TS<i64>>> values) {
    return reduce(sum_values, values, "default"_n = i64{0});
});

const auto sum_middle_values = graph([](wp<TSD<i64, TSD<i64, TS<i64>>>> values) {
    return reduce(sum_values, map(sum_leaf_values, values), "default"_n = i64{0});
});

const auto copy_scalar_dictionary = node([](In<TSD<i64, TS<i64>>> input, Out<TSD<i64, TS<i64>>> output) {
    output.copy_tick(input);
});

} // namespace

TEST_CASE("three nested maps feed a reduction for each outer key",
          "[feature:map][feature:reduce][series:tsd][shape:deeply-nested][transition:update]") {
    const auto tested = [=](wp<TSD<i64, TSD<i64, TSD<i64, TS<i64>>>>> values) {
        return copy_scalar_dictionary(map(sum_middle_values, map(increment_middle_values, values)));
    };

    const auto actual = run_graph(tested,
                                  {{{1, {{10, {{1, 1}, {2, 2}}}, {20, {{1, 4}}}}},
                                    {2, {{10, {{1, 10}}}}}},
                                   {{1, {{10, {{2, literal::REMOVE}}}}}},
                                   literal::SKIP,
                                   {{2, {{10, {{1, 11}}}}}}});

    CHECK(actual.equals({{{1, 10}, {2, 11}}, {{1, 7}}, literal::SKIP, {{2, 12}}}));
}

TEST_CASE("a deep map keeps sibling leaves through same-key removal and recreation",
          "[feature:map][feature:reduce][series:tsd][shape:deeply-nested]"
          "[transition:removal][transition:addition][transition:update]") {
    const auto tested = [=](wp<TSD<i64, TSD<i64, TSD<i64, TS<i64>>>>> values) {
        return copy_scalar_dictionary(map(sum_middle_values, map(increment_middle_values, values)));
    };

    const auto actual = run_graph(tested,
                                  {{{1, {{10, {{1, 10}, {2, 20}}}, {20, {{1, 5}}}}}},
                                   {{1, {{10, {{1, literal::REMOVE}}}}}},
                                   {{1, {{10, {{1, 7}}}}}},
                                   {{1, {{20, {{1, 6}}}}}}});

    CHECK(actual.equals({{{1, 38}}, {{1, 27}}, {{1, 35}}, {{1, 36}}}));
}

TEST_CASE("removing final leaves preserves their middle dictionary and outer siblings",
          "[feature:map][series:tsd][shape:deeply-nested][transition:removal][transition:addition]") {
    const auto materialize =
        node([](In<TSD<i64, TSD<i64, TSD<i64, TS<i64>>>>> input,
                Out<TSD<i64, TSD<i64, TSD<i64, TS<i64>>>>> output) { output.copy_tick(input); });

    const auto tested = [=](wp<TSD<i64, TSD<i64, TSD<i64, TS<i64>>>>> values) {
        return materialize(map(increment_middle_values, values));
    };

    const auto actual = run_graph(tested,
                                  {{{1, {{10, {{1, 2}, {2, 3}}}}}, {2, {{20, {{1, 5}}}}}},
                                   {{1, {{10, {{1, literal::REMOVE}, {2, literal::REMOVE}}}}}},
                                   literal::SKIP,
                                   {{1, {{10, {{2, 7}}}}}}});

    CHECK(actual.equals({{{1, {{10, {{1, 3}, {2, 4}}}}}, {2, {{20, {{1, 6}}}}}},
                         {{1, {{10, {{1, literal::REMOVE}, {2, literal::REMOVE}}}}}},
                         literal::SKIP,
                         {{1, {{10, {{2, 8}}}}}}}));
}

TEST_CASE("a nested switch samples inactive dictionary changes on reentry",
          "[feature:map][feature:switch][feature:reduce][series:tsd][shape:deeply-nested]"
          "[feature:sampling][transition:update]") {
    const auto select_nested = graph([](wp<TSD<i64, TSD<i64, TS<i64>>>> first,
                                        wp<TSD<i64, TSD<i64, TS<i64>>>> second, wp<TS<bool>> choose_first) {
        return switch_(choose_first,
                       cases{case_(true, [](auto left, auto) { return left; }),
                             case_(false, [](auto, auto right) { return right; })},
                       first, second);
    });

    const auto tested = [=](wp<TSD<i64, TSD<i64, TSD<i64, TS<i64>>>>> first,
                            wp<TSD<i64, TSD<i64, TSD<i64, TS<i64>>>>> second,
                            wp<TSD<i64, TS<bool>>> gates) {
        const auto selected = map(select_nested, first, second, gates);
        return copy_scalar_dictionary(map(sum_middle_values, selected));
    };

    const auto first = ticks({{{1, {{10, {{1, 1}}}}}, {2, {{20, {{1, 2}}}}}},
                              literal::SKIP,
                              literal::SKIP,
                              {{1, {{10, {{1, 3}}}}}},
                              literal::SKIP});
    const auto second = ticks({{{1, {{10, {{1, 100}}}}}, {2, {{20, {{1, 200}}}}}},
                               {{1, {{10, {{1, 101}}}}}},
                               literal::SKIP,
                               {{1, {{10, {{1, 102}}}}}},
                               literal::SKIP});
    const auto gates = ticks({{{1, true}, {2, false}}, literal::SKIP, {{1, false}}, literal::SKIP, {{1, true}}});
    const auto actual = run_graph(tested, first, second, gates);

    CHECK(actual.equals({{{1, 1}, {2, 200}}, literal::SKIP, {{1, 101}}, {{1, 102}}, {{1, 3}}}));
}

TEST_CASE("outer map branches keep independent switch selections",
          "[feature:map][feature:switch][feature:reduce][series:tsd][shape:deeply-nested]"
          "[feature:sampling][transition:update]") {
    const auto select_nested = graph([](wp<TSD<i64, TSD<i64, TS<i64>>>> first,
                                        wp<TSD<i64, TSD<i64, TS<i64>>>> second, wp<TS<bool>> choose_first) {
        return switch_(choose_first,
                       cases{case_(true, [](auto left, auto) { return left; }),
                             case_(false, [](auto, auto right) { return right; })},
                       first, second);
    });

    const auto tested = [=](wp<TSD<i64, TSD<i64, TSD<i64, TS<i64>>>>> first,
                            wp<TSD<i64, TSD<i64, TSD<i64, TS<i64>>>>> second,
                            wp<TSD<i64, TS<bool>>> gates) {
        return copy_scalar_dictionary(map(sum_middle_values, map(select_nested, first, second, gates)));
    };

    const auto first = ticks({{{1, {{10, {{1, 1}}}}}, {2, {{20, {{1, 2}}}}}},
                              literal::SKIP,
                              {{2, {{20, {{1, 3}}}}}},
                              {{1, {{10, {{1, 4}}}}}}});
    const auto second = ticks({{{1, {{10, {{1, 10}}}}}, {2, {{20, {{1, 20}}}}}},
                               {{1, {{10, {{1, 11}}}}}},
                               literal::SKIP,
                               {{1, {{10, {{1, 12}}}}}}});
    const auto gates = ticks({{{1, true}, {2, true}}, {{1, false}}, literal::SKIP, {{2, false}}});
    const auto actual = run_graph(tested, first, second, gates);

    CHECK(actual.equals({{{1, 1}, {2, 2}}, {{1, 11}}, {{2, 3}}, {{1, 12}, {2, 20}}}));
}

TEST_CASE("removing and recreating an outer key resets only its deep map state",
          "[feature:map][series:tsd][shape:deeply-nested]"
          "[transition:removal][transition:addition][transition:update]") {
    const auto count_leaf_values = graph([](wp<TSD<i64, TS<i64>>> values) { return map(operators::count, values); });

    const auto count_middle_values = graph([=](wp<TSD<i64, TSD<i64, TS<i64>>>> values) {
        return map(count_leaf_values, values);
    });

    const auto materialize =
        node([](In<TSD<i64, TSD<i64, TSD<i64, TS<i64>>>>> input,
                Out<TSD<i64, TSD<i64, TSD<i64, TS<i64>>>>> output) { output.copy_tick(input); });

    const auto tested = [=](wp<TSD<i64, TSD<i64, TSD<i64, TS<i64>>>>> values) {
        return materialize(map(count_middle_values, values));
    };

    const auto values = ticks({{{1, {{10, {{1, 5}, {2, 6}}}, {20, {{1, 7}}}}}, {2, {{10, {{1, 8}}}}}},
                               {{1, literal::REMOVE}},
                               {{2, {{10, {{1, 9}}}}}},
                               {{1, {{10, {{1, 10}}}, {20, {{1, 11}}}}}}});
    const auto actual = run_graph(tested, values);

    CHECK(actual.equals({{{1, {{10, {{1, 1}, {2, 1}}}, {20, {{1, 1}}}}}, {2, {{10, {{1, 1}}}}}},
                         {{1, literal::REMOVE}},
                         {{2, {{10, {{1, 2}}}}}},
                         {{1, {{10, {{1, 1}}}, {20, {{1, 1}}}}}}}));
}

TEST_CASE("nested explicit-key maps survive switch changes and key-set shrink and rebuild",
          "[feature:map][feature:switch][feature:reduce][series:tss][series:tsd]"
          "[shape:deeply-nested][transition:removal][transition:addition]") {
    const auto map_inner_keys = graph([](wp<TS<i64>> key, wp<TSS<i64>> keys) {
        return map(increment, key, "__keys__"_n = keys);
    });

    const auto double_sum = graph([](wp<TSD<i64, TSD<i64, TS<i64>>>> values) {
        const auto total = sum_middle_values(values);
        return sum_values(total, total);
    });

    const auto tested = [=](wp<TSS<i64>> keys, wp<TS<i64>> selector) {
        const auto mapped = map(map_inner_keys, keys, pass_through(keys), "__key_arg__"_n = 0);
        return switch_(selector,
                       cases{case_(i64{0}, sum_middle_values), case_(i64{1}, double_sum)},
                       mapped);
    };

    const auto actual = run_graph(tested,
                                  {{0, 1}, literal::SKIP, {literal::REMOVED(0)}, {literal::REMOVED(1)}, {0}},
                                  {0, 1, 1, 0, 1});

    INFO("actual: " << actual);
    CHECK(actual.equals<i64>({6, 12, 4, 0, 2}));
}
