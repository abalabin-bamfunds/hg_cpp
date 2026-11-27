#include <hg/library.hpp>
#include <hg/run_graph.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/tsl/tsl.hpp>
#include <hg/time_series/tss/tss_type.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace hg;
using namespace hg::literals;

TEST_CASE("collect appends each valid event and preserves history across invalidation",
          "[feature:operator][series:value][scalar:list][validity:optional]"
          "[transition:first-tick][transition:update][transition:invalidation][transition:revalidation]") {
    const auto collect = [](wp<TS<i64>> value) {
        return operators::collect[type<TS<List<i64>>>](value);
    };

    CHECK(hg::run_graph(collect, {1, 1, literal::INVALID, 2})
              .equals({{1}, {1, 1}, literal::SKIP, {1, 1, 2}}));
}

TEST_CASE("collect resets a scalar list while its source is invalid and appends simultaneous data",
          "[feature:operator][series:value][scalar:list][validity:optional]"
          "[transition:update][transition:invalidation]") {
    const auto collect = [](wp<TS<i64>> value, wp<TS<bool>> reset) {
        return operators::collect[type<TS<List<i64>>>](value, "reset"_n = reset);
    };

    CHECK(hg::run_graph(collect,
                              {1, literal::INVALID, literal::SKIP, 2},
                              {literal::SKIP, literal::SKIP, false, literal::SKIP})
              .equals({{1}, literal::SKIP, {}, {2}}));
    CHECK(hg::run_graph(collect, {1, 2}, {literal::SKIP, false}).equals({{1}, {2}}));
}

TEST_CASE("collect scalar sets publish equal ordinary ticks and deduplicate requested outputs",
          "[feature:operator][series:value][scalar:set][guarantee:ordinary][guarantee:deduplicated]"
          "[transition:first-tick][transition:update]") {
    const auto ordinary = [](wp<TS<i64>> value) {
        return operators::collect[type<TS<Set<i64>>>](value);
    };
    const auto deduplicated = [](wp<TS<i64>> value) {
        return operators::collect[type<TS<Set<i64>, TimeSeriesGuarantee::deduplicated>>](value);
    };

    CHECK(hg::run_graph(ordinary, {1, 1, 2}).equals({{1}, {1}, {1, 2}}));
    CHECK(hg::run_graph(deduplicated, {1, 1, 2}).equals({{1}, literal::SKIP, {1, 2}}));
}

TEST_CASE("collect into TSS uses membership deltas and reset clears before inserting",
          "[feature:operator][series:tss][scalar:integer][collection-change][validity:optional]"
          "[transition:first-tick][transition:update]") {
    const auto collect = [](wp<TS<i64>> value, wp<TS<bool>> reset) {
        return operators::collect[type<TSS<i64>>](value, "reset"_n = reset);
    };

    CHECK(hg::run_graph(collect,
                              {1, 1, 2, literal::INVALID, literal::SKIP, 2},
                              {literal::SKIP, literal::SKIP, literal::SKIP, literal::SKIP,
                               false, literal::SKIP})
              .equals({{1}, literal::SKIP, {2}, literal::SKIP, {literal::REMOVED(1), literal::REMOVED(2)}, {2}}));
}

TEST_CASE("collect scalar dictionaries replace values only on value ticks when keys are passive",
          "[feature:operator][series:value][scalar:dict][validity:optional]"
          "[activity:passive][transition:first-tick][transition:update]") {
    const auto collect = [](wp<TS<i64>> key, wp<TS<i64>> value) {
        return operators::collect[type<TS<Dict<i64, i64>>>]("key"_n = passive(key), "value"_n = value);
    };

    CHECK(hg::run_graph(collect, {1, 1, 2, literal::SKIP}, {10, 10, literal::SKIP, 20})
              .equals({{{1, 10}}, {{1, 10}}, literal::SKIP, {{1, 10}, {2, 20}}}));
}

TEST_CASE("collect scalar dictionaries ignore value ticks without a valid key and reset while invalid",
          "[feature:operator][series:value][scalar:dict][validity:optional]"
          "[transition:first-tick][transition:update][transition:invalidation]") {
    const auto collect = [](wp<TS<i64>> key, wp<TS<i64>> value, wp<TS<bool>> reset) {
        return operators::collect[type<TS<Dict<i64, i64>>>]("key"_n = key, "value"_n = value,
                                                            "reset"_n = reset);
    };

    CHECK(hg::run_graph(collect,
                              {literal::INVALID, 2, 1, literal::SKIP},
                              {5, 6, 10, literal::INVALID},
                              {literal::SKIP, literal::SKIP, literal::SKIP, false})
              .equals({literal::SKIP, {{2, 6}}, {{1, 10}, {2, 6}}, {}}));
    CHECK(hg::run_graph(collect, {1, 2}, {10, 20}, {literal::SKIP, false})
              .equals({{{1, 10}}, {{2, 20}}}));
}

TEST_CASE("collect into TSD inserts and replaces values with normal dictionary deltas when keys are passive",
          "[feature:operator][series:tsd][scalar:integer][collection-change][validity:optional]"
          "[activity:passive][transition:first-tick][transition:update]") {
    const auto collect = [](wp<TS<i64>> key, wp<TS<i64>> value) {
        return operators::collect[type<TSD<i64, TS<i64>>>]("key"_n = passive(key), "value"_n = value);
    };

    CHECK(hg::run_graph(collect, {1, 1, 1, 2}, {10, 11, literal::SKIP, 20})
              .equals({{{1, 10}}, {{1, 11}}, literal::SKIP, {{2, 20}}}));
}

TEST_CASE("collect scalar values when either input ticks by default",
          "[feature:operator][series:tsd][scalar:integer][activity:active][transition:first-tick]"
          "[transition:update]") {
    const auto collect = [](wp<TS<i64>> key, wp<TS<i64>> value) {
        return operators::collect[type<TSD<i64, TS<i64>>>]("key"_n = key, "value"_n = value);
    };

    const auto actual = hg::run_graph(collect, {1, 2, literal::SKIP}, {10, literal::SKIP, literal::SKIP});
    CHECK(actual.equals({{{1, 10}}, {{2, 10}}, literal::SKIP}));
}

template <template <typename, auto...> typename Field> struct CollectPair {
    Field<TS<i64>> left;
    Field<TS<i64>> right;
};

TEST_CASE("collect snapshots a composite value when only the key ticks",
          "[feature:operator][series:tsd][series:tsb][schema:named][activity:active]"
          "[transition:first-tick][transition:update]") {
    const auto collect = [](wp<TS<i64>> key, wp<TSB<CollectPair>> value) {
        return operators::collect[type<TSD<i64, TSB<CollectPair>>>]("key"_n = key, "value"_n = value);
    };

    CHECK(hg::run_graph(collect, {1, 2, literal::SKIP},
                        {{{"left", 10}, {"right", 100}}, literal::SKIP, {{"right", 101}}})
              .equals({{{1, {{"left", 10}, {"right", 100}}}},
                       {{2, {{"left", 10}, {"right", 100}}}},
                       {{2, {{"right", 101}}}}}));
}

TEST_CASE("collect preserves passive key activity through graph forwarding and typed views",
          "[feature:operator][series:tsd][series:tsb][schema:named]"
          "[activity:passive][transition:update]") {
    const auto collect = graph([](wp<TS<i64>> key, wp<TSB<CollectPair>> value) {
        return operators::collect[type<TSD<i64, TSB<CollectPair>>>]("key"_n = key, "value"_n = value);
    });

    const auto forward = graph([=](wp<TS<i64>> key, wp<TSB<CollectPair>> value) {
        return collect(passive(key).as<TS<i64>>(), value);
    });

    CHECK(hg::run_graph(forward, {1, 2, 1},
                        {{{"left", 10}, {"right", 100}}, literal::SKIP, {{"right", 101}}})
              .equals({{{1, {{"left", 10}, {"right", 100}}}}, literal::SKIP, {{1, {{"right", 101}}}}}));
}

TEST_CASE("collect copies bundle deltas into independent dictionary items",
          "[feature:operator][series:tsd][series:tsb][schema:named][collection-change][validity:optional]"
          "[activity:active][transition:first-tick][transition:update]") {
    const auto collect = [](wp<TS<i64>> key, wp<TSB<CollectPair>> value) {
        return operators::collect[type<TSD<i64, TSB<CollectPair>>>]("key"_n = key, "value"_n = value);
    };

    CHECK(hg::run_graph(collect, {1, literal::SKIP, 2, literal::SKIP},
                              {{{"left", 10}, {"right", 100}}, {{"left", 11}},
                               {{"left", 20}, {"right", 200}}, {{"right", 201}}})
              .equals({{{1, {{"left", 10}, {"right", 100}}}},
                       {{1, {{"left", 11}}}},
                       {{2, {{"left", 20}, {"right", 200}}}},
                       {{2, {{"right", 201}}}}}));
}

TEST_CASE("collect copies nested dictionary deltas into the selected outer item",
          "[feature:operator][series:tsd][collection-change][validity:optional]"
          "[activity:active][transition:first-tick][transition:removal]") {
    const auto collect = [](wp<TS<i64>> key, wp<TSD<i64, TS<i64>>> value) {
        return operators::collect[type<TSD<i64, TSD<i64, TS<i64>>>>]("key"_n = key, "value"_n = value);
    };

    const auto actual = hg::run_graph(collect, {10, literal::SKIP, literal::SKIP},
                                      {{{1, 100}, {2, 200}}, {{1, literal::REMOVE}}, {{2, literal::REMOVE}}});
    CHECK(actual.equals({{{10, {{1, 100}, {2, 200}}}}, {{10, {{1, literal::REMOVE}}}},
                         {{10, {{2, literal::REMOVE}}}}}));
}

TEST_CASE("collect ignores nested removals absent from the selected item",
          "[feature:operator][series:tsd][collection-change][validity:optional]"
          "[activity:active][transition:first-tick][transition:removal]") {
    const auto collect = [](wp<TS<i64>> key, wp<TSD<i64, TS<i64>>> value) {
        return operators::collect[type<TSD<i64, TSD<i64, TS<i64>>>>]("key"_n = key, "value"_n = value);
    };

    const auto actual = hg::run_graph(collect, {10, 11}, {{{1, 100}, {2, 200}}, {{2, literal::REMOVE}}});
    CHECK(actual.equals({{{10, {{1, 100}, {2, 200}}}}, {{11, {}}}}));
}

TEST_CASE("collect copies fixed-list deltas into independent dictionary items",
          "[feature:operator][series:tsd][series:fixed-tsl][collection-change][validity:optional]"
          "[activity:active][transition:first-tick][transition:update]") {
    const auto collect = [](wp<TS<i64>> key, wp<TSL<TS<i64>, 2>> value) {
        return operators::collect[type<TSD<i64, TSL<TS<i64>, 2>>>]("key"_n = key, "value"_n = value);
    };

    CHECK(hg::run_graph(collect, {1, 2, 1}, {{{0, 10}, {1, 20}}, {{0, 30}}, {{1, 21}}})
              .equals({{{1, {{0, 10}, {1, 20}}}}, {{2, {{0, 30}}}}, {{1, {{1, 21}}}}}));
}

TEST_CASE("collect copies set deltas into independent dictionary items",
          "[feature:operator][series:tsd][series:tss][collection-change][validity:optional]"
          "[activity:active][transition:first-tick][transition:update][transition:removal]") {
    const auto collect = [](wp<TS<i64>> key, wp<TSS<i64>> value) {
        return operators::collect[type<TSD<i64, TSS<i64>>>]("key"_n = key, "value"_n = value);
    };

    const auto actual = hg::run_graph(collect, {1, 2, 2}, {{1, 2}, {3}, {literal::REMOVED(1)}});
    CHECK(actual.equals({{{1, {1, 2}}}, {{2, {3}}}, literal::SKIP}));
}

TEST_CASE("collect resets composite dictionary items before copying the current delta",
          "[feature:operator][series:tsd][series:tsb][schema:named][collection-change][validity:optional]"
          "[activity:active][transition:first-tick][transition:update][transition:removal]") {
    const auto collect = [](wp<TS<i64>> key, wp<TSB<CollectPair>> value, wp<TS<bool>> reset) {
        return operators::collect[type<TSD<i64, TSB<CollectPair>>>]("key"_n = key, "value"_n = value,
                                                                    "reset"_n = reset);
    };

    CHECK(hg::run_graph(collect, {1, literal::SKIP, literal::SKIP},
                              {{{"left", 10}, {"right", 100}}, literal::SKIP, {{"left", 11}}},
                              {literal::SKIP, true, literal::SKIP})
              .equals({{{1, {{"left", 10}, {"right", 100}}}}, {{1, literal::REMOVE}},
                       {{1, {{"left", 11}}}}}));
}

TEST_CASE("collect copies bundle deltas reached through a root reference",
          "[feature:operator][feature:reference][series:tsd][series:tsb][schema:named]"
          "[binding:reference-to-value][transition:first-tick][transition:update]") {
    const auto collect = [](wp<TSD<i64, TSB<CollectPair>>> values, wp<TS<i64>> key) {
        return operators::collect[type<TSD<i64, TSB<CollectPair>>>](
            "key"_n = key, "value"_n = operators::getitem(values, i64{1}));
    };

    CHECK(hg::run_graph(collect, {{{1, {{"left", 10}, {"right", 100}}}}, {{1, {{"left", 11}}}},
                                  {{1, {{"right", 101}}}}},
                              {10, 20, 20})
              .equals({{{10, {{"left", 10}, {"right", 100}}}},
                       {{20, {{"left", 11}}}},
                       {{20, {{"right", 101}}}}}));
}

TEST_CASE("collect samples a root dictionary reference when its selected key changes",
          "[feature:operator][feature:reference][series:tsd][series:tsb][schema:named]"
          "[binding:reference-to-value][transition:first-tick][transition:update]") {
    const auto collect = [](wp<TSD<i64, TSB<CollectPair>>> values, wp<TS<i64>> selected) {
        return operators::collect[type<TSD<i64, TSB<CollectPair>>>](
            "key"_n = i64{10}, "value"_n = operators::getitem(values, selected));
    };

    CHECK(hg::run_graph(collect,
                              {{{1, {{"left", 10}, {"right", 100}}},
                                {2, {{"left", 20}, {"right", 200}}}}, literal::SKIP,
                               {{2, {{"left", 21}}}}},
                              {1, 2, 2})
              .equals({{{10, {{"left", 10}, {"right", 100}}}},
                       {{10, {{"left", 20}, {"right", 200}}}},
                       {{10, {{"left", 21}}}}}));
}

template <template <typename, auto...> typename Field> struct CollectNested {
    Field<TSD<i64, TS<i64>>> values;
};

TEST_CASE("collect copies nested dictionary deltas reached through a root reference",
          "[feature:operator][feature:reference][series:tsd][series:tsb][schema:named]"
          "[binding:reference-to-value][transition:first-tick][transition:update][transition:removal]") {
    const auto collect = [](wp<TSB<CollectNested>> values, wp<TS<i64>> key) {
        return operators::collect[type<TSD<i64, TSD<i64, TS<i64>>>>](
            "key"_n = key, "value"_n = operators::getattr(values, util::symbol{"values"}));
    };

    const auto actual = hg::run_graph(collect,
                                      {{{"values", {{1, 100}, {2, 200}}}}, {{"values", {{1, 101}}}},
                                       {{"values", {{2, literal::REMOVE}}}}},
                                      {10, 20, 20});
    CHECK(actual.equals({{{10, {{1, 100}, {2, 200}}}},
                         {{20, {{1, 101}}}},
                         literal::SKIP}));
}

TEST_CASE("collect materializes free bundles without sharing them across keys",
          "[feature:operator][feature:reference][series:tsd][series:tsb][schema:named]"
          "[representation:free][binding:reference-to-value][transition:first-tick][transition:update]") {
    const auto make_bundle = graph([](wp<TS<i64>> left, wp<TS<i64>> right) {
        return bundle<CollectPair>("left"_n = left, "right"_n = right);
    });
    const auto collect = [&](wp<TS<i64>> key, wp<TS<i64>> left, wp<TS<i64>> right) {
        return operators::collect[type<TSD<i64, TSB<CollectPair>>>]("key"_n = key,
                                                                    "value"_n = make_bundle(left, right));
    };

    const auto actual = hg::run_graph(collect, {1, 2, 2}, {10, 20, literal::SKIP}, {100, 200, 201});
    CHECK(actual.equals({{{1, {{"left", 10}, {"right", 100}}}},
                         {{2, {{"left", 20}, {"right", 200}}}},
                         {{2, {{"right", 201}}}}}));
}

TEST_CASE("collect copies values from dictionary inputs that contain references",
          "[feature:operator][feature:reference][series:tsd][binding:reference-to-value]"
          "[transition:first-tick]") {
    const auto make_references = node([](In<REF<TS<i64>>> value, Out<TSD<i64, REF<TS<i64>>>> output) {
        output[1].copy(value);
    });
    const auto collect = [&](wp<TSD<i64, TS<i64>>> values) {
        return operators::collect[type<TSD<i64, TSD<i64, TS<i64>>>>](
            "key"_n = i64{10}, "value"_n = make_references(operators::getitem(values, i64{1})));
    };

    CHECK(hg::run_graph(collect, {{{1, 10}}}).equals({{{10, {{1, 10}}}}}));
}

TEST_CASE("collect into TSD resets while invalid and publishes simultaneous key and value",
          "[feature:operator][series:tsd][scalar:integer][collection-change][validity:optional]"
          "[transition:update][transition:invalidation]") {
    const auto collect = [](wp<TS<i64>> key, wp<TS<i64>> value, wp<TS<bool>> reset) {
        return operators::collect[type<TSD<i64, TS<i64>>>]("key"_n = key, "value"_n = value,
                                                            "reset"_n = reset);
    };

    CHECK(hg::run_graph(collect, {1, literal::SKIP, 2}, {10, literal::INVALID, 20},
                              {literal::SKIP, false, false})
              .equals({{{1, 10}}, {{1, literal::REMOVE}}, {{2, 20}}}));
}

TEST_CASE("collect reads changes through a selected TSD reference",
          "[feature:operator][feature:reference][series:value][scalar:list][binding:reference-to-value]"
          "[transition:first-tick][transition:update]") {
    const auto collect = [](wp<TSD<i64, TS<i64>>> values) {
        return operators::collect[type<TS<List<i64>>>](operators::getitem(values, i64{1}));
    };

    CHECK(hg::run_graph(collect, hg::input<TSD<i64, TS<i64>>>({{{1, 10}}, {{1, 20}}}))
              .equals({{10}, {10, 20}}));
}

TEST_CASE("collect requires a compatible explicit accumulating output type",
          "[feature:operator][feature:wiring][series:value][scalar:list]") {
    const auto wrong_shape = [](wp<TS<i64>> value) {
        return operators::collect[type<TS<i64>>](value);
    };
    const auto final_output = [](wp<TS<i64>> value) {
        return operators::collect[type<TS<List<i64>, TimeSeriesGuarantee::final>>](value);
    };
    const auto final_item = [](wp<TS<i64>> key, wp<TS<i64>> value) {
        return operators::collect[type<TSD<i64, TS<i64, TimeSeriesGuarantee::final>>>]("key"_n = key,
                                                                                       "value"_n = value);
    };
    const auto inferred_output = [](wp<TS<i64>> value) { return operators::collect(value); };

    CHECK_THROWS_AS(hg::run_graph(wrong_shape, {1}), WiringError);
    CHECK_THROWS_AS(hg::run_graph(final_output, {1}), WiringError);
    CHECK_THROWS_AS(hg::run_graph(final_item, {1}, {1}), WiringError);
    CHECK_THROWS_AS(hg::run_graph(inferred_output, {1}), WiringError);
}
