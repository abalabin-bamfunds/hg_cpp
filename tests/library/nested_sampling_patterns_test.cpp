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

TEST_CASE("sample reads a switched dictionary only when its signal ticks",
          "[feature:sampling][feature:switch][series:tsd][series:reference]"
          "[shape:nested][activity:passive][transition:update]") {
    const auto selected_values =
        graph([](wp<TS<bool>> select_first, wp<TSD<i64, TS<i64>>> first, wp<TSD<i64, TS<i64>>> second) {
            return switch_(select_first,
                           cases{case_(true, [](auto left, auto) { return left; }),
                                 case_(false, [](auto, auto right) { return right; })},
                           first, second);
        });

    const auto tested = [&](wp<TS<i64>> signal, wp<TS<bool>> select_first, wp<TSD<i64, TS<i64>>> first,
                            wp<TSD<i64, TS<i64>>> second) {
        return operators::sample(signal, selected_values(select_first, first, second));
    };

    CHECK(run_graph(tested, {0, literal::SKIP, 1, literal::SKIP, 2}, {true, false, false, true, true},
                    {{{1, 10}, {2, 20}}, literal::SKIP, literal::SKIP, {{1, 11}, {2, literal::REMOVE}}, literal::SKIP},
                    {{{1, 100}}, {{2, 200}}, {{1, literal::REMOVE}, {3, 300}}, literal::SKIP, literal::SKIP})
              .equals({{{1, 10}, {2, 20}},
                       literal::SKIP,
                       {{1, literal::REMOVE}, {2, 200}, {3, 300}},
                       literal::SKIP,
                       {{1, 11}, {2, literal::REMOVE}, {3, literal::REMOVE}}}));
}

TEST_CASE("filter reconciles a switched dictionary after both sources change while closed",
          "[feature:operator][feature:switch][series:tsd][series:reference]"
          "[validity:optional][shape:nested][transition:removal][transition:update]") {
    const auto selected_values =
        graph([](wp<TS<bool>> select_first, wp<TSD<i64, TS<i64>>> first, wp<TSD<i64, TS<i64>>> second) {
            return switch_(select_first,
                           cases{case_(true, [](auto left, auto) { return left; }),
                                 case_(false, [](auto, auto right) { return right; })},
                           first, second);
        });

    const auto tested = [&](wp<TS<bool>> open, wp<TS<bool>> select_first, wp<TSD<i64, TS<i64>>> first,
                            wp<TSD<i64, TS<i64>>> second) {
        return operators::filter_(open, selected_values(select_first, first, second));
    };

    CHECK(
        run_graph(tested, {true, false, false, true, true}, {true, false, false, false, false},
                  {{{1, 10}, {2, 20}}, literal::SKIP, literal::SKIP, literal::SKIP, literal::SKIP},
                  {{{1, 100}, {2, 200}}, literal::SKIP, {{2, literal::REMOVE}, {3, 300}}, literal::SKIP, literal::SKIP})
            .equals({{{1, 10}, {2, 20}},
                     literal::SKIP,
                     literal::SKIP,
                     {{1, 100}, {2, literal::REMOVE}, {3, 300}},
                     literal::SKIP}));
}

TEST_CASE("mapped filters reconcile each nested dictionary independently when they reopen",
          "[feature:operator][feature:map][series:tsd][shape:doubly-nested]"
          "[validity:optional][transition:removal][transition:update]") {
    const auto filter_branch =
        graph([](wp<TS<bool>> open, wp<TSD<string, TS<i64>>> values) { return operators::filter_(open, values); });

    const auto capture = node([](In<TSD<i64, TSD<string, TS<i64>>>> input, Out<TSD<i64, TSD<string, TS<i64>>>> output) {
        output.copy_tick(input);
    });

    const auto tested = [&](wp<TSD<i64, TS<bool>>> open, wp<TSD<i64, TSD<string, TS<i64>>>> values) {
        return capture(map(filter_branch, open, values));
    };

    CHECK(run_graph(tested, {{{1, true}, {2, true}}, {{1, false}}, {{1, true}}},
                    {{{1, {{"a", 10}, {"b", 20}}}, {2, {{"x", 5}}}},
                     {{1, {{"a", 11}, {"b", literal::REMOVE}, {"c", 30}}}, {2, {{"x", 6}}}},
                     {{1, {{"a", 12}, {"c", literal::REMOVE}, {"d", 40}}}}})
              .equals({{{1, {{"a", 10}, {"b", 20}}}, {2, {{"x", 5}}}},
                       {{2, {{"x", 6}}}},
                       {{1, {{"a", 12}, {"b", literal::REMOVE}, {"d", 40}}}}}));
}

TEST_CASE("mapped samples preserve invalid nested dictionaries until a signal sees empty",
          "[feature:sampling][feature:validity][feature:map][series:tsd][activity:passive]"
          "[shape:doubly-nested][transition:invalidation][transition:revalidation][transition:removal]") {
    const auto sample_branch =
        graph([](wp<TS<bool>> signal, wp<TSD<i64, TS<i64>>> values) { return operators::sample(signal, values); });

    const auto capture = node([](In<TSD<i64, TSD<i64, TS<i64>>>> input, Out<TSD<i64, TSD<i64, TS<i64>>>> output) {
        output.copy_tick(input);
    });

    const auto tested = [&](wp<TSD<i64, TS<bool>>> signals, wp<TSD<i64, TSD<i64, TS<i64>>>> values) {
        return capture(map(sample_branch, signals, values));
    };

    CHECK(run_graph(tested, {{{1, true}, {2, true}}, {{1, false}}, {{1, true}}},
                    {{{1, {{1, 10}}}, {2, {{2, 20}}}}, {{1, literal::INVALID}}, {{1, {}}}})
              .equals({{{1, {{1, 10}}}, {2, {{2, 20}}}}, literal::SKIP, {{1, {{1, literal::REMOVE}}}}}));
}

TEST_CASE("filter reconciles switched set membership after the set changes while closed",
          "[feature:operator][feature:switch][series:tss][series:reference]"
          "[validity:optional][shape:nested][transition:addition][transition:removal]") {
    const auto selected_values = graph([](wp<TS<bool>> select_first, wp<TSS<i64>> first, wp<TSS<i64>> second) {
        return switch_(select_first,
                       cases{case_(true, [](auto left, auto) { return left; }),
                             case_(false, [](auto, auto right) { return right; })},
                       first, second);
    });

    const auto tested = [&](wp<TS<bool>> open, wp<TS<bool>> select_first, wp<TSS<i64>> first, wp<TSS<i64>> second) {
        return operators::filter_(open, selected_values(select_first, first, second));
    };

    CHECK(run_graph(tested, {true, false, false, true}, {true, false, false, false},
                    {{1, 2}, literal::SKIP, literal::SKIP, literal::SKIP},
                    {{2, 3}, literal::SKIP, {literal::REMOVED(2), 4}, literal::SKIP})
              .equals({{1, 2}, literal::SKIP, literal::SKIP, {literal::REMOVED(1), literal::REMOVED(2), 3, 4}}));
}

TEST_CASE("a restarted nested sampler holds fixed-list items until its signal ticks",
          "[feature:sampling][feature:nested-graph][series:fixed-tsl][activity:passive]"
          "[transition:stop][transition:restart][transition:invalidation][transition:revalidation]") {
    const auto sample_values =
        graph([](wp<TS<bool>> signal, wp<TSL<TS<i64>, 2>> values) { return operators::sample(signal, values); });

    const auto tested = [&](wp<TS<bool>> run, wp<TS<bool>> signal, wp<TS<i64>> left, wp<TS<i64>> right) {
        return nested(sample_values, run, signal, tsl(left, right));
    };

    const auto actual = run_graph(tested, {true, true, false, true, true, true},
                                  {true, literal::SKIP, literal::SKIP, true, literal::SKIP, true},
                                  {10, 20, 30, 40, 50, 60}, {100, 200, 300, literal::INVALID, 400, 500});
    CHECK(actual.equals({{{0, 10}, {1, 100}},
                         literal::SKIP,
                         literal::INVALID,
                         {{0, 40}, {1, literal::INVALID}},
                         literal::SKIP,
                         {{0, 60}, {1, 500}}}));
}
