#include <hg/library.hpp>
#include <hg/nested.hpp>
#include <hg/node.hpp>
#include <hg/scalar/bundle/scalar.hpp>
#include <hg/scalar/bundle/value.hpp>
#include <hg/evaluation_profiler.hpp>
#include <hg/graph/compiled_graph.hpp>
#include <hg/run_graph.hpp>
#include <hg/testing/test_wiring.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/type/time_series_dict_type.hpp>
#include <hg/time_series/tsl/tsl.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <array>
#include <string>
#include <utility>

using namespace hg;
using namespace hg::literals;
using namespace hg::util::literals;

template <template <typename, auto...> typename Field> struct ConversionScalarRecord {
    Field<i64> count;
    Field<double> ratio;
};

template <template <typename, auto...> typename Field>
struct ConversionDerivedScalarRecord : schema_extends<ConversionScalarRecord, Field> {
    Field<bool> extra;
};

template <template <typename, auto...> typename Field> struct ConversionOptionalScalarRecord {
    Field<i64> count;
    Field<double, optional> ratio;
};

template <template <typename, auto...> typename Field> struct ConversionAllOptionalScalarRecord {
    Field<double, optional> ratio;
};

template <template <typename, auto...> typename Field> struct ConversionOptionalSeriesRecord {
    Field<TS<double>, optional> ratio;
    Field<TS<i64>> count;
};

template <template <typename, auto...> typename Field> struct ConversionSeriesRecord {
    Field<TS<double>> ratio;
    Field<TS<i64>> count;
};

template <template <typename, auto...> typename Field> struct ConversionOtherSeriesRecord {
    Field<TS<i64>> count;
    Field<TS<double>> different;
};

template <template <typename, auto...> typename Field> struct CombineNestedValue {
    Field<TS<i64>> count;
    Field<TS<string>> label;
};

template <template <typename, auto...> typename Field> struct CombineColumnsInput {
    Field<TSD<i64, TS<i64>>, optional> left;
    Field<TSD<i64, TS<string>>, optional> right;
    Field<TSD<i64, TSB<CombineNestedValue>>, optional> nested;
};

template <template <typename, auto...> typename Field> struct CombineColumnsRow {
    Field<TS<i64>, optional> left;
    Field<TS<string>, optional> right;
    Field<TSB<CombineNestedValue>, optional> nested;
};

template <template <typename, auto...> typename Field> struct CombineNonDictionaryInput {
    Field<TS<i64>> value;
};

template <template <typename, auto...> typename Field> struct CombineMismatchedKeyInput {
    Field<TSD<i64, TS<i64>>> integer_keys;
    Field<TSD<string, TS<i64>>> string_keys;
};

template <template <typename, auto...> typename Field> struct CombineSingleColumnInput {
    Field<TSD<i64, TS<i64>>> values;
};

template <template <typename, auto...> typename Field> struct CombineSingleColumnRow {
    Field<TS<i64>> values;
};

using PARTIAL_COMBINE_VALUE = ScalarVariable<"PARTIAL_COMBINE_VALUE">;
using PARTIAL_COMBINE_SET_VALUE = ScalarVariable<"PARTIAL_COMBINE_SET_VALUE", Hashable>;

const auto summarize_combine_columns = node([](In<TSD<i64, TSB<CombineColumnsRow>>, optional> rows) {
    if (!rows.valid()) {
        return i64{-1};
    }

    auto result = i64{};
    rows.for_each_key_value([&](const auto &key, const auto &row) {
        result += 100 + key.value();
        if (row->left.valid()) {
            result += *row->left;
        }
        if (row->right.valid()) {
            result += static_cast<i64>(row->right.value_view().value().size());
        }
    });
    return result;
});

const auto summarize_single_column = node([](In<TSD<i64, TSB<CombineSingleColumnRow>>, optional> rows) {
    if (!rows.valid()) {
        return i64{-1};
    }

    auto result = i64{};
    rows.for_each_key_value([&](const auto &key, const auto &row) { result += 100 + key.value() + *row->values; });
    return result;
});

TEST_CASE("convert copies scalar lists into fixed TSL snapshots",
          "[feature:operator][series:fixed-tsl][scalar:list]") {
    const auto list_to_tsl_sum = [] {
        const auto values = ScalarValue<List<i64>>{std::array<i64, 3>{1, 2, 3}};
        const auto source = operators::const_(values);
        const auto snapshot = operators::convert[type<TSL<TS<i64, TimeSeriesGuarantee::const_>, 3,
                                                         TimeSeriesGuarantee::const_>>](source);
        return operators::sum_(snapshot);
    };

    CHECK(hg::run_graph(list_to_tsl_sum).equals<i64>({6}));
}

TEST_CASE("convert copies scalar lists into TSS snapshots",
          "[feature:operator][series:tss][scalar:list]") {
    const auto list_to_tss_sum = [] {
        const auto values = ScalarValue<List<i64>>{std::array<i64, 3>{2, 4, 6}};
        const auto source = operators::const_(values);
        const auto snapshot = operators::convert[type<TSS<i64, TimeSeriesGuarantee::const_>>](source);
        return operators::sum_(snapshot);
    };

    CHECK(hg::run_graph(list_to_tss_sum).equals<i64>({12}));
}

TEST_CASE("convert copies scalar sets into TSS snapshots",
          "[feature:operator][series:tss][scalar:set]") {
    const auto set_to_tss_sum = [] {
        const auto values = ScalarValue<Set<i64>>{std::array<i64, 3>{2, 4, 6}};
        const auto source = operators::const_(values);
        const auto snapshot = operators::convert[type<TSS<i64, TimeSeriesGuarantee::const_>>](source);
        return operators::sum_(snapshot);
    };

    CHECK(hg::run_graph(set_to_tss_sum).equals<i64>({12}));
}

TEST_CASE("convert maps scalar List and Set snapshots",
          "[feature:operator][scalar:list][scalar:set]") {
    const auto sum_set = node([](In<TS<Set<i64>>> values) {
        auto total = i64{};
        values.value_view().for_each([&](const auto &item) { total += item.value(); });
        return total;
    });
    const auto list_to_set = [&](wp<TS<List<i64>>> values) {
        return sum_set(operators::convert[type<TS<Set<i64>>>](values));
    };

    CHECK(hg::run_graph(list_to_set, hg::input<TS<List<i64>>>({{1, 2, 2}, {4, 5}}))
              .equals<i64>({3, 9}));

    const auto sum_list = node([](In<TS<List<i64>>> values) {
        auto total = i64{};
        const auto items = values.value_view();
        for (auto index = std::size_t{}; index < items.size(); ++index) {
            total += items[index].value();
        }
        return total;
    });
    const auto set_to_list = [&](wp<TS<Set<i64>>> values) {
        return sum_list(operators::convert[type<TS<List<i64>>>](values));
    };

    CHECK(hg::run_graph(set_to_list, hg::input<TS<Set<i64>>>({{1, 2}, {4, 5}}))
              .equals<i64>({3, 9}));
}

TEST_CASE("convert copies TSS snapshots into scalar lists",
          "[feature:operator][series:tss][scalar:list]") {
    const auto sum_list = node([](In<TS<List<i64>>> values) {
        auto total = i64{};
        const auto items = values.value_view();
        for (auto index = std::size_t{}; index < items.size(); ++index) {
            total += items[index].value();
        }
        return total;
    });
    const auto tss_to_list = [&](wp<TSS<i64>> values) {
        return sum_list(operators::convert[type<TS<List<i64>>>](values));
    };

    CHECK(hg::run_graph(tss_to_list,
                        hg::input<TSS<i64>>({{1, 2}, {literal::REMOVED(1), 3}, literal::INVALID, {}, {4}}))
              .equals<i64>({3, 5, std::nullopt, 0, 4}));
}

TEST_CASE("convert wraps one scalar value in List and Set snapshots",
          "[feature:operator][scalar:list][scalar:set]") {
    const auto sum_list = node([](In<TS<List<i64>>> values) {
        return values.value_view()[0].value();
    });
    const auto sum_set = node([](In<TS<Set<i64>>> values) {
        auto total = i64{};
        values.value_view().for_each([&](const auto &item) { total += item.value(); });
        return total;
    });
    const auto singleton_list = [&](wp<TS<i64>> value) {
        return sum_list(operators::convert[type<TS<List<i64>>>](value));
    };
    const auto singleton_set = [&](wp<TS<i64>> value) {
        return sum_set(operators::convert[type<TS<Set<i64>>>](value));
    };

    CHECK(hg::run_graph(singleton_list, {1, 2}).equals<i64>({1, 2}));
    CHECK(hg::run_graph(singleton_set, {1, 2}).equals<i64>({1, 2}));
}

TEST_CASE("convert wraps a scalar collection value instead of unpacking it",
          "[feature:operator][scalar:list][shape:nested]") {
    const auto sum_nested = node([](In<TS<List<List<i64>>>> values) {
        const auto outer = values.value_view().value();
        auto total = i64{};
        for (const auto &inner : outer) {
            for (auto index = std::size_t{}; index < inner.size(); ++index) {
                total += inner[index];
            }
        }
        return total;
    });
    const auto singleton_list = [&](wp<TS<List<i64>>> value) {
        return sum_nested(operators::convert[type<TS<List<List<i64>>>>](value));
    };

    CHECK(hg::run_graph(singleton_list, hg::input<TS<List<i64>>>({{1, 2}, {4}}))
              .equals<i64>({3, 4}));
}

TEST_CASE("convert replaces the singleton TSS value on input ticks",
          "[feature:operator][series:tss][scalar:integer][transition:update]") {
    const auto observe_changes = node([](In<TSS<i64>> values) {
        auto changes = i64{};
        values.for_each_added([&](const auto &) { changes += 10; });
        values.for_each_removed([&](const auto &) { ++changes; });
        return changes;
    });
    const auto singleton_tss = [&](wp<TS<i64>> value) {
        return observe_changes(operators::convert[type<TSS<i64>>](value));
    };

    CHECK(hg::run_graph(singleton_tss, {1, 2, 2, 3}).equals<i64>({10, 11, std::nullopt, 11}));
}

TEST_CASE("convert preserves singleton collection invalidation and input guarantees",
          "[feature:operator][scalar:list][guarantee:const][guarantee:deduplicated]"
          "[transition:invalidation][transition:revalidation]") {
    const auto observes_singleton = node([](In<TS<List<i64>>, optional> values) {
        return values.valid() && values.value_view().size() == 1;
    });
    const auto singleton = [&](wp<TS<i64>> value) {
        return observes_singleton(operators::convert[type<TS<List<i64>>>](value));
    };

    CHECK(hg::run_graph(singleton, {1, literal::INVALID, 2}).equals<bool>({true, false, true}));

    const auto deduplicated = [&](wp<TS<i64>> value) {
        const auto source = operators::dedup(value);
        const auto values = operators::convert[type<TS<List<i64>, TimeSeriesGuarantee::deduplicated>>](source);
        return observes_singleton(values);
    };
    CHECK(hg::run_graph(deduplicated, {1, 1, 2}).equals<bool>({true, std::nullopt, true}));

    const auto read_first = node([](In<TS<List<i64>, TimeSeriesGuarantee::const_>> values) {
        return values.value_view()[0].value();
    });
    const auto const_collection = [&] {
        const auto const_source = operators::const_(ScalarValue<i64>{7});
        const auto const_values =
            operators::convert[type<TS<List<i64>, TimeSeriesGuarantee::const_>>](const_source);
        return read_first(const_values);
    };
    CHECK(hg::run_graph(const_collection).equals<i64>({7}));
}

TEST_CASE("convert rejects different scalar collection item types",
          "[feature:operator][feature:type-system][scalar:list][scalar:set]") {
    const auto list = node([](Out<TS<List<i64>>>) {});
    testing::test_wiring([&] {
        CHECK_THROWS_AS(operators::convert[type<TS<Set<double>>>](list()), WiringError);
    });
}

TEST_CASE("convert copies fixed TSL snapshots into scalar lists",
          "[feature:operator][series:fixed-tsl][scalar:list]") {
    const auto sum_list = node([](In<TS<List<i64>>> values) {
        const auto items = values.value_view();
        return items[0].value() + items[1].value();
    });
    const auto convert_and_sum = [&](wp<TSL<TS<i64>, 2>> values) {
        return sum_list(operators::convert[type<TS<List<i64>>>](values));
    };

    CHECK(hg::run_graph(convert_and_sum,
                              hg::input<TSL<TS<i64>, 2>>({{{0, 1}, {1, 2}}, {{0, 5}}}))
              .equals<i64>({3, 7}));
}

TEST_CASE("convert copies occupied sparse TSL items when they are all valid",
          "[feature:operator][series:sparse-tsl][scalar:list][feature:validity]"
          "[transition:invalidation][transition:revalidation][transition:removal]") {
    const auto graph = [&](wp<TS<bool>> selected, wp<TSD<i64, TS<i64>>> dictionary) {
        const auto current = operators::if_then_else(
            selected, dictionary, operators::nothing[type<TSD<i64, TS<i64>>>]());
        return operators::convert[type<TS<List<i64>>>](operators::values(current));
    };

    const auto selected = hg::input<TS<bool>>({true, true, true, true, true, true, false, true, true});
    const auto dictionary = hg::input<TSD<i64, TS<i64>>>(
        {{{1, 10}, {2, 20}, {3, 30}}, {{2, literal::REMOVE}}, {{3, literal::INVALID}}, {{3, 31}},
         {{3, literal::INVALID}}, {{3, literal::REMOVE}}, literal::SKIP, literal::SKIP, {{1, literal::REMOVE}}});
    CHECK(hg::run_graph(graph, selected, dictionary)
              .equals({{10, 20, 30}, {10, 30}, literal::INVALID, {10, 31}, literal::INVALID, {10},
                       literal::INVALID, {10}, {}}));
}

TEST_CASE("convert preserves strings through a scalar List and fixed TSL round trip",
          "[feature:operator][series:fixed-tsl][scalar:list][scalar:string]") {
    const auto concatenate = node([](In<TS<List<string>>> input) {
        const auto values = input.value_view();
        auto result = std::string{values[0].value()};
        result.append(values[1].value());
        return result;
    });
    const auto round_trip = [&] {
        const auto values = ScalarValue<List<string>>{std::array<std::string_view, 2>{"first", "second"}};
        const auto source = operators::const_(values);
        const auto snapshot = operators::convert[
            type<TSL<TS<string, TimeSeriesGuarantee::const_>, 2, TimeSeriesGuarantee::const_>>](source);
        const auto result = operators::convert[type<TS<List<string>>>](snapshot);
        return concatenate(result);
    };

    CHECK(hg::run_graph(round_trip).equals<string>({"firstsecond"}));
}

TEST_CASE("convert supports fixed TSL sizes and sparse TSL inputs",
          "[feature:operator][feature:type-system][series:fixed-tsl][series:sparse-tsl]") {
    const auto list = node([](Out<TS<List<i64>>>) {});
    const auto empty = node([](Out<TSL<TS<i64>, 0>>) {});
    const auto pair = node([](Out<TSL<TS<i64>, 2>>) {});

    testing::test_wiring([&] { (void)operators::convert[type<TSL<TS<i64>, 0>>](list()); });
    testing::test_wiring([&] { (void)operators::convert[type<TSL<TS<i64>, 2>>](list()); });
    testing::test_wiring([&] { (void)operators::convert[type<TS<List<i64>>>](empty()); });
    testing::test_wiring([&] { (void)operators::convert[type<TS<List<i64>>>](pair()); });

    CHECK_THROWS_WITH(
        testing::test_wiring([&] { (void)operators::convert[type<TSL<TS<double>, 2>>](list()); }),
        Catch::Matchers::ContainsSubstring("convert requires a compatible explicit time-series result type"));
    CHECK_THROWS_WITH(
        testing::test_wiring(
            [&] { (void)operators::convert[type<TS<List<i64>, TimeSeriesGuarantee::final>>](pair()); }),
        Catch::Matchers::ContainsSubstring("convert requires a compatible explicit time-series result type"));

    const auto sparse = node([](Out<TSL<TS<i64>>>) {});
    CHECK_THROWS_WITH(
        testing::test_wiring([&] { (void)operators::convert[type<TSL<TS<i64>>>](list()); }),
        Catch::Matchers::ContainsSubstring("convert requires a fixed TSL result"));
    testing::test_wiring([&] { (void)operators::convert[type<TS<List<i64>>>](sparse()); });
}

TEST_CASE("convert copies TSS snapshots into scalar sets",
          "[feature:operator][series:tss][scalar:set]") {
    const auto sum_set = node([](In<TS<Set<i64>>> values) {
        auto sum = i64{};
        values.value_view().for_each([&](const auto &item) { sum += item.value(); });
        return sum;
    });
    const auto convert_and_sum = [&](wp<TSS<i64>> values) {
        return sum_set(operators::convert[type<TS<Set<i64>>>](values));
    };

    CHECK(hg::run_graph(convert_and_sum, hg::input<TSS<i64>>({{1, 2}, {literal::REMOVED(1), 3}}))
              .equals<i64>({3, 5}));
}

TEST_CASE("convert copies TSD snapshots into scalar dictionaries",
          "[feature:operator][series:tsd][scalar:dict]") {
    const auto sum_dict = node([](In<TS<Dict<i64, i64>>> values) {
        auto sum = i64{};
        values.value_view().for_each([&](const auto &, const auto &item) { sum += item.value(); });
        return sum;
    });
    const auto convert_and_sum = [&](wp<TSD<i64, TS<i64>>> values) {
        return sum_dict(operators::convert[type<TS<Dict<i64, i64>>>](values));
    };

    CHECK(hg::run_graph(convert_and_sum,
                              hg::input<TSD<i64, TS<i64>>>({{{1, 10}, {2, 20}},
                                                                 {{1, literal::REMOVE}, {2, 7}},
                                                                 {{2, literal::REMOVE}}}))
              .equals<i64>({30, 7, 0}));
}

TEST_CASE("convert maps Bundle and TSB fields by name",
          "[feature:operator][series:tsb][scalar:hierarchical][schema:named]") {
    const auto bundle_to_tsb = [](wp<TS<Bundle<ConversionScalarRecord>>> source) {
        return operators::convert[type<TSB<ConversionSeriesRecord>>](source);
    };

    CHECK(hg::run_graph(bundle_to_tsb,
                              hg::input<TS<Bundle<ConversionScalarRecord>>>(
                                  {{{"count", 7}, {"ratio", 2.5}}}))
              .equals({{{"ratio", 2.5}, {"count", 7}}}));

    const auto tsb_to_bundle = [](wp<TSB<ConversionSeriesRecord>> source) {
        return operators::convert[type<TS<Bundle<ConversionScalarRecord>>>](source);
    };

    const auto actual = hg::run_graph(tsb_to_bundle,
                                      hg::input<TSB<ConversionSeriesRecord>>({{{"count", 7}},
                                                                              {{"ratio", 2.5}},
                                                                              {{"count", 9}},
                                                                              {{"ratio", 3.5}}}));
    CHECK(actual.equals({literal::SKIP, {{"count", 7}, {"ratio", 2.5}},
                         {{"count", 9}, {"ratio", 2.5}}, {{"count", 9}, {"ratio", 3.5}}}));
}

TEST_CASE("convert follows a reference field in a free TSB through retargeting and target updates",
          "[feature:operator][series:reference][series:tsb][scalar:hierarchical][schema:named]"
          "[transition:update]") {
    const auto convert_selected = [](wp<TS<bool>> select_first, wp<TS<i64>> first, wp<TS<i64>> second) {
        const auto count = operators::if_then_else(select_first, first, second);
        const auto values = bundle("count"_n = count, "ratio"_n = operators::const_(1.5));
        return operators::convert[type<TS<Bundle<ConversionScalarRecord>>>](values);
    };

    const auto actual = hg::run_graph(
        convert_selected,
        {true, literal::SKIP, false, literal::SKIP, literal::SKIP},
        {1, 2, literal::SKIP, literal::SKIP, literal::SKIP},
        {10, 11, 12, 13, 14});

    CHECK(actual.equals({{{"count", 1}, {"ratio", 1.5}}, {{"count", 2}, {"ratio", 1.5}},
                         {{"count", 12}, {"ratio", 1.5}}, {{"count", 13}, {"ratio", 1.5}},
                         {{"count", 14}, {"ratio", 1.5}}}));
}

TEST_CASE("convert preserves all_valid gating for optional TSB fields",
          "[feature:operator][feature:validity][series:tsb][scalar:hierarchical][schema:named]"
          "[transition:first-tick][transition:update][transition:invalidation][transition:revalidation]") {
    const auto tsb_to_bundle = [](wp<TSB<ConversionOptionalSeriesRecord>> source) {
        return operators::convert[type<TS<Bundle<ConversionOptionalScalarRecord>>>](source);
    };

    const auto actual = hg::run_graph(tsb_to_bundle,
                                      hg::input<TSB<ConversionOptionalSeriesRecord>>({{{"count", 1}},
                                                                                     {{"ratio", 2.5}},
                                                                                     {{"count", 2}},
                                                                                     {{"ratio", literal::INVALID}},
                                                                                     {{"count", 3}},
                                                                                     {{"ratio", 4.5}}}));
    CHECK(actual.equals({literal::SKIP, {{"count", 1}, {"ratio", 2.5}},
                         {{"count", 2}, {"ratio", 2.5}}, literal::INVALID, literal::SKIP,
                         {{"count", 3}, {"ratio", 4.5}}}));
}

TEST_CASE("convert maps fields from a derived Bundle through its declared base schema",
          "[feature:operator][series:tsb][scalar:hierarchical][schema:named]") {
    auto memory = allocator{};
    const auto derived = bundle<ConversionDerivedScalarRecord>(memory, i64{7}, 2.5, true);
    const auto base = ScalarValue<Bundle<ConversionScalarRecord>>{derived.view()};
    const auto publish_base = node([](In<TS<i64>>, Scalar<Bundle<ConversionScalarRecord>> value,
                                      Out<TS<Bundle<ConversionScalarRecord>>> output) { output.set(value); });
    const auto convert_derived = [&](wp<TS<i64>> trigger) {
        const auto source = publish_base(trigger, base);
        return operators::convert[type<TSB<ConversionSeriesRecord>>](source);
    };

    CHECK(hg::run_graph(convert_derived, hg::input<TS<i64>>({0}))
              .equals({{{"ratio", 2.5}, {"count", 7}}}));
}

TEST_CASE("convert maps optional Bundle fields through present and absent updates",
          "[feature:operator][feature:validity][series:tsb][scalar:hierarchical][schema:named]"
          "[transition:update][transition:invalidation][transition:revalidation]") {
    const auto bundle_to_tsb = [](wp<TS<Bundle<ConversionOptionalScalarRecord>>> source) {
        return operators::convert[type<TSB<ConversionOptionalSeriesRecord>>](source);
    };

    CHECK(hg::run_graph(
              bundle_to_tsb,
              hg::input<TS<Bundle<ConversionOptionalScalarRecord>>>(
                  {{{"count", 1}, {"ratio", 2.5}}, {{"count", 2}}, {{"count", 3}, {"ratio", 4.5}}}))
              .equals({{{"ratio", 2.5}, {"count", 1}}, {{"ratio", literal::INVALID}, {"count", 2}},
                       {{"ratio", 4.5}, {"count", 3}}}));
}

TEST_CASE("getattr propagates scalar Bundle field absence and source invalidation",
          "[feature:getattr][feature:validity][series:value][scalar:hierarchical][schema:named]"
          "[transition:update][transition:invalidation][transition:revalidation]") {
    const auto observe_validity = node([](In<TS<Bundle<ConversionOptionalScalarRecord>>, optional>,
                                          In<TS<double>, optional> selected) {
        return selected.valid();
    });
    const auto select_ratio = [&](wp<TS<Bundle<ConversionOptionalScalarRecord>>> source) {
        return observe_validity(source, operators::getattr(source, "ratio"_sym));
    };

    const auto actual = hg::run_graph(
        select_ratio,
        hg::input<TS<Bundle<ConversionOptionalScalarRecord>>>(
            {{{"count", 1}, {"ratio", 2.5}}, {{"count", 2}}, literal::INVALID, {{"count", 4}, {"ratio", 4.5}}}));

    CHECK(actual.equals<bool>({true, false, false, true}));
}

TEST_CASE("convert rejects a non-TSB result for a Bundle input",
          "[feature:operator][feature:wiring][series:tsb][scalar:hierarchical]") {
    const auto invalid_result = [](wp<TS<Bundle<ConversionScalarRecord>>> source) {
        return operators::convert[type<TS<List<i64>>>](source);
    };

    CHECK_THROWS_AS(hg::run_graph(invalid_result,
                                        hg::input<TS<Bundle<ConversionScalarRecord>>>(
                                            {{{"count", 7}, {"ratio", 2.5}}})),
                    WiringError);
}

TEST_CASE("convert rejects non-Bundle results for a TSB input",
          "[feature:operator][feature:wiring][series:tsb][series:fixed-tsl]") {
    const auto to_scalar_series = [](wp<TSB<ConversionSeriesRecord>> source) {
        return operators::convert[type<TS<double>>](source);
    };
    const auto to_fixed_list = [](wp<TSB<ConversionSeriesRecord>> source) {
        return operators::convert[type<TSL<TS<double>, 2>>](source);
    };
    const auto expect_resolver_rejection = [&](const auto &graph) {
        try {
            (void)hg::run_graph(graph, hg::input<TSB<ConversionSeriesRecord>>({{{"ratio", 2.5}, {"count", 7}}}));
            FAIL("expected a rejected TSB conversion candidate");
        } catch (const WiringError &error) {
            REQUIRE(error.diagnostic());
            CHECK_FALSE(error.cause());
            CHECK(std::ranges::any_of(error.diagnostic()->candidates, [](const auto &candidate) {
                return candidate.stage == WiringFailureStage::resolver;
            }));
            CHECK_FALSE(std::ranges::any_of(error.diagnostic()->candidates, [](const auto &candidate) {
                return candidate.stage == WiringFailureStage::callback;
            }));
        }
    };

    expect_resolver_rejection(to_scalar_series);
    expect_resolver_rejection(to_fixed_list);
}

TEST_CASE("convert rejects mismatched Bundle and TSB field names",
          "[feature:operator][series:tsb][scalar:hierarchical][schema:named]") {
    const auto mismatched_graph = [](wp<TS<Bundle<ConversionScalarRecord>>> source) {
        return operators::convert[type<TSB<ConversionOtherSeriesRecord>>](source);
    };
    CHECK_THROWS_AS(hg::run_graph(mismatched_graph,
                                        hg::input<TS<Bundle<ConversionScalarRecord>>>(
                                            {{{"count", 7}, {"ratio", 2.5}}})),
                    WiringError);
}

TEST_CASE("convert reconciles scalar dictionaries into TSD snapshots",
          "[feature:operator][series:tsd][scalar:dict]") {
    const auto dict_to_tsd_sum = [](wp<TS<Dict<i64, i64>>> values) {
        const auto snapshot = operators::convert[type<TSD<i64, TS<i64>>>](values);
        return operators::sum_(snapshot);
    };

    CHECK(hg::run_graph(dict_to_tsd_sum,
                              {{{1, 10}, {2, 20}}, {{2, 7}}, {}})
              .equals<i64>({30, 7, 0}));
}

TEST_CASE("convert deduplicates TSD items from an ordinary dictionary input",
          "[feature:operator][feature:collection-change][series:tsd][scalar:dict][guarantee:deduplicated]"
          "[transition:update]") {
    const auto convert_dictionary = [](wp<TS<Dict<i64, i64>>> values) {
        return operators::convert[type<TSD<i64, TS<i64, TimeSeriesGuarantee::deduplicated>>>](values);
    };

    CHECK(hg::run_graph(convert_dictionary, {{{1, 10}, {2, 20}}, {{1, 11}, {2, 20}}})
              .equals({{{1, 10}, {2, 20}}, {{1, 11}}}));
}

TEST_CASE("convert does not publish an unchanged dictionary into a deduplicated TSD",
          "[feature:operator][feature:collection-change][series:tsd][scalar:dict][guarantee:deduplicated]"
          "[transition:update]") {
    const auto convert_dictionary = [](wp<TS<Dict<i64, i64>>> values) {
        return operators::convert[type<TSD<i64, TS<i64>, TimeSeriesGuarantee::deduplicated>>](values);
    };

    CHECK(hg::run_graph(convert_dictionary, {{{1, 10}, {2, 20}}, {{1, 10}, {2, 20}}})
              .equals({{{1, 10}, {2, 20}}, literal::SKIP}));
}

TEST_CASE("convert defaults TSD guarantees to the source and preserves stronger guarantees",
          "[feature:operator][feature:wiring][series:tsd][scalar:dict]"
          "[guarantee:ordinary][guarantee:deduplicated]") {
    testing::test_wiring([] {
        auto &wiring = WiringContext::current().wiring();
        const auto &ordinary_source = wiring.borrowed_input(TS<Dict<i64, i64>>::type());
        const auto ordinary_result = operators::convert[type<TSD<i64, TS<i64>>>](ordinary_source);
        const auto &ordinary_dictionary = type_cast<TimeSeriesDictionaryType>(ordinary_result.type());
        CHECK(ordinary_dictionary.guarantee().value() == TimeSeriesGuarantee::ordinary);
        CHECK(ordinary_dictionary.value_type().guarantee().value() == TimeSeriesGuarantee::ordinary);

        const auto &deduplicated_source =
            wiring.borrowed_input(TS<Dict<i64, i64>, TimeSeriesGuarantee::deduplicated>::type());
        const auto deduplicated_result = operators::convert[type<TSD<i64, TS<i64>>>](deduplicated_source);
        const auto &deduplicated_dictionary = type_cast<TimeSeriesDictionaryType>(deduplicated_result.type());
        CHECK(deduplicated_dictionary.guarantee().value() == TimeSeriesGuarantee::deduplicated);
        CHECK(deduplicated_dictionary.value_type().guarantee().value() == TimeSeriesGuarantee::deduplicated);

        const auto root_deduplicated = operators::convert[
            type<TSD<i64, TS<i64>, TimeSeriesGuarantee::deduplicated>>](ordinary_source);
        const auto &root_deduplicated_dictionary = type_cast<TimeSeriesDictionaryType>(root_deduplicated.type());
        CHECK(root_deduplicated_dictionary.guarantee().value() == TimeSeriesGuarantee::deduplicated);
        CHECK(root_deduplicated_dictionary.value_type().guarantee().value() == TimeSeriesGuarantee::deduplicated);

        const auto item_deduplicated =
            operators::convert[type<TSD<i64, TS<i64, TimeSeriesGuarantee::deduplicated>>>](ordinary_source);
        const auto &item_deduplicated_dictionary = type_cast<TimeSeriesDictionaryType>(item_deduplicated.type());
        CHECK(item_deduplicated_dictionary.guarantee().value() == TimeSeriesGuarantee::ordinary);
        CHECK(item_deduplicated_dictionary.value_type().guarantee().value() == TimeSeriesGuarantee::deduplicated);
    });
}

TEST_CASE("convert rejects final and const TSD guarantees unsupported by the dictionary input",
          "[feature:operator][feature:wiring][series:tsd][scalar:dict]"
          "[guarantee:final][guarantee:const]") {
    testing::test_wiring([] {
        auto &wiring = WiringContext::current().wiring();
        const auto &source = wiring.borrowed_input(TS<Dict<i64, i64>>::type());

        CHECK_THROWS_AS((operators::convert[type<TSD<i64, TS<i64>, TimeSeriesGuarantee::final>>](source)),
                        WiringError);
        CHECK_THROWS_AS((operators::convert[type<TSD<i64, TS<i64, TimeSeriesGuarantee::final>>>](source)),
                        WiringError);
        CHECK_THROWS_AS((operators::convert[type<TSD<i64, TS<i64>, TimeSeriesGuarantee::const_>>](source)),
                        WiringError);
        CHECK_THROWS_AS((operators::convert[type<TSD<i64, TS<i64, TimeSeriesGuarantee::const_>>>](source)),
                        WiringError);
    });
}

TEST_CASE("convert reconciles repeated set snapshots without publishing false changes",
          "[feature:operator][feature:collection-change][series:tss][scalar:set]") {
    const auto observe_changes = node([](In<TSS<i64>> values) {
        auto changes = i64{};
        values.for_each_added([&](const auto &) { changes += 10; });
        values.for_each_removed([&](const auto &) { ++changes; });
        return changes;
    });
    const auto convert_and_observe = [&](wp<TS<Set<i64>>> values) {
        return observe_changes(operators::convert[type<TSS<i64>>](values));
    };

    CHECK(hg::run_graph(convert_and_observe,
                              hg::input<TS<Set<i64>>>({{1, 2}, {1, 2}, {2, 3}}))
              .equals<i64>({20, std::nullopt, 11}));
}

TEST_CASE("convert invalidates a TSS snapshot when its scalar collection input is invalid",
          "[feature:operator][feature:validity][series:tss][scalar:list][guarantee:deduplicated]"
          "[transition:update][transition:invalidation][transition:revalidation]") {
    const auto observe = node([](In<TS<List<i64>, TimeSeriesGuarantee::deduplicated>, optional> values,
                                 In<TSS<i64, TimeSeriesGuarantee::deduplicated>, optional> snapshot) {
        return snapshot.valid() && (!values.valid() || values.value_view().empty());
    });
    const auto convert_and_observe = [&](wp<TS<List<i64>>> values) {
        const auto deduplicated = operators::dedup(values);
        const auto snapshot = operators::convert[type<TSS<i64, TimeSeriesGuarantee::deduplicated>>](deduplicated);
        return observe(deduplicated, snapshot);
    };

    CHECK(hg::run_graph(convert_and_observe, hg::input<TS<List<i64>>>({{}, {}, literal::INVALID, {}}))
              .equals<bool>({true, std::nullopt, false, true}));
}

TEST_CASE("combine rejects partial output forms before resolving their children",
          "[feature:operator][feature:wiring][series:generic][declaration:partially-generic]") {
    const auto check_requirement_rejection = [](auto &&wire) {
        try {
            testing::test_wiring(std::forward<decltype(wire)>(wire));
            FAIL("expected combine to reject the requested output form");
        } catch (const WiringError &error) {
            REQUIRE(error.diagnostic());
            auto saw_requirement_rejection = false;
            for (const auto &candidate : error.diagnostic()->candidates) {
                CHECK(candidate.stage != WiringFailureStage::callback);
                saw_requirement_rejection |= candidate.stage == WiringFailureStage::requirement;
            }
            CHECK(saw_requirement_rejection);
        }
    };

    check_requirement_rejection([] {
        (void)operators::combine[type<TSS<PARTIAL_COMBINE_SET_VALUE>>](
            "year"_n = 2024, "month"_n = 1, "day"_n = 1);
    });
    check_requirement_rejection([] {
        (void)operators::combine[type<TS<List<PARTIAL_COMBINE_VALUE>>>](
            "year"_n = 2024, "month"_n = 1, "day"_n = 1);
    });
}

TEST_CASE("combine captures homogeneous time-series arguments into a TSL",
          "[feature:operator][series:fixed-tsl][scalar:integer]") {
    const auto combine_and_sum = [](wp<TS<i64>> first, wp<TS<i64>> second) {
        const auto values = operators::combine[type<TSL<TS<i64>, 2>>](first, second);
        return operators::sum_(values);
    };

    CHECK(hg::run_graph(combine_and_sum, {1, 10}, {2, 20}).equals<i64>({3, 30}));
}

TEST_CASE("combine captures mixed scalar and time-series arguments into a TSL",
          "[feature:operator][series:fixed-tsl][scalar:integer]") {
    const auto combine_and_sum = [](wp<TS<i64>> first, wp<TS<i64>> last) {
        const auto values = operators::combine[type<TSL<TS<i64>, 3>>](first, 5, last);
        return operators::sum_(values);
    };

    CHECK(hg::run_graph(combine_and_sum, {1, literal::INVALID, 3}, {10, literal::SKIP, 20})
              .equals<i64>({16, std::nullopt, 28}));
}

TEST_CASE("combine preserves named scalar fields in a TSB",
          "[feature:operator][series:tsb][schema:named][scalar:integer]") {
    const auto sum = node([](In<TSB<ConversionSeriesRecord>> values) { return *values->count + *values->ratio; });
    const auto combine_named = [&](wp<TS<double>> ratio) {
        return sum(operators::combine[type<TSB<ConversionSeriesRecord>>]("ratio"_n = ratio, "count"_n = 7));
    };

    CHECK(hg::run_graph(combine_named, {2.5, 3.5}).equals<double>({9.5, 10.5}));
}

TEST_CASE("combine reconciles distinct TSS values across invalidation and revalidation",
          "[feature:operator][feature:validity][series:tss][scalar:integer]"
          "[transition:update][transition:invalidation][transition:revalidation]") {
    const auto sum = node([](In<TSS<i64>> values) {
        auto total = i64{};
        values.for_each([&](const auto &value) { total += value.value(); });
        return total;
    });
    const auto combine_and_sum = [&](wp<TS<i64>> first, wp<TS<i64>> second) {
        return sum(operators::combine[type<TSS<i64>>](first, second));
    };

    CHECK(hg::run_graph(combine_and_sum, {1, 1, 2, literal::INVALID, 5},
                        {1, 2, 2, literal::SKIP, 5})
              .equals<i64>({1, 3, 2, std::nullopt, 5}));

    const auto combine_optional = [&](wp<TS<i64>> first, wp<TS<i64>> second) {
        return sum(operators::combine[type<TSS<i64>>](first, opt(second)));
    };
    CHECK(hg::run_graph(combine_optional, {1, 1, 2, literal::INVALID, 5},
                        {1, 2, literal::INVALID, 3, literal::SKIP})
              .equals<i64>({1, 3, 2, std::nullopt, 8}));
}

TEST_CASE("combine builds an empty typed TSS",
          "[feature:operator][series:tss][scalar:integer]") {
    const auto sum = node([](In<TSS<i64>> values) {
        auto total = i64{};
        values.for_each([&](const auto &value) { total += value.value(); });
        return total;
    });
    const auto combine_empty = [&] { return sum(operators::combine[type<TSS<i64>>]()); };

    CHECK(hg::run_graph(combine_empty).equals<i64>({0}));
}

TEST_CASE("combine builds scalar Bundles with optional fields",
          "[feature:operator][feature:validity][series:value][scalar:hierarchical][schema:named]"
          "[transition:update][transition:invalidation][transition:revalidation]") {
    const auto sum_fields = node([](In<TS<i64>> count, In<TS<double>, optional> ratio) {
        return static_cast<double>(*count) + (ratio.valid() ? *ratio : 0.0);
    });
    const auto combine_optional = [&](wp<TS<i64>> count, wp<TS<double>> ratio) {
        const auto value = operators::combine[type<TS<Bundle<ConversionOptionalScalarRecord>>>](
            "count"_n = count, "ratio"_n = opt(ratio));
        return sum_fields(operators::getattr(value, "count"_sym), operators::getattr(value, "ratio"_sym));
    };

    CHECK(hg::run_graph(combine_optional, {1, 2, 3, 4}, {2.5, literal::SKIP, literal::INVALID, 4.5})
              .equals<double>({3.5, 4.5, 3.0, 8.5}));
}

TEST_CASE("combine follows a retargeted reference in a scalar Bundle field",
          "[feature:operator][feature:reference][series:value][scalar:hierarchical][schema:named]"
          "[binding:reference-to-value][transition:update]") {
    const auto read_count = node([](In<TS<i64>> count) { return *count; });
    const auto combine_selected = [&](wp<TS<bool>> condition, wp<TS<i64>> left, wp<TS<i64>> right) {
        const auto selected = operators::if_then_else(condition, left, right);
        const auto value = operators::combine[type<TS<Bundle<ConversionOptionalScalarRecord>>>](
            "count"_n = selected);
        return read_count(operators::getattr(value, "count"_sym));
    };

    CHECK(hg::run_graph(combine_selected, {true, true, false, false}, {1, 2, 3, 4}, {10, 20, 30, 40})
              .equals<i64>({1, 2, 30, 40}));
}

TEST_CASE("combine builds an empty Bundle when every field is optional",
          "[feature:operator][series:value][scalar:hierarchical][schema:named]") {
    const auto has_ratio = node([](In<TS<Bundle<ConversionAllOptionalScalarRecord>>> value) {
        return value.value_view().value().present(0);
    });
    const auto combine_empty = [&] {
        return has_ratio(operators::combine[type<TS<Bundle<ConversionAllOptionalScalarRecord>>>]());
    };

    CHECK(hg::run_graph(combine_empty).equals<bool>({false}));
}

TEST_CASE("combine rejects missing, incompatible, and optional required Bundle fields",
          "[feature:operator][feature:wiring][series:value][scalar:hierarchical][schema:named]") {
    const auto integer_source = node([](Out<TS<i64>>) {});
    const auto double_source = node([](Out<TS<double>>) {});
    testing::test_wiring([&] {
        CHECK_THROWS_AS((operators::combine[type<TS<Bundle<ConversionScalarRecord>>>]("count"_n = integer_source())),
                        WiringError);
        CHECK_THROWS_AS((operators::combine[type<TS<Bundle<ConversionScalarRecord>>>](
                            "count"_n = integer_source(), "ratio"_n = integer_source())),
                        WiringError);
        CHECK_THROWS_AS((operators::combine[type<TS<Bundle<ConversionScalarRecord>>>](
                            "count"_n = opt(integer_source()), "ratio"_n = double_source())),
                        WiringError);
        CHECK_THROWS_AS((operators::combine[type<TS<Bundle<ConversionScalarRecord>>>](
                            "count"_n = integer_source(), "unknown"_n = double_source())),
                        WiringError);
    });
}

template <template <typename, auto...> typename Field>
struct ConversionPartialSeriesRecord : schema_extends<ConversionSeriesRecord, Field> {
    Field<TS<string>> label;
    Field<TSB<CombineNestedValue>> nested;
};

TEST_CASE("combine fills omitted TSB fields in declaration order and lifts scalar fields",
          "[feature:operator][feature:wiring][series:tsb][schema:named]") {
    const auto combine = [](wp<TS<i64>> count) {
        return operators::combine[type<TSB<ConversionPartialSeriesRecord>>]("label"_n = "hi", "count"_n = count);
    };

    const auto actual = hg::run_graph(combine, {1, 2});
    CHECK(actual.equals({{{"count", 1}, {"label", "hi"}}, {{"count", 2}}}));
}

TEST_CASE("combine rejects unknown TSB fields after receiving every declared field",
          "[feature:operator][feature:wiring][series:tsb][schema:named]") {
    const auto integer_source = node([] { return i64{1}; });

    const auto double_source = node([] { return 2.0; });

    CHECK_THROWS_WITH(testing::test_wiring([&] {
                          (void)operators::combine[type<TSB<ConversionSeriesRecord>>](
                              "ratio"_n = double_source(), "count"_n = integer_source(), "extra"_n = true);
                      }),
                      Catch::Matchers::ContainsSubstring("combine received unknown TSB field 'extra'"));
}

TEST_CASE("combine accepts a TSB with every field omitted",
          "[feature:operator][feature:wiring][series:tsb][schema:named][guarantee:ordinary]") {
    const auto all_missing = [] { return operators::combine[type<TSB<ConversionSeriesRecord>>](); };

    CHECK(hg::run_graph(all_missing).event_count() == 0);
}

template <template <typename, auto...> typename Field>
struct ConversionConstSeriesRecord {
    Field<TS<i64, TimeSeriesGuarantee::const_>> fixed;
    Field<TS<double>> supplied;
};

TEST_CASE("combine rejects an omitted TSB field when nothing cannot meet its guarantee",
          "[feature:operator][feature:wiring][series:tsb][schema:named][guarantee:const]") {
    const auto double_source = node([] { return 2.0; });

    CHECK_THROWS_WITH(testing::test_wiring([&] {
                          (void)operators::combine[type<TSB<ConversionConstSeriesRecord>>](
                              "supplied"_n = double_source());
                      }),
                      Catch::Matchers::ContainsSubstring("cannot fill TSB field 'fixed' with nothing"));
}

template <template <typename, auto...> typename Field>
struct ConversionConstReferenceSeriesRecord {
    Field<TS<i64>> count;
    Field<REF<TS<i64>, TimeSeriesGuarantee::const_>> reference;
};

TEST_CASE("combine rejects an omitted const REF TSB field",
          "[feature:operator][feature:wiring][feature:reference][series:tsb][schema:named][guarantee:const]") {
    const auto &requested =
        type_cast<TimeSeriesBundleType>(TSB<ConversionConstReferenceSeriesRecord>::type()).item_type(1);
    const auto &nothing_type = requested.with_guarantee(TimeSeriesGuarantee::final);
    CHECK_FALSE(requested.accepts(nothing_type));

    const auto count = node([] { return i64{1}; });

    CHECK_THROWS_WITH(testing::test_wiring([&] {
                          (void)operators::combine[type<TSB<ConversionConstReferenceSeriesRecord>>](
                              "count"_n = count());
                      }),
                      Catch::Matchers::ContainsSubstring("cannot fill TSB field 'reference' with nothing"));
}

template <template <typename, auto...> typename Field>
struct ConversionReferenceSeriesRecord {
    Field<TS<i64>> count;
    Field<REF<TS<i64>>> reference;
};

TEST_CASE("combine fills an omitted TSB REF field with an invalid reference",
          "[feature:operator][feature:reference][series:tsb][schema:named][guarantee:final]") {
    const auto inspect = node([](In<REF<TS<i64>, TimeSeriesGuarantee::final>, optional> reference,
                                 In<TS<i64>, optional> target, i64 count) {
        return !reference.valid() && !target.valid() && count > 0;
    });
    const auto combine = [&](wp<TS<i64>> count) {
        const auto value = operators::combine[type<TSB<ConversionReferenceSeriesRecord>>]("count"_n = count)
                               .as<TSB<ConversionReferenceSeriesRecord>>();
        return inspect(value->reference, value->reference, count);
    };

    CHECK(hg::run_graph(combine, {1, 2}).equals<bool>({true, true}));

    const auto all_valid = [](wp<TS<i64>> count) {
        const auto value = operators::combine[type<TSB<ConversionReferenceSeriesRecord>>]("count"_n = count);
        return operators::all_valid(value);
    };
    CHECK(hg::run_graph(all_valid, {1, 2}).equals<bool>({false, std::nullopt}));
}

TEST_CASE("combine preserves the requested TSB root guarantee",
          "[feature:operator][feature:wiring][series:tsb][schema:named][guarantee:const]") {
    const auto integer_source = node([] { return i64{1}; });

    CHECK_THROWS_WITH(testing::test_wiring([&] {
                          (void)operators::combine[type<TSB<ConversionSeriesRecord, TimeSeriesGuarantee::const_>>](
                              "ratio"_n = 2.0, "count"_n = integer_source());
                      }),
                      Catch::Matchers::ContainsSubstring("TSB guarantee supported by its inputs"));
}

TEST_CASE("combine reports an incompatible TSB field type",
          "[feature:operator][feature:wiring][series:tsb][schema:named]") {
    const auto integer_source = node([] { return i64{1}; });

    CHECK_THROWS_WITH(testing::test_wiring([&] {
                          (void)operators::combine[type<TSB<ConversionSeriesRecord>>](
                              "count"_n = integer_source(), "ratio"_n = integer_source());
                      }),
                      Catch::Matchers::ContainsSubstring(
                          "combine field 'ratio': expected TS<double>, received TS<i64, const>"));
}

TEST_CASE("combine builds scalar Lists from required and optional arguments",
          "[feature:operator][feature:validity][scalar:list][scalar:integer][validity:optional]"
          "[transition:update][transition:invalidation][transition:revalidation]") {
    const auto encode = node([](In<TS<List<i64>>> values) {
        const auto items = values.value_view();
        auto result = i64{};
        for (auto index = std::size_t{}; index < items.size(); ++index) {
            result = result * 10 + items[index].value();
        }
        return result;
    });
    const auto combine_and_encode = [&](wp<TS<i64>> required, wp<TS<i64>> optional) {
        return encode(operators::combine[type<TS<List<i64>>>](required, opt(optional), 7));
    };

    CHECK(hg::run_graph(combine_and_encode, {1, 2, literal::INVALID, 4}, {2, literal::INVALID, 5,
                                                                           literal::SKIP})
              .equals<i64>({127, 27, std::nullopt, 457}));
}

TEST_CASE("combine snapshots scalar-only required arguments into a List",
          "[feature:operator][scalar:list][scalar:integer]") {
    const auto sum = node([](In<TS<List<i64>>> values) {
        return values.value_view()[0].value() + values.value_view()[1].value();
    });
    const auto combine_scalars = [&] {
        return sum(operators::combine[type<TS<List<i64>>>](1, 2));
    };

    CHECK(hg::run_graph(combine_scalars).equals<i64>({3}));
}

TEST_CASE("combine preserves string and nested collection scalar types",
          "[feature:operator][scalar:list][scalar:string]") {
    const auto string_size = node([](In<TS<List<string>>> values) {
        const auto items = values.value_view();
        return static_cast<i64>(items[0].value().size() * 10 + items[1].value().size());
    });
    const auto combine_strings = [&](wp<TS<string>> value) {
        return string_size(operators::combine[type<TS<List<string>>>](value, std::string{"xy"}));
    };
    CHECK(hg::run_graph(combine_strings, {std::string{"a"}, std::string{"hello"}}).equals<i64>({12, 52}));

    const auto nested_size = node([](In<TS<List<List<i64>>>> values) {
        return static_cast<i64>(values.value_view()[0].value().size() * 10 +
                                values.value_view()[1].value().size());
    });
    const auto combine_nested = [&](wp<TS<List<i64>>> value) {
        const auto item = ScalarValue<List<i64>>{std::array<i64, 2>{3, 4}};
        return nested_size(operators::combine[type<TS<List<List<i64>>>>](value, item));
    };
    CHECK(hg::run_graph(combine_nested, hg::input<TS<List<i64>>>({{1}, {5, 6}})).equals<i64>({12, 22}));
}

TEST_CASE("combine requires exact scalar types and a matching fixed TSL size",
          "[feature:operator][feature:wiring][series:fixed-tsl][scalar:list]") {
    const auto integer_source = node([](Out<TS<i64>>) {});
    testing::test_wiring([&] {
        CHECK_THROWS_AS((operators::combine[type<TSL<TS<double>, 2>>](integer_source(), 1)), WiringError);
        CHECK_THROWS_AS(operators::combine[type<TS<List<double>>>](integer_source(), 1), WiringError);
        CHECK_THROWS_AS((operators::combine[type<TSL<TS<i64>, 1>>](integer_source(), 1)), WiringError);
    });
}

TEST_CASE("combine rejects unsupported output guarantees",
          "[feature:operator][feature:wiring][scalar:list][guarantee:deduplicated]"
          "[guarantee:final][guarantee:const]") {
    const auto source = node([](Out<TS<i64>>) {});
    testing::test_wiring([&] {
        CHECK_THROWS_AS((operators::combine[type<TS<List<i64>, TimeSeriesGuarantee::final>>](1, 2)), WiringError);
        CHECK_THROWS_AS((operators::combine[type<TS<List<i64>, TimeSeriesGuarantee::const_>>](1, 2)), WiringError);
        CHECK_THROWS_AS((operators::combine[type<TS<List<i64>, TimeSeriesGuarantee::deduplicated>>](opt(source()), 2)),
                        WiringError);
    });
}

TEST_CASE("combine keeps TSL item validity for unmarked inputs",
          "[feature:operator][feature:validity][series:fixed-tsl][scalar:integer][validity:all-valid]"
          "[transition:update][transition:invalidation][transition:revalidation]") {
    const auto combine_values = [](wp<TS<i64>> first, wp<TS<i64>> second) {
        const auto values = operators::combine[type<TSL<TS<i64>, 2>>](first, second);
        CHECK(values.type().guarantee().value() == TimeSeriesGuarantee::ordinary);
        return values;
    };

    CHECK(hg::run_graph(combine_values, {1, 2, literal::INVALID, 3}, {10, literal::SKIP, literal::SKIP,
                                                                           literal::SKIP})
              .equals({{{0, 1}, {1, 10}}, {{0, 2}}, {{0, literal::INVALID}}, {{0, 3}}}));
}

TEST_CASE("combine keeps named TSB item validity for unmarked inputs",
          "[feature:operator][feature:validity][series:tsb][schema:named][validity:all-valid]"
          "[transition:update][transition:invalidation][transition:revalidation]") {
    const auto combine_values = [](wp<TS<i64>> count, wp<TS<double>> ratio) {
        const auto values = operators::combine[type<TSB<ConversionSeriesRecord>>]("ratio"_n = ratio,
                                                                                   "count"_n = count);
        CHECK(values.type().guarantee().value() == TimeSeriesGuarantee::ordinary);
        return values;
    };

    CHECK(hg::run_graph(combine_values, {7, 8, literal::INVALID, 9}, {2.5, literal::SKIP,
                                                                           literal::SKIP, literal::SKIP})
              .equals({{{"ratio", 2.5}, {"count", 7}}, {{"count", 8}}, {{"count", literal::INVALID}},
                       {{"count", 9}}}));
}

TEST_CASE("combine publishes initially partial TSL and TSB values from unmarked inputs",
          "[feature:operator][feature:validity][series:fixed-tsl][series:tsb][schema:named]"
          "[transition:first-tick][transition:update]") {
    const auto combine_tsl = [](wp<TS<i64>> count, wp<TS<i64>> ratio) {
        return operators::combine[type<TSL<TS<i64>, 2>>](count, ratio);
    };
    const auto combine_tsb = [](wp<TS<i64>> count, wp<TS<double>> ratio) {
        return operators::combine[type<TSB<ConversionSeriesRecord>>]("ratio"_n = ratio, "count"_n = count);
    };

    CHECK(hg::run_graph(combine_tsl, {literal::INVALID, 7}, {2, literal::SKIP})
              .equals({{{1, 2}}, {{0, 7}}}));
    CHECK(hg::run_graph(combine_tsb, {literal::INVALID, 7}, {2.5, literal::SKIP})
              .equals({{{"ratio", 2.5}}, {{"count", 7}}}));
}

TEST_CASE("combine publishes partial optional named TSB updates and item validity changes",
          "[feature:operator][feature:validity][series:tsb][schema:named][validity:optional]"
          "[transition:first-tick][transition:update][transition:invalidation][transition:revalidation]") {
    const auto combine_values = [](wp<TS<i64>> count, wp<TS<double>> ratio) {
        return operators::combine[type<TSB<ConversionSeriesRecord>>]("count"_n = opt(count),
                                                                      "ratio"_n = opt(ratio));
    };

    CHECK(hg::run_graph(combine_values,
                              {literal::INVALID, 7, literal::INVALID, literal::SKIP, 9},
                              {2.5, literal::SKIP, literal::SKIP, literal::INVALID, 3.5})
              .equals({{{"ratio", 2.5}}, {{"count", 7}}, {{"count", literal::INVALID}}, literal::INVALID,
                       {{"count", 9}, {"ratio", 3.5}}}));
}

TEST_CASE("combine forwards a free named TSB with a referenced field",
          "[feature:operator][feature:variadic-wiring][series:tsb][schema:named]"
          "[binding:reference-to-value]") {
    const auto sum = node([](In<TSB<ConversionSeriesRecord>> input) { return *input->count + *input->ratio; });
    const auto combine_values = [&](wp<TS<i64>> count, wp<TS<double>> ratio) {
        const auto values = bundle("count"_n = count.as<REF<TS<i64>>>(), "ratio"_n = ratio);
        const auto combined = operators::combine[type<TSB<ConversionSeriesRecord>>](kwargs(values));
        return sum(combined);
    };

    CHECK(hg::run_graph(combine_values, {7, 8}, {2.5, literal::SKIP}).equals<double>({9.5, 10.5}));
}

TEST_CASE("combine accepts a referenced free TSB against its resolved scalar Bundle schema",
          "[feature:operator][feature:reference][series:tsb][scalar:hierarchical][schema:named]"
          "[binding:reference-to-value][transition:update]") {
    const auto combine_selected = [](wp<TS<bool>> condition, wp<TS<i64>> left, wp<TS<i64>> right) {
        const auto selected = operators::if_then_else(condition, left, right);
        const auto values = bundle("count"_n = selected.as<REF<TS<i64>>>(),
                                   "ratio"_n = operators::const_(1.5));
        const auto combined =
            operators::combine[type<TS<Bundle<ConversionScalarRecord>>>](kwargs(values));
        return operators::getattr(combined, "count"_sym);
    };

    CHECK(hg::run_graph(combine_selected,
                        {true, true, false, false},
                        {1, 2, 3, 4},
                        {10, 20, 30, 40})
              .equals<i64>({1, 2, 30, 40}));
}

TEST_CASE("combine rejects explicit result guarantees stronger than its free collection",
          "[feature:operator][feature:wiring][series:fixed-tsl][series:tsb]"
          "[guarantee:deduplicated][guarantee:final][guarantee:const]") {
    const auto final_tsl = [](wp<TS<i64>> first, wp<TS<i64>> second) {
        return operators::combine[type<TSL<TS<i64>, 2, TimeSeriesGuarantee::final>>](first, second);
    };
    const auto const_tsb = [](wp<TS<i64>> count, wp<TS<double>> ratio) {
        return operators::combine[type<TSB<ConversionSeriesRecord, TimeSeriesGuarantee::const_>>](
            "count"_n = count, "ratio"_n = ratio);
    };
    const auto deduplicated_tsl = [](wp<TS<i64>> first, wp<TS<i64>> second) {
        return operators::combine[type<TSL<TS<i64, TimeSeriesGuarantee::deduplicated>, 2,
                                          TimeSeriesGuarantee::deduplicated>>](operators::dedup(first),
                                                                              operators::dedup(second));
    };

    CHECK_THROWS_AS(hg::run_graph(final_tsl, {1}, {2}), WiringError);
    CHECK_THROWS_AS(hg::run_graph(const_tsb, {1}, {2.0}), WiringError);
    CHECK_THROWS_AS(hg::run_graph(deduplicated_tsl, {1}, {2}), WiringError);
}

TEST_CASE("combine preserves partial optional TSL updates",
          "[feature:operator][feature:validity][series:fixed-tsl][scalar:integer][validity:optional]"
          "[transition:update][transition:invalidation]") {
    const auto combine_values = [](wp<TS<i64>> first, wp<TS<i64>> second) {
        return operators::combine[type<TSL<TS<i64>, 2>>](opt(first), opt(second));
    };

    CHECK(hg::run_graph(combine_values, {1, literal::INVALID, 3}, {10, literal::SKIP, literal::SKIP})
              .equals({{{0, 1}, {1, 10}}, {{0, literal::INVALID}}, {{0, 3}}}));
}

TEST_CASE("combine starts invalid when every TSL item is invalid",
          "[feature:operator][feature:validity][series:fixed-tsl][scalar:integer][validity:all-valid]"
          "[transition:first-tick]") {
    const auto combine_values = [](wp<TS<i64>> first, wp<TS<i64>> second) {
        return operators::combine[type<TSL<TS<i64>, 2>>](first, second);
    };

    CHECK(hg::run_graph(combine_values, {literal::INVALID, 2}, {literal::SKIP, 10})
              .equals({literal::SKIP, {{0, 2}, {1, 10}}}));
}

TEST_CASE("combine publishes an initially partial optional TSL",
          "[feature:operator][feature:validity][series:fixed-tsl][scalar:integer][validity:optional]"
          "[transition:first-tick][transition:update]") {
    const auto combine_values = [](wp<TS<i64>> first, wp<TS<i64>> second) {
        return operators::combine[type<TSL<TS<i64>, 2>>](opt(first), opt(second));
    };

    CHECK(hg::run_graph(combine_values, {literal::INVALID, 2}, {10, literal::SKIP})
              .equals({{{1, 10}}, {{0, 2}}}));
}

TEST_CASE("combine forwards a free TSL with a referenced item",
          "[feature:operator][feature:variadic-wiring][series:fixed-tsl][scalar:integer]"
          "[binding:reference-to-value]") {
    const auto combine_values = [](wp<TS<i64>> first, wp<TS<i64>> second) {
        const auto values = tsl(first.as<REF<TS<i64>>>(), second);
        const auto combined = operators::combine[type<TSL<TS<i64>, 2>>]("values"_n = values);
        return operators::sum_(combined);
    };

    CHECK(hg::run_graph(combine_values, {1, 2}, {10, literal::SKIP}).equals<i64>({11, 12}));
}

TEST_CASE("combine exposes partial items to all_valid consumers",
          "[feature:operator][feature:validity][validity:all-valid][series:fixed-tsl]"
          "[transition:first-tick][transition:update]") {
    const auto all_items_valid = [](wp<TS<i64>> first, wp<TS<i64>> second) {
        const auto values = operators::combine[type<TSL<TS<i64>, 2>>](opt(first), opt(second));
        return operators::all_valid(values);
    };

    CHECK(hg::run_graph(all_items_valid, {literal::INVALID, 2}, {10, literal::SKIP})
              .equals<bool>({false, true}));
}

TEST_CASE("combine gates TSL and TSB consumers that require all items valid",
          "[feature:operator][feature:validity][validity:all-valid][series:fixed-tsl][series:tsb]"
          "[transition:first-tick][transition:update]") {
    const auto sum_tsl = node([](In<TSL<TS<i64>, 2>, all_valid> values) { return *values[0] + *values[1]; });
    const auto sum_tsb = node([](In<TSB<ConversionSeriesRecord>, all_valid> values) {
        return *values->count + *values->ratio;
    });
    const auto combined_tsl = [&](wp<TS<i64>> count, wp<TS<i64>> ratio) {
        return sum_tsl(operators::combine[type<TSL<TS<i64>, 2>>](count, ratio));
    };
    const auto combined_tsb = [&](wp<TS<i64>> count, wp<TS<double>> ratio) {
        return sum_tsb(operators::combine[type<TSB<ConversionSeriesRecord>>]("count"_n = count,
                                                                                "ratio"_n = ratio));
    };

    CHECK(hg::run_graph(combined_tsl, {literal::INVALID, 2}, {10, literal::SKIP})
              .equals<i64>({std::nullopt, 12}));
    CHECK(hg::run_graph(combined_tsb, {literal::INVALID, 7}, {2.5, literal::SKIP})
              .equals<double>({std::nullopt, 9.5}));
}

TEST_CASE("combine preserves child guarantees under an ordinary collection root",
          "[feature:operator][feature:variadic-wiring][series:fixed-tsl]"
          "[guarantee:ordinary][guarantee:deduplicated][guarantee:final]") {
    testing::test_wiring([] {
        const auto final_source = node([](Out<TS<i64, TimeSeriesGuarantee::final>>) {});
        const auto final_values = operators::combine[type<TSL<TS<i64, TimeSeriesGuarantee::final>, 2>>](
            final_source(), final_source());
        const auto &final_type = type_cast<TimeSeriesListType>(final_values.type());
        CHECK(final_values.type().guarantee().value() == TimeSeriesGuarantee::ordinary);
        CHECK(final_type.item_type().guarantee().value() == TimeSeriesGuarantee::final);

        const auto deduplicated_source = node([](Out<TS<i64, TimeSeriesGuarantee::deduplicated>>) {});
        const auto deduplicated_values =
            operators::combine[type<TSL<TS<i64, TimeSeriesGuarantee::deduplicated>, 2>>](
                deduplicated_source(), deduplicated_source());
        const auto &deduplicated_type = type_cast<TimeSeriesListType>(deduplicated_values.type());
        CHECK(deduplicated_values.type().guarantee().value() == TimeSeriesGuarantee::ordinary);
        CHECK(deduplicated_type.item_type().guarantee().value() == TimeSeriesGuarantee::deduplicated);
    });
}

TEST_CASE("adapted variadic collection views preserve stronger source guarantees",
          "[feature:wiring][feature:variadic-wiring][series:fixed-tsl][series:tsb]"
          "[guarantee:ordinary][guarantee:final][representation:free]") {
    const auto final_list = node([](Out<TSL<TS<i64, TimeSeriesGuarantee::final>, 2, TimeSeriesGuarantee::final>>) {});
    const auto inspect_list = graph(
        "name"_n = "inspect_list",
        [](wp<TSL<TS<i64, TimeSeriesGuarantee::final>, 2, TimeSeriesGuarantee::final>, "values"_n, var_args> values) {
            const auto adapted = values.as<TSL<TS<i64>, 2>>();
            CHECK(&adapted.type() == &values.type());
            CHECK(adapted.type().guarantee().value() == TimeSeriesGuarantee::final);
            CHECK(adapted[0].type().guarantee().value() == TimeSeriesGuarantee::final);
        });

    const auto final_bundle =
        node([](Out<TSB<ConversionSeriesRecord, TimeSeriesGuarantee::final>>) {});
    const auto inspect_bundle = graph(
        "name"_n = "inspect_bundle",
        [](wp<TSB<ConversionSeriesRecord, TimeSeriesGuarantee::final>, "values"_n, var_kwargs> values) {
            const auto adapted = values.as<TSB<ConversionSeriesRecord>>();
            CHECK(&adapted.type() == &values.type());
            CHECK(adapted.type().guarantee().value() == TimeSeriesGuarantee::final);
            const auto &source_type = type_cast<TimeSeriesBundleType>(values.type());
            const auto count_index = source_type.find_item_index(util::symbol{"count"});
            REQUIRE(count_index);
            CHECK(&adapted->count.type() == &source_type.item_type(*count_index));
            CHECK(adapted->count.type().guarantee().value() == TimeSeriesGuarantee::final);
        });

    testing::test_wiring([&] { inspect_list("values"_n = final_list()); });
    testing::test_wiring([&] { inspect_bundle("values"_n = final_bundle()); });
}

TEST_CASE("combine reuses free TSL wiring and keeps item selection lazy",
          "[feature:operator][feature:variadic-wiring][series:fixed-tsl][representation:free]") {
    const auto source = node([](Out<TS<i64>>) {});
    auto wiring = GraphWiring{};
    const auto context = WiringContext{wiring};
    const auto values = operators::combine[type<TSL<TS<i64>, 2>>](source(), source()).as<TSL<TS<i64>, 2>>();

    (void)wiring.complete_pending_wiring(static_cast<WiringPoint>(values[0]));
    CHECK(wiring.nodes().size() == 1);
}

TEST_CASE("combine constructs an empty TSL from its requested item type",
          "[feature:operator][feature:variadic-wiring][series:fixed-tsl]") {
    testing::test_wiring([] {
        const auto empty = tsl(TS<i64>::type());
        const auto values = operators::combine[type<TSL<TS<i64>, 0>>]("values"_n = empty);
        const auto *list = type_cast<TimeSeriesListType>(&values.type());
        REQUIRE(list != nullptr);
        CHECK(list->item_count() == 0);
        CHECK(&list->item_type() == &TS<i64>::type());
    });
}

TEST_CASE("combine matches free bundle materialization for named TSB field selection",
          "[feature:operator][feature:variadic-wiring][series:tsb][schema:named][representation:free]") {
    const auto count_source = node([](Out<TS<i64>>) {});
    const auto ratio_source = node([](Out<TS<double>>) {});

    auto bundle_wiring = GraphWiring{};
    {
        const auto context = WiringContext{bundle_wiring};
        const auto values = bundle("count"_n = count_source(), "ratio"_n = ratio_source());
        (void)bundle_wiring.complete_pending_wiring(static_cast<WiringPoint>(operators::getattr(values, "count"_sym)));
    }

    auto wiring = GraphWiring{};
    {
        const auto context = WiringContext{wiring};
        const auto values = operators::combine[type<TSB<ConversionSeriesRecord>>]("count"_n = count_source(),
                                                                                    "ratio"_n = ratio_source())
                                .as<TSB<ConversionSeriesRecord>>();

        (void)wiring.complete_pending_wiring(static_cast<WiringPoint>(operators::getattr(values, "count"_sym)));
    }
    CHECK(bundle_wiring.nodes().size() == 2);
    CHECK(wiring.nodes().size() == bundle_wiring.nodes().size());
}

TEST_CASE("an adapted combined TSL supplies a nested reference consumer",
          "[feature:operator][feature:variadic-wiring][feature:nested-graph][feature:reference]"
          "[series:fixed-tsl][representation:free][binding:value-to-reference]") {
    const auto sum = node([](In<TSL<TS<i64>, 2>> values) { return *values[0] + *values[1]; });
    const auto inner = graph("name"_n = "inner", [&](wp<TSL<TS<i64>, 2>> values) { return sum(values); });
    const auto outer = [&](wp<TS<i64>> first, wp<TS<i64>> second, wp<TS<bool>> run) {
        const auto values = operators::combine[type<TSL<TS<i64>, 2>>](first, second).as<TSL<TS<i64>, 2>>();
        return nested(inner, run, values);
    };

    CHECK(hg::run_graph(outer, {1, 2, 3, 4}, {10, 20, 30, 40}, {true, true, false, true})
              .equals({11, 22, std::nullopt, 44}));
}

TEST_CASE("combine projects TSD columns with union keys and tracks removals and re-additions",
          "[feature:operator][feature:reference][series:tsd][series:tsb][shape:nested]"
          "[transition:addition][transition:removal]") {
    const auto tested = [&](wp<TSB<CombineColumnsInput>> columns) {
        return summarize_combine_columns(operators::combine(columns));
    };

    const auto actual = run_graph(
        tested,
        input<TSB<CombineColumnsInput>>({
            {{"left", {{1, 10}, {2, 20}, {4, literal::INVALID}}}, {"right", {{1, "a"}, {3, "ccc"}}}},
            {{"left", {{2, literal::REMOVE}}}, {"right", literal::SKIP}},
            {{"left", literal::SKIP}, {"right", {{2, "bb"}}}},
            {{"left", {{1, literal::REMOVE}}}, {"right", {{2, literal::REMOVE}}}},
            {{"left", {{4, literal::REMOVE}}}, {"right", {{1, literal::REMOVE}, {3, literal::REMOVE}}}},
        }));

    CHECK(actual.equals<i64>({444, 322, 426, 312, 0}));
}

TEST_CASE("combine preserves a row when one column removes a key and another adds it in the same cycle",
          "[feature:operator][feature:reference][series:tsd][series:tsb][transition:addition][transition:removal]") {
    const auto tested = [&](wp<TSB<CombineColumnsInput>> columns) {
        return summarize_combine_columns(operators::combine(columns));
    };

    const auto actual = run_graph(
        tested,
        input<TSB<CombineColumnsInput>>({
            {{"left", {{1, 10}}}, {"right", {}}},
            {{"left", {{1, literal::REMOVE}}}, {"right", {{1, "abc"}}}},
            {{"left", {{1, 20}}}, {"right", {{1, literal::REMOVE}}}},
        }));

    CHECK(actual.equals<i64>({111, 104, 121}));
}

TEST_CASE("combine reconciles invalid columns and the TSB root across invalidation and revalidation",
          "[feature:operator][feature:reference][feature:validity][series:tsd][series:tsb]"
          "[transition:invalidation][transition:revalidation]") {
    const auto tested = [&](wp<TSB<CombineColumnsInput>> columns) {
        return summarize_combine_columns(operators::combine(columns));
    };

    const auto actual = run_graph(
        tested,
        input<TSB<CombineColumnsInput>>({
            {{"left", {{1, 5}}}, {"right", {{1, "x"}}}},
            {{"left", {{1, literal::INVALID}}}, {"right", literal::SKIP}},
            {{"left", literal::SKIP}, {"right", literal::INVALID}},
            {{"left", literal::SKIP}, {"right", {{1, "abc"}}}},
            literal::INVALID,
            {{"left", {{2, 7}}}, {"right", {{2, "yz"}}}},
        }));

    CHECK(actual.equals<i64>({107, 102, 101, 104, -1, 111}));
}

TEST_CASE("combine preserves unchanged column references when another column changes",
          "[feature:operator][feature:reference][series:tsd][series:tsb]"
          "[transition:update][transition:removal]") {
    const auto observe_right = node([](In<TS<string>, optional> value) {
        return value.valid() ? std::string{*value} : std::string{"invalid"};
    });
    const auto tested = [&](wp<TSB<CombineColumnsInput>> columns) {
        const auto rows = operators::combine(columns).as<TSD<i64, TSB<CombineColumnsRow>>>();
        const auto row = rows[i64{1}].as<TSB<CombineColumnsRow>>();
        return observe_right(row->right);
    };

    const auto actual = run_graph(
        tested,
        input<TSB<CombineColumnsInput>>({
            {{"left", {{1, 10}}}, {"right", {{1, "one"}}}},
            {{"left", {{1, 11}}}, {"right", literal::SKIP}},
            {{"left", {{1, literal::REMOVE}}}, {"right", literal::SKIP}},
            {{"left", literal::SKIP}, {"right", {{1, "two"}}}},
        }));

    CHECK(actual.equals<string>({"one", std::nullopt, std::nullopt, "two"}));
}

TEST_CASE("combine weakens final and const column targets to ordinary row references",
          "[feature:operator][feature:reference][series:tsd][series:tsb]"
          "[guarantee:final][guarantee:const]") {
    const auto final_values = node([](Out<TSD<i64, TS<i64, TimeSeriesGuarantee::final>>>) {});
    const auto const_values = node([](Out<TSD<i64, TS<i64, TimeSeriesGuarantee::const_>>>) {});
    const auto inspect = [](const auto &values) {
        const auto columns = bundle("values"_n = values);
        const auto rows = operators::combine(columns);
        const auto &dictionary = type_cast<TimeSeriesDictionaryType>(rows.type().dereferenced_type());
        const auto &row = type_cast<TimeSeriesBundleType>(dictionary.value_type().dereferenced_type());
        CHECK(row.item_type(0).guarantee().value() == TimeSeriesGuarantee::ordinary);
    };

    testing::test_wiring([&] {
        inspect(final_values());
        inspect(const_values());
    });
}

TEST_CASE("combine rejects non-dictionary fields and columns with different key types",
          "[feature:operator][feature:wiring][series:tsd][series:tsb]") {
    const auto non_dictionary = node([](Out<TSB<CombineNonDictionaryInput>>) {});
    const auto mismatched_keys = node([](Out<TSB<CombineMismatchedKeyInput>>) {});

    testing::test_wiring([&] {
        CHECK_THROWS_AS(operators::combine(non_dictionary()), WiringError);
        CHECK_THROWS_AS(operators::combine(mismatched_keys()), WiringError);
    });
}

TEST_CASE("combine switches dictionary references through an invalid source",
          "[feature:operator][feature:reference][feature:validity][feature:switch]"
          "[series:tsd][series:tsb][transition:invalidation][transition:revalidation]") {
    const auto tested = [&](wp<TS<bool>> select_first, wp<TSD<i64, TS<i64>>> first,
                            wp<TSD<i64, TS<i64>>> second) {
        const auto selected = operators::if_then_else(select_first, first, second);
        return summarize_single_column(operators::combine(bundle("values"_n = selected)));
    };

    const auto actual = run_graph(
        tested, input<TS<bool>>({true, false, true, true, false}),
        input<TSD<i64, TS<i64>>>({literal::INVALID, literal::SKIP, literal::SKIP, {{2, 30}}, literal::SKIP}),
        input<TSD<i64, TS<i64>>>({{{1, 20}}, {{2, 30}}, literal::SKIP, literal::SKIP, {{2, 22}}}));

    CHECK(actual.equals<i64>({-1, 253, -1, 132, 245}));
}

TEST_CASE("combine forwards nested column targets without evaluating on target updates",
          "[feature:operator][feature:reference][feature:profiling][series:tsd][series:tsb]"
          "[shape:nested][transition:update]") {
    auto observations = std::vector<i64>{};
    const auto read_nested = node([&](In<TSB<CombineNestedValue>, optional> original,
                                      In<TSB<CombineNestedValue>, optional> value) {
        if (!original.valid() || !value.valid()) {
            observations.push_back(-1);
            return;
        }
        const auto shares_scalar_storage =
            original->count.input_data().data() == value->count.input_data().data() &&
            original->label.input_data().data() == value->label.input_data().data();
        observations.push_back((shares_scalar_storage ? i64{1000} : i64{}) + *value->count +
                               static_cast<i64>(value->label.value_view().value().size()));
    });
    const auto tested = [&](wp<TSB<CombineColumnsInput>> columns) {
        const auto rows = operators::combine(columns).as<TSD<i64, TSB<CombineColumnsRow>>>();
        const auto row = rows[i64{1}].as<TSB<CombineColumnsRow>>();
        const auto original = columns->nested[i64{1}].as<TSB<CombineNestedValue>>();
        read_nested(original, row->nested);
    };

    auto profiler = EvaluationProfiler{};
    run_graph(
        tested, GraphRunOptions{.recorder = profiler.recorder(), .capture_output = false},
        input<TSB<CombineColumnsInput>>({
            {{"left", literal::SKIP}, {"right", literal::SKIP},
             {"nested", {{1, {{"count", 4}, {"label", "a"}}}}}},
            {{"left", literal::SKIP}, {"right", literal::SKIP},
             {"nested", {{1, {{"count", 5}, {"label", literal::SKIP}}}}}},
            {{"left", literal::SKIP}, {"right", literal::SKIP},
             {"nested", {{1, {{"count", literal::SKIP}, {"label", "bb"}}}}}},
        }));

    CHECK(observations == std::vector<i64>{1005, 1006, 1007});
    const auto root = profiler.root_graph_id();
    REQUIRE(root);
    const auto *profiled_graph = profiler.graph(*root);
    REQUIRE(profiled_graph);
    CHECK(profiled_graph->node_count > 0);
    const auto profile_time = profiled_graph->last_updated;
    REQUIRE(profile_time);

    auto combine_index = std::size_t{};
    testing::test_wiring([&] {
        const auto source = node([](Out<TSB<CombineColumnsInput>>) {});
        tested(source());
        auto &wiring = WiringContext::current().wiring();
        wiring.finalize();
        const auto compiled = CompiledGraph{wiring};
        CHECK(compiled.node_count() == profiled_graph->node_count);
        const auto nodes = wiring.nodes();
        const auto combine = std::ranges::find_if(nodes, [](const auto &node) {
            return node.signature().name.text() == "combine_columns_impl";
        });
        REQUIRE(combine != nodes.end());
        combine_index = compiled.node_count();
        for (auto index = std::size_t{}; index < compiled.node_count(); ++index) {
            const auto &path = compiled.wiring_path(index);
            if (path.text() == combine->path().text()) {
                combine_index = index;
                break;
            }
        }
        REQUIRE(combine_index < compiled.node_count());
    });

    profiler.advance_to(*profile_time + std::chrono::minutes{1});
    REQUIRE(profiler.node_period(*root, static_cast<std::uint32_t>(combine_index), *profile_time));
    CHECK(profiler.node_period(*root, static_cast<std::uint32_t>(combine_index), *profile_time)->evaluations == 1);
}
