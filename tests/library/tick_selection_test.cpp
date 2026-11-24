#include <hg/graph.hpp>
#include <hg/evaluation_profiler.hpp>
#include <hg/mesh.hpp>
#include <hg/service.hpp>
#include <hg/service_catalogue.hpp>
#include <hg/graph/details/nested.hpp>
#include <hg/graph/details/nested_graph_execution.hpp>
#include <hg/graph/graph_wiring.hpp>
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
#include <memory>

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

TEST_CASE("take defaults to the first valid tick",
          "[feature:operator][series:value][transition:update][transition:invalidation]") {
    const auto take_first = hg::graph([](wp<TS<i64>> value) { return operators::take(value).as<TS<i64>>(); });

    CHECK(hg::run_graph(take_first, {literal::SKIP, literal::SKIP, 1, 2, 3})
              .equals({literal::SKIP, literal::SKIP, 1, literal::SKIP, literal::SKIP}));
    CHECK(hg::run_graph(take_first, {literal::INVALID, literal::SKIP, 1, literal::INVALID, 2})
              .equals({literal::SKIP, literal::SKIP, 1, literal::SKIP, literal::SKIP}));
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

TEST_CASE("until_true accepts a node predicate and its source",
          "[feature:operator][feature:graph-argument][series:value][shape:single-node]") {
    const auto predicate = node([](In<TS<i64>> value, Out<TS<bool>> output) {
        output.set(value.value() > 2);
    });
    const auto select = [&](wp<TS<i64>> value) { return operators::until_true(predicate, value).as<TS<bool>>(); };

    CHECK(hg::run_graph(select, {1, 2, 3, 4}).equals<bool>({false, false, true, std::nullopt}));
}

TEST_CASE("until_true accepts a direct scalar predicate lambda",
          "[feature:operator][feature:graph-argument][series:value][shape:single-node]") {
    const auto select = [](wp<TS<i64>> value) {
        return operators::until_true([](i64 item) { return item > 2; }, value).as<TS<bool>>();
    };

    CHECK(hg::run_graph(select, {1, 2, 3, 4}).equals<bool>({false, false, true, std::nullopt}));
}

TEST_CASE("until_true accepts a direct multi-node predicate lambda",
          "[feature:operator][feature:graph-argument][series:value][shape:chain]") {
    const auto select = [](wp<TS<i64>> value) {
        return operators::until_true(
                   [](wp<TS<i64>> input) { return operators::gt(operators::add(input, i64{1}), i64{3}); }, value)
            .as<TS<bool>>();
    };

    CHECK(hg::run_graph(select, {1, 2, 3, 4}).equals<bool>({false, false, true, std::nullopt}));
}

TEST_CASE("until_true retains a direct predicate lambda capture through evaluation",
          "[feature:operator][feature:graph-argument][series:value][shape:single-node]") {
    auto threshold_lifetime = std::weak_ptr<const i64>{};
    const auto select = [&](wp<TS<i64>> value) {
        const auto threshold = std::make_shared<const i64>(2);
        threshold_lifetime = threshold;
        return operators::until_true([threshold](i64 item) { return item > *threshold; }, value).as<TS<bool>>();
    };

    CHECK(hg::run_graph(select, {1, 2, 3, 4}).equals<bool>({false, false, true, std::nullopt}));
    CHECK(threshold_lifetime.expired());
}

TEST_CASE("until_true forwards named arguments using the callable parameter names",
          "[feature:operator][feature:graph-argument][feature:wiring][series:value]") {
    const auto select_predicate_first = [](wp<TS<i64>> value) {
        return operators::until_true("condition"_n = node({"value"_n}, [](i64 item) { return item > 2; }),
                                     "value"_n = value)
            .as<TS<bool>>();
    };
    const auto select_value_first = [](wp<TS<i64>> value) {
        return operators::until_true("value"_n = value,
                                     "condition"_n = node({"value"_n}, [](i64 item) { return item > 2; }))
            .as<TS<bool>>();
    };

    CHECK(hg::run_graph(select_predicate_first, {1, 2, 3, 4}).equals<bool>({false, false, true, std::nullopt}));
    CHECK(hg::run_graph(select_value_first, {1, 2, 3, 4}).equals<bool>({false, false, true, std::nullopt}));
}

TEST_CASE("predicate operators reject direct lambdas with non-Boolean outputs",
          "[feature:operator][feature:graph-argument][feature:wiring]") {
    const auto wrong_node_result = [](i64 value) { return value; };
    const auto wrong_graph_result = [](wp<TS<i64>> value) { return value; };
    const auto wire = [](const auto &predicate) {
        return hg::testing::test_wiring([&] {
            const auto value = operators::const_(i64{1});
            (void)operators::until_true(predicate, value);
        });
    };

    CHECK_THROWS(wire(wrong_node_result));
    CHECK_THROWS(wire(wrong_graph_result));
}

TEST_CASE("until_true accepts an identity predicate graph",
          "[feature:operator][feature:graph-argument][series:value]") {
    const auto predicate = graph([](wp<TS<bool>> value) { return value; });
    const auto select = [&](wp<TS<bool>> value) { return operators::until_true(predicate, value).as<TS<bool>>(); };

    CHECK(hg::run_graph(select, {false, false, true, false})
              .equals<bool>({false, false, true, std::nullopt}));
}

TEST_CASE("until_true accepts a multi-node predicate graph",
          "[feature:operator][feature:graph-argument][series:value][shape:chain]") {
    const auto predicate = graph([](wp<TS<i64>> value) {
        return operators::gt(operators::add(value, i64{1}), i64{3});
    });
    const auto select = [&](wp<TS<i64>> value) { return operators::until_true(predicate, value).as<TS<bool>>(); };

    CHECK(hg::run_graph(select, {1, 2, 3, 4}).equals<bool>({false, false, true, std::nullopt}));
}

TEST_CASE("until_true preserves predicate state retained in its output",
          "[feature:operator][feature:graph-argument][feature:lifecycle][series:value][shape:nested]") {
    const auto predicate = graph([](wp<TS<i64>> value) { return operators::gt(operators::count(value), 2); });
    const auto select = [&](wp<TS<i64>> value) { return operators::until_true(predicate, value).as<TS<bool>>(); };

    CHECK(hg::run_graph(select, {10, 10, 10, 10}).equals<bool>({false, false, true, std::nullopt}));
}

TEST_CASE("until_true follows a predicate graph that returns a Boolean reference",
          "[feature:operator][feature:graph-argument][series:reference][transition:update]") {
    const auto predicate = graph([](wp<TS<i64>> value) {
        return operators::if_then_else(operators::gt(value, 2), operators::const_(true), operators::const_(false));
    });
    const auto select = [&](wp<TS<i64>> value) { return operators::until_true(predicate, value).as<TS<bool>>(); };

    const auto actual = hg::run_graph(select, {1, 2, 3, 4});
    CHECK(actual.equals<bool>({false, std::nullopt, true, std::nullopt}));
}

namespace {

struct retained_predicate_counter {
    In<TS<i64>> value;
    State<i64> count;
    Out<TS<bool>> output;

    void start() const {
        ++start_count;
        *count = 0;
    }

    void evaluate() const {
        ++evaluation_count;
        const auto next = *count + 1;
        *count = next;
        output.set(next > 3);
    }

    void stop() const noexcept { ++stop_count; }

    inline static std::size_t start_count{};
    inline static std::size_t evaluation_count{};
    inline static std::size_t stop_count{};
};

} // namespace

TEST_CASE("until_true keeps the state of a nested predicate across invalidation",
          "[feature:operator][feature:graph-argument][feature:nested-graph][transition:invalidation]"
          "[transition:revalidation]") {
    const auto predicate = node<retained_predicate_counter>();
    const auto select = [&](wp<TS<i64>> value) { return operators::until_true(predicate, value).as<TS<bool>>(); };
    retained_predicate_counter::start_count = 0;
    retained_predicate_counter::evaluation_count = 0;
    retained_predicate_counter::stop_count = 0;

    const auto actual = hg::run_graph(select, {10, 10, literal::INVALID, 10, 10, 10});
    CHECK(actual.equals<bool>({false, false, std::nullopt, false, true, std::nullopt}));
    CHECK(retained_predicate_counter::start_count == 1);
    CHECK(retained_predicate_counter::evaluation_count == 4);
    CHECK(retained_predicate_counter::stop_count == 1);
}

TEST_CASE("until_true evaluates a timer in a nested predicate graph",
          "[feature:operator][feature:graph-argument][feature:nested-graph][feature:timed-scheduling]") {
    const auto predicate = graph([](wp<TS<i64>> value) { return operators::timeout(value, timedelta_t{2}); });
    const auto select = [&](wp<TS<i64>> value) { return operators::until_true(predicate, value).as<TS<bool>>(); };
    const auto independent_predicate = graph([](wp<TS<i64>>) {
        return operators::schedule(timedelta_t{1}, true, i64{1});
    });
    const auto select_independent = [&](wp<TS<i64>> value) {
        return operators::until_true(independent_predicate, value).as<TS<bool>>();
    };

    CHECK(hg::run_graph(select, {1}).equals<bool>({std::nullopt, std::nullopt, true}));
    CHECK(hg::run_graph(select_independent, {literal::INVALID}).equals<bool>({std::nullopt, true}));
}

TEST_CASE("until_true resumes a pending mesh dependency in a predicate graph",
          "[feature:operator][feature:graph-argument][feature:mesh][feature:nested-graph]"
          "[series:value][transition:update]") {
    auto events = std::vector<int>{};
    const auto predicate = graph([](wp<TS<i64>> dependency_key) {
        return operators::default_(mesh()[dependency_key], true);
    });
    const auto observe = node([&events](In<TS<i64, TimeSeriesGuarantee::const_>> key, In<TS<bool>> condition,
                                        Out<TS<bool>> output) {
        events.push_back(static_cast<int>(*key * 10 + 1));
        output.copy(condition);
    });
    const auto tested = [&](wp<TSD<i64, TS<i64>>> values, wp<TSD<i64, TS<i64>>> dependencies) {
        const auto result = mesh(
            [&](auto key, auto, auto dependency_key) {
                const auto condition = operators::until_true(predicate, dependency_key);
                return observe(key, condition);
            },
            values, dependencies, "__key_arg__"_n = 0);
        return result[i64{2}];
    };

    const auto actual = hg::run_graph(tested, {{{2, 20}, {1, 10}}}, {{{2, 1}}});

    CHECK(actual.equals<bool>({true}));
    CHECK(events == std::vector{11, 21});
}

TEST_CASE("until_true forwards a predicate graph context requirement",
          "[feature:operator][feature:graph-argument][feature:context-time-series]") {
    const auto compare = node([](In<TS<i64>> value, In<TS<i64>, "threshold"_n, context> threshold,
                                 Out<TS<bool>> output) {
        output.set(value.value() > threshold.value());
    });
    const auto predicate = graph([&](wp<TS<i64>> value) { return compare(value); });
    const auto select = [&](wp<TS<i64>> value, wp<TS<i64>> threshold) {
        return with_context("threshold"_n = threshold,
                            [&] { return operators::until_true(predicate, value).as<TS<bool>>(); });
    };

    CHECK(hg::run_graph(select, {3, literal::SKIP, literal::SKIP}, {4, 2, 2})
              .equals<bool>({false, true, std::nullopt}));
    CHECK(hg::run_graph(select, {3, 3}, {literal::INVALID, 2})
              .equals<bool>({std::nullopt, true}));
}

TEST_CASE("until_true evaluates independent instances of a predicate graph",
          "[feature:operator][feature:graph-argument][feature:lifecycle][feature:nested-graph]") {
    const auto predicate = graph([](wp<TS<i64>> value) { return operators::gt(operators::count(value), 2); });
    const auto select = [&](wp<TS<i64>> first, wp<TS<i64>> second) {
        const auto first_result = operators::until_true(predicate, first);
        const auto second_result = operators::until_true(predicate, second);
        return tsl(first_result, second_result);
    };

    const auto actual = hg::run_graph(select, {10, 10, 10, 10}, {10, literal::SKIP, 10, 10});
    CHECK(actual.equals({{{0, false}, {1, false}}, {{0, false}}, {{0, true}, {1, false}}, {{1, true}}}));
}

TEST_CASE("until_true forwards context inputs without explicit predicate inputs",
          "[feature:operator][feature:graph-argument][feature:context-time-series]") {
    const auto compare = node([](In<TS<i64>, "threshold"_n, context> threshold, Out<TS<bool>> output) {
        output.set(threshold.value() > 2);
    });
    const auto predicate = graph([&] { return compare(); });
    const auto select = [&](wp<TS<i64>> threshold) {
        return with_context("threshold"_n = threshold,
                            [&] { return operators::until_true(predicate).as<TS<bool>>(); });
    };

    CHECK(hg::run_graph(select, {1, 2, 3, 4}).equals<bool>({false, false, true, std::nullopt}));
    CHECK(hg::run_graph(select, {literal::INVALID, 3}).equals<bool>({std::nullopt, true}));
}

TEST_CASE("until_true reads a Boolean item from a free predicate collection",
          "[feature:operator][feature:graph-argument][series:fixed-tsl]") {
    const auto output_conditions = node([](In<TS<i64>> value, Out<TSL<TS<bool>, 2>> output) {
        output[0].set(false);
        output[1].set(value.value() > 2);
    });
    const auto predicate = graph([&](wp<TS<i64>> value) {
        return output_conditions(value)[1];
    });
    const auto select = [&](wp<TS<i64>> value) { return operators::until_true(predicate, value).as<TS<bool>>(); };

    CHECK(hg::run_graph(select, {1, 2, 3, 4})
              .equals<bool>({false, false, true, std::nullopt}));
}

TEST_CASE("until_true accepts a free collection as its source",
          "[feature:operator][feature:graph-argument][series:fixed-tsl]") {
    const auto predicate = graph([](wp<TSL<TS<i64>, 2>> values) {
        return operators::gt(operators::sum_(values), 3);
    });
    const auto select = [&](wp<TS<i64>> first, wp<TS<i64>> second) {
        return operators::until_true(predicate, tsl(first, second)).as<TS<bool>>();
    };

    CHECK(hg::run_graph(select, {1, 2, 3, 4}, {1, 1, 1, 1})
              .equals<bool>({false, false, true, std::nullopt}));
}

TEST_CASE("predicate operators validate predicate graph outputs and inputs",
          "[feature:operator][feature:graph-argument][feature:wiring]") {
    const auto wrong_result = graph([](wp<TS<i64>> value) { return operators::add(value, 1); });
    const auto no_result = graph([](wp<TS<i64>>) {});
    const auto extra_required_input = graph([](wp<TS<i64>> value, i64 threshold) {
        return operators::gt(value, threshold);
    });

    const auto wire = [](const auto &predicate) {
        return hg::testing::test_wiring([&] {
            const auto value = operators::const_(i64{1});
            (void)operators::until_true(predicate, value);
        });
    };

    CHECK_THROWS(wire(wrong_result));
    CHECK_THROWS(wire(no_result));
    CHECK_THROWS(wire(extra_required_input));
}

TEST_CASE("until_true preserves the source guarantee when the source is constant",
          "[feature:operator][feature:graph-argument][feature:type-system][guarantee:const]") {
    const auto predicate = node([](In<TS<i64, TimeSeriesGuarantee::const_>> value) { return *value > 2; });
    const auto select = [&] {
        const auto source = operators::const_(i64{1});
        CHECK(&source.type() == &TS<i64, TimeSeriesGuarantee::const_>::type());
        return operators::until_true(predicate, source);
    };

    const auto result = hg::run_graph(select);
    CHECK(result.equals<bool>({false}));
}

TEST_CASE("freeze waits for a valid value when its predicate becomes true on invalidation",
          "[feature:operator][feature:graph-argument][transition:invalidation][transition:revalidation]") {
    const auto predicate = node([](In<TS<i64>, optional> value) { return !value.valid(); });
    const auto freeze_invalid = [&](wp<TS<i64>> value, wp<TS<i64>> signal) {
        return operators::sample(signal, operators::freeze(predicate, value)).as<TS<i64>>();
    };

    CHECK(hg::run_graph(freeze_invalid, {10, literal::INVALID, 20, 30}, {0, 1, 2, 3})
              .equals<i64>({10, std::nullopt, 20, 20}));
}

TEST_CASE("freeze accepts a direct scalar predicate lambda",
          "[feature:operator][feature:graph-argument][series:value][shape:single-node]") {
    const auto freeze_first_match = [](wp<TS<i64>> value, wp<TS<i64>> signal) {
        const auto frozen = operators::freeze([](i64 item) { return item >= 30; }, value);
        return operators::sample(signal, frozen).as<TS<i64>>();
    };

    CHECK(hg::run_graph(freeze_first_match, {10, 20, 30, 40}, {0, 1, 2, 3}).equals<i64>({10, 20, 30, 30}));
}

TEST_CASE("until_true promotes a scalar node predicate input",
          "[feature:operator][feature:graph-argument][series:value][shape:single-node]") {
    const auto scalar_predicate = node([](i64 value) { return value > 2; });
    const auto select_scalar = [&](wp<TS<i64>> value) {
        return operators::until_true(scalar_predicate, value).as<TS<bool>>();
    };

    CHECK(hg::run_graph(select_scalar, {1, 2, 3, 4}).equals<bool>({false, false, true, std::nullopt}));
}

TEST_CASE("until_true accepts a default scalar predicate argument",
          "[feature:operator][feature:graph-argument][feature:wiring-defaults][series:value]") {
    const auto default_predicate = graph({"value"_n, "limit"_n = i64{2}}, [](wp<TS<i64>> value, i64 limit) {
        return operators::gt(value, limit);
    });
    const auto select_default = [&](wp<TS<i64>> value) {
        return operators::until_true(default_predicate, value).as<TS<bool>>();
    };

    CHECK(hg::run_graph(select_default, {1, 2, 3, 4}).equals<bool>({false, false, true, std::nullopt}));
}

TEST_CASE("until_true preserves named argument order and names",
          "[feature:operator][feature:graph-argument][feature:wiring]") {
    const auto predicate = node({"value"_n}, [](In<TS<i64>> value, Out<TS<bool>> output) {
        output.set(value.value() > 2);
    });
    const auto select_named_reversed = [&](wp<TS<i64>> value) {
        return operators::until_true("value"_n = value, "condition"_n = predicate).as<TS<bool>>();
    };
    CHECK(hg::run_graph(select_named_reversed, {1, 2, 3, 4}).equals<bool>({false, false, true, std::nullopt}));

    const auto wrong_name = [&](wp<TS<i64>> value) {
        return operators::until_true("wrong"_n = predicate, value).as<TS<bool>>();
    };
    CHECK_THROWS(hg::run_graph(wrong_name, {1}));
}

TEST_CASE("until_true lifts a constant predicate source",
          "[feature:operator][feature:graph-argument][feature:constant][series:value]") {
    const auto predicate = node([](i64 value) { return value > 2; });
    const auto select = [&] { return operators::until_true(predicate, operators::const_(i64{1})).as<TS<bool>>(); };

    CHECK(hg::run_graph(select).equals<bool>({false}));
}

TEST_CASE("until_true accepts constant graph results",
          "[feature:operator][feature:graph-argument][feature:constant][series:value]") {
    const auto predicate = graph([](bool result) { return operators::const_(result); });
    for (const auto result : {false, true}) {
        const auto select = [&] { return operators::until_true(predicate, result).as<TS<bool>>(); };
        CHECK(hg::run_graph(select).equals<bool>({result}));
    }
    const auto always_true = graph([] { return operators::const_(true); });
    const auto select = [&] { return operators::until_true(always_true).as<TS<bool>>(); };
    CHECK(hg::run_graph(select).equals<bool>({true}));
}

TEST_CASE("until_true profiles predicate execution from a node output",
          "[feature:operator][feature:graph-argument][feature:profiling][shape:single-node]") {
    const auto source = node([](i64 value) { return value; });
    const auto predicate = node([](In<TS<i64>> value, Out<TS<bool>> output) {
        output.set(value.value() > 1);
    });
    const auto select = [&](wp<TS<i64>> value) {
        return operators::until_true(predicate, source(value)).as<TS<bool>>();
    };
    auto profiler = EvaluationProfiler{};

    const auto actual = hg::run_graph(select, GraphRunOptions{.recorder = profiler.recorder()}, {1, 2, 3});

    CHECK(actual.equals<bool>({false, true, std::nullopt}));
    REQUIRE(profiler.root_graph_id());
    auto child_count = std::size_t{};
    const EvaluationProfilerGraph *child{};
    for (const auto graph_id : profiler.graph_ids()) {
        const auto *graph = profiler.graph(graph_id);
        if (graph != nullptr && graph->parent_graph_id == *profiler.root_graph_id()) {
            ++child_count;
            child = graph;
        }
    }
    REQUIRE(child_count == 1);
    CHECK(child->node_count == 1);
    CHECK_FALSE(child->active);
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

TEST_CASE("until_true forwards multiple positional named and default predicate arguments",
          "[feature:operator][feature:graph-argument][feature:wiring-defaults][series:value]") {
    const auto predicate = node({"x"_n, "y"_n, "limit"_n = i64{10}},
                                [](i64 x, i64 y, i64 limit) { return x + y >= limit; });
    const auto explicit_limit = [&](wp<TS<i64>> x, wp<TS<i64>> y) {
        return operators::until_true(predicate, x, y, "limit"_n = i64{10});
    };
    const auto default_limit = [&](wp<TS<i64>> x, wp<TS<i64>> y) {
        return operators::until_true("condition"_n = predicate, "y"_n = y, "x"_n = x);
    };

    CHECK(run_graph(explicit_limit, {1, 3, 8, 9}, {2, 4, 2, 3})
              .equals<bool>({false, false, true, std::nullopt}));
    CHECK(run_graph(default_limit, {1, 3, 8, 9}, {2, 4, 2, 3})
              .equals<bool>({false, false, true, std::nullopt}));
}

TEST_CASE("until_true preserves scalar origin through predicate overload selection",
          "[feature:operator][feature:graph-argument][feature:constant][series:value]") {
    auto scalar_calls = 0;
    auto series_calls = 0;
    auto predicate = operator_<auto(TS<i64>, SCALAR) -> TS<bool>>{"predicate_scalar_origin", {"x", "limit"}};
    predicate.overload(graph([&](wp<TS<i64>> x, i64 limit) {
        ++scalar_calls;
        return operators::ge(x, limit);
    }));
    predicate.overload(graph([&](wp<TS<i64>> x, wp<TS<i64>> limit) {
        ++series_calls;
        return operators::ge(x, limit);
    }));
    const auto tested = [&](wp<TS<i64>> x) { return operators::until_true(predicate, x, i64{2}); };

    CHECK(run_graph(tested, {1, 2, 3}).equals<bool>({false, true, std::nullopt}));
    CHECK(scalar_calls >= 1);
    CHECK(series_calls == 0);
}

namespace {

struct IntegerGraphState {
    static constexpr bool supports_byte_copy_initialization = true;

    details::NestedGraphExecution execution;
    bool terminal{};
};

template <bool StopOnNegative> class IntegerGraphNode {
  public:
    using compiled_data_type = CompiledNestedGraph;
    using state_type = IntegerGraphState;
    using Invocation = NodeInvocation<compiled_data_type, state_type>;

    static constexpr bool uses_cycle_callbacks = true;
    static constexpr bool schedule_on_start = true;

    explicit IntegerGraphNode(const details::NestedGraphPreparation &prepared)
        : wiring_{prepared.wiring}, signature_{[&] {
              auto parameters = std::vector<Parameter>{};
              for (const auto &parameter : prepared.signature.parameters) {
                  parameters.push_back({.name = parameter.name,
                                        .type = parameter.type,
                                        .activity = active,
                                        .validity = optional,
                                        .accepts_absent_scalar = parameter.accepts_absent_scalar,
                                        .dynamic_activity = parameter.type->is_time_series(),
                                        .valid_items = parameter.valid_items});
              }
              return Signature{prepared.signature.name, std::move(parameters), TS<i64>::type()};
          }()}, identity_{NodeTemplateIdentity::from_value(Identity{*prepared.structure})} {}

    const Signature &signature() const { return signature_; }
    NodeTemplateIdentity definition_identity() const { return identity_; }
    compiled_data_type compile(const ResolvedSignature &, allocator &memory) const { return wiring_.compile(memory); }

    static bool evaluate(Invocation invocation) {
        auto &state = invocation.state();
        if (state.terminal) {
            return true;
        }
        if (!state.execution.evaluate(invocation.compiled_data(), invocation)) {
            return false;
        }
        const auto result = state.execution.result(invocation.compiled_data(), invocation);
        auto output = invocation.output<TS<i64>>();
        if (!result || !result->valid()) {
            output.invalidate();
            return true;
        }
        if (!result->modified() && output.valid()) {
            return true;
        }
        const auto value = In<TS<i64>>{*result};
        output.copy(value);
        if constexpr (StopOnNegative) {
            if (*value < 0) {
                state.terminal = true;
                state.execution.graph.stop(invocation.context());
                for (const auto input : invocation.inputs()) {
                    invocation.input<In<TS_T, dynamic_activity>>(input.parameter_index()).make_passive();
                }
            }
        }
        return true;
    }

    static void cancel_evaluation(Invocation invocation) noexcept {
        invocation.state().execution.graph.cancel_evaluation(invocation.context());
    }
    static void stop(Invocation invocation) noexcept {
        invocation.state().execution.graph.stop(invocation.context());
    }
    static void destroy_state(Invocation invocation) noexcept {
        invocation.state().execution.graph.stop_and_destroy(invocation.context());
    }

  private:
    struct Identity {
        details::GraphWiringStructure graph;
        std::size_t hash() const { return graph.hash(); }
        bool cacheable() const { return graph.cacheable(); }
        bool operator==(const Identity &) const = default;
    };
    details::NestedGraphWiring wiring_;
    Signature signature_;
    NodeTemplateIdentity identity_;
};

template <bool StopOnNegative> WiringPoint wire_integer_graph(const details::NestedGraphPreparation &prepared) {
    const auto node_template = NodeTemplate{node(IntegerGraphNode<StopOnNegative>{prepared})};
    auto &outer = WiringContext::current().wiring();
    const auto call = outer.invoke_node(node_template, prepared.arguments);
    outer.register_nested_service_consumers(*prepared.wiring.wiring, call.identity);
    return *call.output;
}

} // namespace

TEST_CASE("an ordinary node copies a prepared constant graph result",
          "[feature:graph-argument][feature:nested-graph][feature:constant][series:value]") {
    const auto constant = graph([](i64 value) { return operators::const_(value); });
    const auto tested = [&] {
        const auto prepared = GraphArgument{constant}.prepare(std::array<WiringArgument, 1>{i64{7}});
        CHECK_FALSE(prepared.compact);
        return wire_integer_graph<false>(prepared).as<TS<i64>>();
    };
    CHECK(run_graph(tested).equals<i64>({7}));
}

TEST_CASE("an ordinary node observes a prepared lowered nothing graph result",
          "[feature:graph-argument][feature:nested-graph][feature:constant][series:value]") {
    const auto nothing = graph([] { return operators::nothing[type<TS<i64>>](); });
    const auto tested = [&] {
        const auto prepared = GraphArgument{nothing}.prepare({});
        CHECK_FALSE(prepared.compact);
        return wire_integer_graph<false>(prepared).as<TS<i64>>();
    };
    CHECK(run_graph(tested).equals<i64>({std::nullopt}));
}

TEST_CASE("a custom higher order operator uses nested preparation with a different signature and result",
          "[feature:operator][feature:graph-argument][feature:nested-graph][series:value][shape:multiple]") {
    auto until_negative = operator_<auto(GRAPH_T, TS<i64>, TS<i64>) -> TS<i64>>{
        "until_negative", {"operation", "left", "right"}};
    until_negative.overload(graph({"operation"_n, "left"_n, "right"_n},
        [](GRAPH_T operation, wp<TS<i64>> left, wp<TS<i64>> right) -> wp<TS<i64>> {
            const auto supplied = hg::details::make_wiring_arguments(left, right);
            auto prepared = operation.graph_argument().prepare(supplied);
            return wp<TS<i64>>{wire_integer_graph<true>(prepared)};
        }));
    const auto subtract = node([](i64 left, i64 right) { return left - right; });
    const auto tested = [&](wp<TS<i64>> left, wp<TS<i64>> right) {
        const auto supplied = hg::details::make_wiring_arguments(left, right);
        auto prepared = GraphArgument{subtract}.prepare(supplied);
        return tsl(until_negative(subtract, left, right).as<TS<i64>>(),
                   wire_integer_graph<false>(prepared).as<TS<i64>>());
    };

    CHECK(run_graph(tested, {5, 3, 1, 8}, {1, 2, 2, 1})
              .equals({{{0, 4}, {1, 4}}, {{0, 1}, {1, 1}}, {{0, -1}, {1, -1}}, {{1, 7}}}));
}

TEST_CASE("until_true observes reference result retargeting to values from an earlier cycle",
          "[feature:operator][feature:graph-argument][series:reference][transition:update]") {
    const auto predicate = graph([](wp<TS<bool>> choose) {
        return operators::if_then_else(choose, operators::const_(true), operators::const_(false));
    });
    const auto tested = [&](wp<TS<bool>> choose, wp<TS<i64>> signal) {
        return operators::sample(signal, operators::until_true(predicate, choose));
    };

    CHECK(run_graph(tested, {false, literal::SKIP, true, false}, {0, 1, 2, 3})
              .equals<bool>({false, false, true, true}));
}

TEST_CASE("until_true registers a predicate graph service dependency",
          "[feature:operator][feature:graph-argument][feature:service][shape:nested]") {
    const auto threshold = reference_service<auto() -> TS<i64>>{"predicate_threshold"};
    auto catalogue = ServiceCatalogue{};
    catalogue.register_impl(threshold, graph([] { return operators::const_(i64{2}); }));
    const auto predicate = graph([&](wp<TS<i64>> value) {
        return operators::gt(value, threshold());
    });
    const auto select = [&](wp<TS<i64>> value) {
        return operators::until_true(predicate, value).as<TS<bool>>();
    };
    CHECK(hg::run_graph(select, GraphRunOptions{.services = &catalogue}, {1, 2, 3, 4})
              .equals<bool>({false, false, true, std::nullopt}));
}
