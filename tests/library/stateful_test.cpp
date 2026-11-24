#include <hg/graph.hpp>
#include <hg/library.hpp>
#include <hg/nested.hpp>
#include <hg/simulation_evaluation_engine.hpp>
#include <hg/run_graph.hpp>
#include <hg/time_series/tsb/tsb.hpp>

#include <catch2/catch_test_macros.hpp>

#include "../utils/counting_memory_resource.hpp"

#include <array>
#include <chrono>
#include <optional>
#include <string>
#include <string_view>

using namespace hg;
using namespace hg::literals;

template <template <typename, auto...> typename Field> struct StatefulLagPair {
    Field<TS<i64>> left;
    Field<TS<i64>> right;
};

TEST_CASE("count counts valid input ticks and resets after invalidation",
          "[feature:operator][series:value][scalar:i64][guarantee:ordinary]"
          "[transition:first-tick][transition:update][transition:invalidation][transition:revalidation]") {
    const auto count = [](wp<TS<i64>> value) { return operators::count(value); };

    CHECK(hg::run_graph(count, {literal::INVALID, literal::SKIP, 7, 7,
                                      literal::INVALID, literal::SKIP, 9,
                                      literal::INVALID, 11})
              .equals<i64>({std::nullopt, std::nullopt, 1, 2, std::nullopt, std::nullopt, 1,
                            std::nullopt, 1}));
}

TEST_CASE("count propagates a const guarantee",
          "[feature:operator][series:value][scalar:i64][guarantee:const][transition:first-tick]") {
    const auto graph = [] {
        const auto result = operators::count(operators::const_(i64{7}));
        CHECK(&result.type() == &TS<i64, TimeSeriesGuarantee::const_>::type());
        return result;
    };

    CHECK(hg::run_graph(graph).equals<i64>({1}));
}

TEST_CASE("count counts updates to a collection root",
          "[feature:operator][series:tss][scalar:i64][guarantee:ordinary][transition:update]") {
    const auto count = [](wp<TSS<i64>> value) { return operators::count(value); };

    CHECK(hg::run_graph(count, {{1}, {1, 2}, {1, 2, 3}}).equals<i64>({1, 2, 3}));
}

TEST_CASE("count reset publishes zero and counts a simultaneous value tick as one",
          "[feature:operator][feature:state][series:value][scalar:i64][guarantee:ordinary]"
          "[transition:update][transition:invalidation][transition:revalidation]") {
    const auto count = [](wp<TS<i64>> value, wp<TS<bool>> reset) {
        return operators::count(value, "reset"_n = reset);
    };

    CHECK(hg::run_graph(count,
                        hg::input<TS<i64>>({10, literal::SKIP, 11, 12, literal::INVALID, 13,
                                            literal::SKIP, 14}),
                        hg::input<TS<bool>>({literal::SKIP, false, literal::SKIP, true,
                                             false, literal::SKIP, literal::INVALID, literal::SKIP}))
              .equals<i64>({1, 0, 1, 1, 0, 1, std::nullopt, 2}));

    CHECK(hg::run_graph(count,
                        hg::input<TS<i64>>({literal::SKIP, 10}),
                        hg::input<TS<bool>>({true, literal::SKIP}))
              .equals<i64>({0, 1}));
}

TEST_CASE("count preserves a final guarantee",
          "[feature:operator][series:value][scalar:i64][guarantee:final][transition:first-tick]") {
    const auto source = node([](In<TS<bool>> publish, Out<TS<i64, TimeSeriesGuarantee::final>> output) {
        if (*publish) {
            output.set(7);
        }
    });

    const auto count = [&](wp<TS<bool>> publish) {
        const auto value = source(publish);
        const auto result = operators::count(value);
        CHECK(&result.type() == &TS<i64, TimeSeriesGuarantee::final>::type());
        return result;
    };

    CHECK(hg::run_graph(count, {false, true}).equals<i64>({std::nullopt, 1}));
}

TEST_CASE("count preserves a deduplicated guarantee",
          "[feature:operator][series:value][scalar:i64][guarantee:deduplicated][transition:update]") {
    const auto count = [](wp<TS<i64>> value) {
        const auto result = operators::count(operators::dedup(value));
        CHECK(&result.type() == &TS<i64, TimeSeriesGuarantee::deduplicated>::type());
        return result;
    };

    CHECK(hg::run_graph(count, {1, 1, 2}).equals<i64>({1, std::nullopt, 2}));
}

TEST_CASE("count observes retargeted references as value updates",
          "[feature:operator][series:value][series:reference][scalar:i64][guarantee:ordinary]"
          "[binding:reference-to-value][transition:update]") {
    const auto count_selected = [](wp<TS<bool>> condition) {
        const auto selected = operators::if_then_else(condition, operators::const_(i64{10}),
                                                       operators::const_(i64{20}));
        const auto result = operators::count(selected);
        CHECK(&result.type() == &TS<i64>::type());
        return result;
    };

    CHECK(hg::run_graph(count_selected, std::array{false, true, false}).equals<i64>({1, 2, 3}));
}

TEST_CASE("count and lag observe target updates through an unchanged reference",
          "[feature:operator][feature:state][series:value][series:reference][scalar:i64]"
          "[guarantee:ordinary][binding:reference-to-value][transition:update]") {
    const auto count_selected = [](wp<TS<i64>> value) {
        const auto selected = operators::if_then_else(operators::const_(true), value, operators::const_(20));
        return operators::count(selected);
    };
    const auto lag_selected = [](wp<TS<i64>> value) {
        const auto selected = operators::if_then_else(operators::const_(true), value, operators::const_(20));
        return operators::lag(selected);
    };
    const auto inputs = std::array<i64, 3>{10, 11, 12};

    CHECK(hg::run_graph(count_selected, inputs).equals<i64>({1, 2, 3}));
    CHECK(hg::run_graph(lag_selected, inputs).equals<i64>({std::nullopt, 10, 11}));
}

TEST_CASE("lag delays values and invalidations by one input event",
          "[feature:operator][feature:state][series:value][scalar:i64][guarantee:ordinary]"
          "[validity:optional][transition:first-tick][transition:update][transition:invalidation]"
          "[transition:revalidation]") {
    const auto lag = [](wp<TS<i64>> value) { return operators::lag(value); };

    CHECK(hg::run_graph(lag, {literal::SKIP, 10, 20, literal::INVALID,
                                    literal::SKIP, 30, literal::INVALID, 40})
              .equals<i64>({std::nullopt, std::nullopt, 10, 20, std::nullopt, std::nullopt, 30,
                            std::nullopt}));
}

TEST_CASE("lag delays invalidation until the next input event",
          "[feature:operator][feature:state][series:value][scalar:i64][validity:optional]"
          "[transition:update][transition:invalidation][transition:revalidation]") {
    const auto observe = [](wp<TS<i64>> value) { return operators::valid(operators::lag(value)); };

    CHECK(hg::run_graph(observe, {10, 20, literal::INVALID, 30, 40})
              .equals<bool>({false, true, std::nullopt, false, true}));
}

TEST_CASE("random returns seeded uniform samples and skips invalidation",
          "[feature:operator][feature:state][series:value][transition:update][transition:invalidation]") {
    const auto seeded = [](wp<TS<bool>> trigger) {
        return operators::random(trigger, "seed"_n = i64{-42});
    };
    const auto with_invalidation = hg::run_graph(seeded, {true, literal::INVALID, false});
    const auto continuous = hg::run_graph(seeded, {true, false});
    const auto repeated = hg::run_graph(seeded, {true, literal::INVALID, false});
    const auto first_only = hg::run_graph(seeded, {true});
    const auto after_idle = hg::run_graph(seeded, {literal::SKIP, false});
    const auto after_invalidation = hg::run_graph(seeded, {literal::INVALID, false});
    const auto first_sample = [](const auto &samples) -> std::optional<double> {
        for (auto index = std::size_t{}; index < samples.size(); ++index) {
            if (samples[index]) {
                return scalar_cast<double>(samples[index]->view()).value();
            }
        }
        return std::nullopt;
    };

    REQUIRE(with_invalidation.size() == 3);
    REQUIRE(continuous.size() == 2);
    CHECK_FALSE(with_invalidation[1]);
    CHECK(scalar_cast<double>(with_invalidation[0]->view()).value() ==
          scalar_cast<double>(repeated[0]->view()).value());
    CHECK(scalar_cast<double>(with_invalidation[2]->view()).value() ==
          scalar_cast<double>(repeated[2]->view()).value());
    CHECK(scalar_cast<double>(with_invalidation[0]->view()).value() ==
          scalar_cast<double>(continuous[0]->view()).value());
    CHECK(scalar_cast<double>(with_invalidation[2]->view()).value() ==
          scalar_cast<double>(continuous[1]->view()).value());
    REQUIRE(first_sample(first_only));
    CHECK(first_sample(after_idle) == first_sample(first_only));
    CHECK(first_sample(after_invalidation) == first_sample(first_only));
    for (const auto &sample : {with_invalidation[0], with_invalidation[2]}) {
        const auto value = scalar_cast<double>(sample->view()).value();
        CHECK(value >= 0.0);
        CHECK(value < 1.0);
    }
}

TEST_CASE("random uses system entropy when the seed is omitted",
          "[feature:operator][feature:state][series:value][transition:update]") {
    const auto unseeded = [](wp<TS<bool>> trigger) { return operators::random(trigger); };
    const auto samples = hg::run_graph(unseeded, {true, false, true, false});

    REQUIRE(samples.size() == 4);
    for (auto index = std::size_t{}; index < samples.size(); ++index) {
        const auto sample = samples[index];
        REQUIRE(sample);
        const auto value = scalar_cast<double>(sample->view()).value();
        CHECK(value >= 0.0);
        CHECK(value < 1.0);
    }
}

TEST_CASE("random calls with the same inputs own separate nodes",
          "[feature:operator][feature:wiring][feature:state][feature:graph-compilation]") {
    const auto sum_of_random_calls = [](wp<TS<bool>> trigger) {
        const auto first = operators::random(trigger, "seed"_n = i64{7});
        const auto second = operators::random(trigger, "seed"_n = i64{7});
        return operators::add(first, second);
    };

    auto wiring = GraphWiring{};
    {
        auto context = WiringContext{wiring};
        const auto &trigger = wiring.borrowed_input(TS<bool>::type());
        static_cast<void>(sum_of_random_calls(trigger));
    }
    wiring.finalize();

    CHECK(CompiledGraph{wiring}.node_count() == 3);
}

TEST_CASE("lag delays a requested number of scalar events",
          "[feature:operator][feature:state][series:value][scalar:i64][validity:optional]"
          "[transition:update][transition:invalidation][transition:revalidation]") {
    const auto lag_two = [](wp<TS<i64>> value) { return operators::lag(value, 2); };
    const auto valid_lag_two = [](wp<TS<i64>> value) { return operators::valid(operators::lag(value, 2)); };
    const auto lag_zero = [](wp<TS<i64>> value) { return operators::lag(value, 0); };
    const auto lag_three = [](wp<TS<i64>> value) { return operators::lag(value, 3); };

    CHECK(hg::run_graph(lag_two, {literal::SKIP, 10, 20, literal::INVALID,
                                  literal::SKIP, 30, literal::INVALID, 40})
              .equals<i64>({std::nullopt, std::nullopt, std::nullopt, 10, std::nullopt,
                            20, std::nullopt, 30}));
    CHECK(hg::run_graph(valid_lag_two, {10, 20, literal::INVALID, 30, 40})
              .equals<bool>({false, std::nullopt, true, std::nullopt, false}));
    CHECK(hg::run_graph(lag_zero, {literal::SKIP, 10, literal::INVALID, 20})
              .equals<i64>({std::nullopt, 10, std::nullopt, 20}));
    CHECK(hg::run_graph(lag_three, {7, 7, 7, 7, 7})
              .equals<i64>({std::nullopt, std::nullopt, std::nullopt, 7, 7}));
    CHECK_THROWS_AS(hg::run_graph([](wp<TS<i64>> value) { return operators::lag(value, -1); }, {1}),
                    WiringError);

    const auto lag_constant = [] {
        const auto result = operators::lag(operators::const_(i64{7}), 0);
        CHECK(&result.type() == &TS<i64, TimeSeriesGuarantee::const_>::type());
        return result;
    };
    CHECK(hg::run_graph(lag_constant).equals<i64>({7}));
}

TEST_CASE("lag counts fixed TSL root ticks and replays each partial update",
          "[feature:operator][feature:state][series:fixed-tsl][scalar:i64][validity:optional]"
          "[transition:first-tick][transition:update][transition:invalidation]") {
    const auto lag = [](wp<TSL<TS<i64>, 2>> values) { return operators::lag(values, 1); };

    CHECK(hg::run_graph(lag, {{{0, 1}, {1, 10}}, {{0, 2}}, {{1, 20}}, literal::INVALID,
                              {{0, 3}, {1, 30}}})
              .equals({literal::SKIP, {{0, 1}, {1, 10}}, {{0, 2}}, {{1, 20}}, literal::INVALID}));
}

TEST_CASE("lag counts TSD root ticks and replays additions, updates, and removals",
          "[feature:operator][feature:state][series:tsd][scalar:i64][validity:optional]"
          "[transition:first-tick][transition:update][transition:removal][transition:invalidation]") {
    const auto lag = [](wp<TSD<i64, TS<i64>>> values) { return operators::lag(values, 1); };

    CHECK(hg::run_graph(lag, hg::input<TSD<i64, TS<i64>>>({{{1, 10}}, {{2, 20}}, {{1, 11}},
                                                             {{2, literal::REMOVE}}, literal::INVALID,
                                                             {{3, 30}}}))
              .equals({literal::SKIP, {{1, 10}}, {{2, 20}}, {{1, 11}}, {{2, literal::REMOVE}},
                       literal::INVALID}));
}

TEST_CASE("lag counts TSS root ticks and replays additions and removals",
          "[feature:operator][feature:state][series:tss][scalar:i64][validity:optional]"
          "[transition:first-tick][transition:update][transition:removal][transition:invalidation]") {
    const auto lag = [](wp<TSS<i64>> values) { return operators::lag(values, 1); };

    CHECK(hg::run_graph(lag, hg::input<TSS<i64>>({{1}, {2}, {literal::REMOVED(1)}, literal::INVALID, {3}}))
              .equals({literal::SKIP, {1}, {2}, {literal::REMOVED(1)}, literal::INVALID}));
}

TEST_CASE("lag counts TSB root ticks and replays partial field updates",
          "[feature:operator][feature:state][series:tsb][schema:named][validity:optional]"
          "[transition:first-tick][transition:update]") {
    const auto sum = node([](In<TSB<StatefulLagPair>> values) { return *values->left + *values->right; });
    const auto lag = [&](wp<TS<i64>> left, wp<TS<i64>> right) {
        const auto values = bundle<StatefulLagPair>("left"_n = left, "right"_n = right);
        return sum(operators::lag(values, 1));
    };

    CHECK(hg::run_graph(lag, {1, 2, literal::SKIP, 3}, {10, literal::SKIP, 20, 30})
              .equals<i64>({std::nullopt, 11, 12, 22}));
}

TEST_CASE("lag counts nested TSD root ticks and replays nested item changes",
          "[feature:operator][feature:state][series:tsd][scalar:i64][shape:nested]"
          "[transition:update][transition:removal][validity:optional]") {
    const auto total = node([](In<TSD<i64, TSD<i64, TS<i64>>>> values) {
        auto result = i64{};
        values.for_each_value([&](const auto &group) {
            group.for_each_value([&](const auto &value) { result += *value; });
        });
        return result;
    });
    const auto lag = [&](wp<TSD<i64, TSD<i64, TS<i64>>>> values) { return total(operators::lag(values, 1)); };

    CHECK(hg::run_graph(lag, {{{1, {{10, 1}, {11, 2}}}}, {{1, {{10, 3}}}},
                              {{1, {{11, literal::REMOVE}}}}, {{1, literal::REMOVE}}})
              .equals<i64>({std::nullopt, 3, 5, 3}));
}

TEST_CASE("lag samples a referenced TSD and delays its target changes",
          "[feature:operator][feature:state][series:tsd][series:reference][scalar:i64]"
          "[binding:reference-to-value][transition:update]") {
    const auto total = node([](In<TSD<i64, TS<i64>>> values) {
        auto result = i64{};
        values.for_each_value([&](const auto &value) { result += *value; });
        return result;
    });
    const auto lag = [&](wp<TSD<i64, TS<i64>>> values) {
        return total(operators::lag(values.as<REF<TSD<i64, TS<i64>>>>(), 1));
    };

    CHECK(hg::run_graph(lag, {{{1, 10}}, {{1, 20}}, {{2, 30}}}).equals<i64>({std::nullopt, 10, 20}));
}

TEST_CASE("multi-event collection lag delays each root tick",
          "[feature:operator][feature:state][series:fixed-tsl][scalar:i64][validity:optional]"
          "[transition:first-tick][transition:update]") {
    const auto lag = [](wp<TSL<TS<i64>, 2>> values) { return operators::lag(values, 2); };

    CHECK(hg::run_graph(lag, {{{0, 1}, {1, 10}}, {{0, 2}}, {{1, 20}}, {{0, 3}}})
              .equals({literal::SKIP, literal::SKIP, {{0, 1}, {1, 10}}, {{0, 2}}}));
}

TEST_CASE("positive collection lag limits root and item guarantees to ordinary",
          "[feature:operator][feature:state][series:fixed-tsl][scalar:i64][guarantee:const]") {
    const auto const_values = node([](Out<TSL<TS<i64, TimeSeriesGuarantee::const_>, 2,
                                               TimeSeriesGuarantee::const_>> output) {
        output[0].set(1);
        output[1].set(2);
    });

    const auto graph = [&] {
        const auto values = const_values();
        const auto result = operators::lag(values, 1);
        const auto unchanged = operators::lag(values, 0);
        CHECK(&result.type() == &TSL<TS<i64>, 2>::type());
        CHECK(&unchanged.type() == &values.type());
        return result;
    };

    CHECK(hg::run_graph(graph).event_count() == 0);
}

TEST_CASE("multi-event lag retains owned string and collection values",
          "[feature:operator][feature:state][series:value][scalar:string][scalar:dict]"
          "[transition:update]") {
    const auto lag_string = [](wp<TS<string>> value) { return operators::lag(value, 2); };
    CHECK(hg::run_graph(lag_string, std::array<std::string, 4>{"first", "second", "third", "fourth"})
              .equals<string>({std::nullopt, std::nullopt, "first", "second"}));

    const auto lag_dictionary = [](wp<TS<Dict<i64, string>>> value) { return operators::lag(value, 2); };
    CHECK(hg::run_graph(lag_dictionary,
                        {{{1, "first"}}, {{1, "second"}}, {{2, "third"}}, {{3, "fourth"}}})
              .equals({literal::SKIP, literal::SKIP, {{1, "first"}}, {{1, "second"}}}));
}

TEST_CASE("lag publishes repeated equal values and owns scalar snapshots",
          "[feature:operator][feature:state][series:value][scalar:string][guarantee:ordinary]"
          "[validity:optional][transition:update]") {
    const auto lag = [](wp<TS<string>> value) { return operators::lag(value); };

    CHECK(hg::run_graph(lag, std::array<std::string, 3>{"same", "same", "next"})
              .equals<string>({std::nullopt, "same", "same"}));
}

TEST_CASE("lag retains owned collection scalar snapshots",
          "[feature:operator][feature:state][series:value][scalar:dict][scalar:string]"
          "[guarantee:ordinary][validity:optional][transition:update]") {
    const auto lag = [](wp<TS<Dict<i64, string>>> value) { return operators::lag(value); };
    const auto actual = hg::run_graph(lag, {{{1, "old"}}, {{1, "new"}}, {{2, "last"}}});

    REQUIRE(actual.size() == 3);
    CHECK_FALSE(actual[0]);
    REQUIRE(actual[1]);
    CHECK(scalar_cast<Dict<i64, string>>(actual[1]->view()).at(1).value() == "old");
    REQUIRE(actual[2]);
    CHECK(scalar_cast<Dict<i64, string>>(actual[2]->view()).at(1).value() == "new");
}

TEST_CASE("lag releases runtime-resolved collection state at runtime graph teardown",
          "[feature:operator][feature:state][series:value][scalar:dict][scalar:string][allocation]"
          "[transition:stop]") {
    const auto graph = [] {
        const auto values = ScalarValue<Dict<i64, string>>{
            std::array{std::pair{i64{1}, std::string_view{"a retained string"}}}};
        return operators::lag(operators::const_(values));
    };
    auto wiring = GraphWiring{};
    {
        auto context = WiringContext{wiring};
        static_cast<void>(graph());
    }
    wiring.finalize();
    const auto compiled = CompiledGraph{wiring};
    auto memory = counting_memory_resource{};
    auto global_state = GlobalState{allocator{memory}};
    const auto allocations_before = memory.allocations();

    {
        auto runtime = RuntimeGraph{compiled, allocator{memory}, global_state};
        const auto allocations_after_construction = memory.allocations();
        SimulationEvaluationEngine{}.run(runtime, MIN_DT + std::chrono::microseconds{1});
        CHECK(memory.allocations() > allocations_after_construction);
    }

    CHECK(memory.allocations() == allocations_before);
}

TEST_CASE("i64 lag uses its resolved scalar size in packed runtime state",
          "[feature:operator][feature:state][series:value][scalar:i64][allocation]") {
    const auto lag = [] { return operators::lag(operators::const_(i64{7})); };
    auto wiring = GraphWiring{};
    {
        auto context = WiringContext{wiring};
        static_cast<void>(lag());
    }
    wiring.finalize();
    const auto compiled = CompiledGraph{wiring};

    const CompiledNode *lag_node = nullptr;
    for (auto index = std::size_t{}; index < compiled.node_count(); ++index) {
        const auto &candidate = compiled.node(index);
        if (candidate.has_state() && candidate.parameters().size() == 1) {
            lag_node = &candidate;
            break;
        }
    }

    REQUIRE(lag_node != nullptr);
    CHECK(&lag_node->generic_state_runtime_type(0).type() == &int64_type());
    CHECK(lag_node->generic_state_runtime_type(0).size() == sizeof(i64));
    CHECK(lag_node->state_field_offset(0) == 0);
    CHECK(lag_node->state_field_offset(1) == sizeof(i64));
    CHECK(lag_node->state_offset() % alignof(i64) == 0);
    CHECK(lag_node->state_offset() + sizeof(i64) + sizeof(bool) <= compiled.runtime_storage_size());

    auto memory = counting_memory_resource{};
    auto global_state = GlobalState{allocator{memory}};
    const auto allocations_before = memory.allocations();
    {
        auto runtime = RuntimeGraph{compiled, allocator{memory}, global_state};
        const auto allocations_after_construction = memory.allocations();
        SimulationEvaluationEngine{}.run(runtime, MIN_DT + std::chrono::microseconds{1});
        CHECK(memory.allocations() == allocations_after_construction);
    }
    CHECK(memory.allocations() == allocations_before);
}

TEST_CASE("lag follows retargeted value references",
          "[feature:operator][feature:state][series:value][series:reference][scalar:i64]"
          "[guarantee:ordinary][binding:reference-to-value][transition:update]") {
    const auto lag_selected = [](wp<TS<bool>> condition) {
        const auto selected = operators::if_then_else(condition, operators::const_(i64{10}),
                                                       operators::const_(i64{20}));
        return operators::lag(selected);
    };

    CHECK(hg::run_graph(lag_selected, std::array{true, true, false, true})
              .equals<i64>({std::nullopt, std::nullopt, 10, 20}));
}

TEST_CASE("lag keeps an ordinary output for a const input",
          "[feature:operator][feature:state][series:value][scalar:i64][guarantee:const]"
          "[transition:first-tick]") {
    const auto graph = [] {
        const auto result = operators::lag(operators::const_(i64{7}));
        CHECK(&result.type() == &TS<i64>::type());
        return result;
    };

    CHECK(hg::run_graph(graph).equals<i64>({std::nullopt}));
}

TEST_CASE("lag state is independent across nested graph instances",
          "[feature:operator][feature:state][feature:nested-graph][series:value][scalar:i64]"
          "[guarantee:ordinary][shape:nested]") {
    const auto delayed = graph("name"_n = "delayed_value", [](wp<TS<i64>> value) {
        return wp<TS<i64>>{operators::lag(value)};
    });
    const auto combine = [&](wp<TS<i64>> lhs, wp<TS<i64>> rhs, wp<TS<bool>> run) {
        return operators::add(nested(delayed, run, lhs), nested(delayed, run, rhs));
    };

    CHECK(hg::run_graph(combine, std::array<i64, 3>{1, 2, 3}, std::array<i64, 3>{10, 20, 30},
                              std::array{true, true, true})
              .equals<i64>({std::nullopt, 11, 22}));
}

TEST_CASE("runtime-resolved lag state is independent across nested graph instances",
          "[feature:operator][feature:state][feature:nested-graph][series:value][scalar:string]"
          "[guarantee:ordinary][shape:nested]") {
    const auto delayed = graph("name"_n = "delayed_text", [](wp<TS<string>> value) {
        return wp<TS<string>>{operators::lag(value)};
    });
    const auto combine = [&](wp<TS<string>> lhs, wp<TS<string>> rhs, wp<TS<bool>> run) {
        return operators::add(nested(delayed, run, lhs), nested(delayed, run, rhs));
    };

    CHECK(hg::run_graph(combine, std::array<std::string, 2>{"left", "next"},
                              std::array<std::string, 2>{"right", "next"}, std::array{true, true})
              .equals<string>({std::nullopt, "leftright"}));
}
