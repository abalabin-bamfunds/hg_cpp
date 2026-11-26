#include <hg/library.hpp>
#include <hg/literal/value.hpp>
#include <hg/run_graph.hpp>
#include <hg/scalar/bundle/scalar.hpp>
#include <hg/scalar/bundle/value.hpp>
#include <hg/testing/test_wiring.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <array>

using namespace hg;
using namespace hg::literals;

namespace {

template <template <typename, auto...> typename Field> struct CopyWithRecord {
    Field<i64> count;
    Field<double, optional> ratio;
};

template <template <typename, auto...> typename Field>
struct CopyWithDerivedRecord : schema_extends<CopyWithRecord, Field> {
    Field<bool> extra;
};

template <template <typename, auto...> typename Field> struct CopyWithSeriesRecord {
    Field<TS<i64>> count;
    Field<TS<double>> ratio;
};

template <template <typename, auto...> typename Field> struct CopyWithNameCollisionRecord {
    Field<TS<i64>> value;
    Field<TS<i64>> source;
};

template <template <typename, auto...> typename Field> struct CopyWithListRecord {
    Field<List<i64>> values;
};

struct NativeRecord {
    i64 count;
    double ratio;
};

} // namespace

TEST_CASE("copy_with copies a scalar Bundle and preserves source updates and validity",
          "[feature:operator][scalar:hierarchical][series:value][transition:update]"
          "[transition:invalidation][transition:revalidation]") {
    const auto graph = [](wp<TS<Bundle<CopyWithRecord>>> value) {
        const auto copied = operators::copy_with(value, "count"_n = i64{9});
        const auto compare = node([](In<TS<Bundle<CopyWithRecord>>> original,
                                     In<TS<Bundle<CopyWithRecord>>> changed) {
            const auto original_value = original.value_view();
            const auto changed_value = changed.value_view();
            return scalar_cast<i64>(original_value[0]).value() * 100 +
                   scalar_cast<i64>(changed_value[0]).value();
        });
        return compare(value, copied);
    };

    const auto source = input<TS<Bundle<CopyWithRecord>>>(
        {{{"count", 1}, {"ratio", 1.5}}, literal::INVALID, {{"count", 3}, {"ratio", 3.5}}});
    CHECK(run_graph(graph, source).equals<i64>({109, std::nullopt, 309}));
}

TEST_CASE("copy_with preserves derived scalar Bundle fields through an updating reference",
          "[feature:operator][feature:reference][scalar:hierarchical][schema:named]"
          "[transition:update]") {
    auto memory = allocator{};
    const auto derived = bundle<CopyWithDerivedRecord>(memory, i64{7}, 2.5, true);
    const auto derived_view = derived.view();
    const auto base = Scalar<Bundle<CopyWithRecord>>::from(derived_view);
    const auto publish = node([](In<TS<i64>>, Scalar<Bundle<CopyWithRecord>> value,
                                 Out<TS<Bundle<CopyWithRecord>>> output) { output.set(value); });
    const auto inspect = node([](In<TS<Bundle<CopyWithRecord>>> original,
                                 In<TS<Bundle<CopyWithRecord>>> changed, In<TS<i64>> replacement) {
        const auto original_value = scalar_cast<Bundle<CopyWithRecord>>(original.value_view());
        const auto changed_value = scalar_cast<Bundle<CopyWithRecord>>(changed.value_view());
        const auto derived_value = scalar_cast<Bundle<CopyWithDerivedRecord>>(changed.value_view());
        return scalar_cast<i64>(original_value[0]).value() == 7 &&
               scalar_cast<i64>(changed_value[0]).value() == *replacement &&
               scalar_cast<bool>(derived_value[2]).value();
    });
    const auto graph = [&](wp<TS<i64>> replacement) {
        const auto source = publish(replacement, base);
        const auto reference = source.as<REF<TS<Bundle<CopyWithRecord>>>>();
        const auto changed = operators::copy_with(reference, "count"_n = replacement);
        return inspect(source, changed, replacement);
    };

    CHECK(run_graph(graph, input<TS<i64>>({1, 2, 3})).equals<bool>({true, true, true}));
}

TEST_CASE("copy_with retains absent optional Bundle fields",
          "[feature:operator][scalar:hierarchical][validity:optional]") {
    auto memory = allocator{};
    const auto source_value = bundle<CopyWithRecord>(memory, "count"_n = i64{7});
    const auto source_view = source_value.view();
    const auto source_scalar = Scalar<Bundle<CopyWithRecord>>::from(source_view);
    const auto publish = node([](In<TS<i64>>, Scalar<Bundle<CopyWithRecord>> value,
                                 Out<TS<Bundle<CopyWithRecord>>> output) { output.set(value); });
    const auto inspect = node([](In<TS<Bundle<CopyWithRecord>>> original,
                                 In<TS<Bundle<CopyWithRecord>>> changed) {
        const auto original_value = original.value_view();
        const auto changed_value = changed.value_view();
        return !original_value.present(1) && !changed_value.present(1);
    });
    const auto graph = [&](wp<TS<i64>> replacement) {
        const auto source = publish(replacement, source_scalar);
        const auto changed = operators::copy_with(source, "count"_n = replacement);
        return inspect(source, changed);
    };

    CHECK(run_graph(graph, input<TS<i64>>({1, 2})).equals<bool>({true, true}));
}

TEST_CASE("copy_with selects only replaced fields from a TSB",
          "[feature:operator][series:tsb][transition:update]") {
    const auto graph = [](wp<TS<i64>> count, wp<TS<double>> ratio, wp<TS<i64>> replacement) {
        const auto source = operators::combine[type<TSB<CopyWithSeriesRecord>>](
            "count"_n = count, "ratio"_n = ratio);
        const auto changed = operators::copy_with(source, "count"_n = replacement);
        return node([](In<TSB<CopyWithSeriesRecord>> updated) {
            return *updated->count + *updated->ratio;
        })(changed);
    };

    CHECK(run_graph(graph, input<TS<i64>>({1, 2, literal::SKIP}),
                    input<TS<double>>({0.5, literal::SKIP, 1.0}),
                    input<TS<i64>>({9, literal::SKIP, literal::SKIP}))
              .equals<double>({9.5, std::nullopt, 10.0}));
}

TEST_CASE("copy_with accepts a literal for a native Bundle list field",
          "[feature:operator][scalar:hierarchical][scalar:list][feature:wiring]") {
    auto memory = allocator{};
    const auto original_values = ScalarValue<List<i64>>{std::array<i64, 2>{8, 9}, memory};
    const auto original = bundle<CopyWithListRecord>(memory, original_values.view());
    const auto original_view = original.view();
    const auto source = Scalar<Bundle<CopyWithListRecord>>::from(original_view);

    const auto graph = [&] {
        const auto changed = operators::copy_with(operators::const_(source),
                                                  "values"_n = Literal{i64{1}, i64{2}});
        return node([](In<TS<Bundle<CopyWithListRecord>>> value) {
            const auto values = scalar_cast<List<i64>>(value.value_view()[0]);
            return values[0].value() + values[1].value();
        })(changed);
    };

    CHECK(run_graph(graph).equals<i64>({3}));
}

TEST_CASE("copy_with accepts replacement names matching the public alias and implementation parameter",
          "[feature:operator][series:tsb][schema:named][validity:optional]") {
    const auto graph = [](wp<TS<i64>> value, wp<TS<i64>> source, wp<TS<i64>> replacement) {
        const auto original = operators::combine[type<TSB<CopyWithNameCollisionRecord>>](
            "value"_n = value, "source"_n = source);
        const auto changed_value = operators::copy_with(original, "value"_n = replacement);
        const auto changed_source = operators::copy_with(original, "source"_n = replacement);
        const auto inspect = node([](In<TSB<CopyWithNameCollisionRecord>> original,
                                     In<TSB<CopyWithNameCollisionRecord>> changed_value,
                                     In<TSB<CopyWithNameCollisionRecord>> changed_source) {
            return *original->value + *original->source * 10 + *changed_value->value * 100 +
                   *changed_value->source * 1000 + *changed_source->value * 10000 +
                   *changed_source->source * 100000;
        });
        return inspect(original, changed_value, changed_source);
    };

    CHECK(run_graph(graph, input<TS<i64>>({1}), input<TS<i64>>({2}), input<TS<i64>>({3})).equals<i64>({312321}));
}

TEST_CASE("copy_with copies native compound values without changing the source",
          "[feature:operator][scalar:compound][series:value][transition:update]"
          "[transition:invalidation][transition:revalidation]") {
    const auto graph = [](wp<TS<NativeRecord>> value, wp<TS<i64>> replacement) {
        const auto changed = operators::copy_with(value, "count"_n = replacement);
        const auto inspect = node([](In<TS<NativeRecord>> original, In<TS<NativeRecord>> updated) {
            const auto original_view = original.value_view();
            const auto updated_view = updated.value_view();
            const auto original_value = Scalar<STRUCT>::from(original_view);
            const auto updated_value = Scalar<STRUCT>::from(updated_view);
            return scalar_cast<i64>(original_value[0]).value() * 100 +
                   scalar_cast<i64>(updated_value[0]).value();
        });
        return inspect(value, changed);
    };

    const auto first = ScalarValue<NativeRecord>{NativeRecord{1, 1.5}};
    const auto last = ScalarValue<NativeRecord>{NativeRecord{3, 3.5}};
    CHECK(run_graph(graph, std::initializer_list<literal::TimeSeriesLiteral>{first, literal::INVALID, last},
                    {9, 9, 9})
              .equals<i64>({109, std::nullopt, 309}));
}

TEST_CASE("copy_with validates native compound replacements against declared fields",
          "[feature:operator][scalar:compound][feature:wiring]") {
    const auto value = node([](Out<TS<NativeRecord>>) {});
    const auto wrong_type = node([](Out<TS<string>>) {});

    CHECK_THROWS_WITH(testing::test_wiring([&] {
                          (void)operators::copy_with(value(), "count"_n = wrong_type());
                      }),
                      Catch::Matchers::ContainsSubstring("expected TS<i64>, supplied TS<string>"));
    CHECK_THROWS_AS(testing::test_wiring([&] {
                        (void)operators::copy_with(value(), "missing"_n = node([](Out<TS<i64>>) {})());
                    }),
                    WiringError);
}

TEST_CASE("copy_with replacement invalidation and revalidation follow the replacement time series",
          "[feature:operator][scalar:compound][transition:invalidation][transition:revalidation]") {
    const auto graph = [](wp<TS<NativeRecord>> value, wp<TS<i64>> replacement) {
        const auto updated = operators::copy_with(value, "count"_n = replacement);
        return node([](In<TS<NativeRecord>>, In<TS<NativeRecord>, optional> updated) {
            if (!updated.valid()) {
                return i64{-1};
            }
            const auto view = updated.value_view();
            const auto updated_value = Scalar<STRUCT>::from(view);
            return scalar_cast<i64>(updated_value[0]).value();
        })(value, updated);
    };

    const auto value = ScalarValue<NativeRecord>{NativeRecord{1, 1.5}};
    CHECK(run_graph(graph,
                    std::initializer_list<literal::TimeSeriesLiteral>{value, value, value},
                    {i64{9}, literal::INVALID, i64{7}})
              .equals<i64>({9, -1, 7}));
}

TEST_CASE("copy_with preserves the weakest guarantee from reference inputs",
          "[feature:operator][scalar:compound][feature:reference][guarantee:const]"
          "[guarantee:final][guarantee:deduplicated][guarantee:ordinary]") {
    const auto const_value = node([](Out<TS<NativeRecord, TimeSeriesGuarantee::const_>>) {});
    const auto const_replacement = node([](Out<TS<i64, TimeSeriesGuarantee::const_>>) {});
    const auto final_value = node([](Out<TS<NativeRecord, TimeSeriesGuarantee::final>>) {});
    const auto final_replacement = node([](Out<TS<i64, TimeSeriesGuarantee::final>>) {});
    const auto deduplicated_value = node([](Out<TS<NativeRecord, TimeSeriesGuarantee::deduplicated>>) {});
    const auto deduplicated_replacement = node([](Out<TS<i64, TimeSeriesGuarantee::deduplicated>>) {});
    const auto ordinary_replacement = node([](Out<TS<i64>>) {});

    testing::test_wiring([&] {
        const auto const_output = operators::copy_with(const_value(), "count"_n = const_replacement());
        const auto final_source = final_value();
        const auto final_reference = final_source.as<REF<TS<NativeRecord, TimeSeriesGuarantee::final>>>();
        const auto final_output = operators::copy_with(final_reference, "count"_n = final_replacement());
        const auto deduplicated_output =
            operators::copy_with(deduplicated_value(), "count"_n = deduplicated_replacement());
        const auto ordinary_output =
            operators::copy_with(deduplicated_value(), "count"_n = ordinary_replacement());

        CHECK(&const_output.type() == &TS<NativeRecord, TimeSeriesGuarantee::const_>::type());
        CHECK(&final_output.type() == &TS<NativeRecord, TimeSeriesGuarantee::final>::type());
        CHECK(&deduplicated_output.type() == &TS<NativeRecord, TimeSeriesGuarantee::deduplicated>::type());
        CHECK(&ordinary_output.type() == &TS<NativeRecord>::type());
    });
}

TEST_CASE("copy_with without replacements returns the original wiring point",
          "[feature:operator][scalar:compound][feature:wiring]") {
    const auto value = node([](Out<TS<NativeRecord>>) {});

    testing::test_wiring([&] {
        const auto source = value();
        const auto copied = operators::copy_with(source);

        CHECK(static_cast<WiringPoint>(copied).record() == static_cast<WiringPoint>(source).record());
    });
}
