#include <hg/library.hpp>
#include <hg/run_graph.hpp>
#include <hg/testing/test_wiring.hpp>
#include <hg/time_series/tsl/tsl.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <limits>

using namespace hg;
using namespace hg::literals;

TEST_CASE("TSS reductions read the complete current membership",
          "[feature:operator][series:tss][scalar:i64][shape:single-node][transition:addition]"
          "[transition:removal]") {
    const auto sum = [](wp<TSS<i64>> values) { return operators::sum_("values"_n = values); };
    const auto minimum = [](wp<TSS<i64>> values) { return operators::min_("values"_n = values); };
    const auto maximum = [](wp<TSS<i64>> values) { return operators::max_("values"_n = values); };
    const auto mean = [](wp<TSS<i64>> values) { return operators::mean("values"_n = values); };
    const auto run = [](auto operation) {
        const auto graph = [operation](wp<TSS<i64>> values) { return operation(values); };
        return hg::run_graph(graph,
                                   {{1, 2}, {3}, {literal::REMOVED(1), 4},
                                    {literal::REMOVED(2), literal::REMOVED(3), literal::REMOVED(4)}});
    };

    CHECK(run(sum).equals<i64>({3, 6, 9, 0}));
    CHECK(run(minimum).equals<i64>({1, 1, 2, std::nullopt}));
    CHECK(run(maximum).equals<i64>({2, 3, 4, std::nullopt}));
    CHECK(run(mean).equals<double>({1.5, 2.0, 3.0, std::nullopt}));
}

TEST_CASE("min_ reduces date-time TSS values through removal and re-addition",
          "[feature:operator][series:tss][scalar:evaluation-time][validity:optional]"
          "[transition:removal][transition:invalidation][transition:revalidation]") {
    const auto minimum = [](wp<TSS<date_time_t>> values) { return operators::min_(opt(values)); };
    const auto first = MIN_DT + timedelta_t{1};
    const auto second = MIN_DT + timedelta_t{2};

    const auto actual = hg::run_graph(
        minimum, hg::input<TSS<date_time_t>>({{second, first}, {literal::REMOVED(first)},
                                              {literal::REMOVED(second)}, {second}, literal::INVALID,
                                              {first}}));

    CHECK(actual.equals<date_time_t>({first, second, std::nullopt, second, std::nullopt, first}));
}

TEST_CASE("TSD reductions gate invalid items and optional reductions skip them",
          "[feature:operator][series:tsd][scalar:i64][shape:single-node][validity:all-valid]"
          "[validity:optional][transition:invalidation][transition:revalidation][transition:removal]") {
    const auto sum = [](wp<TSD<i64, TS<i64>>> values) { return operators::sum_("values"_n = values); };
    const auto optional_sum = [](wp<TSD<i64, TS<i64>>> values) {
        return operators::sum_("values"_n = opt(values));
    };
    const auto minimum = [](wp<TSD<i64, TS<i64>>> values) { return operators::min_("values"_n = values); };
    const auto optional_minimum = [](wp<TSD<i64, TS<i64>>> values) {
        return operators::min_("values"_n = opt(values));
    };
    const auto maximum = [](wp<TSD<i64, TS<i64>>> values) { return operators::max_("values"_n = values); };
    const auto optional_maximum = [](wp<TSD<i64, TS<i64>>> values) {
        return operators::max_("values"_n = opt(values));
    };
    const auto mean = [](wp<TSD<i64, TS<i64>>> values) { return operators::mean("values"_n = values); };
    const auto optional_mean = [](wp<TSD<i64, TS<i64>>> values) {
        return operators::mean("values"_n = opt(values));
    };
    const auto run = [](auto operation) {
        const auto graph = [operation](wp<TSD<i64, TS<i64>>> values) { return operation(values); };
        return hg::run_graph(
            graph,
            {{{1, 10}, {2, 20}},
             {{1, literal::INVALID}, {2, 30}},
             {{1, literal::REMOVE}, {2, 20}}});
    };

    CHECK(run(sum).equals<i64>({30, std::nullopt, 20}));
    CHECK(run(optional_sum).equals<i64>({30, 30, 20}));
    CHECK(run(minimum).equals<i64>({10, std::nullopt, 20}));
    CHECK(run(optional_minimum).equals<i64>({10, 30, 20}));
    CHECK(run(maximum).equals<i64>({20, std::nullopt, 20}));
    CHECK(run(optional_maximum).equals<i64>({20, 30, 20}));
    CHECK(run(mean).equals<double>({15.0, std::nullopt, 20.0}));
    CHECK(run(optional_mean).equals<double>({15.0, 30.0, 20.0}));
}

TEST_CASE("TSL reductions scan fixed items and optional reductions skip invalid items",
          "[feature:operator][series:fixed-tsl][scalar:i64][shape:single-node][validity:all-valid]"
          "[validity:optional][transition:invalidation]") {
    const auto sum = [](wp<TS<i64>> first, wp<TS<i64>> second) {
        return operators::sum_("values"_n = tsl(std::array{first, second}));
    };
    const auto optional_sum = [](wp<TS<i64>> first, wp<TS<i64>> second) {
        return operators::sum_("values"_n = opt(tsl(std::array{first, second})));
    };
    const auto minimum = [](wp<TS<i64>> first, wp<TS<i64>> second) {
        return operators::min_("values"_n = tsl(std::array{first, second}));
    };
    const auto optional_minimum = [](wp<TS<i64>> first, wp<TS<i64>> second) {
        return operators::min_("values"_n = opt(tsl(std::array{first, second})));
    };
    const auto maximum = [](wp<TS<i64>> first, wp<TS<i64>> second) {
        return operators::max_("values"_n = tsl(std::array{first, second}));
    };
    const auto optional_maximum = [](wp<TS<i64>> first, wp<TS<i64>> second) {
        return operators::max_("values"_n = opt(tsl(std::array{first, second})));
    };
    const auto mean = [](wp<TS<i64>> first, wp<TS<i64>> second) {
        return operators::mean("values"_n = tsl(std::array{first, second}));
    };
    const auto optional_mean = [](wp<TS<i64>> first, wp<TS<i64>> second) {
        return operators::mean("values"_n = opt(tsl(std::array{first, second})));
    };
    CHECK(hg::run_graph(sum, {1, 2, literal::INVALID, 4},
                              {10, literal::SKIP, 20, literal::INVALID})
              .equals<i64>({11, 12, std::nullopt, std::nullopt}));
    CHECK(hg::run_graph(optional_sum, {1, 2, literal::INVALID, 4},
                              {10, literal::SKIP, 20, literal::INVALID})
              .equals<i64>({11, 12, 20, 4}));
    CHECK(hg::run_graph(mean, {1, 2, literal::INVALID, 4},
                              {10, literal::SKIP, 20, literal::INVALID})
              .equals<double>({5.5, 6.0, std::nullopt, std::nullopt}));
    CHECK(hg::run_graph(optional_mean, {1, 2, literal::INVALID, 4},
                              {10, literal::SKIP, 20, literal::INVALID})
              .equals<double>({5.5, 6.0, 20.0, 4.0}));
    CHECK(hg::run_graph(minimum, {1, 2, literal::INVALID, 4},
                              {10, literal::SKIP, 20, literal::INVALID})
              .equals<i64>({1, 2, std::nullopt, std::nullopt}));
    CHECK(hg::run_graph(optional_minimum, {1, 2, literal::INVALID, 4},
                              {10, literal::SKIP, 20, literal::INVALID})
              .equals<i64>({1, 2, 20, 4}));
    CHECK(hg::run_graph(maximum, {1, 2, literal::INVALID, 4},
                              {10, literal::SKIP, 20, literal::INVALID})
              .equals<i64>({10, 10, std::nullopt, std::nullopt}));
    CHECK(hg::run_graph(optional_maximum, {1, 2, literal::INVALID, 4},
                              {10, literal::SKIP, 20, literal::INVALID})
              .equals<i64>({10, 10, 20, 4}));
}

TEST_CASE("collection reductions accept native fixed TSL inputs",
          "[feature:operator][series:fixed-tsl][scalar:i64][representation:native]"
          "[validity:all-valid][validity:optional][transition:invalidation]") {
    const auto sum = [](wp<TSL<TS<i64>, 2>> values) { return operators::sum_("values"_n = values); };
    const auto optional_sum = [](wp<TSL<TS<i64>, 2>> values) {
        return operators::sum_("values"_n = opt(values));
    };

    CHECK(hg::run_graph(sum,
                              {{{0, 1}, {1, 10}},
                               {{0, 2}},
                               {{0, literal::INVALID}, {1, 20}}})
              .equals<i64>({11, 12, std::nullopt}));
    CHECK(hg::run_graph(optional_sum,
                              {{{0, 1}, {1, 10}},
                               {{0, 2}},
                               {{0, literal::INVALID}, {1, 20}}})
              .equals<i64>({11, 12, 20}));
}

TEST_CASE("collection reductions visit live sparse TSL IDs",
          "[feature:operator][series:sparse-tsl][scalar:i64][validity:optional]"
          "[transition:addition][transition:update][transition:removal]") {
    const auto sum = [](wp<TSL<TS<i64>>> values) { return operators::sum_("values"_n = opt(values)); };
    const auto minimum = [](wp<TSL<TS<i64>>> values) { return operators::min_("values"_n = opt(values)); };
    const auto values = input<TSL<TS<i64>>>({{{5, 1}, {100, 10}},
                                              {{100, 20}, {5, literal::REMOVE}},
                                              {{100, literal::REMOVE}}});

    CHECK(hg::run_graph(sum, values).equals<i64>({11, 20, 0}));
    CHECK(hg::run_graph(minimum, values).equals<i64>({1, 20, std::nullopt}));
}

TEST_CASE("collection reductions handle valid empty TSS membership",
          "[feature:operator][series:tss][scalar:i64][validity:optional][transition:first-tick]"
          "[transition:removal]") {
    const auto sum = [](auto values) { return operators::sum_("values"_n = opt(values)); };
    const auto minimum = [](auto values) { return operators::min_("values"_n = opt(values)); };
    const auto maximum = [](auto values) { return operators::max_("values"_n = opt(values)); };
    const auto mean = [](auto values) { return operators::mean("values"_n = opt(values)); };
    const auto run = [](auto operation) {
        const auto graph = [operation](wp<TSS<i64>> values) { return operation(values); };
        return hg::run_graph(
            graph, {literal::SKIP, {}, {4}, {literal::REMOVED(4)}, {5},
                    {literal::REMOVED(5)}});
    };

    CHECK(run(sum).equals<i64>({std::nullopt, 0, 4, 0, 5, 0}));
    CHECK(run(minimum).equals<i64>({std::nullopt, std::nullopt, 4, std::nullopt, 5, std::nullopt}));
    CHECK(run(maximum).equals<i64>({std::nullopt, std::nullopt, 4, std::nullopt, 5, std::nullopt}));
    CHECK(run(mean).equals<double>({std::nullopt, std::nullopt, 4.0, std::nullopt, 5.0, std::nullopt}));
}

TEST_CASE("min_ and max_ use default_value for empty optional collections",
          "[feature:operator][series:tss][scalar:i64][validity:optional][transition:removal]") {
    const auto minimum = [](wp<TSS<i64>> values) {
        return operators::min_("values"_n = opt(values), "default_value"_n = i64{99});
    };
    const auto maximum = [](wp<TSS<i64>> values) {
        return operators::max_("values"_n = opt(values), "default_value"_n = i64{-99});
    };

    const auto updates = hg::input<TSS<i64>>({literal::SKIP, {}, {4}, {literal::REMOVED(4)}});
    CHECK(hg::run_graph(minimum, updates).equals<i64>({99, 99, 4, 99}));
    CHECK(hg::run_graph(maximum, updates).equals<i64>({-99, -99, 4, -99}));
}

TEST_CASE("min_ default_value does not bypass required collection validity",
          "[feature:operator][series:tsd][scalar:i64][validity:all-valid][transition:invalidation]") {
    const auto minimum = [](wp<TSD<i64, TS<i64>>> values) {
        return operators::min_("values"_n = values, "default_value"_n = i64{99});
    };

    CHECK(hg::run_graph(minimum, {{{1, 10}}, {{1, literal::INVALID}}, {{1, literal::REMOVE}}})
              .equals<i64>({10, std::nullopt, 99}));
}

TEST_CASE("min_ default_value changes do not tick while candidates remain",
          "[feature:operator][series:tss][scalar:i64][validity:optional][transition:update]") {
    const auto minimum = [](wp<TSS<i64>> values, wp<TS<i64>> fallback) {
        return operators::min_("values"_n = opt(values), "default_value"_n = fallback);
    };

    CHECK(hg::run_graph(minimum, {{1}, {}, {literal::REMOVED(1)}, {}}, {9, 8, 7, literal::INVALID})
              .equals<i64>({1, std::nullopt, 7, std::nullopt}));
}

TEST_CASE("min_ default_value covers TSL and scalar collection inputs",
          "[feature:operator][series:fixed-tsl][scalar:list][scalar:set][scalar:dict][validity:optional]") {
    const auto minimum_tsl = [](wp<TSL<TS<i64>, 2>> values) {
        return operators::min_("values"_n = opt(values), "default_value"_n = i64{99});
    };
    const auto minimum_list = [](wp<TS<List<i64>>> values) {
        return operators::min_("values"_n = opt(values), "default_value"_n = i64{99});
    };
    const auto minimum_set = [](wp<TS<Set<i64>>> values) {
        return operators::min_("values"_n = opt(values), "default_value"_n = i64{99});
    };
    const auto minimum_dict = [](wp<TS<Dict<i64, i64>>> values) {
        return operators::min_("values"_n = opt(values), "default_value"_n = i64{99});
    };
    const auto minimum_window = [](wp<TS<i64>> value) {
        return operators::min_("values"_n = operators::to_window(value, i64{3}, i64{2}),
                               "default_value"_n = i64{99});
    };

    CHECK(hg::run_graph(minimum_tsl,
                        hg::input<TSL<TS<i64>, 2>>({{{0, literal::INVALID}, {1, literal::INVALID}},
                                                  {{0, 4}, {1, 5}},
                                                  {{0, literal::INVALID}, {1, literal::INVALID}}}))
              .equals<i64>({99, 4, 99}));
    CHECK(hg::run_graph(minimum_list, hg::input<TS<List<i64>>>({{}, {1, 2}})).equals<i64>({99, 1}));
    CHECK(hg::run_graph(minimum_set, hg::input<TS<Set<i64>>>({{}, {1, 2}})).equals<i64>({99, 1}));
    CHECK(hg::run_graph(minimum_dict, hg::input<TS<Dict<i64, i64>>>({{}, {{1, 2}}})).equals<i64>({99, 2}));
    CHECK(hg::run_graph(minimum_window, {10, 20, 30}).equals<i64>({std::nullopt, 10, 10}));
}

TEST_CASE("max_ default_value covers scalar collection families",
          "[feature:operator][series:value][scalar:list][scalar:set][scalar:dict][validity:optional]") {
    const auto maximum_list = [](wp<TS<List<i64>>> values) {
        return operators::max_("values"_n = opt(values), "default_value"_n = i64{-99});
    };
    const auto maximum_set = [](wp<TS<Set<i64>>> values) {
        return operators::max_("values"_n = opt(values), "default_value"_n = i64{-99});
    };
    const auto maximum_dict = [](wp<TS<Dict<i64, i64>>> values) {
        return operators::max_("values"_n = opt(values), "default_value"_n = i64{-99});
    };

    CHECK(hg::run_graph(maximum_list, hg::input<TS<List<i64>>>({{}, {1, 2}})).equals<i64>({-99, 2}));
    CHECK(hg::run_graph(maximum_set, hg::input<TS<Set<i64>>>({{}, {1, 2}})).equals<i64>({-99, 2}));
    CHECK(hg::run_graph(maximum_dict, hg::input<TS<Dict<i64, i64>>>({{}, {{1, 2}, {2, 3}}}))
              .equals<i64>({-99, 3}));
}

TEST_CASE("min_ and max_ reduce unary, pairwise and variadic scalar time series",
          "[feature:operator][series:fixed-tsl][scalar:i64][validity:all-valid]") {
    const auto unary = [] { return operators::min_(i64{7}); };
    const auto pairwise = [](wp<TS<i64>> value) { return operators::min_(value, i64{2}); };
    const auto variadic = [](wp<TS<i64>> value) {
        return operators::max_(i64{5}, value, operators::const_(i64{3}));
    };

    CHECK(hg::run_graph(unary).equals<i64>({7}));
    CHECK(hg::run_graph(pairwise, {4, 1, 3}).equals<i64>({2, 1, 2}));
    CHECK(hg::run_graph(variadic, {1, 8, 3}).equals<i64>({5, 8, 5}));
}

TEST_CASE("optional scalar extrema skip invalid candidates and use default_value when empty",
          "[feature:operator][series:fixed-tsl][scalar:i64][validity:optional][transition:invalidation]") {
    const auto minimum = [](wp<TS<i64>> lhs, wp<TS<i64>> rhs, wp<TS<i64>> fallback) {
        return operators::min_(opt(lhs), opt(rhs), "default_value"_n = fallback);
    };

    CHECK(hg::run_graph(minimum, {1, literal::INVALID, literal::SKIP, literal::INVALID},
                        {2, literal::SKIP, literal::INVALID, literal::INVALID}, {99, 98, 97, 96})
              .equals<i64>({1, 2, 97, 96}));
}

TEST_CASE("required variadic scalar extrema still require every unqualified input",
          "[feature:operator][series:fixed-tsl][scalar:i64][validity:optional]") {
    const auto minimum = [](wp<TS<i64>> optional_value, wp<TS<i64>> required_value,
                            wp<TS<i64>> other_required_value, wp<TS<i64>> final_required_value) {
        return operators::min_(opt(optional_value), required_value, other_required_value, final_required_value);
    };
    const auto minimum_with_default = [](wp<TS<i64>> lhs, wp<TS<i64>> rhs, wp<TS<i64>> fallback) {
        return operators::min_(lhs, rhs, "default_value"_n = fallback);
    };

    CHECK(hg::run_graph(minimum, {1, 2}, {literal::INVALID, 3}, {0, 4}, {5, 6})
              .equals<i64>({std::nullopt, 2}));
    CHECK(hg::run_graph(minimum_with_default, {1, literal::INVALID, 4}, {2, 3, literal::INVALID}, {99, 99, 99})
              .equals<i64>({1, std::nullopt, std::nullopt}));
}

TEST_CASE("variadic scalar extrema accept scalar and time-series arguments together",
          "[feature:operator][series:fixed-tsl][scalar:string][validity:all-valid]") {
    const auto maximum = [](wp<TS<string>> value) {
        return operators::max_("b", value, "c");
    };

    CHECK(hg::run_graph(maximum, {"a", "z", "c"}).equals<string>({"c", "z", "c"}));
}

TEST_CASE("required scalar pair extrema preserve the weakest input guarantee",
          "[feature:operator][scalar:i64][guarantee:const]") {
    const auto minimum = [] {
        const auto lhs = operators::const_(i64{2});
        const auto rhs = operators::const_(i64{1});
        const auto result = operators::min_(lhs, rhs);
        CHECK(&result.type() == &TS<i64, TimeSeriesGuarantee::const_>::type());
        return result;
    };

    CHECK(hg::run_graph(minimum).equals<i64>({1}));
}

TEST_CASE("variadic scalar extrema reject missing values, mixed scalar types and unknown options",
          "[feature:operator][scalar:i64][scalar:floating-point][validity:all-valid]") {
    CHECK_THROWS_AS(hg::run_graph([] { return operators::min_(); }), WiringError);
    CHECK_THROWS_AS(hg::run_graph([] { return operators::min_(i64{1}, 2.0); }), WiringError);
    CHECK_THROWS_AS(hg::run_graph([] { return operators::max_(i64{1}, "other"_n = i64{2}); }), WiringError);
}

TEST_CASE("collection extrema invalidate and revalidate on membership changes",
          "[feature:operator][series:tss][scalar:i64][transition:removal][transition:revalidation]") {
    const auto valid_minimum = [](wp<TSS<i64>> values) {
        return operators::valid(operators::min_("values"_n = values));
    };
    const auto valid_maximum = [](wp<TSS<i64>> values) {
        return operators::valid(operators::max_("values"_n = values));
    };
    const auto valid_mean = [](wp<TSS<i64>> values) {
        return operators::valid(operators::mean("values"_n = values));
    };

    CHECK(hg::run_graph(valid_minimum, {{4}, {literal::REMOVED(4)}, {5}}).equals<bool>({true, false, true}));
    CHECK(hg::run_graph(valid_maximum, {{4}, {literal::REMOVED(4)}, {5}}).equals<bool>({true, false, true}));
    CHECK(hg::run_graph(valid_mean, {{4}, {literal::REMOVED(4)}, {5}}).equals<bool>({true, false, true}));
}

TEST_CASE("collection reductions observe empty results and revalidate",
          "[feature:operator][series:tss][scalar:i64][validity:optional][transition:first-tick]"
          "[transition:removal][transition:revalidation]") {
    const auto valid_sum = [](wp<TSS<i64>> values) {
        return operators::valid(operators::sum_("values"_n = opt(values)));
    };
    const auto valid_minimum = [](wp<TSS<i64>> values) {
        return operators::valid(operators::min_("values"_n = opt(values)));
    };
    const auto valid_maximum = [](wp<TSS<i64>> values) {
        return operators::valid(operators::max_("values"_n = opt(values)));
    };
    const auto valid_mean = [](wp<TSS<i64>> values) {
        return operators::valid(operators::mean("values"_n = opt(values)));
    };
    CHECK(hg::run_graph(valid_sum, {literal::SKIP, {}, {4}, {literal::REMOVED(4)}, {5}})
              .equals<bool>({false, true, std::nullopt, std::nullopt, std::nullopt}));
    CHECK(hg::run_graph(valid_minimum, {literal::SKIP, {}, {4}, {literal::REMOVED(4)}, {5}})
              .equals<bool>({false, std::nullopt, true, false, true}));
    CHECK(hg::run_graph(valid_maximum, {literal::SKIP, {}, {4}, {literal::REMOVED(4)}, {5}})
              .equals<bool>({false, std::nullopt, true, false, true}));
    CHECK(hg::run_graph(valid_mean, {literal::SKIP, {}, {4}, {literal::REMOVED(4)}, {5}})
              .equals<bool>({false, std::nullopt, true, false, true}));
}

TEST_CASE("optional collection reductions handle a REF retargeted to an invalid collection",
          "[feature:operator][series:tss][series:reference][scalar:i64][validity:optional]"
          "[transition:invalidation][transition:revalidation]") {
    const auto sum = [](auto values) { return operators::sum_("values"_n = opt(values)); };
    const auto minimum = [](auto values) { return operators::min_("values"_n = opt(values)); };
    const auto maximum = [](auto values) { return operators::max_("values"_n = opt(values)); };
    const auto mean = [](auto values) { return operators::mean("values"_n = opt(values)); };
    const auto run = [](auto operation) {
        const auto select = node([](In<TS<i64>> cycle, In<REF<TSS<i64>>, passive> populated,
                                    In<REF<TSS<i64>>, passive> invalid, Out<REF<TSS<i64>>> output) {
            output.copy(*cycle == 1 ? invalid : populated);
        });
        const auto graph = [&, operation](wp<TS<i64>> cycle, wp<TSS<i64>> populated, wp<TSS<i64>> invalid) {
            return operation(select(cycle, populated, invalid));
        };
        return hg::run_graph(graph, {0, 1, 2}, {{4}, literal::SKIP, literal::SKIP}, {});
    };

    CHECK(run(sum).equals<i64>({4, 0, 4}));
    CHECK(run(minimum).equals<i64>({4, std::nullopt, 4}));
    CHECK(run(maximum).equals<i64>({4, std::nullopt, 4}));
    CHECK(run(mean).equals<double>({4.0, std::nullopt, 4.0}));
}

TEST_CASE("collection reductions follow TSD reference items through updates and retargeting",
          "[feature:operator][series:tsd][series:reference][scalar:i64][binding:reference-to-value]"
          "[transition:update]") {
    const auto retain_reference = node([](In<TS<bool>> select, In<REF<TS<i64>>, passive> first,
                                          In<REF<TS<i64>>, passive> second,
                                          Out<TSD<i64, REF<TS<i64>>>> output) {
        output[1].copy(*select ? first : second);
    });
    const auto graph = [=](wp<TS<i64>> first, wp<TS<i64>> second, wp<TS<bool>> select) {
        const auto values = retain_reference(select, first, second);
        return operators::sum_("values"_n = values);
    };

    CHECK(hg::run_graph(graph, std::array{1, 2, 3, 4, 5}, std::array{10, 20, 30, 40, 50},
                              std::array{true, true, false, false, true})
              .equals<i64>({1, 2, 30, 40, 5}));
}

TEST_CASE("optional TSS sum publishes zero before a final REF target becomes valid",
          "[feature:operator][series:tss][series:reference][scalar:i64][guarantee:ordinary]"
          "[validity:optional][feature:scheduling][transition:revalidation]") {
    const auto retain_reference = node(
        eval = [](In<REF<TSS<i64, TimeSeriesGuarantee::final>>, passive> values,
                  Out<REF<TSS<i64, TimeSeriesGuarantee::final>, TimeSeriesGuarantee::final>> output) {
            output.copy(values);
        },
        schedule_on_start = true);
    const auto final_values = node([](In<TS<bool>> publish, Out<TSS<i64, TimeSeriesGuarantee::final>> output) {
        if (*publish) {
            output.apply({0});
        }
    });
    const auto graph = [=](wp<TS<bool>> publish) {
        const auto bound = retain_reference(final_values(publish));
        const auto result = operators::sum_("values"_n = opt(bound));
        CHECK(&result.type() == &TS<i64>::type());
        return result;
    };

    const auto result = hg::run_graph(graph, {false, true});
    CHECK(result.equals<i64>({0, 0}));
}

TEST_CASE("optional TSS sum publishes equal results for a deduplicated collection",
          "[feature:operator][series:tss][scalar:i64][guarantee:deduplicated]"
          "[guarantee:ordinary][validity:optional][transition:addition]") {
    const auto make_set = node([](In<TS<i64>> key, Out<TSS<i64, TimeSeriesGuarantee::deduplicated>> output) {
        output.apply({*key});
    });
    const auto graph = [&](wp<TS<i64>> keys) {
        const auto result = operators::sum_("values"_n = opt(make_set(keys)));
        CHECK(&result.type() == &TS<i64>::type());
        return result;
    };

    CHECK(hg::run_graph(graph, {1, 0}).equals<i64>({1, 1}));
}

TEST_CASE("collection reductions preserve sound guarantees and weaken const extrema",
          "[feature:operator][series:fixed-tsl][scalar:i64][guarantee:const][guarantee:final]") {
    const auto check_sum = [] {
        const auto values = std::array{operators::const_(i64{2}), operators::const_(i64{4})};
        const auto result = operators::sum_("values"_n = tsl(values));
        const auto optional_result = operators::sum_("values"_n = opt(tsl(values)));
        CHECK(&result.type() == &TS<i64>::type());
        CHECK(&optional_result.type() == &TS<i64>::type());
        return result;
    };
    const auto check_minimum = [] {
        const auto values = std::array{operators::const_(i64{2}), operators::const_(i64{4})};
        const auto result = operators::min_("values"_n = tsl(values));
        const auto maximum = operators::max_("values"_n = tsl(values));
        const auto mean = operators::mean("values"_n = tsl(values));
        const auto optional_minimum = operators::min_("values"_n = opt(tsl(values)));
        const auto optional_maximum = operators::max_("values"_n = opt(tsl(values)));
        const auto optional_mean = operators::mean("values"_n = opt(tsl(values)));
        CHECK(&result.type() == &TS<i64>::type());
        CHECK(&maximum.type() == &TS<i64>::type());
        CHECK(&mean.type() == &TS<double>::type());
        CHECK(&optional_minimum.type() == &TS<i64>::type());
        CHECK(&optional_maximum.type() == &TS<i64>::type());
        CHECK(&optional_mean.type() == &TS<double>::type());
        return result;
    };
    const auto check_optional_minimum = [] {
        const auto values = std::array{operators::const_(i64{2}), operators::const_(i64{4})};
        const auto result = operators::min_("values"_n = opt(tsl(values)));
        CHECK(&result.type() == &TS<i64>::type());
        return result;
    };
    const auto const_values = node([](Out<TSL<TS<i64, TimeSeriesGuarantee::const_>, 2,
                                                  TimeSeriesGuarantee::const_>> output) {
        output[0].set(2);
        output[1].set(4);
    });
    const auto final_values = node([](Out<TSL<TS<i64, TimeSeriesGuarantee::final>, 2,
                                                  TimeSeriesGuarantee::final>> output) {
        output[0].set(2);
        output[1].set(4);
    });
    const auto check_empty_sum = [] {
        const auto result = operators::sum_("values"_n = tsl<TS<i64>>());
        CHECK(&result.type() == &TS<i64>::type());
        return result;
    };
    const auto check_empty_minimum = [] {
        const auto result = operators::min_("values"_n = tsl<TS<i64>>());
        CHECK(&result.type() == &TS<i64>::type());
        return result;
    };
    const auto check_const_tsl = [&] {
        const auto values = const_values();
        const auto sum = operators::sum_("values"_n = values);
        const auto optional_sum = operators::sum_("values"_n = opt(values));
        const auto minimum = operators::min_("values"_n = values);
        const auto maximum = operators::max_("values"_n = values);
        const auto mean = operators::mean("values"_n = values);
        CHECK(&sum.type() == &TS<i64, TimeSeriesGuarantee::const_>::type());
        CHECK(&optional_sum.type() == &TS<i64>::type());
        CHECK(&minimum.type() == &TS<i64, TimeSeriesGuarantee::final>::type());
        CHECK(&maximum.type() == &TS<i64, TimeSeriesGuarantee::final>::type());
        CHECK(&mean.type() == &TS<double, TimeSeriesGuarantee::final>::type());
        return sum;
    };
    const auto check_final_tsl = [&] {
        const auto items = final_values();
        const auto sum = operators::sum_("values"_n = items);
        const auto optional_sum = operators::sum_("values"_n = opt(items));
        const auto minimum = operators::min_("values"_n = items);
        const auto maximum = operators::max_("values"_n = items);
        const auto mean = operators::mean("values"_n = items);
        CHECK(&sum.type() == &TS<i64, TimeSeriesGuarantee::final>::type());
        CHECK(&optional_sum.type() == &TS<i64>::type());
        CHECK(&minimum.type() == &TS<i64, TimeSeriesGuarantee::final>::type());
        CHECK(&maximum.type() == &TS<i64, TimeSeriesGuarantee::final>::type());
        CHECK(&mean.type() == &TS<double, TimeSeriesGuarantee::final>::type());
        return sum;
    };
    const auto const_dictionary = node([](Out<TSD<i64, TS<i64, TimeSeriesGuarantee::const_>,
                                                  TimeSeriesGuarantee::const_>> output) {
        output[1].set(2);
        output[2].set(4);
    });
    const auto check_const_tsd = [&] {
        const auto values = const_dictionary();
        const auto sum = operators::sum_("values"_n = values);
        const auto optional_sum = operators::sum_("values"_n = opt(values));
        CHECK(&sum.type() == &TS<i64, TimeSeriesGuarantee::const_>::type());
        CHECK(&optional_sum.type() == &TS<i64>::type());
        return sum;
    };
    const auto const_set = node([](Out<TSS<i64, TimeSeriesGuarantee::const_>> output) { output.apply({2, 4}); });
    const auto check_const_tss = [&] {
        const auto values = const_set();
        const auto sum = operators::sum_("values"_n = values);
        const auto optional_sum = operators::sum_("values"_n = opt(values));
        CHECK(&sum.type() == &TS<i64, TimeSeriesGuarantee::const_>::type());
        CHECK(&optional_sum.type() == &TS<i64>::type());
        return sum;
    };

    CHECK(hg::run_graph(check_sum).equals<i64>({6}));
    CHECK(hg::run_graph(check_minimum).equals<i64>({2}));
    CHECK(hg::run_graph(check_optional_minimum).equals<i64>({2}));
    CHECK(hg::run_graph(check_empty_sum).equals<i64>({0}));
    CHECK(hg::run_graph(check_empty_minimum).equals<i64>({std::nullopt}));
    CHECK(hg::run_graph(check_const_tsl).equals<i64>({6}));
    CHECK(hg::run_graph(check_final_tsl).equals<i64>({6}));
    CHECK(hg::run_graph(check_const_tsd).equals<i64>({6}));
    CHECK(hg::run_graph(check_const_tss).equals<i64>({6}));
}

TEST_CASE("collection reductions resolve final and deduplicated guarantees for required and optional inputs",
          "[feature:operator][series:tss][scalar:i64][guarantee:final][guarantee:deduplicated]"
          "[validity:all-valid][validity:optional]") {
    const auto final_set = node([](Out<TSS<i64, TimeSeriesGuarantee::final>> output) { output.apply({4}); });
    const auto check_final = [&] {
        const auto values = final_set();
        const auto sum = operators::sum_("values"_n = values);
        const auto minimum = operators::min_("values"_n = values);
        const auto maximum = operators::max_("values"_n = values);
        const auto mean = operators::mean("values"_n = values);
        const auto optional_sum = operators::sum_("values"_n = opt(values));
        const auto optional_minimum = operators::min_("values"_n = opt(values));
        const auto optional_maximum = operators::max_("values"_n = opt(values));
        const auto optional_mean = operators::mean("values"_n = opt(values));
        CHECK(&sum.type() == &TS<i64, TimeSeriesGuarantee::final>::type());
        CHECK(&minimum.type() == &TS<i64, TimeSeriesGuarantee::final>::type());
        CHECK(&maximum.type() == &TS<i64, TimeSeriesGuarantee::final>::type());
        CHECK(&mean.type() == &TS<double, TimeSeriesGuarantee::final>::type());
        CHECK(&optional_sum.type() == &TS<i64>::type());
        CHECK(&optional_minimum.type() == &TS<i64, TimeSeriesGuarantee::final>::type());
        CHECK(&optional_maximum.type() == &TS<i64, TimeSeriesGuarantee::final>::type());
        CHECK(&optional_mean.type() == &TS<double, TimeSeriesGuarantee::final>::type());
        return sum;
    };
    const auto make_set = node([](In<TS<i64>> key, Out<TSS<i64, TimeSeriesGuarantee::deduplicated>> output) {
        output.apply({*key});
    });
    const auto check_deduplicated = [&](wp<TS<i64>> keys) {
        const auto values = make_set(keys);
        const auto sum = operators::sum_("values"_n = values);
        const auto minimum = operators::min_("values"_n = values);
        const auto maximum = operators::max_("values"_n = values);
        const auto mean = operators::mean("values"_n = values);
        const auto optional_sum = operators::sum_("values"_n = opt(values));
        const auto optional_minimum = operators::min_("values"_n = opt(values));
        const auto optional_maximum = operators::max_("values"_n = opt(values));
        const auto optional_mean = operators::mean("values"_n = opt(values));
        CHECK(&sum.type() == &TS<i64, TimeSeriesGuarantee::deduplicated>::type());
        CHECK(&minimum.type() == &TS<i64, TimeSeriesGuarantee::deduplicated>::type());
        CHECK(&maximum.type() == &TS<i64, TimeSeriesGuarantee::deduplicated>::type());
        CHECK(&mean.type() == &TS<double, TimeSeriesGuarantee::deduplicated>::type());
        CHECK(&optional_sum.type() == &TS<i64>::type());
        CHECK(&optional_minimum.type() == &TS<i64, TimeSeriesGuarantee::deduplicated>::type());
        CHECK(&optional_maximum.type() == &TS<i64, TimeSeriesGuarantee::deduplicated>::type());
        CHECK(&optional_mean.type() == &TS<double, TimeSeriesGuarantee::deduplicated>::type());
        return sum;
    };

    CHECK(hg::run_graph(check_final).equals<i64>({4}));
    CHECK(hg::run_graph(check_deduplicated, {1, 2}).equals<i64>({1, 3}));
}

TEST_CASE("i64 collection sums wrap and collection means accumulate in double",
          "[feature:operator][series:tss][series:fixed-tsl][scalar:i64][scalar:floating-point]"
          "[transition:update][transition:removal]") {
    const auto sum = [](wp<TSS<i64>> values) { return operators::sum_("values"_n = values); };
    const auto mean = [](wp<TS<i64>> first, wp<TS<i64>> second) {
        return operators::mean("values"_n = tsl(std::array{first, second}));
    };
    const auto maximum = std::numeric_limits<i64>::max();

    CHECK(hg::run_graph(sum, {{maximum, 1}, {literal::REMOVED(1)}})
              .equals<i64>({std::numeric_limits<i64>::min(), maximum}));
    CHECK(hg::run_graph(mean, std::array{maximum}, std::array{maximum})
              .equals<double>({static_cast<double>(maximum)}));
}

TEST_CASE("TSD and TSS reductions support double items",
          "[feature:operator][series:tsd][series:tss][scalar:floating-point][transition:update]"
          "[transition:removal]") {
    const auto sum_tsd = [](wp<TSD<i64, TS<double>>> values) {
        return operators::sum_("values"_n = values);
    };
    const auto sum_tss = [](wp<TSS<double>> values) { return operators::sum_("values"_n = values); };

    CHECK(hg::run_graph(sum_tsd, {{{1, 1.25}, {2, 2.5}}, {{1, 2.0}}}).equals<double>({3.75, 4.5}));
    CHECK(hg::run_graph(sum_tss, {{1.25, 2.5}, {2.0}, {literal::REMOVED(1.25)}})
              .equals<double>({3.75, 5.75, 4.5}));
}

TEST_CASE("fixed TSL extrema and means use ordinary floating-point comparisons",
          "[feature:operator][series:fixed-tsl][scalar:floating-point][transition:update]") {
    const auto minimum = [](wp<TS<double>> first, wp<TS<double>> second) {
        return operators::min_("values"_n = tsl(std::array{first, second}));
    };
    const auto maximum = [](wp<TS<double>> first, wp<TS<double>> second) {
        return operators::max_("values"_n = tsl(std::array{first, second}));
    };
    const auto mean = [](wp<TS<double>> first, wp<TS<double>> second) {
        return operators::mean("values"_n = tsl(std::array{first, second}));
    };
    const auto nan = std::numeric_limits<double>::quiet_NaN();
    const auto positive_infinity = std::numeric_limits<double>::infinity();
    const auto negative_infinity = -positive_infinity;
    const auto first = std::array{nan, 1.0, positive_infinity};
    const auto second = std::array{2.0, negative_infinity, nan};

    const auto minimum_result = hg::run_graph(minimum, first, second);
    const auto maximum_result = hg::run_graph(maximum, first, second);
    const auto mean_result = hg::run_graph(mean, first, second);
    REQUIRE(minimum_result.size() == first.size());
    REQUIRE(maximum_result.size() == first.size());
    REQUIRE(mean_result.size() == first.size());
    const auto minimum_at_zero = minimum_result[0];
    const auto maximum_at_zero = maximum_result[0];
    const auto mean_at_zero = mean_result[0];
    const auto minimum_at_one = minimum_result[1];
    const auto minimum_at_two = minimum_result[2];
    const auto maximum_at_one = maximum_result[1];
    const auto maximum_at_two = maximum_result[2];
    const auto mean_at_one = mean_result[1];
    const auto mean_at_two = mean_result[2];
    REQUIRE(minimum_at_zero.has_value());
    REQUIRE(maximum_at_zero.has_value());
    REQUIRE(mean_at_zero.has_value());
    REQUIRE(minimum_at_one.has_value());
    REQUIRE(minimum_at_two.has_value());
    REQUIRE(maximum_at_one.has_value());
    REQUIRE(maximum_at_two.has_value());
    REQUIRE(mean_at_one.has_value());
    REQUIRE(mean_at_two.has_value());
    CHECK(std::isnan(scalar_cast<double>(*minimum_at_zero).value()));
    CHECK(std::isnan(scalar_cast<double>(*maximum_at_zero).value()));
    CHECK(std::isnan(scalar_cast<double>(*mean_at_zero).value()));
    CHECK(scalar_cast<double>(*minimum_at_one).value() == negative_infinity);
    CHECK(scalar_cast<double>(*minimum_at_two).value() == positive_infinity);
    CHECK(scalar_cast<double>(*maximum_at_one).value() == 1.0);
    CHECK(scalar_cast<double>(*maximum_at_two).value() == positive_infinity);
    CHECK(scalar_cast<double>(*mean_at_one).value() == negative_infinity);
    CHECK(std::isnan(scalar_cast<double>(*mean_at_two).value()));
}

TEST_CASE("collection reductions reject non-numeric item types",
          "[feature:operator][series:tss][scalar:string]") {
    const auto sum = [](wp<TSS<string>> values) { return operators::sum_("values"_n = values); };

    CHECK_THROWS_AS(hg::run_graph(sum, {{"value"}}), WiringError);
}
