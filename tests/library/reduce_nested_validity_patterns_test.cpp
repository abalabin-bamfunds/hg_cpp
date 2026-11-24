#include <hg/graph.hpp>
#include <hg/library.hpp>
#include <hg/map.hpp>
#include <hg/node.hpp>
#include <hg/operators.hpp>
#include <hg/reduce.hpp>
#include <hg/run_graph.hpp>
#include <hg/switch.hpp>
#include <hg/time_series/tsb/tsb.hpp>

#include <catch2/catch_test_macros.hpp>

namespace {

using namespace hg;
using namespace hg::literals;

const auto add_values = node([](i64 left, i64 right) { return left + right; });

const auto add_or_zero = graph("name"_n = "add_optional_nested_reduce_values", [](wp<TS<i64>> left, wp<TS<i64>> right) {
    return add_values(operators::default_(left, i64{0}), operators::default_(right, i64{0}));
});

const auto merge_nested_dictionaries =
    graph("name"_n = "merge_nested_reduce_dictionaries",
          [](wp<TSD<i64, TS<i64>>> left, wp<TSD<i64, TS<i64>>> right) { return map(add_or_zero, left, right); });

TEST_CASE("reduce removes and restores an invalid nested dictionary while a sibling remains",
          "[feature:reduce][feature:map][feature:invalidation][series:tsd][shape:doubly-nested]"
          "[transition:invalidation][transition:revalidation]") {
    const auto tested = [](wp<TSD<i64, TSD<i64, TS<i64>>>> values) {
        return reduce(merge_nested_dictionaries, values);
    };

    const auto actual = run_graph(
        tested, {{{1, {{1, 10}, {2, 20}}}, {2, {{1, 1}, {3, 3}}}}, {{1, literal::INVALID}}, {{1, {{2, 25}, {4, 4}}}}});

    CHECK(actual.equals(
        {{{1, 11}, {2, 20}, {3, 3}}, {{1, 1}, {2, literal::REMOVE}, {3, 3}}, {{1, 1}, {2, 25}, {3, 3}, {4, 4}}}));
}

TEST_CASE("reduce combines valid nested items while another child invalidates and revalidates",
          "[feature:reduce][feature:map][feature:invalidation][series:tsd][shape:doubly-nested]"
          "[validity:optional][transition:invalidation][transition:revalidation]") {
    const auto tested = [](wp<TSD<i64, TSD<i64, TS<i64>>>> values) {
        return reduce(merge_nested_dictionaries, values);
    };

    const auto actual = run_graph(tested, {{{1, {{10, 5}, {20, 7}}}, {2, {{10, 2}, {20, 3}}}},
                                           {{1, {{10, literal::INVALID}}}},
                                           {{1, {{10, 8}}}},
                                           {{2, {{10, literal::INVALID}}}}});

    CHECK(actual.equals({{{10, 7}, {20, 10}}, {{10, 2}}, {{10, 10}}, {{10, 8}}}));
}

template <template <typename, auto...> typename Field> struct NestedValuesBundle {
    Field<TSD<i64, TS<i64>>> values;
    Field<TS<i64>> total;
};

TEST_CASE("reduce updates a bundle collection field independently of its scalar field",
          "[feature:reduce][feature:map][feature:invalidation][series:tsd][series:tsb]"
          "[series:reference][shape:doubly-nested][transition:invalidation][transition:revalidation]") {
    const auto add_bundles =
        graph("name"_n = "merge_nested_collection_bundle_fields",
              [](wp<TSB<NestedValuesBundle>> left, wp<TSB<NestedValuesBundle>> right) {
                  return bundle<TSB<NestedValuesBundle>>("values"_n = map(add_or_zero, left->values, right->values),
                                                         "total"_n = add_values(left->total, right->total));
              });

    const auto tested = [=](wp<TSD<i64, TSB<NestedValuesBundle>>> values) { return reduce(add_bundles, values); };

    const auto actual = run_graph(
        tested, ticks({{{1, {{"values", {{1, 10}}}, {"total", 2}}}, {2, {{"values", {{1, 3}, {2, 5}}}, {"total", 4}}}},
                       {{1, {{"values", literal::INVALID}, {"total", 3}}}},
                       {{1, {{"values", {{4, 8}}}, {"total", 4}}}}}));

    CHECK(actual.equals({{{"values", {{1, 13}, {2, 5}}}, {"total", 6}},
                         {{"values", {{1, 3}}}, {"total", 7}},
                         {{"values", {{4, 8}}}, {"total", 8}}}));
}

TEST_CASE("reduce counts two references to one nested dictionary and follows its validity",
          "[feature:reduce][feature:reference][series:tsd][series:reference][shape:doubly-nested]"
          "[transition:update][transition:invalidation][transition:revalidation]") {
    const auto retain_shared_dictionary = node([](In<TS<bool>> install, In<REF<TSD<i64, TS<i64>>>, passive> target,
                                                  Out<TSD<i64, REF<TSD<i64, TS<i64>>>>> output) {
        if (*install) {
            output[1].copy(target);
            output[2].copy(target);
        }
    });

    const auto tested = [=](wp<TSD<i64, TS<i64>>> target, wp<TS<bool>> install) {
        const auto references = retain_shared_dictionary(install, target);
        return reduce(merge_nested_dictionaries, references);
    };

    const auto actual = run_graph(tested, ticks({{{10, 1}}, {{10, 2}}, literal::INVALID, {{11, 3}}}),
                                  ticks({true, false, false, false}));

    CHECK(actual.equals({{{10, 2}}, {{10, 4}}, literal::INVALID, {{11, 6}}}));
}

TEST_CASE("switch follows the selected nested reduction and samples it after invalidation",
          "[feature:reduce][feature:switch][feature:reference][series:tsd][series:reference]"
          "[shape:doubly-nested][transition:update][transition:invalidation][transition:revalidation]") {
    const auto reduce_first = graph("name"_n = "reduce_first_nested_dictionary",
                                    [](wp<TSD<i64, TSD<i64, TS<i64>>>> first, wp<TSD<i64, TSD<i64, TS<i64>>>>) {
                                        return reduce(merge_nested_dictionaries, first);
                                    });

    const auto reduce_second = graph("name"_n = "reduce_second_nested_dictionary",
                                     [](wp<TSD<i64, TSD<i64, TS<i64>>>>, wp<TSD<i64, TSD<i64, TS<i64>>>> second) {
                                         return reduce(merge_nested_dictionaries, second);
                                     });

    const auto tested = [=](wp<TS<bool>> select_second, wp<TSD<i64, TSD<i64, TS<i64>>>> first,
                            wp<TSD<i64, TSD<i64, TS<i64>>>> second) {
        return switch_(select_second, cases{case_(true, reduce_second), case_(false, reduce_first)}, first, second);
    };

    const auto actual =
        run_graph(tested, ticks({false, true, true, false, false}),
                  ticks({{{1, {{1, 10}}}}, {{1, literal::INVALID}}, {{1, {{2, 20}}}}, literal::SKIP, literal::SKIP}),
                  ticks({{{1, {{1, 1}}}}, {{1, {{1, 2}}}}, {{1, literal::INVALID}}, {{1, {{1, 3}}}}, {{1, {{1, 4}}}}}));

    CHECK(actual.equals({{{1, 10}}, {{1, 2}}, literal::INVALID, {{2, 20}}, literal::SKIP}));
}

TEST_CASE("reduce uses its default for invalid nested dictionaries but forwards a valid empty one",
          "[feature:reduce][series:tsd][series:reference][shape:doubly-nested]"
          "[transition:invalidation][transition:revalidation]") {
    const auto tested = [](wp<TSD<i64, TSD<i64, TS<i64>>>> values, wp<TSD<i64, TS<i64>>> fallback) {
        return reduce(merge_nested_dictionaries, values, "default"_n = fallback);
    };

    const auto actual = run_graph(tested,
                                  ticks({{{1, {}}, {2, literal::INVALID}},
                                         {{1, literal::INVALID}},
                                         {{2, {}}},
                                         {{2, literal::INVALID}},
                                         literal::INVALID,
                                         {{1, {{1, 5}}}}}),
                                  ticks({{{90, 9}}, {{90, 10}}, {{90, 11}}, {{90, 12}}, {{90, 13}}, {{90, 14}}}));

    CHECK(actual.equals({{}, {{90, 10}}, {{90, literal::REMOVE}}, {{90, 12}}, literal::INVALID, {{1, 5}}}));
}

TEST_CASE("reduce follows a nested dictionary as its tree shrinks to one item and grows again",
          "[feature:reduce][series:tsd][series:reference][shape:doubly-nested]"
          "[transition:invalidation][transition:revalidation][transition:removal][transition:addition]") {
    const auto tested = [](wp<TSD<i64, TSD<i64, TS<i64>>>> values) {
        return reduce(merge_nested_dictionaries, values);
    };

    const auto actual = run_graph(tested, {{{1, {{1, 10}}}, {2, {{1, 2}}}},
                                           {{1, literal::INVALID}},
                                           {{2, {{1, 3}}}},
                                           {{1, {{2, 20}}}},
                                           {{2, literal::REMOVE}},
                                           {{1, {{2, 25}, {3, 30}}}},
                                           {{2, {{3, 5}}}}});

    CHECK(actual.equals({{{1, 12}},
                         {{1, 2}},
                         {{1, 3}},
                         {{1, 3}, {2, 20}},
                         {{1, literal::REMOVE}, {2, 20}},
                         {{2, 25}, {3, 30}},
                         {{2, 25}, {3, 35}}}));
}

TEST_CASE("reduce samples every key when its tree collapses to one dictionary",
          "[feature:reduce][feature:map][series:tsd][series:reference][shape:doubly-nested]"
          "[transition:update][transition:removal]") {
    const auto increment = node([](i64 value) { return value + 1; });
    const auto materialize =
        node([](In<TSD<i64, TS<i64>>> input, Out<TSD<i64, TS<i64>>> output) { output.copy_tick(input); });

    const auto tested = [=](wp<TSD<i64, TSD<i64, TS<i64>>>> values) {
        const auto reduced = reduce(merge_nested_dictionaries, values);
        return materialize(map(increment, reduced));
    };

    const auto actual =
        run_graph(tested, {{{0, {{1, 10}, {2, 20}}}, {1, {{1, 1}}}}, {{1, literal::REMOVE}}, {{0, {{2, 30}}}}});

    CHECK(actual.equals({{{1, 12}, {2, 21}}, {{1, 11}, {2, 21}}, {{2, 31}}}));
}

} // namespace
