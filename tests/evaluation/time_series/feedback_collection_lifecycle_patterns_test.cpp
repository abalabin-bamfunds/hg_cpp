#include <hg/feedback.hpp>
#include <hg/graph.hpp>
#include <hg/map.hpp>
#include <hg/nested.hpp>
#include <hg/node.hpp>
#include <hg/run_graph.hpp>
#include <hg/switch.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/tsl/tsl.hpp>
#include <hg/time_series/tss/tss_type.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace hg;
using namespace hg::literals;

TEST_CASE("mapped feedback replays each nested dictionary independently",
          "[feature:feedback][feature:map][feature:nested-graph][series:tsd]"
          "[shape:doubly-nested][transition:first-tick][transition:update]") {
    const auto delayed = graph([](wp<TSD<i64, TS<i64>>> values) {
        auto loop = feedback<TSD<i64, TS<i64>>>();
        loop = values;
        return wp<TSD<i64, TS<i64>>>{loop};
    });

    const auto materialize = node([](In<TSD<i64, TSD<i64, TS<i64>>>> values, Out<TSD<i64, TSD<i64, TS<i64>>>> output) {
        output.copy_tick(values);
    });

    const auto tested = [&](wp<TSD<i64, TSD<i64, TS<i64>>>> values) { return materialize(map(delayed, values)); };

    const auto actual = run_graph(tested, {{{1, {{10, 1}, {20, 2}}}, {2, {{30, 3}}}},
                                           {{1, {{20, 4}}}, {2, {{30, 5}}}},
                                           {{1, literal::REMOVE}, {2, {{30, literal::REMOVE}, {31, 6}}}},
                                           {{1, {{10, 99}}}, {2, {{31, 7}}}},
                                           {{1, {{10, 100}}}, {2, literal::REMOVE}}});

    CHECK(actual.equals({{{1, literal::INVALID}, {2, literal::INVALID}},
                         {{1, {{10, 1}, {20, 2}}}, {2, {{30, 3}}}},
                         {{1, literal::REMOVE}, {2, {{30, 5}}}},
                         {{1, literal::INVALID}, {2, {{30, literal::REMOVE}, {31, 6}}}},
                         {{2, literal::REMOVE}, {1, {{10, 99}}}},
                         {{1, {{10, 100}}}}}));
}

template <template <typename, auto...> typename Field> struct FeedbackCollections {
    Field<TSD<i64, TS<i64>>> values;
    Field<TSS<i64>> keys;
};

TEST_CASE("mapped bundle feedback preserves partial collection field changes",
          "[feature:feedback][feature:map][feature:nested-graph][series:tsb]"
          "[series:tsd][series:tss][schema:named][shape:doubly-nested][transition:update]") {
    const auto delayed = graph([](wp<TSB<FeedbackCollections>> values) {
        auto loop = feedback<TSB<FeedbackCollections>>();
        loop = values;
        return wp<TSB<FeedbackCollections>>{loop};
    });

    const auto materialize = node([](In<TSD<i64, TSB<FeedbackCollections>>> values,
                                     Out<TSD<i64, TSB<FeedbackCollections>>> output) { output.copy_tick(values); });

    const auto tested = [&](wp<TSD<i64, TSB<FeedbackCollections>>> values) {
        return materialize(map(delayed, values));
    };

    const std::initializer_list<literal::TimeSeriesLiteral> inputs = {
        {
            {1, {{"values", {{10, 1}, {20, 2}}}, {"keys", {4, 5}}}},
            {2, {{"values", {{30, 3}}}, {"keys", {6}}}},
        },
        {
            {1, {{"values", {{10, literal::REMOVE}}}}},
            {2, {{"keys", {7}}}},
        },
        {
            {1, {{"values", literal::INVALID}, {"keys", {literal::REMOVED(4)}}}},
            {2, {{"values", {{30, 4}}}}},
        },
        {
            {1, {{"values", {{10, 8}}}, {"keys", literal::INVALID}}},
            {2, {{"values", literal::INVALID}}},
        },
        {
            {1, {{"keys", {9}}}},
            {2, {{"values", {{30, 5}}}, {"keys", {8}}}},
        },
    };
    const auto actual = run_graph(tested, inputs);

    const std::initializer_list<literal::TimeSeriesLiteral> expected = {
        {{1, literal::INVALID}, {2, literal::INVALID}},
        {{1, {{"values", {{10, 1}, {20, 2}}}, {"keys", {4, 5}}}}, {2, {{"values", {{30, 3}}}, {"keys", {6}}}}},
        {{1, {{"values", {{10, literal::REMOVE}}}}}, {2, {{"keys", {7}}}}},
        {{1, {{"values", literal::INVALID}, {"keys", {literal::REMOVED(4)}}}}, {2, {{"values", {{30, 4}}}}}},
        {{1, {{"values", {{10, 8}}}, {"keys", literal::INVALID}}}, {2, {{"values", literal::INVALID}}}},
        {{1, {{"keys", {9}}}}, {2, {{"values", {{30, 5}}}, {"keys", {8}}}}},
    };
    CHECK(actual.equals(expected));
}

TEST_CASE("mapped feedback replays collection root and child validity changes",
          "[feature:feedback][feature:map][feature:nested-graph][feature:validity][series:tsd]"
          "[shape:doubly-nested][transition:invalidation][transition:revalidation]") {
    const auto delayed = graph([](wp<TSD<i64, TS<i64>>> values) {
        auto loop = feedback<TSD<i64, TS<i64>>>();
        loop = values;
        return wp<TSD<i64, TS<i64>>>{loop};
    });

    const auto materialize = node([](In<TSD<i64, TSD<i64, TS<i64>>>> values, Out<TSD<i64, TSD<i64, TS<i64>>>> output) {
        output.copy_tick(values);
    });

    const auto tested = [&](wp<TSD<i64, TSD<i64, TS<i64>>>> values) { return materialize(map(delayed, values)); };

    CHECK(run_graph(tested, {{{1, {{10, 1}, {20, 2}}}},
                             {{1, literal::INVALID}},
                             {{1, {{10, literal::INVALID}}}},
                             {{1, {{10, 3}}}},
                             {{1, {{10, 4}}}}})
              .equals({{{1, literal::INVALID}},
                       {{1, {{10, 1}, {20, 2}}}},
                       {{1, literal::INVALID}},
                       {{1, {{10, literal::INVALID}}}},
                       {{1, {{10, 3}}}},
                       {{1, {{10, 4}}}}}));
}

TEST_CASE("switch feedback discards a stopped branch's pending dictionary tick",
          "[feature:feedback][feature:switch][feature:nested-graph][series:tsd]"
          "[shape:doubly-nested][transition:stop][transition:restart]") {
    const auto first_branch = graph([](wp<TSD<i64, TS<i64>>> values) {
        auto loop = feedback<TSD<i64, TS<i64>>>();
        loop = values;
        return wp<TSD<i64, TS<i64>>>{loop};
    });

    const auto second_branch = graph([](wp<TSD<i64, TS<i64>>> values) {
        auto loop = feedback<TSD<i64, TS<i64>>>();
        loop = values;
        return wp<TSD<i64, TS<i64>>>{loop};
    });

    const auto tested = [&](wp<TS<bool>> select_second, wp<TSD<i64, TS<i64>>> values) {
        return switch_(select_second, cases{case_(false, first_branch), case_(true, second_branch)}, values);
    };

    const auto actual =
        run_graph(tested, {false, true, true, false, false}, {{{1, 10}}, {{1, 11}}, {{1, 12}}, {{1, 13}}, {{1, 14}}});

    CHECK(actual.equals({literal::SKIP, literal::SKIP, {{1, 11}}, literal::INVALID, {{1, 13}}, {{1, 14}}}));
}

TEST_CASE("nested set feedback restarts with current membership after its graph stops",
          "[feature:feedback][feature:nested-graph][feature:validity][series:tss]"
          "[transition:stop][transition:restart][transition:addition][transition:removal]") {
    const auto delayed = graph([](wp<TSS<i64>> keys) {
        auto loop = feedback<TSS<i64>>();
        loop = keys;
        return wp<TSS<i64>>{loop};
    });

    const auto tested = [&](wp<TS<bool>> run, wp<TSS<i64>> keys) { return nested(delayed, run, keys); };

    const auto actual = run_graph(tested, {true, false, true, true, true},
                                  {{1}, {literal::REMOVED(1), 2}, {2, 3}, {literal::REMOVED(2)}, {4}});
    CHECK(actual.equals({literal::SKIP, literal::SKIP, literal::SKIP, {2, 3}, {literal::REMOVED(2)}, {4}}));
}

TEST_CASE("switch feedback restarts a fixed list branch without replaying stopped ticks",
          "[feature:feedback][feature:switch][feature:nested-graph][series:fixed-tsl]"
          "[transition:stop][transition:restart][transition:update]") {
    const auto delayed = graph([](wp<TS<i64>> first, wp<TS<i64>> second) {
        auto loop = feedback<TSL<TS<i64>, 2>>();
        loop = tsl(first, second);
        return wp<TSL<TS<i64>, 2>>{loop};
    });

    const auto tested = [&](wp<TS<bool>> select_second, wp<TS<i64>> first, wp<TS<i64>> second) {
        return switch_(select_second, cases{case_(false, delayed), case_(true, delayed)}, first, second);
    };

    CHECK(run_graph(tested, {false, true, true, false, false}, {10, 11, 12, 13, 14}, {20, 21, 22, 23, 24})
              .equals({literal::SKIP,
                       literal::SKIP,
                       {{0, 11}, {1, 21}},
                       literal::INVALID,
                       {{0, 13}, {1, 23}},
                       {{0, 14}, {1, 24}}}));
}
