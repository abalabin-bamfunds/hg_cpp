#include <hg/graph.hpp>
#include <hg/node.hpp>
#include <hg/run_graph.hpp>
#include <hg/scalar/tuple/scalar.hpp>
#include <hg/scalar/value.hpp>
#include <hg/time_series/tsd/tsd_type.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>

using namespace hg;

TEST_CASE("a generic tuple-keyed dictionary output accepts literals and erased lookup",
          "[evaluation][tsd][feature:node-api][series:tsd][scalar:tuple]"
          "[transition:addition][transition:removal]") {
    using KEY = ScalarVariable<"OUTPUT_KEY", Hashable>;
    using KEY1 = ScalarVariable<"OUTPUT_KEY1", Hashable>;

    const auto inspect = node([](In<TSD<Tuple<KEY, KEY1>, TS<i64>>>,
                                 Out<TSD<Tuple<KEY, KEY1>, TS<i64>>> output) {
        const auto typed_key = ScalarValue<Tuple<i64, string>>::from_literal({1, "one"});
        const auto erased_key = ScalarValue<>{typed_key.view()};

        CHECK_FALSE(output.valid());
        CHECK(output.size() == 0);
        CHECK(output.empty());
        CHECK_FALSE(output.contains({1, "one"}));

        output.clear();
        CHECK(output.size() == 0);
        CHECK(output.empty());
        CHECK_FALSE(output.contains({1, "one"}));

        output[{1, "one"}].set(42);

        CHECK(output.size() == 1);
        CHECK_FALSE(output.empty());
        CHECK(output.contains({1, "one"}));
        CHECK(output.contains(erased_key.view()));
        CHECK(output.erase({1, "one"}));
        CHECK(output.empty());
    });

    const auto graph = [&](wp<TSD<Tuple<i64, string>, TS<i64>>> input) { return inspect(input); };
    hg::run_graph(graph, {{{7, "seven"}, 70}});
}

namespace {

struct recursive_dictionary_source_definition {
    static constexpr bool uses_timed_scheduling = true;

    State<int> step;
    Out<TSD<i64, TSD<i64, TS<i64>>>> output;

    void start(EvaluationContext *context) const {
        output[1][10].set(10);
        output[2][20].set(20);
        context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
    }

    void evaluate(EvaluationContext *context) const {
        switch (*step) {
        case 0: output[1][10].set(11); break;
        case 1: output[1][11].set(100); break;
        case 2: output[3][30].set(30); break;
        case 3:
            output.erase(1);
            output.erase(3);
            break;
        case 4: output[1][12].set(12); break;
        case 5: output[1][12].set(13); break;
        case 6: output[2][20].set(22); break;
        case 7: output[2][20].set(23); break;
        case 8: output[1][12].set(14); break;
        default: return;
        }

        ++*step;
        if (*step < 9) {
            context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
        }
    }
};

template <template <typename, auto...> typename Field> struct NestedLifecycleBundle {
    Field<TS<i64>> adapted;
    Field<TS<i64>> native;
};

} // namespace

TEST_CASE("recursive TSD adaptation routes nested changes and survives item retirement",
          "[evaluation][tsd][reference][feature:reference][series:tsd][scalar:integer]"
          "[binding:value-to-reference][binding:reference-to-value][transition:update]"
          "[transition:addition][transition:removal][transition:resurrection]") {
    const auto source = node<recursive_dictionary_source_definition>();
    const auto materialize = node([](In<TSD<i64, TSD<i64, REF<TS<i64>>>>> input,
                                     Out<TSD<i64, TSD<i64, REF<TS<i64>>>>> output) {
        output.copy_tick(input);
    });
    const auto sum = node([](In<TSD<i64, TSD<i64, TS<i64>>>, optional> input, Out<TS<i64>> output) {
        if (!input.valid()) {
            output.set(-1);
            return;
        }

        auto total = i64{};
        input.for_each_value([&](const auto &inner) {
            inner.for_each_value([&](const auto &value) { total += *value; });
        });
        output.set(total);
    });
    const auto combine = node([](In<TS<i64>> adapted, In<TS<i64>> native,
                                 Out<TSB<NestedLifecycleBundle>> output) {
        output->adapted.set(*adapted);
        output->native.set(*native);
    });
    const auto compare = node([](In<TSB<NestedLifecycleBundle>> values) {
        return *values->adapted == *values->native;
    });

    const auto graph = [&] {
        const auto values = source();
        const auto adapted_values = materialize(values);
        return compare(combine(sum(adapted_values), sum(values)));
    };

    const auto actual = hg::run_graph(graph);
    CHECK(actual.size() == 10);
    CHECK(actual.equals({true, true, true, true, true, true, true, true, true, true}));
}

namespace {

template <template <typename, auto...> typename Field> struct DictionaryValueBundle {
    Field<TS<i64>> value;
};

} // namespace

TEST_CASE("recursive TSD adaptation supports three dictionary levels and fixed-list children",
          "[evaluation][tsd][reference][feature:reference][series:tsd][series:fixed-tsl]"
          "[series:tsb][scalar:integer][binding:value-to-reference]"
          "[binding:reference-to-value][shape:nested]") {
    const auto read_three_levels = node([](In<TSD<i64, TSD<i64, TSD<i64, TS<i64>>>>> input) {
        return *input[1][2][3];
    });
    const auto three_level_reference = node([](In<REF<TSD<i64, TSD<i64, TSD<i64, REF<TS<i64>>>>>>> input,
                                               Out<REF<TSD<i64, TSD<i64, TSD<i64, REF<TS<i64>>>>>>> output) {
        output.copy(input);
    });
    const auto read_fixed_list = node([](In<TSD<i64, TSL<TS<i64>, 1>>> input) { return *input[1][0]; });
    const auto fixed_list_reference =
        node([](In<REF<TSD<i64, TSL<REF<TS<i64>>, 1>>>> input,
                Out<REF<TSD<i64, TSL<REF<TS<i64>>, 1>>>> output) { output.copy(input); });
    const auto read_bundle = node([](In<TSD<i64, TSB<DictionaryValueBundle>>> input) {
        return *input[1]->value;
    });
    const auto bundle_reference =
        node([](In<REF<TSD<i64, TSB<DictionaryValueBundle>>>> input,
                Out<REF<TSD<i64, TSB<DictionaryValueBundle>>>> output) { output.copy(input); });

    const auto three_level_graph = [&](wp<TSD<i64, TSD<i64, TSD<i64, TS<i64>>>>> input) {
        return read_three_levels(three_level_reference(input));
    };
    const auto fixed_list_graph = [&](wp<TSD<i64, TSL<TS<i64>, 1>>> input) {
        return read_fixed_list(fixed_list_reference(input));
    };
    const auto bundle_graph = [&](wp<TSD<i64, TSB<DictionaryValueBundle>>> input) {
        return read_bundle(bundle_reference(input));
    };

    CHECK(hg::run_graph(three_level_graph, {{{1, {{2, {{3, 42}}}}}}}).equals({42}));
    CHECK(hg::run_graph(fixed_list_graph, {{{1, {{0, 8}}}}}).equals({8}));
    CHECK(hg::run_graph(bundle_graph, {{{1, {{"value", 7}}}}}).equals({7}));
}
