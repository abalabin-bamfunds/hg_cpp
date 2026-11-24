#include <hg/graph.hpp>
#include <hg/library.hpp>
#include <hg/map.hpp>
#include <hg/nested.hpp>
#include <hg/node.hpp>
#include <hg/operators.hpp>
#include <hg/run_graph.hpp>
#include <hg/switch.hpp>
#include <hg/time_series/tsl/tsl.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace hg;
using namespace hg::literals;

TEST_CASE("a named TSS union applies same-cycle membership moves across three inputs",
          "[feature:operator][series:tss][scalar:i64][transition:first-tick]"
          "[transition:update][transition:addition][transition:removal]") {
    const auto union_sets = [](wp<TSS<i64>> first, wp<TSS<i64>> middle, wp<TSS<i64>> last) {
        return operators::union_("values"_n = tsl(first, middle, last));
    };

    CHECK(run_graph(union_sets, {{1, 2}, {literal::REMOVED(1), 5}, literal::SKIP},
                    {{2, 3}, {literal::REMOVED(2), 6}, literal::SKIP}, {{3, 4}, {literal::REMOVED(3)}, literal::SKIP})
              .equals({{1, 2, 3, 4}, {literal::REMOVED(1), 5, 6}, literal::SKIP}));
}

TEST_CASE("a named TSS union accepts a free fixed list through a nested boundary",
          "[feature:operator][feature:nested-graph][series:fixed-tsl][series:tss][shape:nested]") {
    const auto union_values = graph([](wp<TSL<TSS<i64>, 3>> values) {
        return operators::union_("values"_n = values);
    });

    const auto tested = [&](wp<TS<bool>> run, wp<TSS<i64>> first, wp<TSS<i64>> middle, wp<TSS<i64>> last) {
        return nested(union_values, run, tsl(first, middle, last));
    };

    CHECK(run_graph(tested, {true, false, true, true, true},
                    {{1, 2}, {literal::REMOVED(1), 5}, literal::SKIP, {7}, literal::SKIP},
                    {{2, 3}, {literal::REMOVED(2), 6}, literal::SKIP, literal::SKIP, literal::SKIP},
                    {{3, 4}, {literal::REMOVED(3)}, literal::SKIP, literal::SKIP, literal::SKIP})
              .equals({{1, 2, 3, 4}, literal::INVALID, {2, 3, 4, 5, 6}, {7}, literal::SKIP}));
}

TEST_CASE("a named TSD union follows a switched reference and selected target updates",
          "[feature:operator][feature:switch][feature:reference]"
          "[series:tsd][series:reference][scalar:i64][binding:reference-to-value][shape:nested]"
          "[transition:first-tick][transition:update][transition:removal][transition:addition]") {
    const auto materialize =
        node([](In<TSD<i64, TS<i64>>> input, Out<TSD<i64, TS<i64>>> output) { output.copy_tick(input); });

    const auto tested = [&](wp<TS<bool>> select_first, wp<TSD<i64, TS<i64>>> first, wp<TSD<i64, TS<i64>>> second,
                            wp<TSD<i64, TS<i64>>> third, wp<TSD<i64, TS<i64>>> fourth) {
        const auto selected = switch_(select_first,
                                      cases{case_(true, [](auto value, auto) { return value; }),
                                            case_(false, [](auto, auto value) { return value; })},
                                      first, second);
        return materialize(operators::union_(selected, third, fourth));
    };

    CHECK(run_graph(tested, ticks({true, false, false}), ticks({{{1, 10}}, {{1, 11}}, literal::SKIP}),
                    ticks({{{2, 20}}, {{2, 21}}, {{2, 22}}}), ticks({{{3, 30}}, literal::SKIP, literal::SKIP}),
                    ticks({{{4, 40}}, literal::SKIP, literal::SKIP}))
              .equals({{{1, 10}, {3, 30}, {4, 40}}, {{1, literal::REMOVE}, {2, 21}}, {{2, 22}}}));
}

TEST_CASE("mapped named symmetric difference keeps independent nested set values",
          "[feature:operator][feature:map][series:tsd][series:tss][scalar:i64][shape:nested]"
          "[transition:first-tick][transition:update][transition:addition][transition:removal]") {
    const auto symmetric_difference = [](wp<TSS<i64>> first, wp<TSS<i64>> middle, wp<TSS<i64>> last) {
        return operators::symmetric_difference("values"_n = tsl(first, middle, last));
    };

    const auto materialize =
        node([](In<TSD<string, TSS<i64>>> input, Out<TSD<string, TSS<i64>>> output) { output.copy_tick(input); });

    const auto tested = [&](wp<TSD<string, TSS<i64>>> first, wp<TSD<string, TSS<i64>>> middle,
                            wp<TSD<string, TSS<i64>>> last) {
        return materialize(map(symmetric_difference, first, middle, last));
    };

    CHECK(run_graph(tested,
                    {{{"alpha", {1, 2}}, {"beta", {10, 20}}},
                     {{"alpha", {literal::REMOVED(1), 5}}, {"beta", {literal::REMOVED(10)}}}},
                    {{{"alpha", {2, 3}}, {"beta", {20, 30}}},
                     {{"alpha", {literal::REMOVED(2), 6}}, {"beta", {literal::REMOVED(20), 31}}}},
                    {{{"alpha", {3, 4}}, {"beta", {1, 30}}},
                     {{"alpha", {literal::REMOVED(3), 7}}, {"beta", {literal::REMOVED(30), 32}}}})
              .equals({{{"alpha", {1, 4}}, {"beta", {1, 10}}},
                       {{"alpha", {literal::REMOVED(1), 2, 3, 5, 6, 7}},
                        {"beta", {literal::REMOVED(10), 20, 30, 31, 32}}}}));
}

TEST_CASE("mapped named difference applies to each nested set value",
          "[feature:operator][feature:map][series:tsd][series:tss][scalar:i64][shape:nested]"
          "[transition:first-tick][transition:update][transition:addition][transition:removal]") {
    const auto difference = [](wp<TSS<i64>> first, wp<TSS<i64>> second) {
        return operators::difference("values"_n = tsl(first, second));
    };

    const auto materialize =
        node([](In<TSD<string, TSS<i64>>> input, Out<TSD<string, TSS<i64>>> output) { output.copy_tick(input); });

    const auto tested = [&](wp<TSD<string, TSS<i64>>> first, wp<TSD<string, TSS<i64>>> second) {
        return materialize(map(difference, first, second));
    };

    CHECK(run_graph(tested,
                    {{{"red", {1, 2, 3}}, {"blue", {10, 11}}},
                     {{"red", {literal::REMOVED(1), 4}}, {"blue", {literal::REMOVED(10), 13}}}},
                    {{{"red", {2, 3}}, {"blue", {11, 12}}},
                     {{"red", {literal::REMOVED(3), 5}}, {"blue", {literal::REMOVED(11), 14}}}})
              .equals({{{"red", {1}}, {"blue", {10}}},
                       {{"red", {literal::REMOVED(1), 3, 4}}, {"blue", {literal::REMOVED(10), 11, 13}}}}));
}

TEST_CASE("named TSD intersection uses outer keys around nested dictionaries",
          "[feature:operator][feature:nested-graph][series:tsd][series:tss][scalar:i64][shape:nested]"
          "[transition:first-tick][transition:removal][transition:addition]") {
    const auto common_keys =
        graph([](wp<TSD<i64, TSD<string, TS<i64>>>> first, wp<TSD<i64, TSD<string, TS<i64>>>> middle,
                 wp<TSD<i64, TSD<string, TS<i64>>>> last) {
            return operators::keys_(operators::intersection(first, middle, last));
        });

    const auto tested = [&](wp<TS<bool>> run, wp<TSD<i64, TSD<string, TS<i64>>>> first,
                            wp<TSD<i64, TSD<string, TS<i64>>>> middle, wp<TSD<i64, TSD<string, TS<i64>>>> last) {
        return nested(common_keys, run, first, middle, last);
    };

    CHECK(run_graph(tested, {true, true, true},
                    {{{1, {{"a", 10}}}, {2, {{"b", 20}}}}, {{1, literal::REMOVE}}, {{1, {{"x", 15}}}}},
                    {{{1, {{"a", 100}}}, {3, {{"c", 30}}}}, literal::SKIP, literal::SKIP},
                    {{{1, {{"a", 1000}}}, {2, {{"b", 200}}}}, literal::SKIP, literal::SKIP})
              .equals({{1}, {literal::REMOVED(1)}, {1}}));
}

TEST_CASE("optional named union treats an invalid nested input as empty",
          "[feature:operator][feature:nested-graph][feature:invalidation][series:tss]"
          "[scalar:i64][validity:optional][shape:nested]"
          "[transition:first-tick][transition:invalidation][transition:revalidation]") {
    const auto union_values = graph([](wp<TSS<i64>> first, wp<TSS<i64>> middle, wp<TSS<i64>> last) {
        return operators::union_(opt(first), middle, last);
    });

    const auto tested = [&](wp<TS<bool>> run, wp<TSS<i64>> first, wp<TSS<i64>> middle, wp<TSS<i64>> last) {
        return nested(union_values, run, first, middle, last);
    };

    CHECK(run_graph(tested, {true, true, true}, {{1}, literal::INVALID, {4}},
                    {{2}, literal::SKIP, {literal::REMOVED(2), 5}}, {{3}, literal::SKIP, literal::SKIP})
              .equals({{1, 2, 3}, {literal::REMOVED(1)}, {literal::REMOVED(2), 4, 5}}));
}

TEST_CASE("required named intersection invalidates and revalidates through a reference",
          "[feature:operator][feature:reference][feature:invalidation][series:tss][series:reference]"
          "[scalar:i64][binding:reference-to-value][validity:required][shape:nested]"
          "[transition:first-tick][transition:invalidation][transition:revalidation]") {
    const auto intersect = [](wp<TS<bool>> select_first, wp<TSS<i64>> first, wp<TSS<i64>> second, wp<TSS<i64>> common_a,
                              wp<TSS<i64>> common_b) {
        const auto selected = operators::if_then_else(select_first, first, second);
        return operators::intersection(selected, common_a, common_b);
    };

    CHECK(run_graph(intersect, ticks({true, false, false, false}),
                    ticks({{1, 2}, literal::SKIP, literal::SKIP, literal::SKIP}),
                    ticks({literal::INVALID, literal::SKIP, literal::SKIP, {2, 3}}),
                    ticks({{2, 3}, literal::SKIP, literal::SKIP, literal::SKIP}),
                    ticks({{2, 4}, literal::SKIP, literal::SKIP, literal::SKIP}))
              .equals({{2}, literal::INVALID, literal::SKIP, {2}}));
}
