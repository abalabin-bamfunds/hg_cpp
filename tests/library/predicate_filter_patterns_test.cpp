#include <hg/graph.hpp>
#include <hg/library.hpp>
#include <hg/map.hpp>
#include <hg/node.hpp>
#include <hg/operators.hpp>
#include <hg/run_graph.hpp>
#include <hg/scalar/bundle/scalar.hpp>
#include <hg/switch.hpp>
#include <hg/time_series/tsb/tsb.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace hg;
using namespace hg::literals;

TEST_CASE("filter_by returns matching values and updates their membership",
          "[feature:operator][series:tsd][transition:update][transition:removal]") {
    const auto materialize =
        node([](In<TSD<i64, TS<i64>>> input, Out<TSD<i64, TS<i64>>> output) { output.copy_tick(input); });

    const auto tested = [&](wp<TSD<i64, TS<i64>>> values) {
        return materialize(operators::filter_by(values, [](auto value) { return operators::gt(value, 1); }));
    };

    CHECK(run_graph(tested, {{{1, 1}, {2, 20}, {3, 30}}, {{2, 40}, {3, 0}}, {{1, 50}}})
              .equals({{{2, 20}, {3, 30}}, {{2, 40}, {3, literal::REMOVE}}, {{1, 50}}}));
}

TEST_CASE("filter_by updates selection when only the shared threshold ticks",
          "[feature:operator][feature:map][series:tsd][series:value][transition:addition][transition:removal]") {
    const auto materialize =
        node([](In<TSD<i64, TS<i64>>> input, Out<TSD<i64, TS<i64>>> output) { output.copy_tick(input); });

    const auto tested = [&](wp<TSD<i64, TS<i64>>> values, wp<TS<i64>> threshold) {
        return materialize(operators::filter_by(
            values, [](auto value, auto threshold) { return operators::gt(value, threshold); }, threshold));
    };

    CHECK(run_graph(tested, {{{1, 10}, {2, 20}, {3, 30}}, literal::SKIP, literal::SKIP, literal::SKIP}, {15, 25, 5, 35})
              .equals({{{2, 20}, {3, 30}},
                       {{2, literal::REMOVE}},
                       {{1, 10}, {2, 20}},
                       {{1, literal::REMOVE}, {2, literal::REMOVE}, {3, literal::REMOVE}}}));
}

TEST_CASE("filter_by restarts predicate state when a key is removed and re-added",
          "[feature:operator][feature:map][series:tsd][transition:addition][transition:removal]") {
    const auto odd_tick = node([](i64 count) { return count % 2 == 1; });

    const auto predicate = graph([&](wp<TS<i64>> value) { return odd_tick(operators::count(value)); });

    const auto materialize =
        node([](In<TSD<i64, TS<i64>>> input, Out<TSD<i64, TS<i64>>> output) { output.copy_tick(input); });

    const auto tested = [&](wp<TSD<i64, TS<i64>>> values) {
        return materialize(operators::filter_by(values, predicate));
    };

    CHECK(
        run_graph(tested, {{{1, 10}, {2, 20}}, {{1, 11}, {2, 21}}, {{1, literal::REMOVE}, {2, 22}}, {{1, 12}, {2, 23}}})
            .equals({{{1, 10}, {2, 20}},
                     {{1, literal::REMOVE}, {2, literal::REMOVE}},
                     {{2, 22}},
                     {{1, 12}, {2, literal::REMOVE}}}));
}

TEST_CASE("filter_by removes and restores entries as their values become invalid and valid",
          "[feature:operator][feature:validity][series:tsd][transition:invalidation][transition:revalidation]") {
    const auto materialize =
        node([](In<TSD<i64, TS<i64>>> input, Out<TSD<i64, TS<i64>>> output) { output.copy_tick(input); });

    const auto tested = [&](wp<TSD<i64, TS<i64>>> values) {
        return materialize(operators::filter_by(values, [](auto value) { return operators::gt(value, 5); }));
    };

    CHECK(run_graph(tested, {{{1, 10}, {2, 4}}, {{1, literal::INVALID}}, {{1, 4}}, {{1, 8}}})
              .equals({{{1, 10}}, {{1, literal::REMOVE}}, literal::SKIP, {{1, 8}}}));
}

TEST_CASE("filter_by removes and restores selected keys with input invalidation",
          "[feature:operator][feature:validity][series:tsd][transition:invalidation][transition:revalidation]") {
    const auto materialize =
        node([](In<TSD<i64, TS<i64>>> input, Out<TSD<i64, TS<i64>>> output) { output.copy_tick(input); });

    const auto tested = [&](wp<TSD<i64, TS<i64>>> values) {
        return materialize(operators::filter_by(values, [](auto value) { return operators::gt(value, 5); }));
    };

    const auto actual = run_graph(tested, {{{1, 10}, {2, 4}}, literal::INVALID, {{1, 3}, {2, 20}, {3, 5}}});
    CAPTURE(actual);
    CHECK(actual.equals({{{1, 10}}, {{1, literal::REMOVE}}, {{2, 20}}}));
}

TEST_CASE("mapped filter_by clears one nested selection on group invalidation while its sibling stays live",
          "[feature:operator][feature:map][feature:validity][series:tsd][series:reference]"
          "[shape:nested][transition:invalidation][transition:revalidation][transition:update]") {
    const auto filter_group = graph([](wp<TSD<string, TS<i64>>> values) {
        return operators::filter_by(values, [](auto value) { return operators::gt(value, 10); });
    });

    const auto materialize = node([](In<TSD<i64, TSD<string, TS<i64>>>> input,
                                     Out<TSD<i64, TSD<string, TS<i64>>>> output) { output.copy_tick(input); });

    const auto tested = [&](wp<TSD<i64, TSD<string, TS<i64>>>> groups) {
        return materialize(map(filter_group, groups));
    };

    const auto actual = run_graph(tested, {{{1, {{"a", 5}, {"b", 15}}}, {2, {{"x", 25}}}},
                                           {{1, {{"a", 12}, {"b", 16}}}},
                                           {{1, literal::INVALID}},
                                           {{2, {{"x", 30}}}},
                                           {{1, {{"c", 20}}}}});
    CAPTURE(actual);
    CHECK(actual.equals({{{1, {{"b", 15}}}, {2, {{"x", 25}}}},
                         {{1, {{"a", 12}, {"b", 16}}}},
                         {{1, {{"a", literal::REMOVE}, {"b", literal::REMOVE}}}},
                         {{2, {{"x", 30}}}},
                         {{1, {{"c", 20}}}}}));
}

TEST_CASE("filter_by follows a switched dictionary and samples updates made while inactive",
          "[feature:operator][feature:switch][series:tsd][series:reference][shape:nested]"
          "[transition:update]") {
    const auto select_values =
        graph([](wp<TS<bool>> use_first, wp<TSD<i64, TS<i64>>> first, wp<TSD<i64, TS<i64>>> second) {
            return switch_(
                use_first,
                cases{case_(true,
                            [](auto left, auto) {
                                return operators::filter_by(left, [](auto value) { return operators::gt(value, 5); });
                            }),
                      case_(false,
                            [](auto, auto right) {
                                return operators::filter_by(right, [](auto value) { return operators::gt(value, 5); });
                            })},
                first, second);
        });

    const auto materialize =
        node([](In<TSD<i64, TS<i64>>> input, Out<TSD<i64, TS<i64>>> output) { output.copy_tick(input); });

    const auto tested = [&](wp<TS<bool>> use_first, wp<TSD<i64, TS<i64>>> first, wp<TSD<i64, TS<i64>>> second) {
        return materialize(select_values(use_first, first, second));
    };

    CHECK(run_graph(tested, {true, false, literal::SKIP, true, literal::SKIP},
                    {{{1, 10}, {2, 2}}, literal::SKIP, {{1, 11}}, literal::SKIP, {{1, 12}}},
                    {{{3, 30}}, {{3, 31}}, literal::SKIP, literal::SKIP, literal::SKIP})
              .equals({{{1, 10}},
                       {{1, literal::REMOVE}, {3, 31}},
                       literal::SKIP,
                       {{3, literal::REMOVE}, {1, 11}},
                       {{1, 12}}}));
}

TEST_CASE("filter_by retargets a reference when switch changes dictionary sources",
          "[feature:operator][feature:map][feature:switch][series:tsd][series:reference]"
          "[shape:nested][transition:update]") {
    const auto select_values =
        graph([](wp<TS<bool>> use_first, wp<TSD<i64, TS<i64>>> first, wp<TSD<i64, TS<i64>>> second) {
            return switch_(use_first,
                           cases{case_(true, [](auto left, auto) { return left; }),
                                 case_(false, [](auto, auto right) { return right; })},
                           first, second);
        });

    const auto predicate = graph([](wp<TS<i64>> value) { return operators::gt(value, 5); });

    const auto materialize =
        node([](In<TSD<i64, TS<i64>>> input, Out<TSD<i64, TS<i64>>> output) { output.copy_tick(input); });

    const auto tested = [&](wp<TS<bool>> use_first, wp<TSD<i64, TS<i64>>> first, wp<TSD<i64, TS<i64>>> second) {
        const auto values = select_values(use_first, first, second);
        return materialize(operators::filter_by(values, predicate));
    };

    CHECK(run_graph(tested, {true, false, literal::SKIP, true, literal::SKIP},
                    {{{1, 10}, {2, 2}}, literal::SKIP, {{1, 11}}, literal::SKIP, {{1, 12}}},
                    {{{3, 30}}, {{3, 31}}, literal::SKIP, literal::SKIP, literal::SKIP})
              .equals({{{1, 10}},
                       {{1, literal::REMOVE}, {3, 31}},
                       literal::SKIP,
                       {{3, literal::REMOVE}, {1, 11}},
                       {{1, 12}}}));
}

namespace {

template <template <typename, auto...> typename Field> struct score_record {
    Field<TS<i64>> score;
    Field<TS<string>> label;
};

} // namespace

TEST_CASE("filter_by reads structured item fields in its predicate",
          "[feature:operator][feature:getattr][series:tsd][series:tsb][schema:named][transition:removal]") {
    const auto materialize = node([](In<TSD<i64, TSB<score_record>>> input, Out<TSD<i64, TSB<score_record>>> output) {
        output.copy_tick(input);
    });

    const auto tested = [&](wp<TSD<i64, TSB<score_record>>> values) {
        return materialize(operators::filter_by(
            values, [](auto value) { return operators::gt(operators::getattr(value, util::symbol{"score"}), 10); }));
    };

    CHECK(run_graph(tested, {{{1, {{"score", 5}, {"label", "low"}}}, {2, {{"score", 15}, {"label", "middle"}}}},
                             {{2, {{"score", 8}, {"label", "below"}}}, {3, {{"score", 20}, {"label", "high"}}}},
                             {{3, {{"score", 21}}}}})
              .equals({{{2, {{"score", 15}, {"label", "middle"}}}},
                       {{2, literal::REMOVE}, {3, {{"score", 20}, {"label", "high"}}}},
                       {{3, {{"score", 21}}}}}));
}
