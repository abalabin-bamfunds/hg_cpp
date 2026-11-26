#include <hg/library.hpp>
#include <hg/map.hpp>
#include <hg/node.hpp>
#include <hg/switch.hpp>
#include <hg/evaluation_context.hpp>
#include <hg/graph/compiled_graph.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/runtime_graph.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/run_graph.hpp>
#include <hg/testing/test_wiring.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/ref/ref_provider.hpp>
#include <hg/time_series/tsd/tsd_type.hpp>
#include <hg/time_series/tsl/tsl.hpp>

#include "../utils/counting_memory_resource.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

using namespace hg;
using namespace hg::literals;

TEST_CASE("len_ of a TSS follows key membership", "[feature:operator][series:tss][scalar:i64][shape:single-node]") {
    const auto graph = [](wp<TSS<i64>> value) { return operators::len_("value"_n = value); };

    CHECK(hg::run_graph(graph, {{1}, {2, literal::REMOVED(1)}}).equals<i64>({1, 1}));
}

TEST_CASE("keys_where_true follows Boolean dictionary items",
          "[feature:operator][series:tsd][series:tss][scalar:boolean][transition:update][transition:removal]") {
    const auto graph = [](wp<TSD<i64, TS<bool>>> mask) { return operators::keys_where_true(mask); };

    const auto actual = hg::run_graph(
        graph, {{{1, true}, {2, false}}, {{1, false}, {2, true}}, {{1, literal::INVALID}},
                {{2, literal::REMOVE}}, {{1, true}}});

    CHECK(actual.equals({{1}, {2, literal::REMOVED(1)}, literal::SKIP, {literal::REMOVED(2)}, {1}}));
}

TEST_CASE("filter_by maps a predicate and keeps matching TSD entries",
          "[feature:operator][feature:map][series:tsd][series:tss][transition:update][transition:removal]") {
    const auto graph = [](wp<TSD<i64, TS<i64>>> values, wp<TS<i64>> threshold) {
        const auto filtered = operators::filter_by(
            values, [](auto value, auto threshold) { return operators::gt(value, threshold); }, threshold);
        return operators::keys_(filtered);
    };

    CHECK(hg::run_graph(graph, {{{1, 1}, {2, 2}, {3, 3}}, {{2, 4}, {3, 5}, {4, 6}},
                                 {{2, 4}, {3, literal::REMOVE}, {4, 7}}},
                        {1, 4, 6})
              .equals({{2, 3}, {4, literal::REMOVED(2)}, {literal::REMOVED(3)}}));
}

TEST_CASE("filter_by requires a Boolean predicate output",
          "[feature:operator][feature:map][feature:graph-argument][series:tsd][series:tss][shape:single-node]") {
    const auto no_output = graph([](wp<TS<i64>>) {});
    const auto non_boolean = graph([](wp<TS<i64>> value) { return value; });

    const auto reject_no_output = [&](wp<TSD<i64, TS<i64>>> values) {
        (void)operators::filter_by(values, no_output);
        return operators::keys_(values);
    };
    const auto reject_non_boolean = [&](wp<TSD<i64, TS<i64>>> values) {
        (void)operators::filter_by(values, non_boolean);
        return operators::keys_(values);
    };

    CHECK_THROWS_WITH(hg::run_graph(reject_no_output, {{{1, 10}}}),
                      Catch::Matchers::ContainsSubstring("filter_by predicate must return TS<bool>"));
    CHECK_THROWS_WITH(hg::run_graph(reject_non_boolean, {{{1, 10}}}),
                      Catch::Matchers::ContainsSubstring("filter_by predicate must return TS<bool>"));
}

TEST_CASE("filter_by accepts reference Boolean predicate outputs",
          "[feature:operator][feature:map][feature:graph-argument][series:tsd][series:tss][series:reference]") {
    const auto reference_predicate = graph([](wp<REF<TS<bool>>> value) { return value; });
    const auto selected_keys = [&](wp<TSD<i64, TS<bool>>> values) {
        return operators::keys_(operators::filter_by(values, reference_predicate));
    };

    CHECK(hg::run_graph(selected_keys, {{{1, true}, {2, false}}}).equals({{1}}));
}

TEST_CASE("filter_by selects a graph-specific operator overload",
          "[feature:operator][feature:graph-argument][series:tsd][series:tss]") {
    using FILTER = GRAPH<auto(TS<double>, TS<double>) -> TS<bool>>;

    static const auto implementation = graph(
        "name"_n = "filter_by_double_predicate",
        [](wp<TSD<i64, TS<double>>> values, FILTER,
                    wp<TSB<details::MAP_POSITIONAL>, var_args>,
                    wp<TSB<details::MAP_NAMED>, var_kwargs>) {
            return operators::getitem(values, operators::keys_(values));
        });
    operators::filter_by.overload(implementation);

    const auto graph = [](wp<TSD<i64, TS<double>>> values, wp<TS<double>> threshold) {
        const auto filtered = operators::filter_by(
            values,
            [](wp<TS<double>> value, wp<TS<double>> threshold) { return operators::gt(value, threshold); },
            threshold);
        return operators::keys_(filtered);
    };

    const auto result = hg::run_graph(graph, {{{1, 1.0}, {2, 2.0}}, {{3, 3.0}}}, {1.5, 2.5});
    CHECK(result.equals({{1, 2}, {3}}));
}

TEST_CASE("keys_ projects dictionary membership without copying item updates",
          "[feature:operator][series:tsd][series:tss][transition:addition][transition:removal]") {
    const auto graph = [](wp<TSD<i64, TS<i64>>> values) { return operators::keys_(values); };

    const auto actual = hg::run_graph(
        graph, hg::input<TSD<i64, TS<i64>>>(
                   {{}, {{1, 10}, {2, 20}}, {{1, 11}}, {{3, 30}, {2, literal::REMOVE}},
                    {{1, literal::REMOVE}, {3, literal::REMOVE}}}));

    CHECK(actual.equals({{}, {1, 2}, literal::SKIP, {3, literal::REMOVED(2)},
                         {literal::REMOVED(1), literal::REMOVED(3)}}));
}

TEST_CASE("keys_(valid_items) follows item validity and dictionary validity",
          "[feature:operator][series:tsd][series:tss][input-guarantee:valid-items]"
          "[transition:invalidation][transition:revalidation]") {
    const auto graph = [](wp<TSD<i64, TS<i64>>> values) { return operators::keys_(valid_items(values)); };
    const auto validity_graph = [](wp<TS<bool>> selected, wp<TSD<i64, TS<i64>>> values) {
        const auto current =
            operators::if_then_else(selected, values, operators::nothing[type<TSD<i64, TS<i64>>>]());
        return operators::valid(operators::keys_(valid_items(current)));
    };

    const auto input = hg::input<TSD<i64, TS<i64>>>(
        {{{1, literal::INVALID}}, {{1, 10}}, {{2, literal::INVALID}}, {{1, literal::INVALID}},
         {{1, literal::REMOVE}}, {{3, 30}}, literal::SKIP, {{4, 40}}});
    CHECK(hg::run_graph(graph, input)
              .equals({{}, {1}, literal::SKIP, {literal::REMOVED(1)}, literal::SKIP, {3}, literal::SKIP, {4}}));
    CHECK(hg::run_graph(validity_graph, hg::input<TS<bool>>({true, false, true}),
                        hg::input<TSD<i64, TS<i64>>>({{{1, 10}}, literal::SKIP, literal::SKIP}))
              .equals<bool>({true, false, true}));
}

TEST_CASE("keys_ reconciles scalar dictionary membership and values preserves duplicate values",
          "[feature:operator][series:value][series:tss][scalar:dict][scalar:list][transition:update]") {
    const auto keys = [](wp<TS<Dict<i64, i64>>> dictionary) { return operators::keys_(dictionary); };
    const auto value_count = [](wp<TS<Dict<i64, i64>>> dictionary) {
        return operators::len_(operators::values(dictionary));
    };
    const auto sum_list = node([](In<TS<List<i64>>> values) {
        const auto items = values.value_view();
        auto sum = i64{};
        for (auto index = std::size_t{}; index < items.size(); ++index) {
            sum += items[index].value();
        }
        return sum;
    });
    const auto value_sum = [&](wp<TS<Dict<i64, i64>>> dictionary) {
        return sum_list(operators::values(dictionary));
    };

    CHECK(hg::run_graph(keys, {{{1, 7}, {2, 7}}, {{2, 7}, {3, 7}}, {}})
              .equals({{1, 2}, {3, literal::REMOVED(1)}, {literal::REMOVED(2), literal::REMOVED(3)}}));
    CHECK(hg::run_graph(keys, hg::input<TS<Dict<i64, i64>>>({{}, {}, {{1, 7}}, {{1, 7}}}))
              .equals({{}, literal::SKIP, {1}, literal::SKIP}));
    CHECK(hg::run_graph(value_count, {{{1, 7}, {2, 7}}, {{2, 7}, {3, 7}}, {}}).equals<i64>({2, 2, 0}));
    CHECK(hg::run_graph(value_sum, {{{1, 7}, {2, 7}}, {{2, 7}, {3, 7}}, {}}).equals<i64>({14, 14, 0}));
}

TEST_CASE("values projects TSD items and tracks distinct values incrementally",
          "[feature:operator][series:tsd][series:value][series:tss][scalar:list][transition:update]"
          "[transition:addition][transition:removal]") {
    const auto value_count = [](wp<TSD<i64, TS<i64>>> dictionary) {
        return operators::len_(operators::values(dictionary));
    };
    const auto sum_list = node([](In<TS<List<i64>>> values) {
        const auto items = values.value_view();
        auto sum = i64{};
        for (auto index = std::size_t{}; index < items.size(); ++index) {
            sum += items[index].value();
        }
        return sum;
    });
    const auto value_sum = [&](wp<TSD<i64, TS<i64>>> dictionary) {
        return sum_list(operators::convert[type<TS<List<i64>>>](operators::values(dictionary)));
    };
    const auto distinct_values = [](wp<TSD<i64, TS<i64>>> dictionary) {
        return operators::values[type<TSS<i64>>](dictionary);
    };
    const auto input = hg::input<TSD<i64, TS<i64>>>(
        {{{1, 10}, {2, 10}, {3, 20}}, {{1, 20}, {3, 10}}, {{2, 20}}, {{3, literal::REMOVE}},
         {{1, literal::REMOVE}, {2, literal::REMOVE}}});

    CHECK(hg::run_graph(value_count, input).equals<i64>({3, 3, 3, 2, 0}));
    CHECK(hg::run_graph(value_sum, input).equals<i64>({40, 40, 50, 40, 0}));
    CHECK(hg::run_graph(distinct_values, input)
              .equals({{10, 20}, literal::SKIP, literal::SKIP, {literal::REMOVED(10)},
                       {literal::REMOVED(20)}}));
}

TEST_CASE("values handles TSD item and root validity transitions",
          "[feature:operator][series:tsd][series:value][series:tss][feature:validity]"
          "[transition:invalidation][transition:revalidation]") {
    const auto value_count = [](wp<TS<bool>> selected, wp<TSD<i64, TS<i64>>> dictionary) {
        const auto current = operators::if_then_else(
            selected, dictionary, operators::nothing[type<TSD<i64, TS<i64>>>]());
        return operators::len_(operators::values(current));
    };
    const auto distinct_values = [](wp<TS<bool>> selected, wp<TSD<i64, TS<i64>>> dictionary) {
        const auto current = operators::if_then_else(
            selected, dictionary, operators::nothing[type<TSD<i64, TS<i64>>>]());
        return operators::values[type<TSS<i64>>](current);
    };
    const auto selection = hg::input<TS<bool>>({true, true, true, true, true, false, true});
    const auto dictionary = hg::input<TSD<i64, TS<i64>>>(
        {{{1, 10}, {2, 10}}, {{1, literal::INVALID}}, {{2, literal::INVALID}}, {{1, 10}},
         {{1, literal::REMOVE}}, literal::SKIP, {}});

    CHECK(hg::run_graph(value_count, selection, dictionary).equals<i64>(
              {2, 2, 2, 2, 1, std::nullopt, 1}));
    CHECK(hg::run_graph(distinct_values, selection, dictionary)
              .equals({{10}, literal::SKIP, {literal::REMOVED(10)}, {10}, {literal::REMOVED(10)},
                       literal::INVALID, {}}));
}

TEST_CASE("values follows a selected dictionary reference when its target changes",
          "[feature:operator][series:tsd][series:reference][scalar:list][transition:update]") {
    const auto sum_list = node([](In<TS<List<i64>>> values) {
        const auto items = values.value_view();
        auto sum = i64{};
        for (auto index = std::size_t{}; index < items.size(); ++index) {
            sum += items[index].value();
        }
        return sum;
    });
    const auto sum_set = [](wp<TSS<i64>> values) { return operators::sum_("values"_n = values); };
    const auto graph = [&](wp<TS<bool>> condition, wp<TSD<i64, TS<i64>>> first,
                           wp<TSD<i64, TS<i64>>> second) {
        return sum_list(operators::convert[type<TS<List<i64>>>](
            operators::values(operators::if_then_else(condition, first, second))));
    };
    const auto distinct_graph = [&](wp<TS<bool>> condition, wp<TSD<i64, TS<i64>>> first,
                                    wp<TSD<i64, TS<i64>>> second) {
        return sum_set(operators::values[type<TSS<i64>>](operators::if_then_else(condition, first, second))
                           .as<TSS<i64>>());
    };

    const auto condition = hg::input<TS<bool>>({true, false, true});
    const auto first = hg::input<TSD<i64, TS<i64>>>({{{1, 10}}});
    const auto second = hg::input<TSD<i64, TS<i64>>>({{{1, 100}}});
    CHECK(hg::run_graph(graph, condition, first, second)
              .equals<i64>({10, 100, 10}));
    CHECK(hg::run_graph(distinct_graph, condition, first, second).equals<i64>({10, 100, 10}));
}

TEST_CASE("values adapts dictionary references and follows item invalidation and revalidation",
          "[feature:operator][series:tsd][series:reference][series:value][transition:invalidation]"
          "[transition:revalidation]") {
    const auto make_references = node([](In<REF<TS<i64>>> value, Out<TSD<i64, REF<TS<i64>>>> output) {
        output[1].copy(value);
    });
    const auto count_values = [&](wp<TS<i64>> value) {
        return operators::len_(operators::values(make_references(value)));
    };
    const auto distinct_values = [&](wp<TS<i64>> value) {
        return operators::values[type<TSS<i64>>](make_references(value));
    };

    const auto input = hg::input<TS<i64>>({10, literal::INVALID, 20});
    CHECK(hg::run_graph(count_values, input).equals<i64>({1, 1, 1}));
    CHECK(hg::run_graph(distinct_values, input).equals({{10}, {literal::REMOVED(10)}, {20}}));
}

TEST_CASE("values follows target-only changes through a dereferenced dictionary",
          "[feature:operator][series:tsd][series:tsl][series:reference][transition:update]"
          "[transition:invalidation][transition:revalidation]") {
    const auto make_references = node([](In<REF<TS<i64>>> value, Out<TSD<i64, REF<TS<i64>>>> output) {
        output[1].copy(value);
    });
    const auto project_values = hg::graph([](wp<TSD<i64, TS<i64>>> dictionary, wp<TS<bool>> condition) {
        const auto selected = operators::if_then_else(condition, dictionary, dictionary);
        return operators::sum_("values"_n = opt(operators::values(selected)));
    });
    const auto graph = [&](wp<TS<i64>> value) {
        return project_values(make_references(value), operators::const_(true));
    };

    CHECK(hg::run_graph(graph, hg::input<TS<i64>>({10, literal::INVALID, 20})).equals<i64>({10, 0, 20}));
}

TEST_CASE("values defaults to sparse TSL values and routes TSL references",
          "[feature:operator][feature:graph-compilation][series:tsd][series:tsl][series:reference]") {
    const auto dictionary_node = node([](Out<TSD<i64, TS<i64>>> output) { output[1].set(10); });
    auto wiring = GraphWiring{};
    auto result = WiringPoint{};
    {
        auto context = WiringContext{wiring};
        result = operators::values(dictionary_node());
    }

    CHECK(&result.type() == &TSL<TS<i64>>::type());
    result = wiring.complete_pending_wiring(result);
    wiring.finalize();
    CHECK(CompiledGraph{wiring}.node_count() == 1);

    const auto direct = [&](wp<TSD<i64, TS<i64>>> dictionary) {
        return operators::sum_("values"_n = opt(operators::values(dictionary)));
    };
    const auto selected = [](wp<TS<bool>> condition, wp<TSD<i64, TS<i64>>> first,
                             wp<TSD<i64, TS<i64>>> second) {
        const auto dictionary = operators::if_then_else(condition, first, second);
        return operators::sum_("values"_n = opt(operators::values(dictionary)));
    };

    CHECK(hg::run_graph(direct, hg::input<TSD<i64, TS<i64>>>({{{1, 10}, {2, 20}}, {{2, 25}},
                                                               {{1, literal::REMOVE}, {2, literal::REMOVE}}}))
              .equals<i64>({30, 35, 0}));
    CHECK(hg::run_graph(selected, hg::input<TS<bool>>({true, false, false, true}),
                        hg::input<TSD<i64, TS<i64>>>({{{1, 10}}, literal::SKIP, literal::SKIP,
                                                      {{1, literal::REMOVE}}}),
                        hg::input<TSD<i64, TS<i64>>>({{{2, 20}}, {{2, 30}}, {{2, literal::REMOVE}},
                                                      literal::SKIP}))
              .equals<i64>({10, 30, 0, 0}));
}

TEST_CASE("values retains owned string values across dictionary updates",
          "[feature:operator][series:value][scalar:dict][scalar:list][scalar:string][transition:update]") {
    const auto graph = [](wp<TS<Dict<i64, string>>> dictionary) {
        return operators::join(operators::values(dictionary), "|");
    };
    const auto distinct_graph = [](wp<TSD<i64, TS<string>>> dictionary) {
        return operators::values[type<TSS<string>>](dictionary);
    };
    const auto first = std::string{"a distinct string value that does not fit in a small string buffer"};
    const auto second = std::string{"another distinct string value that does not fit in a small string buffer"};

    CHECK(hg::run_graph(graph, hg::input<TS<Dict<i64, string>>>({{{1, "first"}}, {{1, "updated"}}, {}}))
              .equals<string>({"first", "updated", ""}));
    const auto actual = hg::run_graph(
        distinct_graph, hg::input<TSD<i64, TS<string>>>({{{1, first}, {2, first}}, {{1, second}},
                                                          {{2, literal::REMOVE}}, {{1, literal::REMOVE}}}));
    CHECK(actual.equals({{first}, {second}, {literal::REMOVED(first)}, {literal::REMOVED(second)}}));
}

TEST_CASE("values propagates guarantees and rejects incompatible explicit outputs",
          "[feature:operator][feature:wiring][series:tsd][series:tss][scalar:dict][scalar:list]") {
    const auto final_dictionary = node([](Out<TSD<i64, TS<i64, TimeSeriesGuarantee::final>,
                                                   TimeSeriesGuarantee::final>> output) {
        output[1].set(1);
    });
    const auto final_items_dictionary = node([](Out<TSD<i64, TS<i64, TimeSeriesGuarantee::final>>> output) {
        output[1].set(1);
    });
    const auto scalar_values = [](wp<TS<Dict<i64, i64>>> dictionary) {
        return operators::values[type<TS<List<i64>>>](dictionary);
    };
    const auto wrong_scalar_values = [](wp<TS<Dict<i64, i64>>> dictionary) {
        return operators::values[type<TS<List<string>>>](dictionary);
    };
    const auto wrong_tsd_list = [](wp<TSD<i64, TS<i64>>> dictionary) {
        return operators::values[type<TS<List<i64>>>](dictionary);
    };
    const auto wrong_tsd_set = [](wp<TSD<i64, TS<i64>>> dictionary) {
        return operators::values[type<TSS<string>>](dictionary);
    };
    const auto stronger_tsd_list = [](wp<TSD<i64, TS<i64>>> dictionary) {
        return operators::values[type<TS<List<i64>, TimeSeriesGuarantee::final>>](dictionary);
    };
    const auto non_hashable_values = [](wp<TSD<i64, TS<List<i64>>>> dictionary) {
        return operators::len_(operators::values(dictionary));
    };
    const auto final_list = [&] {
        const auto values = operators::convert[type<TS<List<i64>, TimeSeriesGuarantee::final>>](
            operators::values(final_dictionary()));
        CHECK(&values.type() == &TS<List<i64>, TimeSeriesGuarantee::final>::type());
    };
    const auto ordinary_list = [&] {
        const auto values = operators::convert[type<TS<List<i64>>>](operators::values(final_items_dictionary()));
        CHECK(&values.type() == &TS<List<i64>>::type());
    };
    const auto final_set = [&] {
        const auto values = operators::values[type<TSS<i64, TimeSeriesGuarantee::final>>](final_dictionary());
        CHECK(&values.type() == &TSS<i64, TimeSeriesGuarantee::final>::type());
    };

    CHECK(hg::run_graph(scalar_values, hg::input<TS<Dict<i64, i64>>>({{{1, 10}}})).equals({{10}}));
    CHECK_THROWS_AS(hg::run_graph(wrong_scalar_values, hg::input<TS<Dict<i64, i64>>>({{{1, 10}}})),
                    WiringError);
    CHECK_THROWS_AS(hg::run_graph(wrong_tsd_list, hg::input<TSD<i64, TS<i64>>>({{{1, 10}}})), WiringError);
    CHECK_THROWS_AS(hg::run_graph(wrong_tsd_set, hg::input<TSD<i64, TS<i64>>>({{{1, 10}}})), WiringError);
    CHECK_THROWS_AS(hg::run_graph(stronger_tsd_list, hg::input<TSD<i64, TS<i64>>>({{{1, 10}}})), WiringError);
    const auto nested_list_input = hg::input<TSD<i64, TS<List<i64>>>>({{{1, {10, 20}}}});
    CHECK(hg::run_graph(non_hashable_values, nested_list_input).equals<i64>({1}));
    testing::test_wiring(final_list);
    testing::test_wiring(ordinary_list);
    testing::test_wiring(final_set);
}

TEST_CASE("index_of accepts scalar and time-series needles for lists and fixed TSLs",
          "[feature:operator][series:value][series:fixed-tsl][scalar:list][scalar:i64]") {
    const auto list_scalar = [](wp<TS<List<i64>>> values) {
        return operators::index_of(values, i64{2});
    };
    const auto list_series = [](wp<TS<List<i64>>> values, wp<TS<i64>> item) {
        return operators::index_of(values, item);
    };
    const auto tsl_scalar = [](wp<TSL<TS<i64>, 3>> values) {
        return operators::index_of(values, i64{20});
    };
    const auto tsl_series = [](wp<TSL<TS<i64>, 3>> values, wp<TS<i64>> item) {
        return operators::index_of(values, item);
    };
    const auto lists = hg::input<TS<List<i64>>>({{1, 2, 2}, {3, 2}, {}});
    const auto tsl = hg::input<TSL<TS<i64>, 3>>(
        {{{0, 10}, {1, literal::INVALID}, {2, 20}}, {{0, 20}, {2, 20}},
         {{0, literal::INVALID}, {1, 10}, {2, literal::INVALID}}});

    CHECK(hg::run_graph(list_scalar, lists).equals<i64>({1, 1, -1}));
    CHECK(hg::run_graph(list_series, lists, input<TS<i64>>({2, 3, 1})).equals<i64>({1, 0, -1}));
    CHECK(hg::run_graph(tsl_scalar, tsl).equals<i64>({2, 0, -1}));
    CHECK(hg::run_graph(tsl_series, tsl, input<TS<i64>>({20, 10, 1})).equals<i64>({2, -1, -1}));
}

TEST_CASE("index_of returns sparse TSL item IDs",
          "[feature:operator][series:sparse-tsl][scalar:i64][transition:update][transition:removal]") {
    const auto scalar = [](wp<TSL<TS<i64>>> values) { return operators::index_of(values, i64{20}); };
    const auto series = [](wp<TSL<TS<i64>>> values, wp<TS<i64>> item) { return operators::index_of(values, item); };
    const auto values = input<TSL<TS<i64>>>({{{5, 10}, {100, 20}},
                                              {{100, 30}, {5, literal::REMOVE}}});

    CHECK(hg::run_graph(scalar, values).equals<i64>({100, -1}));
    CHECK(hg::run_graph(series, values, input<TS<i64>>({20, 30})).equals<i64>({100, 100}));
}

TEST_CASE("len_ and is_empty accept valid TSD items",
          "[feature:operator][series:tsd][series:tss][scalar:i64][scalar:boolean][input-guarantee:valid-items]") {
    const auto length = [](wp<TSD<i64, TS<i64>>> values) { return operators::len_(valid_items(values)); };
    const auto empty = [](wp<TSD<i64, TS<i64>>> values) { return operators::is_empty(valid_items(values)); };
    const auto physical_length = [](wp<TSD<i64, TS<i64>>> values) { return operators::len_(values); };
    const auto physical_empty = [](wp<TSD<i64, TS<i64>>> values) { return operators::is_empty(values); };

    const auto input = hg::input<TSD<i64, TS<i64>>>(
        {{{1, 10}, {2, literal::INVALID}}, {{2, 20}}, {{1, literal::INVALID}}, {{3, 30}},
         {{1, literal::REMOVE}, {2, literal::REMOVE}, {3, literal::REMOVE}}});
    CHECK(hg::run_graph(length, input).equals<i64>({1, 2, 1, 2, 0}));
    CHECK(hg::run_graph(empty, input).equals<bool>({false, false, false, false, true}));
    CHECK(hg::run_graph(physical_length, input).equals<i64>({2, std::nullopt, std::nullopt, 3, 0}));
    CHECK(hg::run_graph(physical_empty, input).equals<bool>({false, std::nullopt, std::nullopt, false, true}));
}

TEST_CASE("valid-item collection queries ignore value-only updates",
          "[feature:operator][series:tsd][input-guarantee:valid-items][transition:update]") {
    const auto length = [](wp<TSD<i64, TS<i64>>> values) { return operators::len_(valid_items(values)); };
    const auto empty = [](wp<TSD<i64, TS<i64>>> values) { return operators::is_empty(valid_items(values)); };
    const auto input = hg::input<TSD<i64, TS<i64>>>({{{1, 10}}, {{1, 11}}, {{1, 12}}});

    CHECK(hg::run_graph(length, input).equals<i64>({1, std::nullopt, std::nullopt}));
    CHECK(hg::run_graph(empty, input).equals<bool>({false, std::nullopt, std::nullopt}));
}

TEST_CASE("TSD query results retain scalar types for string items",
          "[feature:operator][series:tsd][scalar:i64][scalar:boolean][scalar:string]") {
    const auto length = [](wp<TSD<i64, TS<string>>> values) { return operators::len_(valid_items(values)); };
    const auto empty = [](wp<TSD<i64, TS<string>>> values) { return operators::is_empty(valid_items(values)); };
    const auto input = hg::input<TSD<i64, TS<string>>>({{{1, "one"}, {2, literal::INVALID}}, {{2, "two"}}});

    CHECK(hg::run_graph(length, input).equals<i64>({1, 2}));
    CHECK(hg::run_graph(empty, input).equals<bool>({false, false}));
}

TEST_CASE("TSD set operators select keys from physical membership",
          "[feature:operator][series:tsd][series:tss][transition:addition][transition:removal]") {
    const auto intersection = [](wp<TSD<i64, TS<i64>>> lhs, wp<TSD<i64, TS<i64>>> rhs) {
        return operators::keys_(lhs & rhs);
    };
    const auto difference = [](wp<TSD<i64, TS<i64>>> lhs, wp<TSD<i64, TS<i64>>> rhs) {
        return operators::keys_(lhs - rhs);
    };
    const auto union_ = [](wp<TSD<i64, TS<i64>>> lhs, wp<TSD<i64, TS<i64>>> rhs) {
        return operators::keys_(lhs | rhs);
    };
    const auto symmetric_difference = [](wp<TSD<i64, TS<i64>>> lhs, wp<TSD<i64, TS<i64>>> rhs) {
        return operators::keys_(lhs ^ rhs);
    };

    const auto lhs = hg::input<TSD<i64, TS<i64>>>(
        {{{1, 10}, {2, 20}}, {{1, 11}, {3, 30}, {2, literal::REMOVE}}, {{4, 40}}});
    const auto rhs = hg::input<TSD<i64, TS<i64>>>(
        {{{2, 200}, {3, 300}}, {{2, 201}, {4, 400}}, {{3, literal::REMOVE}}});

    CHECK(hg::run_graph(intersection, lhs, rhs)
              .equals({{2}, {3, literal::REMOVED(2)}, {4, literal::REMOVED(3)}}));
    CHECK(hg::run_graph(difference, lhs, rhs).equals({{1}, literal::SKIP, {3}}));
    CHECK(hg::run_graph(union_, lhs, rhs).equals({{1, 2, 3}, {4}, literal::SKIP}));
    CHECK(hg::run_graph(symmetric_difference, lhs, rhs)
              .equals({{1, 3}, {2, 4, literal::REMOVED(3)}, {3, literal::REMOVED(4)}}));
}

TEST_CASE("TSD set operators use valid-item membership and gate invalid roots",
          "[feature:operator][series:tsd][series:tss][input-guarantee:valid-items]"
          "[transition:invalidation][transition:revalidation]") {
    const auto intersection = [](wp<TSD<i64, TS<i64>>> lhs, wp<TSD<i64, TS<i64>>> rhs) {
        return operators::keys_(valid_items(lhs) & rhs);
    };
    const auto difference = [](wp<TSD<i64, TS<i64>>> lhs, wp<TSD<i64, TS<i64>>> rhs) {
        return operators::keys_(valid_items(lhs) - rhs);
    };
    const auto union_ = [](wp<TSD<i64, TS<i64>>> lhs, wp<TSD<i64, TS<i64>>> rhs) {
        return operators::keys_(valid_items(lhs) | rhs);
    };
    const auto validity = [](wp<TS<bool>> selected, wp<TSD<i64, TS<i64>>> lhs,
                             wp<TSD<i64, TS<i64>>> rhs) {
        const auto current_lhs = operators::if_then_else(
            selected, lhs, operators::nothing[type<TSD<i64, TS<i64>>>]());
        return operators::valid(valid_items(current_lhs) ^ rhs);
    };

    const auto lhs = hg::input<TSD<i64, TS<i64>>>(
        {{{1, 10}, {2, literal::INVALID}, {3, 30}}, {{2, 20}}, {{1, literal::INVALID}},
         {{2, literal::REMOVE}}, {{4, 40}}});
    const auto rhs = hg::input<TSD<i64, TS<i64>>>(
        {{{2, 200}, {3, 300}}, {{1, 100}}, {{3, literal::REMOVE}}, {{5, 500}}, literal::SKIP});

    CHECK(hg::run_graph(intersection, lhs, rhs)
              .equals({{3}, {1, 2}, {literal::REMOVED(1), literal::REMOVED(3)}, {literal::REMOVED(2)},
                       literal::SKIP}));
    CHECK(hg::run_graph(difference, lhs, rhs)
              .equals({{1}, {literal::REMOVED(1)}, {3}, literal::SKIP, {4}}));
    CHECK(hg::run_graph(union_, lhs, rhs)
              .equals({{1, 2, 3}, literal::SKIP, literal::SKIP, {5}, {4}}));
    CHECK(hg::run_graph(validity, hg::input<TS<bool>>({true, false, true, false}),
                        hg::input<TSD<i64, TS<i64>>>({{{1, 10}}, literal::SKIP, literal::SKIP, literal::SKIP}),
                        hg::input<TSD<i64, TS<i64>>>({{{2, 20}}, literal::SKIP, literal::SKIP, literal::SKIP}))
              .equals<bool>({true, false, true, false}));
}

TEST_CASE("TSD set operators preserve valid empty roots and filter invalid left items",
          "[feature:operator][series:tsd][series:tss][input-guarantee:valid-items]") {
    const auto valid_empty = [](wp<TSD<i64, TS<i64>>> lhs, wp<TSD<i64, TS<i64>>> rhs) {
        return operators::valid(lhs & rhs);
    };
    const auto physical_left = [](wp<TSD<i64, TS<i64>>> lhs, wp<TSD<i64, TS<i64>>> rhs) {
        return operators::valid((lhs | valid_items(rhs))[i64{1}]);
    };
    const auto filtered_left = [](wp<TSD<i64, TS<i64>>> lhs, wp<TSD<i64, TS<i64>>> rhs) {
        return operators::valid((valid_items(lhs) | rhs)[i64{1}]);
    };
    const auto both_filtered = [](wp<TSD<i64, TS<i64>>> lhs, wp<TSD<i64, TS<i64>>> rhs) {
        return operators::valid((valid_items(lhs) | valid_items(rhs))[i64{1}]);
    };

    CHECK(hg::run_graph(valid_empty, hg::input<TSD<i64, TS<i64>>>({{}}),
                        hg::input<TSD<i64, TS<i64>>>({{}}))
              .equals<bool>({true}));
    CHECK(hg::run_graph(physical_left, hg::input<TSD<i64, TS<i64>>>({{{1, literal::INVALID}}}),
                        hg::input<TSD<i64, TS<i64>>>({{{1, 10}}}))
              .equals<bool>({false}));
    CHECK(hg::run_graph(filtered_left, hg::input<TSD<i64, TS<i64>>>({{{1, literal::INVALID}}}),
                        hg::input<TSD<i64, TS<i64>>>({{{1, 10}}}))
              .equals<bool>({true}));
    CHECK(hg::run_graph(both_filtered, hg::input<TSD<i64, TS<i64>>>({{{1, literal::INVALID}}}),
                        hg::input<TSD<i64, TS<i64>>>({{{1, 10}}}))
              .equals<bool>({true}));
}

TEST_CASE("TSD set operators produce ordinary dictionaries for nonordinary inputs",
          "[feature:operator][series:tsd][guarantee:ordinary][guarantee:const]"
          "[guarantee:deduplicated][guarantee:final]") {
    const auto final_dictionary = node([](Out<TSD<i64, TS<i64>, TimeSeriesGuarantee::final>> output) {
        output[1].set(1);
    });
    const auto check_final = [&] {
        const auto result = final_dictionary() | final_dictionary();
        CHECK(&result.type().dereferenced_type() ==
              &TSD<i64, REF<TS<i64, TimeSeriesGuarantee::final>>>::type());
    };
    testing::test_wiring(check_final);

    const auto check_filtered_queries = [&] {
        const auto filtered_keys = operators::keys_(valid_items(final_dictionary()));
        const auto filtered_length = operators::len_(valid_items(final_dictionary()));
        const auto filtered_empty = operators::is_empty(valid_items(final_dictionary()));
        CHECK(&filtered_keys.type().dereferenced_type() == &TSS<i64>::type());
        CHECK(&filtered_length.type().dereferenced_type() == &TS<i64>::type());
        CHECK(&filtered_empty.type().dereferenced_type() == &TS<bool>::type());
    };
    testing::test_wiring(check_filtered_queries);

    const auto deduplicated_dictionary = node([](Out<TSD<i64, TS<i64>, TimeSeriesGuarantee::deduplicated>> output) {
        output[1].set(1);
    });
    const auto check_deduplicated = [&] {
        const auto result = deduplicated_dictionary() ^ deduplicated_dictionary();
        CHECK(&result.type().dereferenced_type() ==
              &TSD<i64, REF<TS<i64, TimeSeriesGuarantee::deduplicated>>>::type());
    };
    testing::test_wiring(check_deduplicated);

    const auto constant_dictionary = node([](Out<TSD<i64, TS<i64>, TimeSeriesGuarantee::const_>> output) {
        output[1].set(1);
    });
    const auto check_const = [&] {
        const auto result = constant_dictionary() & constant_dictionary();
        CHECK(&result.type().dereferenced_type() ==
              &TSD<i64, REF<TS<i64, TimeSeriesGuarantee::const_>, TimeSeriesGuarantee::const_>>::type());
    };
    testing::test_wiring(check_const);
}

TEST_CASE("TSD reference union follows a retarget with unchanged keys",
          "[feature:operator][series:tsd][series:reference][transition:update]") {
    const auto sum = [](wp<TS<bool>> select_first, wp<TSD<i64, TS<i64>>> lhs,
                        wp<TSD<i64, TS<i64>>> first, wp<TSD<i64, TS<i64>>> second) {
        return operators::sum_(lhs | operators::if_then_else(select_first, first, second));
    };

    CHECK(hg::run_graph(sum, hg::input<TS<bool>>({true, false}),
                        hg::input<TSD<i64, TS<i64>>>({{{1, 10}}, literal::SKIP}),
                        hg::input<TSD<i64, TS<i64>>>({{{2, 20}}, literal::SKIP}),
                        hg::input<TSD<i64, TS<i64>>>({{{2, 200}}, literal::SKIP}))
              .equals<i64>({30, 210}));
}

TEST_CASE("TSD set operators support reference and nested items",
          "[feature:operator][series:tsd][series:reference][shape:nested]") {
    const auto make_references = node([](In<REF<TS<i64>>> value, Out<TSD<i64, REF<TS<i64>>>> output) {
        output[1].copy(value);
    });
    const auto reference_sum = [&](wp<TS<i64>> lhs, wp<TS<i64>> rhs) {
        return operators::sum_(make_references(lhs) | make_references(rhs));
    };
    const auto nested_keys = [](wp<TSD<i64, TSD<i64, TS<i64>>>> lhs,
                                wp<TSD<i64, TSD<i64, TS<i64>>>> rhs) {
        return operators::keys_(lhs | rhs);
    };

    CHECK(hg::run_graph(reference_sum, hg::input<TS<i64>>({10, 11}),
                        hg::input<TS<i64>>({100, 200}))
              .equals<i64>({10, 11}));
    CHECK(hg::run_graph(nested_keys,
                        hg::input<TSD<i64, TSD<i64, TS<i64>>>>({{{1, {{2, 20}}}}, {{2, {{3, 30}}}}}),
                        hg::input<TSD<i64, TSD<i64, TS<i64>>>>({{{3, {{4, 40}}}}, literal::SKIP}))
              .equals({{1, 3}, {2}}));
}

TEST_CASE("dictionary selection follows references returned by an identity map",
          "[feature:operator][feature:getitem][feature:map][series:tsd][series:reference]"
          "[transition:update][transition:addition][transition:removal]") {
    const auto identity = graph("name"_n = "identity_dictionary_item",
                                [](wp<TS<i64>> value) { return value; });

    const auto copy = node([](In<TSD<i64, TS<i64>>> input, Out<TSD<i64, TS<i64>>> output) {
        output.copy_tick(input);
    });

    const auto with_map = [&](wp<TSD<i64, TS<i64>>> values, wp<TSS<i64>> keys) {
        return copy(operators::getitem(map(identity, values), keys));
    };
    const auto without_map = [&](wp<TSD<i64, TS<i64>>> values, wp<TSS<i64>> keys) {
        return copy(operators::getitem(values, keys));
    };

    const auto values = hg::input<TSD<i64, TS<i64>>>(
        {{{1, 10}, {2, 20}}, {{1, 11}}, {{3, 30}}, {{2, literal::REMOVE}}});
    const auto keys = hg::input<TSS<i64>>({{1, 2}, literal::SKIP, {literal::REMOVED(1), 3}, literal::SKIP});
    const auto actual = hg::run_graph(with_map, values, keys);
    const auto direct = hg::run_graph(without_map, values, keys);

    CHECK(actual.equals({{{1, 10}, {2, 20}}, {{1, 11}}, {{1, literal::REMOVE}, {3, 30}},
                         {{2, literal::INVALID}}}));
    CHECK(direct.equals({{{1, 10}, {2, 20}}, {{1, 11}}, {{1, literal::REMOVE}, {3, 30}},
                         {{2, literal::INVALID}}}));
}

TEST_CASE("dictionary selection accepts nested reference-valued items",
          "[feature:operator][feature:getitem][series:tsd][series:reference][shape:nested]") {
    const auto materialize = node([](In<TSD<string, TSD<i64, TS<i64>>>> input,
                                     Out<TSD<string, TSD<i64, TS<i64>>>> output) {
        output.copy_tick(input);
    });
    const auto tested = [&](wp<TSD<i64, TS<i64>>> values, wp<TSD<i64, TS<string>>> groups,
                            wp<TSS<string>> selected_groups) {
        return materialize(operators::getitem(operators::partition(values, groups), selected_groups));
    };

    const auto actual = hg::run_graph(tested, {{{1, 10}, {2, 20}}}, {{{1, "east"}, {2, "west"}}}, {{"east"}});
    INFO(actual);
    CHECK(actual.equals({{{"east", {{1, 10}}}}}));
}

TEST_CASE("map can select its own changing key set",
          "[feature:operator][feature:getitem][feature:map][series:tsd][series:reference]"
          "[transition:update][transition:addition][transition:removal]") {
    const auto identity = graph("name"_n = "identity_dictionary_item",
                                [](wp<TS<i64>> value) { return value; });

    const auto materialize = node([](In<TSD<i64, TS<i64>>> input, Out<TSD<i64, TS<i64>>> output) {
        output.copy_tick(input);
    });

    const auto tested = [&](wp<TSD<i64, TS<i64>>> values) {
        const auto mapped = map(identity, values);
        return materialize(operators::getitem(mapped, operators::keys_(mapped)));
    };

    CHECK(hg::run_graph(tested,
                        {{{1, 10}, {2, 20}},
                         {{1, 11}},
                         {{2, literal::REMOVE}, {3, 30}},
                         {{1, literal::REMOVE}},
                         {{1, 40}}})
              .equals({{{1, 10}, {2, 20}},
                       {{1, 11}},
                       {{2, literal::REMOVE}, {3, 30}},
                       {{1, literal::REMOVE}},
                       {{1, 40}}}));
}

TEST_CASE("map rebinds items when a switch replaces a direct dictionary with mapped references",
          "[feature:map][feature:switch][feature:nested-graph][series:tsd][series:reference]"
          "[binding:reference-to-value][transition:update]") {
    const auto update_rebound_value = graph(
        "name"_n = "increment_rebound_value_after_update",
        [](wp<TS<i64>> value, wp<TS<bool>> update) {
            return operators::if_then_else(update, value + i64{1}, value);
        });

    const auto add_cycle = node([](i64 value, i64 cycle) { return value + cycle; });

    const auto pass_values = graph("name"_n = "pass_dictionary_through_switch",
                                   [](wp<TSD<i64, TS<i64>>> values, wp<TS<bool>>) { return values; });

    const auto rebind_values = graph("name"_n = "map_rebound_dictionary_items",
                                     [=](wp<TSD<i64, TS<i64>>> values, wp<TS<bool>> rebind) {
                                         return map(update_rebound_value, values, rebind);
                                     });

    const auto initial_values = node([](Out<TSD<i64, TS<i64>>> output) {
        output[1].set(1);
        output[2].set(2);
    });

    const auto materialize = node([](In<TSD<i64, TS<i64>>> input, Out<TSD<i64, TS<i64>>> output) {
        output.copy_tick(input);
    });

    const auto tested = [&](wp<TS<i64>> cycle) {
        const auto selected = switch_(cycle > i64{0},
                                     cases{case_(false, pass_values), case_(true, rebind_values)},
                                     initial_values(), cycle > i64{1});
        return materialize(map(add_cycle, selected, cycle));
    };

    CHECK(hg::run_graph(tested, {0, 1, 2, 3})
              .equals({{{1, 1}, {2, 2}}, {{1, 2}, {2, 3}}, {{1, 4}, {2, 5}}, {{1, 5}, {2, 6}}}));
}

TEST_CASE("key-only map observes removal and re-addition through a retained mapped reference",
          "[feature:map][feature:reference][feature:validity][series:tsd][series:tss]"
          "[binding:reference-to-value][transition:update][transition:removal][transition:addition]") {
    const auto increment = graph("name"_n = "increment_mapped_item",
                                 [](wp<TS<i64>> value) { return value + i64{1}; });

    const auto observe = graph("name"_n = "observe_mapped_item_validity",
                               [](wp<TS<i64>> key, wp<TSD<i64, TS<i64>>> values) {
                                   return operators::valid(operators::getitem(values, key));
                               });

    const auto tested = [&](wp<TSD<i64, TS<i64>>> values, wp<TSS<i64>> selected_keys) {
        const auto mapped = map(increment, values);
        return map(observe, selected_keys, pass_through(mapped), "__key_arg__"_n = 0)[i64{2}];
    };

    CHECK(hg::run_graph(tested,
                        {{{1, 10}, {2, 20}}, {{1, 11}, {2, literal::REMOVE}}, {{1, 12}}, {{2, 22}}},
                        {{2}, literal::SKIP, literal::SKIP, literal::SKIP})
              .equals<bool>({true, false, std::nullopt, true}));
}

TEST_CASE("getitem validity follows a removed and re-added key after a source switch",
          "[feature:getitem][feature:switch][series:tsd][series:tss][series:reference]"
          "[shape:doubly-nested][transition:update][transition:removal][transition:addition]") {
    const auto tested = [](wp<TS<bool>> select_first, wp<TSD<i64, TS<i64>>> first,
                           wp<TSD<i64, TS<i64>>> second, wp<TSS<i64>> keys) {
        const auto selected = operators::if_then_else(select_first, first, second);
        const auto values = operators::getitem(selected, keys);
        return operators::valid(operators::getitem(values, i64{1}));
    };

    const auto actual = hg::run_graph(
        tested,
        {true, literal::SKIP, false, true, literal::SKIP, literal::SKIP, false, literal::SKIP},
        {{{1, 1}, {2, 2}}, {{1, 3}}, {{1, 4}}, {{1, literal::REMOVE}, {2, 5}},
         {{3, 6}}, {{1, 7}}, literal::SKIP, literal::SKIP},
        {{{1, 10}, {2, 20}}, {{1, 30}}, {{1, 40}}, {{1, literal::REMOVE}, {2, 50}},
         {{3, 60}}, {{1, 70}}, literal::SKIP, {{1, 80}}},
        {literal::SKIP, {1}, {2}, {literal::REMOVED(2)}, literal::SKIP,
         literal::SKIP, literal::SKIP, literal::SKIP});

    INFO(actual);
    CHECK(actual.equals<bool>({false, true, std::nullopt, false, std::nullopt, true, std::nullopt, std::nullopt}));
}

TEST_CASE("getitem follows a changing key set across switched dictionary sources",
          "[feature:getitem][feature:switch][series:tsd][series:tss][series:reference]"
          "[transition:update][transition:addition][transition:removal]") {
    const auto materialize = node([](In<TSD<i64, TS<i64>>> input, Out<TSD<i64, TS<i64>>> output) {
        output.copy_tick(input);
    });

    const auto tested = [&](wp<TS<bool>> select_first, wp<TSD<i64, TS<i64>>> first,
                           wp<TSD<i64, TS<i64>>> second, wp<TSS<i64>> keys) {
        const auto selected = operators::if_then_else(select_first, first, second);
        return materialize(operators::getitem(selected, keys));
    };

    const auto actual = hg::run_graph(
        tested,
        {true, literal::SKIP, false, true, literal::SKIP, literal::SKIP, false, literal::SKIP},
        {{{1, 1}, {2, 2}}, {{1, 3}}, {{1, 4}}, {{1, literal::REMOVE}, {2, 5}},
         {{3, 6}}, {{1, 7}}, literal::SKIP, literal::SKIP},
        {{{1, 10}, {2, 20}}, {{1, 30}}, {{1, 40}}, {{1, literal::REMOVE}, {2, 50}},
         {{3, 60}}, {{1, 70}}, literal::SKIP, {{1, 80}}},
        {literal::SKIP, {1}, {2}, {literal::REMOVED(2)}, literal::SKIP,
         literal::SKIP, literal::SKIP, literal::SKIP});

    INFO(actual);
    CHECK(actual.equals({literal::SKIP, {{1, 3}}, {{1, 40}, {2, 20}},
                         {{1, literal::INVALID}, {2, literal::REMOVE}}, literal::SKIP,
                         {{1, 7}}, {{1, 70}}, {{1, 80}}}));
}

TEST_CASE("getitem follows a changing key set through an identity map of switched sources",
          "[feature:getitem][feature:map][feature:switch][series:tsd][series:tss]"
          "[series:reference][transition:update][transition:addition][transition:removal]") {
    const auto identity = graph("name"_n = "identity_dictionary_item",
                                [](wp<TS<i64>> value) { return value; });

    const auto materialize = node([](In<TSD<i64, TS<i64>>> input, Out<TSD<i64, TS<i64>>> output) {
        output.copy_tick(input);
    });

    const auto tested = [&](wp<TS<bool>> select_first, wp<TSD<i64, TS<i64>>> first,
                            wp<TSD<i64, TS<i64>>> second, wp<TSS<i64>> keys) {
        const auto selected = operators::if_then_else(select_first, first, second);
        return materialize(operators::getitem(map(identity, selected), keys));
    };

    const auto actual = hg::run_graph(
        tested,
        {true, literal::SKIP, false, true, literal::SKIP, literal::SKIP, false, literal::SKIP},
        {{{1, 1}, {2, 2}}, {{1, 3}}, {{1, 4}}, {{1, literal::REMOVE}, {2, 5}},
         {{3, 6}}, {{1, 7}}, literal::SKIP, literal::SKIP},
        {{{1, 10}, {2, 20}}, {{1, 30}}, {{1, 40}}, {{1, literal::REMOVE}, {2, 50}},
         {{3, 60}}, {{1, 70}}, literal::SKIP, {{1, 80}}},
        {literal::SKIP, {1}, {2}, {literal::REMOVED(2)}, literal::SKIP,
         literal::SKIP, literal::SKIP, literal::SKIP});

    INFO(actual);
    CHECK(actual.equals({literal::SKIP, {{1, 3}}, {{1, 40}, {2, 20}},
                         {{1, literal::INVALID}, {2, literal::REMOVE}}, literal::SKIP,
                         {{1, 7}}, {{1, 70}}, {{1, 80}}}));
}

TEST_CASE("getitem reconciles same-cycle source changes when switching dictionaries",
          "[feature:getitem][feature:switch][series:tsd][series:tss][series:reference]"
          "[feature:sampling][input-guarantee:valid-items]"
          "[transition:update][transition:addition][transition:removal]") {
    const auto select_source = [](wp<TS<bool>> select_first, wp<TSD<i64, TS<i64>>> first,
                                  wp<TSD<i64, TS<i64>>> second) {
        return operators::if_then_else(select_first, first, second);
    };

    const auto materialize = node([](In<TSD<i64, TS<i64>>> input, Out<TSD<i64, TS<i64>>> output) {
        output.copy_tick(input);
    });

    const auto tested = [&](wp<TS<bool>> select_first, wp<TSD<i64, TS<i64>>> first,
                            wp<TSD<i64, TS<i64>>> second, wp<TSS<i64>> keys) {
        return materialize(operators::getitem(select_source(select_first, first, second), keys));
    };

    const auto selector = ticks({true, false, true, literal::SKIP});
    const auto first = ticks({{{1, 10}}, {{2, 20}}, {{1, 11}}, {{2, 21}}});
    const auto second = ticks({{{1, 100}, {2, 200}}, {{1, 101}, {2, 201}},
                               {{1, 102}, {2, literal::REMOVE}}, literal::SKIP});
    const auto keys = ticks({{1}, {1, 2}, literal::SKIP, literal::SKIP});

    CHECK(hg::run_graph(tested, selector, first, second, keys)
              .equals({{{1, 10}}, {{1, 101}, {2, 201}}, {{1, 11}, {2, 20}}, {{2, 21}}}));

    const auto count_added = node([](In<TSD<i64, TS<i64>>, valid_items> input) {
        auto count = i64{};
        input.for_each_added([&](const auto &) { ++count; });
        return count;
    });

    const auto added_count = [&](wp<TS<bool>> select_first, wp<TSD<i64, TS<i64>>> left,
                                 wp<TSD<i64, TS<i64>>> right) {
        return count_added(select_source(select_first, left, right));
    };

    CHECK(hg::run_graph(added_count, selector, first, second).equals<i64>({1, 1, 0, 0}));
}

TEST_CASE("keys_ projects an ordinary dictionary without adding a runtime node",
          "[feature:operator][feature:graph-compilation][series:tsd][series:tss]") {
    const auto dictionary = node([](Out<TSD<i64, TS<i64>>> output) { output[1].set(1); });
    auto wiring = GraphWiring{};
    auto result = WiringPoint{};
    {
        auto context = WiringContext{wiring};
        result = operators::keys_(dictionary());
    }

    result = wiring.complete_pending_wiring(result);
    wiring.finalize();
    const auto compiled = CompiledGraph{wiring};

    CHECK(compiled.node_count() == 1);
}

TEST_CASE("keys_ follows a selected dictionary reference through switching and invalidation",
          "[feature:operator][series:tsd][series:tss][series:reference][transition:invalidation]"
          "[transition:revalidation]") {
    const auto graph = [](wp<TS<bool>> condition, wp<TSD<i64, TS<i64>>> left,
                          wp<TSD<i64, TS<i64>>> right) {
        return operators::keys_(operators::if_then_else(condition, left, right));
    };
    const auto valid_graph = [](wp<TS<bool>> condition, wp<TSD<i64, TS<i64>>> left,
                                wp<TSD<i64, TS<i64>>> right) {
        return operators::valid(operators::keys_(operators::if_then_else(condition, left, right)));
    };

    const auto actual = hg::run_graph(
        graph, hg::input<TS<bool>>({true, true, false, literal::INVALID, true}),
        hg::input<TSD<i64, TS<i64>>>({{}, {{1, 10}, {2, 20}}, literal::SKIP, literal::SKIP, literal::SKIP}),
        hg::input<TSD<i64, TS<i64>>>({{}, literal::SKIP, {{8, 80}}, literal::SKIP, literal::SKIP}));
    const auto validity = hg::run_graph(
        valid_graph, hg::input<TS<bool>>({true, true, false, literal::INVALID, true}),
        hg::input<TSD<i64, TS<i64>>>({{}, {{1, 10}, {2, 20}}, literal::SKIP, literal::SKIP, literal::SKIP}),
        hg::input<TSD<i64, TS<i64>>>({{}, literal::SKIP, {{8, 80}}, literal::SKIP, literal::SKIP}));

    CHECK(actual.equals({{}, {1, 2}, {8, literal::REMOVED(1), literal::REMOVED(2)}, literal::INVALID, {1, 2}}));
    CHECK(validity.equals<bool>({true, std::nullopt, std::nullopt, false, true}));
}

TEST_CASE("keys_ follows an initially invalid selected dictionary as it becomes valid",
          "[feature:operator][series:tsd][series:tss][series:reference][transition:invalidation]"
          "[transition:revalidation]") {
    const auto graph = [](wp<TS<bool>> condition, wp<TSD<i64, TS<i64>>> left,
                          wp<TSD<i64, TS<i64>>> right) {
        return operators::keys_(operators::if_then_else(condition, left, right));
    };
    const auto valid_graph = [](wp<TS<bool>> condition, wp<TSD<i64, TS<i64>>> left,
                                wp<TSD<i64, TS<i64>>> right) {
        return operators::valid(operators::keys_(operators::if_then_else(condition, left, right)));
    };

    const auto actual = hg::run_graph(
        graph, hg::input<TS<bool>>({true, false, false, false}),
        hg::input<TSD<i64, TS<i64>>>({{{1, 10}}, literal::SKIP, literal::SKIP, literal::SKIP}),
        hg::input<TSD<i64, TS<i64>>>({literal::SKIP, literal::SKIP, {}, {{8, 80}}}));
    const auto validity = hg::run_graph(
        valid_graph, hg::input<TS<bool>>({true, false, false, false}),
        hg::input<TSD<i64, TS<i64>>>({{{1, 10}}, literal::SKIP, literal::SKIP, literal::SKIP}),
        hg::input<TSD<i64, TS<i64>>>({literal::SKIP, literal::SKIP, {}, {{8, 80}}}));

    CHECK(actual.equals({{1}, literal::INVALID, {}, {8}}));
    CHECK(validity.equals<bool>({true, false, true, std::nullopt}));
}

TEST_CASE("keys_ preserves the dictionary key-set guarantee",
          "[feature:operator][series:tsd][series:tss][guarantee:final]") {
    const auto final_dictionary = node([](Out<TSD<i64, TS<i64>, TimeSeriesGuarantee::final>> output) {
        output[1].set(1);
    });

    const auto graph = [&] {
        const auto keys = operators::keys_(final_dictionary());
        CHECK(&keys.type() == &TSS<i64, TimeSeriesGuarantee::final>::type());
        return keys;
    };

    CHECK(hg::run_graph(graph).equals({{1}}));
}

TEST_CASE("keys_where_true follows invalidation and revalidation of a referenced mask item",
          "[feature:operator][series:tsd][series:tss][series:reference][transition:invalidation]"
          "[transition:revalidation]") {
    const auto make_mask = node([](In<REF<TS<bool>>> first, In<REF<TS<bool>>> second,
                                   Out<TSD<i64, REF<TS<bool>>>> output) {
        output[1].copy(first);
        output[2].copy(second);
    });
    const auto graph = [&](wp<TS<bool>> first, wp<TS<bool>> second) {
        return operators::keys_where_true(make_mask(first, second));
    };

    const auto actual = hg::run_graph(graph, hg::input<TS<bool>>({true, literal::INVALID, true}),
                                      hg::input<TS<bool>>({false, false, false}));

    CHECK(actual.equals({{1}, {literal::REMOVED(1)}, {1}}));
}

TEST_CASE("keys_where_true clears its result when the mask reference becomes invalid",
          "[feature:operator][series:tsd][series:tss][series:reference][transition:invalidation]"
          "[transition:revalidation]") {
    const auto invalid_mask = node([](Out<TSD<i64, TS<bool>>>) {});
    const auto select_mask = node([](In<TS<bool>> choose_valid, In<REF<TSD<i64, TS<bool>>>, passive> valid,
                                     In<REF<TSD<i64, TS<bool>>>, passive> invalid,
                                     Out<REF<TSD<i64, TS<bool>>>> output) {
        output.copy(*choose_valid ? valid : invalid);
    });
    const auto graph = [&](wp<TS<bool>> choose_valid, wp<TSD<i64, TS<bool>>> mask) {
        return operators::keys_where_true(select_mask(choose_valid, mask, invalid_mask()));
    };

    const auto actual = hg::run_graph(
        graph, hg::input<TS<bool>>({false, true, false, true}),
        hg::input<TSD<i64, TS<bool>>>({{{1, true}}, literal::SKIP, literal::SKIP, literal::SKIP}));

    CHECK(actual.equals({literal::SKIP, {1}, {literal::REMOVED(1)}, {1}}));
}

namespace {

template <template <typename, auto...> typename Field> struct length_bundle {
    Field<TS<i64>> first;
    Field<TS<double>> second;
};

const auto final_keys = node([](Out<TSS<i64, TimeSeriesGuarantee::final>> output) { output.apply({1, 2}); });

template <bool ValidItems, typename TS_T = TS<i64>> struct tsd_membership_evaluation_count_definition {
    static constexpr bool uses_cycle_callbacks = true;

    In<REF<TSD<i64, TS_T>>> collection;
    In<TS<bool>, optional, dynamic_binding> membership;
    Out<TS<bool>> output;

    void evaluate() const {
        ++evaluation_count;
        const auto key_value = i64{7};
        const auto key = Scalar<i64>::from(key_value);
        if constexpr (ValidItems) {
            membership.bind(collection.valid_item_membership(key));
        } else {
            membership.bind(collection.membership(key));
        }
        output.copy(membership);
    }

    void on_invalidation() const {
        membership.unbind();
        output.invalidate();
    }

    inline static std::size_t evaluation_count{};
};

struct mixed_dynamic_input_definition {
    In<REF<TSD<i64, TS<i64>>>> values;
    In<REF<TSS<i64>>> keys;
    In<TS<i64>> key;
    Scalar<SCALAR> seed;
    State<SCALAR> state;
    In<REF<TS<i64>>, dynamic_binding, optional> selected_value;
    In<TS<bool>, optional, dynamic_binding> selected_membership;
    Out<TS<bool>> output;

    void evaluate() const {
        state.set(seed);
        selected_value.bind(values[key.value_view()]);
        selected_membership.bind(keys.membership(key.value_view()));
        output.set(selected_value.valid() && selected_membership.valid() && *selected_membership);
    }

    void on_invalidation() const {
        selected_value.unbind();
        selected_membership.unbind();
        output.invalidate();
    }
};

class FailedDynamicValueBindingType final : public details::DynamicValueBindingType {
  public:
    TimeSeriesInputData input_data(const void *, EvaluationTime) const noexcept override { return {}; }

    void subscribe(void *, RuntimeGraph &, std::size_t, std::uint32_t) const override {
        throw std::runtime_error{"subscription failed"};
    }

    void unsubscribe(void *, RuntimeGraph &, std::size_t) const noexcept override {}
};

struct failed_membership_rebind_definition {
    static constexpr bool uses_cycle_callbacks = true;

    In<REF<TSD<i64, TS<i64>>>> collection;
    In<TS<bool>, optional, dynamic_binding> membership;
    Out<TS<bool>> output;

    void evaluate() const {
        const auto key = i64{7};
        membership.bind(collection.membership(Scalar<i64>::from(key)));
        try {
            static const auto failed_binding_type = FailedDynamicValueBindingType{};
            static int failed_binding_data{};
            membership.bind(details::DynamicValueBinding<bool>{&failed_binding_data, &failed_binding_type});
        } catch (const std::runtime_error &) {
        }
        output.copy(membership);
    }
};

template <template <typename, auto...> typename Field> struct absent_membership_churn_inputs {
    Field<TSD<i64, TS<i64>>> collection;
    Field<TS<i64>> key;
    Field<TS<i64>> unused_key;
};

struct absent_membership_churn_source {
    static constexpr bool schedule_on_start = true;
    static constexpr bool uses_timed_scheduling = true;

    Out<TSB<absent_membership_churn_inputs>> output;

    void evaluate(EvaluationContext *context) const {
        if (cycle == 0) {
            output->collection[0].set(0);
        }
        output->key.set(static_cast<i64>(100 + cycle));
        output->unused_key.set(static_cast<i64>(100'000 + cycle));
        ++cycle;
        context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
    }

    static inline std::size_t cycle{};
};

struct unused_membership_descriptor_definition {
    static constexpr bool uses_cycle_callbacks = true;

    In<REF<TSD<i64, TS<i64>>>> collection;
    In<TS<i64>> key;
    Out<TS<bool>> output;

    void evaluate() const {
        const auto binding = collection.membership(key.value_view());
        output.set(binding.data != nullptr);
    }
};

} // namespace

TEST_CASE("len_ of a fixed TSL is a wiring-time constant",
          "[feature:operator][series:fixed-tsl][scalar:i64][shape:single-node][guarantee:const]") {
    const auto graph = [] {
        const auto values = std::array{operators::const_(i64{1}), operators::const_(i64{2}), operators::const_(i64{3})};
        return operators::len_("value"_n = tsl(values));
    };

    CHECK(hg::run_graph(graph).equals<i64>({3}));

    auto wiring = GraphWiring{};
    auto result = WiringPoint{};
    {
        auto context = WiringContext{wiring};
        result = graph();
    }
    result = wiring.complete_pending_wiring(result);
    wiring.finalize();
    const auto compiled = CompiledGraph{wiring};
    CHECK(compiled.node_count() == 0);
}

TEST_CASE("len_ of a sparse TSL reports its current member count",
          "[feature:operator][series:sparse-tsl][scalar:i64][transition:addition][transition:removal]") {
    const auto graph = [](wp<TSL<TS<i64>>> values) { return operators::len_("value"_n = values); };

    CHECK(hg::run_graph(graph, {{{1, 10}, {5, 50}}, {{1, literal::REMOVE}}, {{7, 70}}})
              .equals<i64>({2, 1, 2}));
}

TEST_CASE("len_ of a fixed TSB is a wiring-time constant",
          "[feature:operator][series:tsb][schema:named][scalar:i64][shape:single-node][guarantee:const]") {
    const auto graph = [] {
        const auto values = bundle<TSB<length_bundle>>(i64{1}, 2.0);
        return operators::len_("value"_n = values);
    };

    CHECK(hg::run_graph(graph).equals<i64>({2}));
}

TEST_CASE("len_ does not turn an invalid TSS into a valid empty set",
          "[feature:operator][series:tss][scalar:i64][validity:required][transition:first-tick]") {
    const auto graph = [](wp<TSS<i64>> values) { return operators::len_("value"_n = values); };

    CHECK(hg::run_graph(graph, {literal::SKIP, {}}).equals<i64>({std::nullopt, 0}));
}

TEST_CASE("contains_ on a TSS queries the current key set",
          "[feature:operator][series:tss][scalar:i64][shape:single-node][guarantee:ordinary]") {
    const auto graph = [](wp<TSS<i64>> collection) {
        return operators::contains_("collection"_n = collection, "key"_n = i64{1});
    };

    CHECK(hg::run_graph(graph, {{1}, {2, literal::REMOVED(1)}, {1}}).equals<bool>({true, false, true}));
}

TEST_CASE("contains_ distinguishes an invalid TSS from a valid empty TSS",
          "[feature:operator][series:tss][scalar:i64][validity:required][transition:first-tick]") {
    const auto graph = [](wp<TSS<i64>> collection) {
        return operators::contains_("collection"_n = collection, "key"_n = i64{1});
    };

    CHECK(hg::run_graph(graph, {literal::SKIP, {}}).equals<bool>({std::nullopt, false}));
}

TEST_CASE("contains_ on a TSS accepts a time-series key",
          "[feature:operator][series:tss][scalar:i64][shape:single-node][guarantee:ordinary]") {
    const auto graph = [](wp<TSS<i64>> collection, wp<TS<i64>> key) {
        return operators::contains_("collection"_n = collection, "key"_n = key);
    };

    CHECK(hg::run_graph(graph, {{1}, {2}}, {1, 2}).equals<bool>({true, true}));
}

TEST_CASE("contains_ tests TSS subset membership across simultaneous key changes",
          "[feature:operator][series:tss][scalar:i64][transition:addition][transition:removal]") {
    const auto graph = [](wp<TSS<i64>> superset, wp<TSS<i64>> subset) {
        return operators::contains_(superset, subset);
    };

    CHECK(hg::run_graph(
              graph,
              hg::input<TSS<i64>>({{1}, {literal::REMOVED(1)}, {2}, {literal::REMOVED(2)}, {3}}),
              hg::input<TSS<i64>>({{1}, {literal::REMOVED(1)}, {2}, {3, literal::REMOVED(2)},
                                   {literal::REMOVED(3)}}))
              .equals<bool>({true, true, true, false, true}));
}

TEST_CASE("contains_ reconciles TSS subset membership after invalidity",
          "[feature:operator][series:tss][scalar:i64][validity:required][transition:invalidation]"
          "[transition:revalidation]") {
    const auto graph = [](wp<TSS<i64>> superset, wp<TSS<i64>> subset) {
        return operators::contains_(superset, subset);
    };

    CHECK(hg::run_graph(graph, hg::input<TSS<i64>>({literal::INVALID, {}, {1}}),
                        hg::input<TSS<i64>>({{}, {}, {2}}))
              .equals<bool>({std::nullopt, true, false}));
    CHECK(hg::run_graph(graph, hg::input<TSS<i64>>({{}, {}, {1}}),
                        hg::input<TSS<i64>>({literal::INVALID, {}, {2}}))
              .equals<bool>({std::nullopt, true, false}));
    CHECK(hg::run_graph(graph, hg::input<TSS<i64>>({{1}, literal::INVALID, {1}}),
                        hg::input<TSS<i64>>({{1}, {1}, {1}}))
              .equals<bool>({true, std::nullopt, true}));
    CHECK(hg::run_graph(graph, hg::input<TSS<i64>>({{1}, {1}, {1}}),
                        hg::input<TSS<i64>>({{1}, literal::INVALID, {1}}))
              .equals<bool>({true, std::nullopt, true}));
}

TEST_CASE("contains_ reconciles TSS subset membership when references retarget",
          "[feature:operator][series:tss][series:reference][transition:update]") {
    const auto graph = [](wp<TS<bool>> condition, wp<TSS<i64>> first_superset, wp<TSS<i64>> second_superset,
                          wp<TSS<i64>> first_subset, wp<TSS<i64>> second_subset) {
        const auto superset = operators::if_then_else(condition, first_superset, second_superset);
        const auto subset = operators::if_then_else(condition, first_subset, second_subset);
        return operators::contains_(superset, subset);
    };

    CHECK(hg::run_graph(graph, hg::input<TS<bool>>({true, false, true}),
                        hg::input<TSS<i64>>({{1}, literal::SKIP, literal::SKIP}),
                        hg::input<TSS<i64>>({literal::SKIP, {2}, literal::SKIP}),
                        hg::input<TSS<i64>>({{1}, literal::SKIP, literal::SKIP}),
                        hg::input<TSS<i64>>({literal::SKIP, {3}, literal::SKIP}))
              .equals<bool>({true, false, true}));
}

TEST_CASE("contains_ propagates TSS input guarantees",
          "[feature:operator][series:tss][scalar:i64][guarantee:ordinary][guarantee:deduplicated]"
          "[guarantee:final][guarantee:const]") {
    const auto ordinary = [](wp<TSS<i64>> superset, wp<TSS<i64>> subset) {
        const auto result = operators::contains_(superset, subset);
        CHECK(&result.type() == &TS<bool>::type());
        return result;
    };
    CHECK(hg::run_graph(ordinary, {{1}}, {{1}}).equals<bool>({true}));

    const auto make_deduplicated = node([](In<TS<i64>> key,
                                           Out<TSS<i64, TimeSeriesGuarantee::deduplicated>> output) {
        output.apply({*key});
    });
    const auto deduplicated = [&](wp<TS<i64>> superset_key, wp<TS<i64>> subset_key) {
        const auto result = operators::contains_(make_deduplicated(superset_key), make_deduplicated(subset_key));
        CHECK(&result.type() == &TS<bool, TimeSeriesGuarantee::deduplicated>::type());
        return result;
    };
    CHECK(hg::run_graph(deduplicated, {1, 2}, {1, 3}).equals<bool>({true, false}));

    const auto make_final = node([](Scalar<i64> key, Out<TSS<i64, TimeSeriesGuarantee::final>> output) {
        output.apply({*key});
    });
    const auto final = [&] {
        const auto result = operators::contains_(make_final(1), make_final(1));
        CHECK(&result.type() == &TS<bool, TimeSeriesGuarantee::final>::type());
        return result;
    };
    CHECK(hg::run_graph(final).equals<bool>({true}));

    const auto make_const = node([](Scalar<i64> key, Out<TSS<i64, TimeSeriesGuarantee::const_>> output) {
        output.apply({*key});
    });
    const auto constant = [&] {
        const auto result = operators::contains_(make_const(1), make_const(1));
        CHECK(&result.type() == &TS<bool, TimeSeriesGuarantee::const_>::type());
        return result;
    };
    CHECK(hg::run_graph(constant).equals<bool>({true}));
}

TEST_CASE("contains_ on a TSD distinguishes key presence from valid item presence",
          "[feature:operator][series:tsd][scalar:i64][input-guarantee:valid-items][transition:invalidation]"
          "[transition:revalidation]") {
    const auto physical = [](wp<TSD<i64, TS<i64>>> collection) {
        return operators::contains_("collection"_n = collection, "key"_n = i64{7});
    };
    const auto valid_item_contains = [](wp<TSD<i64, TS<i64>>> collection) {
        return operators::contains_("collection"_n = valid_items(collection), "key"_n = i64{7});
    };
    CHECK(hg::run_graph(physical, {{{7, 70}}, {{7, literal::INVALID}}, {{7, 71}}})
              .equals<bool>({true, std::nullopt, std::nullopt}));
    CHECK(hg::run_graph(valid_item_contains, {{{7, 70}}, {{7, literal::INVALID}}, {{7, 71}}})
              .equals<bool>({true, false, true}));
}

TEST_CASE("valid-item TSD membership uses REF item validity, not target validity",
          "[feature:operator][series:tsd][series:reference][input-guarantee:valid-items]"
          "[transition:invalidation][transition:revalidation]") {
    const auto make_dictionary = node([](In<TS<i64>> command, In<REF<TS<i64>>> target,
                                         Out<TSD<i64, REF<TS<i64>>>> output) {
        if (*command == 0) {
            output[7].copy(target);
        } else if (*command == 1) {
            output[7].invalidate();
        } else if (*command == 2) {
            output[7].copy(target);
        }
    });
    const auto run = [&]<bool ValidItems>() {
        using Definition = tsd_membership_evaluation_count_definition<ValidItems, REF<TS<i64>>>;
        const auto observe = node<Definition>();

        const auto graph = [&](wp<TS<i64>> target_value, wp<TS<i64>> command) {
            return observe(make_dictionary(command, target_value));
        };
        Definition::evaluation_count = 0;
        auto actual = hg::run_graph(
            graph,
            hg::input<TS<i64>>({literal::INVALID, i64{10}, i64{20}, literal::INVALID, literal::INVALID, i64{30}}),
            hg::input<TS<i64>>({0, 3, 3, 1, 2, 3}));
        return std::pair{std::move(actual), Definition::evaluation_count};
    };

    const auto [physical, physical_evaluation_count] = run.template operator()<false>();
    CHECK(physical.equals<bool>({true, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt}));
    CHECK(physical_evaluation_count == 1);

    const auto [valid_items, valid_items_evaluation_count] = run.template operator()<true>();
    CHECK(valid_items.equals<bool>({true, std::nullopt, std::nullopt, false, true, std::nullopt}));
    CHECK(valid_items_evaluation_count == 3);
}

TEST_CASE("an aggregate can bind a dynamic reference and dynamic value input together",
          "[feature:reference][series:reference][series:value][binding:reference-to-value]"
          "[shape:multiple][definition:aggregate][transition:update]") {
    const auto observe = node<mixed_dynamic_input_definition>();

    const auto graph = [&](wp<TSD<i64, TS<i64>>> values, wp<TSS<i64>> keys, wp<TS<i64>> key) {
        return observe(values, keys, key, i64{0});
    };

    const auto actual = hg::run_graph(graph, {{{1, 10}}, {{1, 10}}, {{1, 10}}},
                                            {{1}, {literal::REMOVED(1)}, {1}}, {1, 1, 1});

    CHECK(actual.equals<bool>({true, false, true}));
}

TEST_CASE("a TSD membership binding ignores unrelated keys and item updates",
          "[evaluation][series:tsd][series:reference][feature:collection-change]"
          "[binding:reference-to-value][transition:addition][transition:invalidation][transition:revalidation]") {
    using Definition = tsd_membership_evaluation_count_definition<false>;
    const auto observe = node<Definition>();

    const auto graph = [&](wp<TSD<i64, TS<i64>>> input) { return observe(input); };
    Definition::evaluation_count = 0;

    const auto actual = hg::run_graph(
        graph, {{{7, 70}}, {{8, 80}}, {{7, literal::INVALID}}, {{7, literal::REMOVE}}, {{7, 71}}, {{8, 81}}});

    CHECK(actual.equals<bool>({true, std::nullopt, std::nullopt, false, true, std::nullopt}));
    CHECK(Definition::evaluation_count == 3);
}

namespace {

struct shared_tsd_membership_definition {
    static constexpr bool uses_cycle_callbacks = true;

    In<REF<TSD<i64, TS<i64>>>> collection;
    In<TS<i64>> key;
    In<TS<bool>> first_active;
    In<TS<bool>> second_active;
    In<TS<bool>, optional, dynamic_binding> first_membership;
    In<TS<bool>, optional, dynamic_binding> second_membership;
    Out<TS<bool>> output;

    void evaluate() const {
        if (*first_active) {
            first_membership.bind(collection.membership(key.value_view()));
        } else {
            first_membership.unbind();
        }
        if (*second_active) {
            second_membership.bind(collection.membership(key.value_view()));
        } else {
            second_membership.unbind();
        }

        const auto first_contains_key = *first_active && first_membership.valid() && *first_membership;
        const auto second_contains_key = *second_active && second_membership.valid() && *second_membership;
        output.set(first_contains_key || second_contains_key);
    }

    void on_invalidation() const {
        first_membership.unbind();
        second_membership.unbind();
        output.invalidate();
    }
};

} // namespace

TEST_CASE("TSD membership supports shared consumers and release followed by rebinding",
          "[evaluation][series:tsd][series:reference][feature:collection-change]"
          "[shape:multiple][definition:aggregate][transition:removal][transition:addition]") {
    const auto observe = node<shared_tsd_membership_definition>();

    const auto graph = [&](wp<TSD<i64, TS<i64>>> collection, wp<TS<i64>> key, wp<TS<bool>> first_active,
                           wp<TS<bool>> second_active) {
        return observe(collection, key, first_active, second_active);
    };

    const auto actual = hg::run_graph(graph,
                                            {{{7, 70}}, {{7, 70}}, {{7, 70}}, {{7, literal::REMOVE}},
                                             literal::SKIP, literal::SKIP, {{7, 71}}},
                                            {7, 7, 7, 7, 7, 7, 7},
                                            {true, false, false, false, false, false, false},
                                            {true, true, false, false, false, true, true});

    CHECK(actual.equals<bool>({true, true, false, false, false, false, true}));
}

TEST_CASE("a failed dynamic membership subscription preserves the previous binding",
          "[evaluation][series:tsd][series:reference][feature:collection-change]"
          "[shape:single-node][definition:aggregate][transition:update]") {
    const auto observe = node<failed_membership_rebind_definition>();

    const auto graph = [&](wp<TSD<i64, TS<i64>>> collection) { return observe(collection); };

    CHECK(hg::run_graph(graph, {{{7, 70}}, {{7, literal::REMOVE}}}).equals<bool>({true, false}));
}

TEST_CASE("absent TSD membership key churn releases unused descriptors while the graph is alive",
          "[evaluation][series:tsd][series:reference][feature:collection-change][allocation]"
          "[shape:multiple][transition:update]") {
    absent_membership_churn_source::cycle = 0;
    const auto source = node<absent_membership_churn_source>();

    const auto inspect_unused = node<unused_membership_descriptor_definition>();

    const auto sink = node([](bool selected, bool unused) { return selected || unused; });

    auto wiring = GraphWiring{};
    {
        auto context = WiringContext{wiring};
        const auto inputs = source();
        const auto selected = operators::contains_("collection"_n = inputs->collection, "key"_n = inputs->key);
        const auto unused = inspect_unused(inputs->collection, inputs->unused_key);
        (void)sink(selected, unused);
    }
    wiring.finalize();
    const auto compiled = CompiledGraph{wiring};

    auto memory = counting_memory_resource{};
    auto global_state = GlobalState{allocator{memory}};
    const auto allocations_before_runtime = memory.allocations();
    {
        auto runtime = RuntimeGraph{compiled, allocator{memory}, global_state};
        auto time = MIN_DT + std::chrono::microseconds{1};
        runtime.start(time);
        for (auto cycle = std::size_t{}; cycle < 20; ++cycle) {
            time += std::chrono::microseconds{1};
            runtime.evaluate(time);
        }

        const auto steady_allocations = memory.allocations();
        const auto steady_allocated_bytes = memory.allocated_bytes();
        auto maximum_allocations = steady_allocations;
        auto maximum_allocated_bytes = steady_allocated_bytes;
        for (auto cycle = std::size_t{}; cycle < 2'000; ++cycle) {
            time += std::chrono::microseconds{1};
            runtime.evaluate(time);
            maximum_allocations = std::max(maximum_allocations, memory.allocations());
            maximum_allocated_bytes = std::max(maximum_allocated_bytes, memory.allocated_bytes());
        }
        CHECK(maximum_allocations <= steady_allocations + 1);
        CHECK(maximum_allocated_bytes <= steady_allocated_bytes + 256);
        runtime.stop();
    }
    CHECK(memory.allocations() == allocations_before_runtime);
}

TEST_CASE("valid-item TSD membership observes selected item validity only",
          "[evaluation][series:tsd][series:reference][feature:collection-change][input-guarantee:valid-items]"
          "[binding:reference-to-value][transition:invalidation][transition:revalidation]") {
    using Definition = tsd_membership_evaluation_count_definition<true>;
    const auto observe = node<Definition>();

    const auto graph = [&](wp<TSD<i64, TS<i64>>> input) { return observe(input); };
    Definition::evaluation_count = 0;

    const auto actual = hg::run_graph(
        graph, {{{7, 70}}, {{8, 80}}, {{7, literal::INVALID}}, {{8, 81}}, {{7, 71}}});

    CHECK(actual.equals<bool>({true, std::nullopt, false, std::nullopt, true}));
    CHECK(Definition::evaluation_count == 3);
}

TEST_CASE("contains_ on a TSD handles an invalid and revalidated time-series key",
          "[feature:operator][series:tsd][series:value][scalar:i64][transition:invalidation]"
          "[transition:revalidation]") {
    const auto graph = [](wp<TSD<i64, TS<i64>>> collection, wp<TS<i64>> key) {
        return operators::contains_("collection"_n = collection, "key"_n = key);
    };

    const auto actual = hg::run_graph(graph, {{{7, 70}}, {{7, 70}}, {{7, 70}}}, {7, literal::INVALID, 7});

    CHECK(actual.equals({true, literal::INVALID, true}));
}

TEST_CASE("contains_ accepts an unchanged ordinary time-series key",
          "[feature:operator][series:tsd][series:value][scalar:i64][transition:update]") {
    const auto graph = [](wp<TSD<i64, TS<i64>>> collection, wp<TS<i64>> key) {
        return operators::contains_("collection"_n = collection, "key"_n = key);
    };

    const auto actual = hg::run_graph(graph, {{{7, 70}}, {{7, 70}}}, {7, 7});

    CHECK(actual.equals<bool>({true, true}));
}

TEST_CASE("contains_ follows a time-series key through absent-key churn",
          "[feature:operator][series:tsd][series:value][scalar:i64][transition:update]") {
    const auto graph = [](wp<TSD<i64, TS<i64>>> collection, wp<TS<i64>> key) {
        return operators::contains_("collection"_n = collection, "key"_n = key);
    };

    const auto actual = hg::run_graph(graph,
                                            {{{7, 70}}, literal::SKIP, literal::SKIP, literal::SKIP,
                                             literal::SKIP, literal::SKIP},
                                            {8, 9, 8, 7, 9, 7});

    CHECK(actual.equals<bool>({false, false, false, true, false, true}));
}

TEST_CASE("contains_ follows a selected TSD reference when membership is unchanged",
          "[feature:operator][series:tsd][series:reference][feature:collection-change]"
          "[binding:reference-to-value][transition:update][transition:removal]") {
    const auto graph = [](wp<TS<bool>> select_first, wp<TSD<i64, TS<i64>>> first,
                          wp<TSD<i64, TS<i64>>> second) {
        const auto selected = operators::if_then_else(select_first, first, second);
        return operators::contains_("collection"_n = selected, "key"_n = i64{7});
    };

    const auto actual = hg::run_graph(
        graph, {true, false, true, false, true, false, true},
        {{{7, 70}}, literal::SKIP, literal::SKIP, literal::SKIP, literal::SKIP, literal::SKIP,
         {{7, literal::REMOVE}}},
        {{{7, 70}}, literal::SKIP, literal::SKIP, literal::SKIP, literal::SKIP, literal::SKIP, literal::SKIP});

    CHECK(actual.equals<bool>({true, true, true, true, true, true, false}));
}

TEST_CASE("contains_ follows a stable nested TSD reference when its backing changes",
          "[feature:operator][series:tsd][series:reference][feature:collection-change]"
          "[binding:reference-to-value][transition:update]") {
    const auto forward_dictionary = node([](In<REF<TSD<i64, TSD<i64, TS<i64>>>>> input,
                                            Out<REF<TSD<i64, TSD<i64, TS<i64>>>>> output) {
        const auto stable = details::ReferenceProvider::representation(
            input.value(), cpp_time_series_runtime_type<TSD<i64, TSD<i64, TS<i64>>>>());
        output.set_value(stable);
    });
    const auto select_dictionary = node([](In<TS<bool>> select_second, In<REF<TSD<i64, TS<i64>>>> first,
                                           In<REF<TSD<i64, TS<i64>>>> second,
                                           Out<TSD<i64, REF<TSD<i64, TS<i64>>>>> output) {
        output[1].copy(*select_second ? second : first);
    });
    auto observed_references = std::vector<std::uintptr_t>{};
    const auto observe_reference = node([&](In<TS<bool>>, In<REF<TSD<i64, TS<i64>>>> input,
                                            Out<REF<TSD<i64, TS<i64>>>> output) {
        observed_references.push_back(input.value().raw());
        output.copy(input);
    });

    const auto tested = [&](wp<TS<bool>> select_second, wp<TSD<i64, TS<i64>>> first,
                            wp<TSD<i64, TS<i64>>> second) {
        const auto selected = forward_dictionary(select_dictionary(select_second, first, second))[i64{1}];
        const auto observed = observe_reference(select_second, selected);
        return operators::contains_("collection"_n = observed, "key"_n = i64{7});
    };

    const auto actual = hg::run_graph(
        tested, {false, true, false, true}, {{{7, 70}}, literal::SKIP, literal::SKIP, literal::SKIP},
        {{}, literal::SKIP, literal::SKIP, literal::SKIP});

    CHECK(actual.equals<bool>({true, false, true, false}));
    REQUIRE(observed_references.size() == 4);
    CHECK(observed_references[1] == observed_references[0]);
    CHECK(observed_references[2] == observed_references[0]);
    CHECK(observed_references[3] == observed_references[0]);
}

TEST_CASE("TSD membership resubscribes when its switch branch is recreated",
          "[evaluation][series:tsd][series:reference][feature:collection-change][feature:switch]"
          "[feature:nested-graph][shape:nested][transition:stop][transition:restart][definition:function]") {
    using Definition = tsd_membership_evaluation_count_definition<false>;
    const auto observe = node<Definition>();
    const auto make_dictionary = node([](In<TS<i64>> value, Out<TSD<i64, TS<i64>>> output) {
        output[7].set(*value);
    });
    const auto selected_branch = graph("name"_n = "selected_membership_branch", [&](wp<TS<i64>> value) {
        return observe(make_dictionary(value));
    });

    const auto tested = [&](wp<TS<i64>> selector, wp<TS<i64>> value) {
        return switch_(selector,
                       cases{case_(i64{1}, selected_branch),
                             case_(i64{2}, [](wp<TS<i64>>) { return operators::const_(false).as<TS<bool>>(); })},
                       value);
    };

    Definition::evaluation_count = 0;
    const auto actual = hg::run_graph(tested, {1, 2, 1, 2, 1}, {10, 20, 30, 40, 50});

    CHECK(actual.equals<bool>({true, false, true, false, true}));
    CHECK(Definition::evaluation_count == 3);
}

TEST_CASE("is_empty observes required and optional TSS membership",
          "[feature:operator][series:tss][scalar:i64][validity:required][validity:optional]"
          "[transition:first-tick][transition:invalidation][transition:revalidation]") {
    const auto required = [](wp<TSS<i64>> values) { return operators::is_empty(values); };
    const auto optional = [](wp<TSS<i64>> values) { return operators::is_empty(opt(values)); };
    CHECK(hg::run_graph(required, hg::input<TSS<i64>>(
                                           {literal::SKIP, {}, {1}, {literal::REMOVED(1)}}))
              .equals<bool>({std::nullopt, true, false, true}));
    CHECK(hg::run_graph(optional, hg::input<TSS<i64>>(
                                           {literal::SKIP, {}, {1}, {literal::REMOVED(1)}}))
              .equals<bool>({std::nullopt, true, false, true}));
}

TEST_CASE("TSS equality accounts for simultaneous membership changes",
          "[feature:operator][series:tss][scalar:i64][guarantee:ordinary][transition:addition]"
          "[transition:removal]") {
    const auto equal = [](wp<TSS<i64>> lhs, wp<TSS<i64>> rhs) { return lhs == rhs; };
    const auto not_equal = [](wp<TSS<i64>> lhs, wp<TSS<i64>> rhs) { return operators::ne(lhs, rhs); };

    const auto equal_result = hg::run_graph(
        equal, hg::input<TSS<i64>>({{1}, {2}, {3}, {literal::REMOVED(2)}}),
        hg::input<TSS<i64>>({{1}, {3}, {2}, {literal::REMOVED(2)}}));
    const auto not_equal_result = hg::run_graph(
        not_equal, hg::input<TSS<i64>>({{1}, {2}, {3}, {literal::REMOVED(2)}}),
        hg::input<TSS<i64>>({{1}, {3}, {2}, {literal::REMOVED(2)}}));
    CHECK(equal_result.equals<bool>({true, false, true, true}));
    CHECK(not_equal_result.equals<bool>({false, true, false, false}));
}

TEST_CASE("TSS equality preserves mismatch counts across same-cycle key changes",
          "[feature:operator][series:tss][scalar:i64][transition:addition][transition:removal]") {
    const auto equal = [](wp<TSS<i64>> lhs, wp<TSS<i64>> rhs) { return lhs == rhs; };

    CHECK(hg::run_graph(
              equal,
              hg::input<TSS<i64>>({{}, {1}, {2}, {literal::REMOVED(1)}, {literal::REMOVED(2)}, {2},
                                        {literal::REMOVED(2)}, literal::SKIP, {3}}),
              hg::input<TSS<i64>>({{}, {1}, literal::SKIP, {literal::REMOVED(1)}, {2}, literal::SKIP,
                                        {literal::REMOVED(2)}, {3}, literal::SKIP}))
              .equals<bool>({true, true, false, false, false, true, true, false, true}));
}

TEST_CASE("TSS equality reconciles after required input invalidation",
          "[feature:operator][series:tss][scalar:i64][validity:required][transition:invalidation]"
          "[transition:revalidation]") {
    const auto equal = [](wp<TS<bool>> condition, wp<TSS<i64>> never_valid, wp<TSS<i64>> values) {
        return operators::if_then_else(condition, never_valid, values) == values;
    };

    const auto result = hg::run_graph(
        equal, hg::input<TS<bool>>({false, true, true, false}),
        hg::input<TSS<i64>>({literal::SKIP, literal::SKIP, literal::SKIP, literal::SKIP}),
        hg::input<TSS<i64>>({{1}, {1}, {2}, {2}}));
    CHECK(result.equals<bool>({true, std::nullopt, std::nullopt, true}));
}

TEST_CASE("optional TSS equality treats invalid inputs as empty with ordinary outputs",
          "[feature:operator][series:tss][scalar:i64][guarantee:ordinary][validity:optional]"
          "[transition:invalidation][transition:revalidation]") {
    const auto equal = [](wp<TSS<i64>> lhs, wp<TSS<i64>> rhs) {
        return operators::eq("lhs"_n = opt(lhs), "rhs"_n = opt(rhs));
    };

    CHECK(hg::run_graph(equal, hg::input<TSS<i64>>({literal::SKIP, {}, {1}}),
                              hg::input<TSS<i64>>({{}, {}, {2}}))
              .equals<bool>({true, true, false}));
}

TEST_CASE("TSS equality preserves required guarantees and weakens optional guarantees",
          "[feature:operator][series:tss][scalar:i64][guarantee:final][guarantee:deduplicated]"
          "[validity:required][validity:optional]") {
    const auto final_set = node([](Scalar<i64> key, Out<TSS<i64, TimeSeriesGuarantee::final>> output) {
        output.apply({*key});
    });
    const auto check_final = [&] {
        const auto lhs = final_set(1);
        const auto rhs = final_set(1);
        const auto required = operators::eq(lhs, rhs);
        const auto optional = operators::eq("lhs"_n = opt(lhs), "rhs"_n = opt(rhs));
        const auto empty = operators::is_empty("value"_n = opt(lhs));
        CHECK(&required.type() == &TS<bool, TimeSeriesGuarantee::final>::type());
        CHECK(&optional.type() == &TS<bool>::type());
        CHECK(&empty.type() == &TS<bool>::type());
        return required;
    };
    const auto add_key = node([](In<TS<i64>> key, Out<TSS<i64, TimeSeriesGuarantee::deduplicated>> output) {
        output.apply({*key});
    });
    const auto check_deduplicated = [&](wp<TS<i64>> lhs_keys, wp<TS<i64>> rhs_keys) {
        const auto lhs = add_key(lhs_keys);
        const auto rhs = add_key(rhs_keys);
        const auto required = operators::eq(lhs, rhs);
        const auto optional = operators::ne("lhs"_n = opt(lhs), "rhs"_n = opt(rhs));
        CHECK(&required.type() == &TS<bool, TimeSeriesGuarantee::deduplicated>::type());
        CHECK(&optional.type() == &TS<bool>::type());
        return required;
    };

    CHECK(hg::run_graph(check_final).equals<bool>({true}));
    CHECK(hg::run_graph(check_deduplicated, {1, 2}, {1, 3}).equals<bool>({true, false}));
}

TEST_CASE("TSS set operators publish only changes to their result",
          "[feature:operator][series:tss][scalar:i64][transition:addition][transition:removal]") {
    const auto set_union = [](wp<TSS<i64>> lhs, wp<TSS<i64>> rhs) { return lhs | rhs; };
    const auto intersection = [](wp<TSS<i64>> lhs, wp<TSS<i64>> rhs) { return lhs & rhs; };
    const auto difference = [](wp<TSS<i64>> lhs, wp<TSS<i64>> rhs) { return lhs - rhs; };
    const auto symmetric_difference = [](wp<TSS<i64>> lhs, wp<TSS<i64>> rhs) { return lhs ^ rhs; };
    CHECK(hg::run_graph(set_union,
                              hg::input<TSS<i64>>({{1, 2}, {3, literal::REMOVED(1)}, literal::SKIP,
                                                        {literal::REMOVED(2)}}),
                              hg::input<TSS<i64>>({{2, 3}, {1, literal::REMOVED(2)}, {2, literal::REMOVED(3)},
                                                        literal::SKIP}))
              .equals({{1, 2, 3}, literal::SKIP, literal::SKIP, literal::SKIP}));
    CHECK(hg::run_graph(intersection,
                              hg::input<TSS<i64>>({{1, 2}, {3, literal::REMOVED(1)}, literal::SKIP,
                                                        {literal::REMOVED(2)}}),
                              hg::input<TSS<i64>>({{2, 3}, {1, literal::REMOVED(2)}, {2, literal::REMOVED(3)},
                                                        literal::SKIP}))
              .equals({{2}, {3, literal::REMOVED(2)}, {2, literal::REMOVED(3)}, {literal::REMOVED(2)}}));
    CHECK(hg::run_graph(difference,
                              hg::input<TSS<i64>>({{1, 2}, {3, literal::REMOVED(1)}, literal::SKIP,
                                                        {literal::REMOVED(2)}}),
                              hg::input<TSS<i64>>({{2, 3}, {1, literal::REMOVED(2)}, {2, literal::REMOVED(3)},
                                                        literal::SKIP}))
              .equals({{1}, {2, literal::REMOVED(1)}, {3, literal::REMOVED(2)}, literal::SKIP}));
    CHECK(hg::run_graph(symmetric_difference,
                              hg::input<TSS<i64>>({{1, 2}, {3, literal::REMOVED(1)}, literal::SKIP,
                                                        {literal::REMOVED(2)}}),
                              hg::input<TSS<i64>>({{2, 3}, {1, literal::REMOVED(2)}, {2, literal::REMOVED(3)},
                                                        literal::SKIP}))
              .equals({{1, 3}, {2, literal::REMOVED(3)}, {3, literal::REMOVED(2)}, {2}}));
}

TEST_CASE("named TSS set operators fold variadic inputs",
          "[feature:operator][series:tss][scalar:i64][transition:addition][transition:removal]") {
    const auto union_sets = [](wp<TSS<i64>> lhs, wp<TSS<i64>> middle, wp<TSS<i64>> rhs) {
        return operators::union_(lhs, middle, rhs).as<TSS<i64>>();
    };
    const auto packed_union = [](wp<TSS<i64>> lhs, wp<TSS<i64>> middle, wp<TSS<i64>> rhs) {
        return operators::union_("values"_n = tsl(lhs, middle, rhs)).as<TSS<i64>>();
    };
    const auto intersect_sets = [](wp<TSS<i64>> lhs, wp<TSS<i64>> middle, wp<TSS<i64>> rhs) {
        return operators::intersection("values"_n = tsl(lhs, middle, rhs)).as<TSS<i64>>();
    };
    const auto symmetric_sets = [](wp<TSS<i64>> lhs, wp<TSS<i64>> middle, wp<TSS<i64>> rhs) {
        return operators::symmetric_difference("values"_n = tsl(lhs, middle, rhs)).as<TSS<i64>>();
    };
    const auto subtract_sets = [](wp<TSS<i64>> lhs, wp<TSS<i64>> rhs) {
        return operators::difference("values"_n = tsl(lhs, rhs)).as<TSS<i64>>();
    };
    const auto optional_union = [](wp<TSS<i64>> lhs, wp<TSS<i64>> rhs) {
        return operators::union_(opt(lhs), rhs).as<TSS<i64>>();
    };

    const auto lhs = hg::input<TSS<i64>>({{1, 2}});
    const auto middle = hg::input<TSS<i64>>({{2, 3}});
    const auto rhs = hg::input<TSS<i64>>({{3, 4}});
    CHECK(hg::run_graph(union_sets, lhs, middle, rhs).equals({{1, 2, 3, 4}}));
    CHECK(hg::run_graph(packed_union, lhs, middle, rhs).equals({{1, 2, 3, 4}}));
    CHECK(hg::run_graph(intersect_sets, lhs, middle, rhs).equals({{}}));
    CHECK(hg::run_graph(symmetric_sets, lhs, middle, rhs).equals({{1, 4}}));
    CHECK(hg::run_graph(subtract_sets, lhs, middle).equals({{1}}));

    const auto invalidating_union = [](wp<TSS<i64>> first, wp<TSS<i64>> second, wp<TSS<i64>> third) {
        return operators::union_("values"_n = tsl(first, second, third)).as<TSS<i64>>();
    };
    CHECK(hg::run_graph(invalidating_union,
                        hg::input<TSS<i64>>({{1}, literal::INVALID, {4}}),
                        hg::input<TSS<i64>>({{2}, {2, 3}, {2}}),
                        hg::input<TSS<i64>>({{3}, {3}, {3}}))
              .equals({{1, 2, 3}, literal::INVALID, {2, 3, 4}}));
    CHECK(hg::run_graph(optional_union, hg::input<TSS<i64>>({literal::INVALID, {1, 2}}),
                        hg::input<TSS<i64>>({{1}, {2}}))
              .equals({{1}, {2}}));

    CHECK_THROWS_AS(hg::run_graph(
                        [](wp<TSS<i64>> lhs, wp<TSS<i64>> middle, wp<TSS<i64>> rhs) {
                            return operators::difference(lhs, middle, rhs);
                        },
                        {{1}}, {{2}}, {{3}}),
                    WiringError);
    CHECK_THROWS_AS(testing::test_wiring([] { (void)operators::union_("values"_n = tsl<TSS<i64>>()); }), WiringError);
}

TEST_CASE("TSS set operations handle same-cycle additions, removals, and key moves",
          "[feature:operator][series:tss][scalar:i64][transition:addition][transition:removal]") {
    const auto set_union = [](wp<TSS<i64>> lhs, wp<TSS<i64>> rhs) { return lhs | rhs; };
    const auto intersection = [](wp<TSS<i64>> lhs, wp<TSS<i64>> rhs) { return lhs & rhs; };
    const auto difference = [](wp<TSS<i64>> lhs, wp<TSS<i64>> rhs) { return lhs - rhs; };
    const auto symmetric_difference = [](wp<TSS<i64>> lhs, wp<TSS<i64>> rhs) { return lhs ^ rhs; };
    CHECK(hg::run_graph(set_union, hg::input<TSS<i64>>({{1}, {2}, {literal::REMOVED(2)}, {3}}),
                              hg::input<TSS<i64>>({{}, {2}, {3, literal::REMOVED(2)},
                                                        {literal::REMOVED(3)}}))
              .equals({{1}, {2}, {3, literal::REMOVED(2)}, literal::SKIP}));
    CHECK(hg::run_graph(intersection, hg::input<TSS<i64>>({{1}, {2}, {literal::REMOVED(2)}, {3}}),
                              hg::input<TSS<i64>>({{}, {2}, {3, literal::REMOVED(2)},
                                                        {literal::REMOVED(3)}}))
              .equals({{}, {2}, {literal::REMOVED(2)}, literal::SKIP}));
    CHECK(hg::run_graph(difference, hg::input<TSS<i64>>({{1}, {2}, {literal::REMOVED(2)}, {3}}),
                              hg::input<TSS<i64>>({{}, {2}, {3, literal::REMOVED(2)},
                                                        {literal::REMOVED(3)}}))
              .equals({{1}, literal::SKIP, literal::SKIP, {3}}));
    CHECK(hg::run_graph(
              symmetric_difference, hg::input<TSS<i64>>({{1}, {2}, {literal::REMOVED(2)}, {3}}),
              hg::input<TSS<i64>>({{}, {2}, {3, literal::REMOVED(2)}, {literal::REMOVED(3)}}))
              .equals({{1}, literal::SKIP, {3}, literal::SKIP}));
}

TEST_CASE("TSS set operators propagate guarantees and weaken optional inputs",
          "[feature:operator][series:tss][scalar:i64][guarantee:final][guarantee:deduplicated]"
          "[guarantee:const][validity:optional]") {
    const auto final_set = node([](Scalar<i64> key, Out<TSS<i64, TimeSeriesGuarantee::final>> output) {
        output.apply({*key});
    });
    const auto check_final = [&] {
        const auto lhs = final_set(1);
        const auto rhs = final_set(2);
        const auto result = lhs | rhs;
        const auto optional = opt(lhs) | rhs;
        CHECK(&result.type() == &TSS<i64, TimeSeriesGuarantee::final>::type());
        CHECK(&optional.type() == &TSS<i64>::type());
        return result;
    };
    const auto make_deduplicated = node([](Scalar<i64> key,
                                          Out<TSS<i64, TimeSeriesGuarantee::deduplicated>> output) {
        output.apply({*key});
    });
    const auto check_deduplicated = [&] {
        const auto lhs = make_deduplicated(1);
        const auto rhs = make_deduplicated(2);
        const auto result = lhs ^ rhs;
        CHECK(&result.type() == &TSS<i64, TimeSeriesGuarantee::deduplicated>::type());
        return result;
    };
    const auto constant_set = node([](Scalar<i64> first, Out<TSS<i64, TimeSeriesGuarantee::const_>> output) {
        output.apply({*first, *first + 1});
    });
    const auto check_const = [&] {
        const auto lhs = constant_set(1);
        const auto rhs = constant_set(2);
        const auto result = lhs & rhs;
        CHECK(&result.type() == &TSS<i64, TimeSeriesGuarantee::const_>::type());
        return result;
    };

    CHECK(hg::run_graph(check_final).equals({{1, 2}}));
    CHECK(hg::run_graph(check_deduplicated).equals({{1, 2}}));
    CHECK(hg::run_graph(check_const).equals({{2}}));
}

TEST_CASE("TSS set operations accept erased wiring points and treat optional invalid sets as empty",
          "[feature:operator][series:tss][scalar:i64][validity:optional][transition:first-tick]"
          "[declaration:generic]") {
    const auto set_union = [](wp<> lhs, wp<> rhs) { return lhs | rhs; };
    const auto difference = [](wp<> lhs, wp<> rhs) {
        return operators::sub("lhs"_n = opt(lhs), "rhs"_n = opt(rhs));
    };
    CHECK(hg::run_graph(set_union, hg::input<TSS<i64>>({literal::SKIP, {1, 2}}),
                              hg::input<TSS<i64>>({{1}, {2}}))
              .equals({literal::SKIP, {1, 2}}));
    CHECK(hg::run_graph(difference, hg::input<TSS<i64>>({literal::SKIP, {1, 2}}),
                              hg::input<TSS<i64>>({{1}, {2}}))
              .equals({{}, literal::SKIP}));

    const auto one_optional = [](wp<TSS<i64>> lhs, wp<TSS<i64>> rhs) { return opt(lhs) | rhs; };
    CHECK(hg::run_graph(one_optional, hg::input<TSS<i64>>({literal::SKIP, {1, 2}}),
                              hg::input<TSS<i64>>({{1}, {2}}))
              .equals({{1}, {2}}));
}

TEST_CASE("TSS set operations invalidate while a required reference is invalid",
          "[feature:operator][series:tss][series:reference][scalar:i64][validity:required]"
          "[transition:invalidation][transition:revalidation][transition:addition][transition:removal]") {
    const auto select = node([](In<TS<i64>> phase, In<REF<TSS<i64>>, passive> populated,
                                In<REF<TSS<i64>>, passive> invalid, Out<REF<TSS<i64>>> output) {
        output.copy(*phase == 1 || *phase == 2 ? invalid : populated);
    });

    const auto graph = [&](wp<TS<i64>> phase, wp<TSS<i64>> populated, wp<TSS<i64>> invalid,
                           wp<TSS<i64>> rhs) {
        return select(phase, populated, invalid) | rhs;
    };

    CHECK(hg::run_graph(graph, {0, 1, 2, 3}, {{1}, literal::SKIP, literal::SKIP, literal::SKIP},
                              {literal::SKIP},
                              {{2}, {3, literal::REMOVED(2)}, {4, literal::REMOVED(3)}, literal::SKIP})
              .equals({{1, 2}, literal::INVALID, literal::SKIP, {1, 4}}));
}

TEST_CASE("optional TSS set operations remove an invalid reference contribution",
          "[feature:operator][series:tss][series:reference][scalar:i64][validity:optional]"
          "[transition:invalidation][transition:revalidation]") {
    const auto set_union = [](wp<TS<bool>> condition, wp<TSS<i64>> populated, wp<TSS<i64>> invalid,
                              wp<TSS<i64>> rhs) {
        const auto selected = operators::if_then_else(condition, populated, invalid);
        return opt(selected) | rhs;
    };
    const auto intersection = [](wp<TS<bool>> condition, wp<TSS<i64>> populated, wp<TSS<i64>> invalid,
                                 wp<TSS<i64>> rhs) {
        const auto selected = operators::if_then_else(condition, populated, invalid);
        return opt(selected) & rhs;
    };
    const auto difference = [](wp<TS<bool>> condition, wp<TSS<i64>> populated, wp<TSS<i64>> invalid,
                               wp<TSS<i64>> rhs) {
        const auto selected = operators::if_then_else(condition, populated, invalid);
        return opt(selected) - rhs;
    };
    const auto symmetric_difference = [](wp<TS<bool>> condition, wp<TSS<i64>> populated,
                                          wp<TSS<i64>> invalid, wp<TSS<i64>> rhs) {
        const auto selected = operators::if_then_else(condition, populated, invalid);
        return opt(selected) ^ rhs;
    };

    CHECK(hg::run_graph(set_union, {true, false, true}, {{1, 2}, literal::SKIP, literal::SKIP}, {},
                              {{2}, literal::SKIP, literal::SKIP})
              .equals({{1, 2}, {literal::REMOVED(1)}, {1}}));
    CHECK(hg::run_graph(intersection, {true, false, true}, {{1, 2}, literal::SKIP, literal::SKIP}, {},
                              {{2}, literal::SKIP, literal::SKIP})
              .equals({{2}, {literal::REMOVED(2)}, {2}}));
    CHECK(hg::run_graph(difference, {true, false, true}, {{1, 2}, literal::SKIP, literal::SKIP}, {},
                              {{2}, literal::SKIP, literal::SKIP})
              .equals({{1}, {literal::REMOVED(1)}, {1}}));
    CHECK(hg::run_graph(symmetric_difference, {true, false, true},
                              {{1, 2}, literal::SKIP, literal::SKIP}, {}, {{2}, literal::SKIP, literal::SKIP})
              .equals({{1}, {2, literal::REMOVED(1)}, {1, literal::REMOVED(2)}}));
}

TEST_CASE("TSS set operations do not publish when a valid reference selects equal membership",
          "[feature:operator][series:tss][series:reference][scalar:i64][transition:update]") {
    const auto graph = [](wp<TS<bool>> condition, wp<TSS<i64>> first, wp<TSS<i64>> second,
                          wp<TSS<i64>> rhs) {
        return operators::if_then_else(condition, first, second) | rhs;
    };

    CHECK(hg::run_graph(graph, {true, false}, {{1}, literal::SKIP}, {{1}, literal::SKIP},
                              {{2}, literal::SKIP})
              .equals({{1, 2}, literal::SKIP}));
}

TEST_CASE("TSS set operations include the old target's same-cycle change when a reference is retargeted",
          "[feature:operator][series:tss][series:reference][transition:update]") {
    const auto graph = [](wp<TS<bool>> condition, wp<TSS<i64>> lhs, wp<TSS<i64>> old_target,
                          wp<TSS<i64>> new_target) {
        return lhs | operators::if_then_else(condition, old_target, new_target);
    };

    CHECK(hg::run_graph(graph, {true, false}, {{1}, literal::SKIP}, {{2}, {3, literal::REMOVED(2)}},
                              {{3}, literal::SKIP})
              .equals({{1, 2}, {3, literal::REMOVED(2)}}));
}

TEST_CASE("TSS set operations do not replay a stale old-target delta when a reference is retargeted",
          "[feature:operator][series:tss][series:reference][transition:update]") {
    const auto graph = [](wp<TS<bool>> condition, wp<TSS<i64>> lhs, wp<TSS<i64>> old_target,
                          wp<TSS<i64>> new_target) {
        return lhs | operators::if_then_else(condition, old_target, new_target);
    };

    CHECK(hg::run_graph(graph, {true, false}, {{1}, literal::SKIP}, {{2}, literal::SKIP},
                              {{3}, literal::SKIP})
              .equals({{1, 2}, {3, literal::REMOVED(2)}}));
}

TEST_CASE("TSS equality sees same-cycle removals from a sampled previous target",
          "[feature:operator][series:tss][series:reference][transition:update]") {
    const auto graph = [](wp<TS<bool>> condition, wp<TSS<i64>> old_target, wp<TSS<i64>> new_target) {
        return operators::if_then_else(condition, old_target, new_target) == new_target;
    };

    CHECK(hg::run_graph(graph, ticks({true, false}),
                              hg::input<TSS<i64>>({{2}, {3, literal::REMOVED(2)}}),
                              hg::input<TSS<i64>>({{3}, literal::SKIP}))
              .equals<bool>({false, true}));
}

TEST_CASE("TSS set operators support string keys",
          "[feature:operator][series:tss][scalar:string][transition:addition][transition:removal]") {
    const auto graph = [](wp<TSS<string>> lhs, wp<TSS<string>> rhs) { return lhs | rhs; };

    CHECK(hg::run_graph(graph, {{"alpha", "beta"}, {literal::REMOVED("alpha"), "gamma"}}, {{"beta"}})
              .equals({{"alpha", "beta"}, {"gamma", literal::REMOVED("alpha")}}));
}

TEST_CASE("contains_ does not reevaluate when unrelated TSS keys change",
          "[feature:operator][series:tss][scalar:i64][transition:addition][transition:removal]") {
    const auto graph = [](wp<TSS<i64>> collection) {
        return operators::contains_("collection"_n = collection, "key"_n = i64{1});
    };

    CHECK(hg::run_graph(graph, {{2}, {3}, {4}, {1}, {5}, {literal::REMOVED(1)}, {6}})
              .equals<bool>({false, std::nullopt, std::nullopt, true, std::nullopt, false, std::nullopt}));
}

TEST_CASE("mapped contains_ branches share an outer TSS and release removed subscriptions",
          "[feature:map][feature:operator][feature:collection-change][series:tss]"
          "[shape:doubly-nested][transition:addition][transition:removal]") {
    auto evaluations = std::array<std::size_t, 2>{};
    const auto record_membership = node(
        [&](In<TS<i64, TimeSeriesGuarantee::const_>> key, In<TS<bool>> membership) {
            ++evaluations[static_cast<std::size_t>(*key - 7)];
            return *membership;
        });
    const auto branch = graph(
        "name"_n = "mapped_outer_tss_membership",
        [&](wp<TS<i64, TimeSeriesGuarantee::const_>> key, wp<TSS<i64>> collection) {
            return record_membership(key, operators::contains_("collection"_n = collection, "key"_n = key));
        });

    const auto tested = [&](wp<TSS<i64>> branch_keys, wp<TSS<i64>> collection) {
        const auto result = map(branch, branch_keys, pass_through(collection), "__key_arg__"_n = 0);
        return result[i64{7}];
    };

    (void)hg::run_graph(tested, {{7, 8}, {}, {}, {literal::REMOVED(7)}, {}, {7}},
                              {{7}, {9}, {literal::REMOVED(7)}, {}, {7}, {}});

    const auto expected_evaluations = std::array<std::size_t, 2>{3, 1};
    CHECK(evaluations == expected_evaluations);
}

TEST_CASE("contains_ follows a time-series key through invalidation and revalidation",
          "[feature:operator][series:tss][scalar:i64][shape:single-node][validity:required]"
          "[transition:invalidation][transition:revalidation]") {
    const auto graph = [](wp<TSS<i64>> collection, wp<TS<i64>> key) {
        return operators::contains_("collection"_n = collection, "key"_n = key);
    };

    CHECK(hg::run_graph(graph, {{1, 2}, {1, 2}, {1, 2}}, {1, literal::INVALID, 2})
              .equals({true, literal::INVALID, true}));
}

TEST_CASE("contains_ follows a selected TSS reference through retargeting and invalidation",
          "[feature:operator][feature:reference][series:tss][scalar:i64][binding:reference-to-value]"
          "[transition:update][transition:invalidation][transition:revalidation]") {
    const auto query = [](wp<TS<bool>> condition, wp<TSS<i64>> left, wp<TSS<i64>> right) {
        const auto selected = operators::if_then_else(condition, left, right);
        return operators::contains_("collection"_n = selected, "key"_n = i64{1});
    };

    CHECK(hg::run_graph(query, {true, false, literal::INVALID, true, true, true},
                              {{1}, {2}, {3}, {1}, {1}, {1}}, {{2}, {2}, {3}, {3}, {3}, {3}})
              .equals({true, false, literal::INVALID, true, literal::SKIP, literal::SKIP}));

    CHECK(hg::run_graph(
              query, {true, true, true}, {literal::SKIP, literal::SKIP, literal::SKIP}, {{1}, {1}, {1}})
              .equals({literal::SKIP, literal::SKIP, literal::SKIP}));

    const auto observe_validity = [](wp<TS<bool>> condition, wp<TSS<i64>> left, wp<TSS<i64>> right) {
        const auto selected = operators::if_then_else(condition, left, right);
        return operators::valid(operators::contains_("collection"_n = selected, "key"_n = i64{1}));
    };
    CHECK(hg::run_graph(observe_validity,
                              {true, false, literal::INVALID, true, true, true},
                              {{1}, {2}, {3}, {1}, {1}, {1}}, {{2}, {2}, {3}, {3}, {3}, {3}})
              .equals({true, literal::SKIP, false, true, literal::SKIP, literal::SKIP}));
}

TEST_CASE("contains_ propagates a final TSS guarantee",
          "[feature:operator][series:tss][scalar:i64][shape:single-node][guarantee:final]") {
    const auto graph = [] {
        const auto result = operators::contains_("collection"_n = final_keys(), "key"_n = i64{1});
        CHECK(&result.type() == &TS<bool, TimeSeriesGuarantee::final>::type());
        return result;
    };

    CHECK(hg::run_graph(graph).equals<bool>({true}));
}

TEST_CASE("contains_ combines a final TSS with an ordinary time-series key",
          "[feature:operator][series:tss][scalar:i64][shape:single-node][guarantee:ordinary][transition:update]") {
    const auto graph = [](wp<TS<i64>> key) {
        const auto result = operators::contains_("collection"_n = final_keys(), "key"_n = key);
        CHECK(&result.type() == &TS<bool>::type());
        return result;
    };

    CHECK(hg::run_graph(graph, {1, 2, 3}).equals<bool>({true, true, false}));
}

TEST_CASE("contains_ propagates TSD collection and key guarantees",
          "[feature:operator][series:tsd][scalar:i64][guarantee:final][guarantee:ordinary]") {
    const auto final_dictionary = node([](Out<TSD<i64, TS<i64>, TimeSeriesGuarantee::final>> output) {
        output[1].set(1);
    });
    const auto final_key = node([](Out<TS<i64, TimeSeriesGuarantee::final>> output) { output.set(1); });
    const auto ordinary_key = node([](Out<TS<i64>>) {});

    const auto check_final_collection = [&](auto collection) {
        const auto physical = operators::contains_("collection"_n = collection, "key"_n = i64{1});
        const auto valid_item_contains =
            operators::contains_("collection"_n = valid_items(collection), "key"_n = i64{1});
        CHECK(&physical.type() == &TS<bool, TimeSeriesGuarantee::final>::type());
        CHECK(&valid_item_contains.type() == &TS<bool, TimeSeriesGuarantee::final>::type());
    };
    testing::test_wiring([&] { check_final_collection(final_dictionary()); });

    const auto final_collection_ordinary_key = [&](wp<TS<i64>> key) {
        const auto result = operators::contains_("collection"_n = final_dictionary(), "key"_n = key);
        CHECK(&result.type() == &TS<bool>::type());
        return result;
    };
    testing::test_wiring([&] { (void)final_collection_ordinary_key(ordinary_key()); });

    const auto final_collection_and_key = [&] {
        const auto result = operators::contains_("collection"_n = final_dictionary(), "key"_n = final_key());
        CHECK(&result.type() == &TS<bool, TimeSeriesGuarantee::final>::type());
        return result;
    };
    testing::test_wiring([&] { (void)final_collection_and_key(); });
}

TEST_CASE("contains_ rejects optional collection and key inputs for TSS and TSD",
          "[feature:operator][series:tss][series:tsd][validity:optional]") {
    const auto tss_source = node([](Out<TSS<i64>>) {});
    const auto tsd_source = node([](Out<TSD<i64, TS<i64>>>) {});
    const auto key_source = node([](Out<TS<i64>>) {});

    CHECK_THROWS_AS(testing::test_wiring([&] {
                        (void)operators::contains_("collection"_n = opt(tss_source()), "key"_n = i64{1});
                    }),
                    WiringError);
    CHECK_THROWS_AS(testing::test_wiring([&] {
                        (void)operators::contains_("collection"_n = tss_source(), "key"_n = opt(key_source()));
                    }),
                    WiringError);
    CHECK_THROWS_AS(testing::test_wiring([&] {
                        (void)operators::contains_("collection"_n = opt(tsd_source()), "key"_n = i64{1});
                    }),
                    WiringError);
    CHECK_THROWS_AS(testing::test_wiring([&] {
                        (void)operators::contains_("collection"_n = tsd_source(), "key"_n = opt(key_source()));
                    }),
                    WiringError);
}

TEST_CASE("len_ forwards equal sizes for ordinary inputs and suppresses them for deduplicated inputs",
          "[feature:operator][series:tss][scalar:i64][guarantee:ordinary][guarantee:deduplicated]"
          "[transition:update]") {
    const auto ordinary = [](wp<TSS<i64>> values) { return operators::len_("value"_n = values); };
    const auto deduplicated_set = node([](In<TS<i64>> step,
                                          Out<TSS<i64, TimeSeriesGuarantee::deduplicated>> output) {
        if (*step == 0) {
            output.apply({1, 2});
        } else if (*step == 1) {
            output.apply({literal::REMOVED(1), 3});
        } else {
            output.apply({literal::REMOVED(3), 1});
        }
    });
    const auto deduplicated = [&](wp<TS<i64>> step) {
        return operators::len_("value"_n = deduplicated_set(step));
    };

    CHECK(hg::run_graph(ordinary,
                              {{1, 2}, {literal::REMOVED(1), 3}, {literal::REMOVED(3), 1}})
              .equals<i64>({2, 2, 2}));
    CHECK(hg::run_graph(deduplicated, {0, 1, 2}).equals<i64>({2, std::nullopt, std::nullopt}));
}

TEST_CASE("len_ and contains_ query scalar time-series lists",
          "[feature:operator][series:value][scalar:list][scalar:i64][shape:single-node]") {
    const auto length = [](wp<TS<List<i64>>> values) { return operators::len_("value"_n = values); };
    const auto contains = [](wp<TS<List<i64>>> values) {
        return operators::contains_("collection"_n = values, "key"_n = i64{2});
    };
    const auto contains_key_series = [](wp<TS<List<i64>>> values, wp<TS<i64>> key) {
        return operators::contains_("collection"_n = values, "key"_n = key);
    };

    CHECK(hg::run_graph(length, {{1, 2, 3}, {}}).equals<i64>({3, 0}));
    CHECK(hg::run_graph(contains, {{1, 2, 3}, {1, 3}, {}}).equals<bool>({true, false, false}));
    CHECK(hg::run_graph(contains_key_series, {{1, 2, 3}, {1, 3}, {}}, {2, 3, 1})
              .equals<bool>({true, true, false}));
}

TEST_CASE("len_ and contains_ query scalar time-series sets",
          "[feature:operator][series:value][scalar:set][scalar:i64][shape:single-node]") {
    const auto length = [](wp<TS<Set<i64>>> values) { return operators::len_("value"_n = values); };
    const auto contains = [](wp<TS<Set<i64>>> values) {
        return operators::contains_("collection"_n = values, "key"_n = i64{2});
    };
    const auto contains_key_series = [](wp<TS<Set<i64>>> values, wp<TS<i64>> key) {
        return operators::contains_("collection"_n = values, "key"_n = key);
    };

    CHECK(hg::run_graph(length, {{1, 2, 3}, {2, 3}}).equals<i64>({3, 2}));
    CHECK(hg::run_graph(contains, {{1, 2, 3}, {1, 3}, {}}).equals<bool>({true, false, false}));
    CHECK(hg::run_graph(contains_key_series, {{1, 2, 3}, {1, 3}, {}}, {2, 3, 1})
              .equals<bool>({true, true, false}));
}

TEST_CASE("len_ and contains_ query scalar time-series dictionaries",
          "[feature:operator][series:value][scalar:dict][scalar:i64][shape:single-node]") {
    const auto length = [](wp<TS<Dict<i64, i64>>> values) { return operators::len_("value"_n = values); };
    const auto contains = [](wp<TS<Dict<i64, i64>>> values) {
        return operators::contains_("collection"_n = values, "key"_n = i64{2});
    };
    const auto contains_key_series = [](wp<TS<Dict<i64, i64>>> values, wp<TS<i64>> key) {
        return operators::contains_("collection"_n = values, "key"_n = key);
    };

    CHECK(hg::run_graph(length, {{{1, 10}, {2, 20}}, {{2, 20}}}).equals<i64>({2, 1}));
    CHECK(hg::run_graph(contains, {{{1, 10}, {2, 20}}, {{1, 10}}, {}}).equals<bool>({true, false, false}));
    CHECK(hg::run_graph(contains_key_series, {{{1, 10}, {2, 20}}, {{1, 10}}, {}}, {2, 1, 3})
              .equals<bool>({true, true, false}));
}

TEST_CASE("len_ and contains_ query strings and symbols without copying text",
          "[feature:operator][series:value][scalar:string][scalar:symbol][shape:single-node]") {
    const auto string_length = [](wp<TS<string>> value) { return operators::len_("value"_n = value); };
    const auto symbol_length = [](wp<TS<symbol>> value) { return operators::len_("value"_n = value); };
    const auto string_contains = [](wp<TS<string>> value, wp<TS<string>> item) {
        return operators::contains_("collection"_n = value, "key"_n = item);
    };
    const auto symbol_contains = [](wp<TS<symbol>> value, wp<TS<symbol>> item) {
        return operators::contains_("collection"_n = value, "key"_n = item);
    };
    const auto strings = std::array{std::string_view{"a\0bc", 4}, std::string_view{"abc"}};
    const auto string_items = std::array{std::string_view{"\0b", 2}, std::string_view{"d"}};
    const auto symbols = std::array{symbol{"alphabet"}, symbol{"gamma"}};
    const auto symbol_items = std::array{symbol{"pha"}, symbol{"am"}};

    CHECK(hg::run_graph(string_length, strings).equals<i64>({4, 3}));
    CHECK(hg::run_graph(symbol_length, symbols).equals<i64>({8, 5}));
    CHECK(hg::run_graph(string_contains, strings, string_items).equals<bool>({true, false}));
    CHECK(hg::run_graph(symbol_contains, symbols, symbol_items).equals<bool>({true, true}));
}
