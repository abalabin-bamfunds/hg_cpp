#include <hg/graph.hpp>
#include <hg/library.hpp>
#include <hg/node.hpp>
#include <hg/run_graph.hpp>
#include <hg/testing/test_wiring.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/tsb/tsb_type.hpp>
#include <hg/time_series/tsd/tsd_type.hpp>
#include <hg/time_series/tsl/tsl.hpp>
#include <hg/time_series/tsl/tsl_type.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>

using namespace hg;
using namespace hg::literals;

TEST_CASE("take drop and step count valid events and preserve skipped ticks",
          "[feature:operator][series:value][transition:update]"
          "[transition:invalidation][transition:revalidation]") {
    const auto take = hg::graph([](wp<TS<i64>> value) { return operators::take(value, 2).as<TS<i64>>(); });
    const auto drop = hg::graph([](wp<TS<i64>> value) { return operators::drop(value, 2).as<TS<i64>>(); });
    const auto step = hg::graph([](wp<TS<i64>> value) { return operators::step(value, 2).as<TS<i64>>(); });

    CHECK(hg::run_graph(take, {1, literal::INVALID, 2, 3, literal::INVALID, 4})
              .equals({1, literal::INVALID, 2, literal::SKIP, literal::SKIP, literal::SKIP}));
    CHECK(hg::run_graph(drop, {1, literal::INVALID, 2, 3, literal::INVALID, 4})
              .equals({literal::SKIP, literal::SKIP, literal::SKIP, 3, literal::INVALID, 4}));
    CHECK(hg::run_graph(step, {1, 1, 2, literal::INVALID, 3, 4, 5})
              .equals({1, literal::SKIP, 2, literal::INVALID, literal::SKIP, 4, literal::SKIP}));
}

TEST_CASE("counted operators validate their counts and handle zero",
          "[feature:operator][feature:wiring]") {
    const auto take_none = hg::graph([](wp<TS<i64>> value) { return operators::take(value, 0).as<TS<i64>>(); });
    const auto drop_none = hg::graph([](wp<TS<i64>> value) { return operators::drop(value, 0).as<TS<i64>>(); });
    const auto step_every_event =
        hg::graph([](wp<TS<i64>> value) { return operators::step(value, 1).as<TS<i64>>(); });

    CHECK(hg::run_graph(take_none, {1, 2}).equals({literal::SKIP, literal::SKIP}));
    CHECK(hg::run_graph(drop_none, {1, 2}).equals({1, 2}));
    CHECK(hg::run_graph(step_every_event, {1, 2}).equals({1, 2}));
    CHECK_THROWS_AS(hg::run_graph(
                        [](wp<TS<i64>> value) { return operators::take(value, -1); }, {1}),
                    WiringError);
    CHECK_THROWS_AS(hg::run_graph(
                        [](wp<TS<i64>> value) { return operators::drop(value, -1); }, {1}),
                    WiringError);
    CHECK_THROWS_AS(hg::run_graph(
                        [](wp<TS<i64>> value) { return operators::step(value, 0); }, {1}),
                    WiringError);
}

TEST_CASE("take and drop select events by duration without sampling at the boundary",
          "[feature:operator][series:value]"
          "[transition:update][transition:invalidation][transition:revalidation]") {
    const auto take = [](wp<TS<i64>> value) { return operators::take(value, timedelta_t{3}); };
    const auto drop = [](wp<TS<i64>> value) { return operators::drop(value, timedelta_t{3}); };

    CHECK(hg::run_graph(take, {1, literal::INVALID, 2, literal::INVALID, 3, 4})
              .equals<i64>({1, std::nullopt, 2, std::nullopt, std::nullopt, std::nullopt}));
    CHECK(hg::run_graph(drop, {1, literal::INVALID, 2, literal::INVALID, 3, 4})
              .equals<i64>({std::nullopt, std::nullopt, std::nullopt, std::nullopt, 3, 4}));

    const auto delayed_take = [](wp<TS<i64>> value) { return operators::take(value, timedelta_t{2}); };
    const auto delayed_drop = [](wp<TS<i64>> value) { return operators::drop(value, timedelta_t{2}); };
    CHECK(hg::run_graph(delayed_take, {literal::SKIP, 10, 20, 30, 40})
              .equals<i64>({std::nullopt, 10, 20, std::nullopt, std::nullopt}));
    CHECK(hg::run_graph(delayed_drop, {literal::SKIP, 10, 20, 30, 40})
              .equals<i64>({std::nullopt, std::nullopt, std::nullopt, 30, 40}));
    CHECK(hg::run_graph(delayed_take, {10, literal::SKIP, literal::SKIP, 20})
              .equals<i64>({10, std::nullopt, std::nullopt, std::nullopt}));
    CHECK(hg::run_graph(delayed_drop, {10, literal::SKIP, literal::SKIP, 20})
              .equals<i64>({std::nullopt, std::nullopt, std::nullopt, 20}));

    const auto duration_slice = [](wp<TS<i64>> value) {
        return operators::slice_(value, timedelta_t{1}, timedelta_t{4}, 2);
    };
    CHECK(hg::run_graph(duration_slice, {1, 2, 3, 4, 5})
              .equals<i64>({std::nullopt, 2, std::nullopt, 4, std::nullopt}));

    const auto valid_take = [](wp<TS<i64>> value) {
        return operators::valid(operators::take(value, timedelta_t{3}));
    };
    const auto valid_drop = [](wp<TS<i64>> value) {
        return operators::valid(operators::drop(value, timedelta_t{3}));
    };
    CHECK(hg::run_graph(valid_take, {10, literal::INVALID, 20, literal::INVALID, 30})
              .equals<bool>({true, false, true, std::nullopt, std::nullopt}));
    const auto valid_drop_result = hg::run_graph(valid_drop, {10, literal::INVALID, 20, literal::INVALID, 30});
    CHECK(valid_drop_result.equals<bool>({false, std::nullopt, std::nullopt, std::nullopt, true}));

    const auto take_none = [](wp<TS<i64>> value) { return operators::take(value, timedelta_t{}); };
    const auto drop_none = [](wp<TS<i64>> value) { return operators::drop(value, timedelta_t{}); };
    CHECK(hg::run_graph(take_none, {1, 2}).equals<i64>({std::nullopt, std::nullopt}));
    CHECK(hg::run_graph(drop_none, {1, 2}).equals<i64>({1, 2}));
    CHECK_THROWS_AS(hg::run_graph([](wp<TS<i64>> value) { return operators::take(value, timedelta_t{-1}); }, {1}),
                    WiringError);
    CHECK_THROWS_AS(hg::run_graph([](wp<TS<i64>> value) { return operators::drop(value, timedelta_t{-1}); }, {1}),
                    WiringError);
}

TEST_CASE("duration take and drop merge to preserve input ticks across the boundary",
          "[feature:operator][feature:merge][series:value][transition:update]") {
    const auto roundtrip = [](wp<TS<i64>> value) {
        const auto duration = timedelta_t{2};
        return operators::merge(operators::take(value, duration), operators::drop(value, duration));
    };

    CHECK(hg::run_graph(roundtrip, {literal::SKIP, 10, 20, 30, 30})
              .equals<i64>({std::nullopt, 10, 20, 30, 30}));
    CHECK(hg::run_graph(roundtrip, {10, 20, literal::SKIP, 30})
              .equals<i64>({10, 20, std::nullopt, 30}));
}

TEST_CASE("duration lag uses delay semantics",
          "[feature:operator][feature:timed-scheduling][series:value][transition:invalidation]") {
    const auto lag = [](wp<TS<i64>> value) { return operators::lag(value, timedelta_t{2}); };
    CHECK(hg::run_graph(lag, {10, literal::INVALID, 20, 30})
              .equals({literal::SKIP, literal::SKIP, 10, literal::INVALID, 20, 30}));
}

TEST_CASE("slice selects valid root events and does not forward invalidations after stop",
          "[feature:operator][series:value][transition:update][transition:invalidation]") {
    const auto slice = [](wp<TS<i64>> value) { return operators::slice_(value, 1, 5, 2); };
    CHECK(hg::run_graph(slice, {10, literal::INVALID, 20, 30, 40, 50, literal::INVALID, 60})
              .equals<i64>({std::nullopt, std::nullopt, 20, std::nullopt,
                            40, std::nullopt, std::nullopt, std::nullopt}));

    const auto after_stop = [](wp<TS<i64>> value) { return operators::slice_(value, 0, 2); };
    CHECK(hg::run_graph(after_stop, {10, 20, literal::INVALID, 30})
              .equals<i64>({10, 20, std::nullopt, std::nullopt}));
    CHECK(hg::run_graph([](wp<TS<i64>> value) { return operators::slice_(value, 2, 2); }, {1, 2})
              .equals<i64>({std::nullopt, std::nullopt}));
    CHECK_THROWS_AS(hg::run_graph([](wp<TS<i64>> value) { return operators::slice_(value, 2, 1); }, {1}),
                    WiringError);
    CHECK_THROWS_AS(hg::run_graph([](wp<TS<i64>> value) { return operators::slice_(value, 0, 1, 0); }, {1}),
                    WiringError);
    CHECK_THROWS_AS(hg::run_graph(
                        [](wp<TS<i64>> value) { return operators::slice_(value, i64{0}, timedelta_t{1}); }, {1}),
                    WiringError);
}

TEST_CASE("until_true emits the stopping tick and keeps its terminal value",
          "[feature:operator][series:value][transition:invalidation][transition:revalidation]") {
    const auto until_true = [](wp<TS<bool>> condition) { return operators::until_true(condition); };

    CHECK(hg::run_graph(until_true, {false, false, true, false})
              .equals({false, false, true, literal::SKIP}));
    CHECK(hg::run_graph(until_true, {false, literal::INVALID, true, false})
              .equals({false, literal::INVALID, true, literal::SKIP}));
    CHECK(hg::run_graph(until_true, {false, true, literal::INVALID, false})
              .equals({false, true, literal::SKIP, literal::SKIP}));
}

TEST_CASE("freeze snapshots its terminating value and preserves it after invalidation",
          "[feature:operator][series:value][transition:invalidation][transition:revalidation]") {
    const auto frozen_sample = [](wp<TS<bool>> condition, wp<TS<i64>> value, wp<TS<i64>> signal) {
        return operators::sample(signal, operators::freeze(condition, value));
    };

    CHECK(hg::run_graph(frozen_sample, {false, literal::INVALID, false, true, false, false},
                        {10, 20, 30, 40, 50, literal::INVALID},
                        {0, literal::SKIP, 2, 3, 4, 5})
              .equals({10, literal::SKIP, 30, 40, 40, 40}));

    const auto is_valid = [](wp<TS<bool>> condition, wp<TS<i64>> value) {
        return operators::valid(operators::freeze(condition, value));
    };
    CHECK(hg::run_graph(is_valid, {false, literal::INVALID, false, true}, {10, 20, 30, 40})
              .equals({true, false, true, literal::SKIP}));

    const auto frozen_constant = [](wp<TS<bool>> condition, wp<TS<i64>> signal) {
        return operators::sample(signal, operators::freeze(condition, operators::const_(i64{10})));
    };
    CHECK(hg::run_graph(frozen_constant, {false, literal::INVALID, false, true, false}, {0, 1, 2, 3, 4})
              .equals<i64>({10, std::nullopt, 10, 10, 10}));
}

TEST_CASE("freeze snapshots dereferenced collection items",
          "[feature:operator][feature:reference][series:fixed-tsl][transition:update]") {
    const auto frozen_sum = [](wp<TS<bool>> condition, wp<TSD<i64, TS<i64>>> dictionary,
                               wp<TS<i64>> signal) {
        const auto values = tsl(std::array{operators::getitem(dictionary, i64{1}),
                                           operators::getitem(dictionary, i64{2})});
        const auto frozen = operators::freeze(condition, values);
        return operators::sample(signal, operators::sum_(frozen).as<TS<i64>>()).as<TS<i64>>();
    };

    CHECK(hg::run_graph(frozen_sum, {false, true, false, false},
                        {{{1, 10}, {2, 20}}, {{1, 11}, {2, 21}}, {{1, 12}, {2, 22}},
                         {{1, literal::REMOVE}, {2, literal::REMOVE}}},
                        {0, 1, 2, 3})
              .equals({30, 32, 32, 32}));
}

TEST_CASE("slice samples complete collection state after skipped events",
          "[feature:operator][series:tsd][transition:addition][transition:removal]") {
    const auto slice_sum = [](wp<TSD<i64, TS<i64>>> value) {
        return operators::sum_(operators::slice_(value, 1, 3)).as<TS<i64>>();
    };

    CHECK(hg::run_graph(slice_sum, {{{1, 10}}, {{2, 20}}, {{1, literal::REMOVE}, {3, 30}}, {{4, 40}}})
              .equals<i64>({std::nullopt, 30, 50, std::nullopt}));

    const auto strided_slice_sum = [](wp<TSD<i64, TS<i64>>> value) {
        return operators::sum_(operators::slice_(value, 1, 5, 2)).as<TS<i64>>();
    };
    CHECK(hg::run_graph(strided_slice_sum,
                        {{{1, 10}}, {{2, 20}}, {{1, literal::REMOVE}, {3, 30}}, {{4, 40}},
                         {{2, literal::REMOVE}}})
              .equals<i64>({std::nullopt, 30, std::nullopt, 90, std::nullopt}));
}

TEST_CASE("initial skips and invalidations do not consume selected events",
          "[feature:operator][feature:validity][series:value]"
          "[transition:first-tick][transition:invalidation]") {
    const auto take = hg::graph([](wp<TS<i64>> value) { return operators::take(value, 2).as<TS<i64>>(); });
    const auto drop = hg::graph([](wp<TS<i64>> value) { return operators::drop(value, 1).as<TS<i64>>(); });
    const auto step = hg::graph([](wp<TS<i64>> value) { return operators::step(value, 2).as<TS<i64>>(); });
    CHECK(hg::run_graph(take, {literal::SKIP, literal::INVALID, 10, literal::SKIP, 20, 30})
              .equals({literal::SKIP, literal::SKIP, 10, literal::SKIP, 20, literal::SKIP}));
    CHECK(hg::run_graph(drop, {literal::SKIP, literal::INVALID, 10, literal::SKIP, 20, 30})
              .equals({literal::SKIP, literal::SKIP, literal::SKIP, literal::SKIP, 20, 30}));
    CHECK(hg::run_graph(step, {literal::SKIP, literal::INVALID, 10, literal::SKIP, 20, 30})
              .equals({literal::SKIP, literal::SKIP, 10, literal::SKIP, literal::SKIP, 30}));
}

TEST_CASE("drop and step reconcile skipped dictionary changes before publishing",
          "[feature:operator][series:tsd]"
          "[transition:addition][transition:removal]") {
    const auto drop_sum = hg::graph([](wp<TSD<i64, TS<i64>>> value) {
        return operators::sum_(operators::drop(value, 1)).as<TS<i64>>();
    });
    const auto step_sum = hg::graph([](wp<TSD<i64, TS<i64>>> value) {
        return operators::sum_(operators::step(value, 2)).as<TS<i64>>();
    });

    CHECK(hg::run_graph(drop_sum, {{{1, 10}, {2, 20}}, {{2, 21}, {3, 30}}, {{2, literal::REMOVE}, {4, 40}}})
              .equals({literal::SKIP, 61, 80}));
    CHECK(hg::run_graph(step_sum, {{{1, 10}, {2, 20}}, {{2, 21}, {3, 30}}, {{2, literal::REMOVE}, {4, 40}}})
              .equals({30, literal::SKIP, 80}));
}

TEST_CASE("duration drop samples complete dictionary state after skipped changes",
          "[feature:operator][series:tsd][transition:addition][transition:removal]") {
    const auto drop_sum = [](wp<TSD<i64, TS<i64>>> value) {
        return operators::sum_(operators::drop(value, timedelta_t{2})).as<TS<i64>>();
    };

    CHECK(hg::run_graph(drop_sum,
                        {literal::SKIP, {{1, 10}}, {{2, 20}}, {{1, literal::REMOVE}, {3, 30}},
                         {{2, literal::REMOVE}, {4, 40}}})
              .equals<i64>({std::nullopt, std::nullopt, std::nullopt, 50, 70}));
}

template <template <typename, auto...> typename Field> struct changing_pair {
    Field<TS<i64>> first;
    Field<TS<i64>> second;
};

TEST_CASE("step copies the current free TSL and TSB after skipped updates",
          "[feature:operator][series:fixed-tsl][series:tsb][transition:update]") {
    const auto sum_bundle = node([](In<TSB<changing_pair>, all_valid> values) {
        return *values->first + *values->second;
    });
    const auto step_list = hg::graph([](wp<TS<i64>> first, wp<TS<i64>> second) {
        const auto values = tsl(std::array{first, second});
        return operators::sum_(operators::step(values, 2)).as<TS<i64>>();
    });
    const auto step_bundle = hg::graph([&](wp<TS<i64>> first, wp<TS<i64>> second) {
        const auto values = bundle<changing_pair>(first, second);
        return sum_bundle(operators::step(values, 2));
    });

    CHECK(hg::run_graph(step_list, {1, 2}, {10, literal::SKIP, 20})
              .equals({11, literal::SKIP, 22}));
    CHECK(hg::run_graph(step_bundle, {1, 2}, {10, literal::SKIP, 20})
              .equals({11, literal::SKIP, 22}));
}

TEST_CASE("step follows TSS and TSD references through invalid targets and revalidation",
          "[feature:operator][series:reference][series:tss][series:tsd]"
          "[transition:invalidation][transition:revalidation][transition:update]") {
    const auto select_set = node([](In<TS<i64>> cycle, In<REF<TSS<i64>>, passive> populated,
                                    In<REF<TSS<i64>>, passive> invalid, Out<REF<TSS<i64>>> output) {
        output.copy(*cycle == 1 ? invalid : populated);
    });
    const auto set_sum = hg::graph([&](wp<TS<i64>> cycle, wp<TSS<i64>> populated, wp<TSS<i64>> invalid) {
        return operators::sum_(operators::step(select_set(cycle, populated, invalid), 2)).as<TS<i64>>();
    });

    CHECK(hg::run_graph(set_sum, ticks({0, 1, 2, 3}), ticks({{1}, literal::SKIP, {2}, {3}}), ticks({}))
              .equals({1, literal::INVALID, literal::SKIP, 6}));

    const auto select_dictionary = node([](In<TS<i64>> cycle, In<REF<TSD<i64, TS<i64>>>, passive> populated,
                                           In<REF<TSD<i64, TS<i64>>>, passive> invalid,
                                           Out<REF<TSD<i64, TS<i64>>>> output) {
        output.copy(*cycle == 1 ? invalid : populated);
    });
    const auto dictionary_sum = hg::graph([&](wp<TS<i64>> cycle, wp<TSD<i64, TS<i64>>> populated,
                                              wp<TSD<i64, TS<i64>>> invalid) {
        return operators::sum_(operators::step(select_dictionary(cycle, populated, invalid), 2))
            .as<TS<i64>>();
    });

    CHECK(hg::run_graph(dictionary_sum, ticks({0, 1, 2, 3}),
                        ticks({{{1, 10}}, literal::SKIP, {{2, 20}}, {{3, 30}}}), ticks({}))
              .equals({10, literal::INVALID, literal::SKIP, 60}));
}

template <template <typename, auto...> typename Field> struct changing_and_constant {
    Field<TS<i64>> changing;
    Field<TS<i64, TimeSeriesGuarantee::const_>> constant;
};

TEST_CASE("take preserves item guarantees and forwards only changed bundle items",
          "[feature:operator][feature:type-system]"
          "[series:tsb][guarantee:const][guarantee:final]") {
    const auto observe_constant = node([](In<TSB<changing_and_constant>> values) {
        return values.item_updated(1);
    });
    const auto graph = hg::graph([&](wp<TS<i64>> value) {
        return observe_constant(operators::take(
            bundle<changing_and_constant>(value, operators::const_(i64{1})), 2));
    });

    CHECK(hg::run_graph(graph, {10, 20, 30}).equals({true, false, literal::SKIP}));

    testing::test_wiring([] {
        auto &wiring = WiringContext::current().wiring();
        const auto &constant = wiring.borrowed_input(TS<i64, TimeSeriesGuarantee::const_>::type());
        const auto &constant_list = wiring.borrowed_input(
            TSL<TS<i64, TimeSeriesGuarantee::const_>, 2, TimeSeriesGuarantee::const_>::type());

        CHECK(&operators::take(constant, 1).type() == &TS<i64, TimeSeriesGuarantee::const_>::type());
        CHECK(&operators::take(constant, 0).type() == &TS<i64, TimeSeriesGuarantee::final>::type());

        const auto &dropped = type_cast<TimeSeriesListType>(operators::drop(constant_list, 1).type());
        const auto &stepped = type_cast<TimeSeriesListType>(operators::step(constant_list, 2).type());
        CHECK(dropped.guarantee().value() == TimeSeriesGuarantee::final);
        CHECK(dropped.item_type().guarantee().value() == TimeSeriesGuarantee::final);
        CHECK(stepped.guarantee().value() == TimeSeriesGuarantee::final);
        CHECK(stepped.item_type().guarantee().value() == TimeSeriesGuarantee::final);

        const auto &deduplicated_list = wiring.borrowed_input(
            TSL<TS<i64, TimeSeriesGuarantee::deduplicated>, 2, TimeSeriesGuarantee::deduplicated>::type());
        const auto &limited_deduplicated =
            type_cast<TimeSeriesListType>(operators::drop(deduplicated_list, 1).type());
        CHECK(limited_deduplicated.guarantee().value() == TimeSeriesGuarantee::deduplicated);
        CHECK(limited_deduplicated.item_type().guarantee().value() == TimeSeriesGuarantee::deduplicated);

        const auto &strong_child_list = wiring.borrowed_input(
            TSL<TS<i64, TimeSeriesGuarantee::const_>, 2, TimeSeriesGuarantee::ordinary>::type());
        const auto &limited_strong_child =
            type_cast<TimeSeriesListType>(operators::step(strong_child_list, 2).type());
        CHECK(limited_strong_child.guarantee().value() == TimeSeriesGuarantee::ordinary);
        CHECK(limited_strong_child.item_type().guarantee().value() == TimeSeriesGuarantee::ordinary);

        const auto &final_list = wiring.borrowed_input(
            TSL<TS<i64, TimeSeriesGuarantee::final>, 2, TimeSeriesGuarantee::final>::type());
        const auto &limited_final = type_cast<TimeSeriesListType>(operators::step(final_list, 2).type());
        CHECK(limited_final.guarantee().value() == TimeSeriesGuarantee::final);
        CHECK(limited_final.item_type().guarantee().value() == TimeSeriesGuarantee::final);
    });
}

TEST_CASE("take follows ordinary reference target updates",
          "[feature:operator][series:reference]"
          "[binding:reference-to-value][transition:update]") {
    const auto bind_reference = node([](In<REF<TS<i64>>> value, Out<REF<TS<i64>>> output) {
        output.copy(value);
    });
    const auto graph = hg::graph([&](wp<TS<i64>> value) {
        return operators::take(bind_reference(value), 2).as<TS<i64>>();
    });

    CHECK(hg::run_graph(graph, {10, 20, 30, 40})
              .equals({10, 20, literal::SKIP, literal::SKIP}));
}

TEST_CASE("take state is independent for switch branches and map keys",
          "[feature:operator][feature:map][feature:switch][feature:nested-graph]"
          "[feature:lifecycle][series:tsd][shape:nested]") {
    const auto switched = hg::graph([](wp<TS<i64>> selector, wp<TS<i64>> value) {
        const auto take_branch = [](wp<TS<i64>> input) { return operators::take(input, 2).as<TS<i64>>(); };
        const auto pass_branch = [](wp<TS<i64>> input) { return input; };
        return switch_(selector, cases{case_(i64{1}, take_branch), case_(i64{0}, pass_branch)}, value)
            .as<TS<i64>>();
    });
    CHECK(hg::run_graph(switched, {1, 1, 0, 1, 1, 1}, {10, 20, 30, 40, 50, 60})
              .equals({10, 20, 30, 40, 50, literal::SKIP}));

    const auto mapped_sum = hg::graph([](wp<TSD<i64, TS<i64>>> values) {
        const auto selected = map([](wp<TS<i64>> input) { return operators::take(input, 2).as<TS<i64>>(); }, values);
        return operators::sum_(selected).as<TS<i64>>();
    });
    CHECK(hg::run_graph(mapped_sum,
                              {{{1, 10}, {2, 100}}, {{1, 11}}, {{1, 12}, {2, 101}}, {{2, 102}}, {{2, 103}}})
              .equals({110, 111, 112, literal::SKIP, literal::SKIP}));

    CHECK(hg::run_graph(mapped_sum,
                              {{{1, 10}}, {{1, literal::REMOVE}}, {{1, 20}}, {{1, 21}}, {{1, 22}}})
              .equals({10, 0, 20, 21, literal::SKIP}));
}

template <template <typename, auto...> typename Field> struct cascaded_take_branch {
    Field<TSD<string, TS<double>>> direct;
    Field<TSD<string, TS<double>>> gated;
};

template <template <typename, auto...> typename Field> struct cascaded_take_frame {
    Field<TSB<cascaded_take_branch>> item;
    Field<TSD<string, TSB<cascaded_take_branch>>> items;
};

TEST_CASE("take keeps the initial map of branches across nested switch replacement",
          "[feature:operator][feature:map][feature:switch][feature:nested-graph]"
          "[feature:reference][feature:lifecycle][series:tsd][series:tsb][series:reference]"
          "[binding:reference-to-value][schema:named][shape:deeply-nested]"
          "[transition:update][transition:removal][transition:addition]") {
    const auto increment = graph("name"_n = "increment_branch_values",
                                 [](wp<TS<double>> value) { return value + 1.0; });

    const auto empty_values = node([](Out<TSD<string, TS<double>>>) {});

    const auto build_branch = graph(
        "name"_n = "build_take_branch",
        [=](wp<TSD<string, TS<double>>> values, wp<TS<bool>> gate) {
            const auto direct = map(increment, values);
            const auto gated = switch_(gate,
                                      cases{case_(true, [](auto input) { return input; }),
                                            case_(false, [=](auto) { return empty_values(); })},
                                      direct);
            return bundle<cascaded_take_branch>("direct"_n = direct, "gated"_n = gated);
        });

    const auto build_frame = graph(
        "name"_n = "build_take_frame",
        [=](wp<TSD<string, TSD<string, TS<double>>>> values, wp<TS<bool>> gate) {
            const auto items = map(build_branch, values, pass_through(gate));
            return bundle<cascaded_take_frame>("item"_n = items["branch_0"], "items"_n = items);
        });

    const auto tested = [=](wp<TSD<string, TSD<string, TS<double>>>> branches,
                            wp<TS<bool>> outer_gate, wp<TS<bool>> inner_gate) {
        const auto frame = switch_(outer_gate,
                                   cases{case_(false, build_frame), case_(true, build_frame)},
                                   branches, inner_gate)
                               .as<TSB<cascaded_take_frame>>();

        // hgraph's frame.items is value-valued, so take the same representation before limiting ticks.
        const auto items = frame->items.as<TSD<string, TSB<cascaded_take_branch>>>();
        return operators::take(items, 1);
    };

    const auto actual = hg::run_graph(
        tested,
        {{{"branch_0", {{"k00", 1.0}, {"k01", 2.0}, {"k02", 3.0}, {"k03", 4.0}, {"k04", 5.0}}},
          {"branch_1", {{"k00", 1.0}, {"k01", 2.0}, {"k02", 3.0}, {"k03", 4.0}, {"k04", 5.0}}},
          {"branch_2", {{"k00", 1.0}, {"k01", 2.0}, {"k02", 3.0}, {"k03", 4.0}, {"k04", 5.0}}}},
         literal::SKIP, literal::SKIP,
         {{"branch_0", {{"k00", literal::REMOVE}, {"k01", literal::REMOVE}}},
          {"branch_1", {{"k00", literal::REMOVE}, {"k01", literal::REMOVE}}}},
         literal::SKIP,
         {{"branch_0", {{"extra", 10.0}}},
          {"branch_1", {{"extra", 10.0}}},
          {"branch_2", {{"k00", literal::REMOVE}, {"extra", 10.0}}}}},
        {false, literal::SKIP, true, literal::SKIP, literal::SKIP, literal::SKIP},
        {false, literal::SKIP, literal::SKIP, literal::SKIP, true, literal::SKIP});

    CHECK(actual.equals({
        {{"branch_0", {{"direct", {{"k00", 2.0}, {"k01", 3.0}, {"k02", 4.0}, {"k03", 5.0}, {"k04", 6.0}}}}},
         {"branch_1", {{"direct", {{"k00", 2.0}, {"k01", 3.0}, {"k02", 4.0}, {"k03", 5.0}, {"k04", 6.0}}}}},
         {"branch_2", {{"direct", {{"k00", 2.0}, {"k01", 3.0}, {"k02", 4.0}, {"k03", 5.0}, {"k04", 6.0}}}}}},
        literal::SKIP, literal::SKIP, literal::SKIP, literal::SKIP, literal::SKIP}));
}
