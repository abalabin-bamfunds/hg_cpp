#include <hg/graph.hpp>
#include <hg/library.hpp>
#include <hg/map.hpp>
#include <hg/node.hpp>
#include <hg/operators.hpp>
#include <hg/reduce.hpp>
#include <hg/run_graph.hpp>
#include <hg/switch.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace hg;
using namespace hg::literals;

TEST_CASE("partition followed by collapse keeps key moves and value updates together",
          "[feature:operator][feature:reference][series:tsd][scalar:tuple][shape:nested]"
          "[transition:update][transition:removal]") {
    const auto materialize = node([](In<TSD<Tuple<string, i64>, TS<i64>>> input,
                                     Out<TSD<Tuple<string, i64>, TS<i64>>> output) { output.copy_tick(input); });

    const auto tested = [&](wp<TSD<i64, TS<i64>>> values, wp<TSD<i64, TS<string>>> groups) {
        return materialize(operators::collapse_keys(operators::partition(values, groups)));
    };

    CHECK(run_graph(tested, {{{1, 10}, {2, 20}}, {{1, 11}}, {{2, literal::REMOVE}}},
                    {{{1, "a"}, {2, "b"}}, {{1, "b"}, {2, "a"}}, literal::SKIP})
              .equals({{{{"a", 1}, 10}, {{"b", 2}, 20}},
                       {{{"a", 1}, literal::REMOVE}, {{"b", 2}, literal::REMOVE}, {{"b", 1}, 11}, {{"a", 2}, 20}},
                       {{{"a", 2}, literal::REMOVE}}}));
}

TEST_CASE("uncollapse followed by flip transposes grouped tuple keys",
          "[feature:operator][feature:reference][series:tsd][shape:nested]"
          "[transition:update][transition:removal]") {
    const auto materialize = node([](In<TSD<i64, TSD<string, TS<i64>>>> input,
                                     Out<TSD<i64, TSD<string, TS<i64>>>> output) { output.copy_tick(input); });

    const auto tested = [&](wp<TSD<Tuple<string, i64>, TS<i64>>> values) {
        return materialize(operators::flip_keys(operators::uncollapse_keys(values)));
    };

    CHECK(run_graph(tested, {{{{"east", 1}, 10}, {{"west", 1}, 20}, {{"east", 2}, 30}},
                             {{{"east", 1}, literal::REMOVE}, {{"west", 1}, 21}, {{"west", 2}, 40}},
                             {{{"west", 1}, literal::REMOVE}, {{"west", 2}, literal::REMOVE}}})
              .equals({{{1, {{"east", 10}, {"west", 20}}}, {2, {{"east", 30}}}},
                       {{1, {{"east", literal::REMOVE}, {"west", 21}}}, {2, {{"west", 40}}}},
                       {{1, literal::REMOVE}, {2, {{"west", literal::REMOVE}}}}}));
}

TEST_CASE("unpartition invalidates and restores one nested group while its sibling stays live",
          "[feature:operator][feature:reference][series:tsd][shape:nested]"
          "[transition:invalidation][transition:revalidation][transition:removal]") {
    const auto materialize = node([](In<TSD<string, TSD<i64, TS<i64>>>> input,
                                     Out<TSD<string, TSD<i64, TS<i64>>>> output) { output.copy_tick(input); });

    const auto tested = [&](wp<TSD<string, TSD<string, TSD<i64, TS<i64>>>>> groups) {
        return materialize(operators::unpartition(groups));
    };

    CHECK(run_graph(tested, {{{"A", {{"north", {{1, 10}}}}}, {"B", {{"south", {{2, 20}}}}}},
                             {{"A", literal::INVALID}},
                             {{"B", {{"south", {{2, 21}}}}}},
                             {{"A", {{"east", {{3, 30}}}}}},
                             {{"A", literal::REMOVE}}})
              .equals({{{"north", {{1, 10}}}, {"south", {{2, 20}}}},
                       {{"north", literal::REMOVE}},
                       {{"south", {{2, 21}}}},
                       {{"east", {{3, 30}}}},
                       {{"east", literal::REMOVE}}}));
}

TEST_CASE("partition uses mapped keys while its child values become valid later",
          "[feature:map][feature:reduce][feature:operator][feature:timed-scheduling]"
          "[series:tsd][shape:nested][transition:addition]") {
    const auto delay =
        graph([](wp<TS<i64>> value) -> wp<TS<i64>> { return operators::delay(value, timedelta_t{1}).as<TS<i64>>(); });

    const auto add = node([](i64 left, i64 right) { return left + right; });

    const auto add_graph = graph("name"_n = "add_late_partition_values",
                                 [&](wp<TS<i64>> left, wp<TS<i64>> right) { return add(left, right); });

    const auto sum_group = graph("name"_n = "sum_late_partition_group",
                                 [&](wp<TSD<string, TS<i64>>> values) { return reduce(add_graph, values); });

    const auto materialize =
        node([](In<TSD<string, TS<i64>>> input, Out<TSD<string, TS<i64>>> output) { output.copy_tick(input); });

    const auto key_set =
        node([](In<TSD<string, TS<i64>>> input, Out<TSS<string>> output) { output.copy_tick(input.key_set()); });

    const auto tested = [&](wp<TSD<string, TS<i64>>> values) {
        const auto delayed = map(delay, values);
        const auto groups = map([](auto key) { return key; }, "__keys__"_n = key_set(delayed), "__key_arg__"_n = 0);
        return materialize(map(sum_group, operators::partition(delayed, groups), "__valid_items__"_n = true));
    };

    const auto actual = run_graph(tested, {{{"a", 10}}, {{"b", 20}}, literal::SKIP, literal::SKIP});
    CHECK(actual.equals({literal::SKIP, {{"a", 10}}, {{"b", 20}}, literal::SKIP}));
}

TEST_CASE("collapse follows a switched dictionary and samples the held target on reentry",
          "[feature:operator][feature:switch][feature:reference][series:tsd][shape:nested]"
          "[transition:update]") {
    const auto select = graph("name"_n = "select_nested_dictionary_for_collapse",
                              [](wp<TS<bool>> use_first, wp<TSD<string, TSD<i64, TS<i64>>>> first,
                                 wp<TSD<string, TSD<i64, TS<i64>>>> second) {
                                  return switch_(use_first,
                                                 cases{case_(true, [](auto left, auto) { return left; }),
                                                       case_(false, [](auto, auto right) { return right; })},
                                                 first, second);
                              });

    const auto materialize = node([](In<TSD<Tuple<string, i64>, TS<i64>>> input,
                                     Out<TSD<Tuple<string, i64>, TS<i64>>> output) { output.copy_tick(input); });

    const auto tested = [&](wp<TS<bool>> use_first, wp<TSD<string, TSD<i64, TS<i64>>>> first,
                            wp<TSD<string, TSD<i64, TS<i64>>>> second) {
        return materialize(operators::collapse_keys(select(use_first, first, second)));
    };

    const auto actual = run_graph(tested, {true, false, false, true},
                                  {{{"g", {{1, 10}, {2, 20}}}}, literal::SKIP, literal::SKIP, literal::SKIP},
                                  {{{"g", {{1, 10}, {2, 20}}}}, {{"g", {{1, 11}}}}, literal::SKIP, literal::SKIP});
    CHECK(actual.equals({{{{"g", 1}, 10}, {{"g", 2}, 20}},
                         {{{"g", 1}, 11}, {{"g", 2}, 20}},
                         literal::SKIP,
                         {{{"g", 1}, 10}, {{"g", 2}, 20}}}));
}
