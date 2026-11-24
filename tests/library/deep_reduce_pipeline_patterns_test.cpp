#include <hg/graph.hpp>
#include <hg/library.hpp>
#include <hg/map.hpp>
#include <hg/node.hpp>
#include <hg/operators.hpp>
#include <hg/reduce.hpp>
#include <hg/run_graph.hpp>
#include <hg/switch.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/tsd/tsd_type.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace hg;
using namespace hg::literals;

namespace {

const auto add_values = node([](i64 left, i64 right) { return left + right; });

const auto add_graph = graph([](wp<TS<i64>> left, wp<TS<i64>> right) { return add_values(left, right); });

const auto add_present_values = graph([](wp<TS<i64>> left, wp<TS<i64>> right) {
    return add_graph(operators::default_(left, i64{0}), operators::default_(right, i64{0}));
});

const auto merge_inner_dictionaries = graph([](wp<TSD<i64, TS<i64>>> left,
                                                wp<TSD<i64, TS<i64>>> right) {
    return map(add_present_values, left, right);
});

const auto sum_dictionary = graph([](wp<TSD<i64, TS<i64>>> values) {
    return reduce(add_graph, values, "default"_n = i64{0});
});

const auto sum_nested_dictionaries = graph([](wp<TSD<i64, TSD<i64, TS<i64>>>> values) {
    return sum_dictionary(reduce(merge_inner_dictionaries, values));
});

const auto copy_scalar_dictionary = node([](In<TSD<i64, TS<i64>>> input, Out<TSD<i64, TS<i64>>> output) {
    output.copy_tick(input);
});

} // namespace

TEST_CASE("reduce merges nested dictionaries before summing their leaf values",
          "[feature:reduce][feature:map][series:tsd][shape:nested][transition:update][transition:removal]") {
    const auto actual = run_graph(sum_nested_dictionaries,
                                  {{{1, {{1, 2}, {2, 3}}}, {2, {{1, 4}}}},
                                   {{2, {{2, 5}}}},
                                   {{1, literal::REMOVE}}});

    CHECK(actual.equals<i64>({9, 14, 9}));
}

TEST_CASE("outer dictionary branches keep independent nested reduction totals",
          "[feature:map][feature:reduce][series:tsd][shape:deeply-nested]"
          "[transition:update][transition:removal]") {
    const auto tested = [=](wp<TSD<i64, TSD<i64, TSD<i64, TS<i64>>>>> values) {
        return copy_scalar_dictionary(map(sum_nested_dictionaries, values));
    };

    const auto actual = run_graph(tested,
                                  {{{10, {{1, {{1, 1}, {2, 2}}}, {2, {{1, 4}}}}},
                                    {20, {{3, {{1, 10}}}}}},
                                   {{10, {{2, {{2, 5}}}}}},
                                   {{20, literal::REMOVE}}});

    CHECK(actual.equals({{{10, 7}, {20, 10}}, {{10, 12}}, {{20, literal::REMOVE}}}));
}

TEST_CASE("mapped switches reduce each outer branch from its selected nested dictionary",
          "[feature:map][feature:switch][feature:reduce][series:tsd][shape:deeply-nested]"
          "[feature:sampling][transition:update]") {
    const auto select_nested = graph([](wp<TSD<i64, TSD<i64, TS<i64>>>> first,
                                        wp<TSD<i64, TSD<i64, TS<i64>>>> second,
                                        wp<TS<bool>> choose_first) {
        return switch_(choose_first,
                       cases{case_(true, [](auto left, auto) { return left; }),
                             case_(false, [](auto, auto right) { return right; })},
                       first, second);
    });

    const auto tested = [=](wp<TSD<i64, TSD<i64, TSD<i64, TS<i64>>>>> first,
                            wp<TSD<i64, TSD<i64, TSD<i64, TS<i64>>>>> second,
                            wp<TSD<i64, TS<bool>>> gates) {
        return copy_scalar_dictionary(map(sum_nested_dictionaries, map(select_nested, first, second, gates)));
    };

    const auto actual = run_graph(tested,
                                  {{{1, {{10, {{1, 1}}}}}, {2, {{10, {{1, 2}}}}}},
                                   literal::SKIP,
                                   literal::SKIP,
                                   {{1, {{10, {{1, 3}}}}}},
                                   literal::SKIP},
                                  {{{1, {{10, {{1, 100}}}}}, {2, {{10, {{1, 200}}}}}},
                                   literal::SKIP,
                                   {{2, {{10, {{1, 201}}}}}},
                                   {{2, {{10, {{1, 202}}}}}},
                                   literal::SKIP},
                                  {{{1, true}, {2, false}},
                                   literal::SKIP,
                                   {{1, false}},
                                   literal::SKIP,
                                   {{1, true}}});

    CHECK(actual.equals({{{1, 1}, {2, 200}}, literal::SKIP, {{1, 100}, {2, 201}}, {{2, 202}}, {{1, 3}}}));
}

TEST_CASE("a mapped dictionary switch feeds one nested reduction",
          "[feature:map][feature:switch][feature:reduce][series:tsd][shape:nested]"
          "[feature:sampling][transition:update][transition:removal]") {
    const auto select_dictionary = graph([](wp<TSD<i64, TS<i64>>> first,
                                            wp<TSD<i64, TS<i64>>> second,
                                            wp<TS<bool>> choose_first) {
        return switch_(choose_first,
                       cases{case_(true, [](auto left, auto) { return left; }),
                             case_(false, [](auto, auto right) { return right; })},
                       first, second);
    });

    const auto tested = [=](wp<TSD<i64, TSD<i64, TS<i64>>>> first,
                            wp<TSD<i64, TSD<i64, TS<i64>>>> second,
                            wp<TSD<i64, TS<bool>>> gates) {
        return sum_nested_dictionaries(map(select_dictionary, first, second, gates));
    };

    const auto actual = run_graph(tested,
                                  {{{1, {{10, 1}, {20, 2}}}, {2, {{10, 3}}}},
                                   {{1, {{10, 4}}}},
                                   {{2, literal::REMOVE}},
                                   literal::SKIP},
                                  {{{1, {{10, 10}}}, {2, {{20, 20}}}},
                                   literal::SKIP,
                                   {{2, literal::REMOVE}},
                                   literal::SKIP},
                                  {{{1, true}, {2, false}},
                                   {{2, true}},
                                   {{2, literal::REMOVE}},
                                   {{1, false}}});

    CHECK(actual.equals<i64>({23, 9, 6, 10}));
}

TEST_CASE("a nested reduction becomes invalid after its final outer item is removed",
          "[feature:reduce][feature:map][feature:invalidation][series:tsd][shape:doubly-nested]"
          "[transition:removal][transition:invalidation][transition:revalidation]") {
    const auto actual = run_graph(sum_nested_dictionaries,
                                  {{{1, {{1, 2}, {2, 3}}}, {2, {{1, 4}}}},
                                   {{1, literal::REMOVE}},
                                   {{2, literal::REMOVE}},
                                   {{3, {{5, 10}}}}});

    CHECK(actual.equals({9, 4, literal::INVALID, 10}));
}

namespace {

template <template <typename, auto...> typename Field> struct ReducedCollection {
    Field<TSD<i64, TS<i64>>> values;
};

} // namespace

TEST_CASE("a reduced bundle collection field feeds downstream maps independently per outer key",
          "[feature:map][feature:reduce][series:tsd][series:tsb][series:reference]"
          "[representation:free][shape:deeply-nested]"
          "[transition:update][transition:removal][transition:addition][transition:revalidation]") {
    const auto add_collections = graph([](wp<TSB<ReducedCollection>> left, wp<TSB<ReducedCollection>> right) {
        return bundle<ReducedCollection>("values"_n = map(add_present_values, left->values, right->values));
    });

    const auto reduce_collections = graph([=](wp<TSD<i64, TSB<ReducedCollection>>> values) {
        return reduce(add_collections, values);
    });

    const auto project_values = graph([](wp<TSB<ReducedCollection>> values) { return values->values; });

    const auto tested = [=](wp<TSD<i64, TSD<i64, TSB<ReducedCollection>>>> groups) {
        const auto reduced = map(reduce_collections, groups);
        return copy_scalar_dictionary(map(sum_dictionary, map(project_values, reduced)));
    };

    const auto groups = ticks({
        {{1, {{10, {{"values", {{1, 10}, {2, 5}}}}}, {20, {{"values", {{1, 3}, {2, 7}}}}}}},
         {2, {{10, {{"values", {{1, 4}}}}}}}},
        {{1, {{20, {{"values", {{1, 8}}}}}}}},
        {{1, {{20, literal::REMOVE}}}, {2, literal::REMOVE}},
        {{1, {{10, literal::REMOVE}}}},
        {{1, {{30, {{"values", {{1, 7}}}}}}}},
        {{1, {{40, {{"values", {{2, 3}}}}}}}},
    });
    const auto actual = run_graph(tested, groups);

    CHECK(actual.equals({{{1, 25}, {2, 4}},
                         {{1, 30}},
                         {{1, 15}, {2, literal::REMOVE}},
                         {{1, literal::INVALID}},
                         {{1, 7}},
                         {{1, 10}}}));
}

TEST_CASE("each outer switch owns and retires its seventeen-branch reduction tree",
          "[feature:map][feature:switch][feature:reduce][series:tsd][shape:deeply-nested]"
          "[feature:sampling][transition:removal][transition:addition][transition:update]") {
    const auto reduce_first = graph([](wp<TSD<i64, TSD<i64, TS<i64>>>> values) {
        return sum_nested_dictionaries(values);
    });

    const auto reduce_second = graph([](wp<TSD<i64, TSD<i64, TS<i64>>>> values) {
        return sum_nested_dictionaries(values);
    });

    const auto reduce_selected = graph([=](wp<TSD<i64, TSD<i64, TS<i64>>>> values,
                                          wp<TS<bool>> choose_first) {
        return switch_(choose_first, cases{case_(true, reduce_first), case_(false, reduce_second)}, values);
    });

    const auto tested = [=](wp<TSD<i64, TSD<i64, TSD<i64, TS<i64>>>>> first,
                            wp<TSD<i64, TS<bool>>> gates) {
        return copy_scalar_dictionary(map(reduce_selected, first, gates));
    };

    const auto first = ticks({
        {{1, {{1, {{1, 1}, {2, 2}}}, {2, {{1, 2}, {2, 3}}},
              {3, {{1, 3}, {2, 4}}}, {4, {{1, 4}, {2, 5}}},
              {5, {{1, 5}, {2, 6}}}, {6, {{1, 6}, {2, 7}}},
              {7, {{1, 7}, {2, 8}}}, {8, {{1, 8}, {2, 9}}},
              {9, {{1, 9}, {2, 10}}}, {10, {{1, 10}, {2, 11}}},
              {11, {{1, 11}, {2, 12}}}, {12, {{1, 12}, {2, 13}}},
              {13, {{1, 13}, {2, 14}}}, {14, {{1, 14}, {2, 15}}},
              {15, {{1, 15}, {2, 16}}}, {16, {{1, 16}, {2, 17}}},
              {17, {{1, 17}, {2, 18}}}}},
         {2, {{1, {{1, 10}}}}}},
        {{1, {{1, literal::REMOVE}, {2, literal::REMOVE}, {3, literal::REMOVE},
              {4, literal::REMOVE}, {5, literal::REMOVE}, {6, literal::REMOVE},
              {7, literal::REMOVE}, {8, literal::REMOVE}, {9, literal::REMOVE},
              {10, literal::REMOVE}, {11, literal::REMOVE}}},
         {2, {{1, {{1, 11}}}}}},
        {{1, {{12, literal::REMOVE}, {13, literal::REMOVE}, {14, literal::REMOVE},
              {15, literal::REMOVE}, {16, literal::REMOVE}, {17, literal::REMOVE}}},
         {2, {{1, {{1, 12}}}}}},
        {{1, literal::REMOVE}, {2, {{1, {{1, 13}}}}}},
        {{1, {{18, {{1, 10}, {2, 20}}}, {19, {{1, 1}}}}},
         {2, {{1, {{1, 14}}}}}},
        {{1, {{19, literal::REMOVE}}}, {2, {{1, {{1, 15}}}}}},
        {{2, {{1, {{1, 16}}}}}},
    });
    const auto gates = ticks({
        {{1, true}, {2, false}},
        literal::SKIP,
        literal::SKIP,
        {{1, literal::REMOVE}},
        {{1, false}},
        literal::SKIP,
        {{1, true}},
    });
    const auto actual = run_graph(tested, first, gates);

    INFO("actual: " << actual);
    CHECK(actual.equals({{{1, 323}, {2, 10}}, {{1, 180}, {2, 11}},
                         {{1, literal::INVALID}, {2, 12}}, {{1, literal::REMOVE}, {2, 13}},
                         {{1, 31}, {2, 14}}, {{1, 30}, {2, 15}}, {{1, 30}, {2, 16}}}));
}
