#include <hg/graph.hpp>
#include <hg/graph/compiled_graph.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/runtime_graph.hpp>
#include <hg/graph/runtime_graph_input.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/details/evaluation_scratch.hpp>
#include <hg/literal/value.hpp>
#include <hg/map.hpp>
#include <hg/mesh.hpp>
#include <hg/nested.hpp>
#include <hg/node.hpp>
#include <hg/operators.hpp>
#include <hg/run_graph.hpp>
#include <hg/service.hpp>
#include <hg/service_catalogue.hpp>
#include <hg/switch.hpp>
#include <hg/try_except.hpp>
#include <hg/time_series/time_series_runtime_type.hpp>
#include <hg/wall_clock.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using namespace hg;

TEST_CASE("try_except wraps a graph and forwards its output reference",
          "[feature:try-except][feature:nested-graph][series:reference][shape:nested]") {
    const auto identity = graph([](wp<TS<i64>> input) { return input; });
    const auto wrapped = graph([&](wp<TS<i64>> input) {
        const auto captured = try_except(identity, input);
        return operators::getattr(captured, util::symbol{"out"});
    });

    CHECK(run_graph(wrapped, {4, 7, 9}).equals<i64>({4, 7, 9}));
}

TEST_CASE("try_except converts a typed callable to a graph and forwards its output",
          "[feature:try-except][feature:nested-graph][series:reference][shape:nested]") {
    const auto wrapped = [](wp<TS<i64>> input) {
        const auto captured = try_except([](wp<TS<i64>> value) { return value; }, input);
        return operators::getattr(captured, util::symbol{"out"});
    };

    CHECK(run_graph(wrapped, {4, 7, 9}).equals<i64>({4, 7, 9}));
}

TEST_CASE("try_except moves a captured callable into its graph",
          "[feature:try-except][feature:nested-graph][series:reference][shape:nested]") {
    const auto wrapped = [](wp<TS<i64>> input) {
        auto callable = [amount = std::make_unique<i64>(5)](wp<TS<i64>> value) {
            return operators::default_(value, *amount);
        };
        const auto captured = try_except(std::move(callable), input);
        return operators::getattr(captured, util::symbol{"out"});
    };

    CHECK(run_graph(wrapped, {literal::INVALID, 7, literal::INVALID}).equals<i64>({5, 7, 5}));
}

TEST_CASE("try_except converts a zero-argument callable to a graph",
          "[feature:try-except][feature:nested-graph][series:reference][shape:source]") {
    const auto wrapped = [] {
        const auto captured = try_except([] { return operators::const_(i64{42}); });
        return operators::getattr(captured, util::symbol{"out"});
    };

    CHECK(run_graph(wrapped).equals<i64>({42}));
}

TEST_CASE("try_except wraps a wiring operator directly",
          "[feature:try-except][feature:operator][feature:nested-graph][series:reference][shape:nested]") {
    const auto wrapped = [](wp<TS<i64>> input) {
        const auto captured = try_except(operators::default_, input, i64{5});
        return operators::getattr(captured, util::symbol{"out"});
    };

    CHECK(run_graph(wrapped, {1, literal::INVALID, 3}).equals<i64>({1, 5, 3}));
}

TEST_CASE("try_except converts a callable with mixed scalar and time-series arguments",
          "[feature:try-except][feature:nested-graph][series:reference][shape:nested]") {
    const auto wrapped = [](wp<TS<i64>> input) {
        const auto captured = try_except([](wp<TS<i64>> value, i64 fallback) {
            return operators::default_(value, fallback);
        }, input, i64{5});
        return operators::getattr(captured, util::symbol{"out"});
    };

    CHECK(run_graph(wrapped, {4, literal::INVALID, 9}).equals<i64>({4, 5, 9}));
}

TEST_CASE("try_except wires different callable captures from the same call site",
          "[feature:try-except][feature:nested-graph][series:reference][shape:multiple]") {
    const auto encode = node([](i64 first, i64 second) { return first * 10 + second; });
    const auto wrapped = [&](wp<TS<i64>> input) {
        const auto with_fallback = [&](i64 fallback) {
            const auto callable = [fallback](wp<TS<i64>> value) {
                return operators::default_(value, fallback);
            };
            const auto captured = try_except(callable, input);
            return operators::getattr(captured, util::symbol{"out"});
        };

        return encode(with_fallback(5), with_fallback(7));
    };

    CHECK(run_graph(wrapped, {literal::INVALID}).equals<i64>({57}));
}

TEST_CASE("try_except retains literal time-series graph arguments",
          "[feature:try-except][feature:nested-graph][series:reference][shape:nested]") {
    const auto identity = graph([](wp<TS<i64>> input) { return input; });
    const auto wrapped = graph([&] {
        const auto captured = try_except(identity, Literal(i64{42}));
        return operators::getattr(captured, util::symbol{"out"});
    });
    const auto nested_wrapped = graph([&] { return nested(identity, true, Literal(i64{42})); });

    CHECK(run_graph(wrapped).equals<i64>({42}));
    CHECK(run_graph(nested_wrapped).equals<i64>({42}));
}

TEST_CASE("try_except forwards collection literals to a TSL graph parameter",
          "[feature:try-except][feature:nested-graph][series:fixed-tsl][feature:graph-argument]") {
    const auto identity = graph([](wp<TSL<TS<i64>, 2>> values) { return values; });
    const auto inspect = node([](In<TSL<TS<i64>, 2>> values) {
        return values[0].value() * 10 + values[1].value();
    });
    const auto wrapped = graph([&] {
        const auto captured = try_except(identity, Literal{{0, i64{1}}, {1, i64{2}}});
        return inspect(operators::getattr(captured, util::symbol{"out"}));
    });

    CHECK(run_graph(wrapped).equals<i64>({12}));
}

TEST_CASE("try_except forwards partially invalid collection literals",
          "[feature:try-except][feature:nested-graph][series:fixed-tsl][transition:invalidation]") {
    const auto identity = graph([](wp<TSL<TS<i64>, 2>> values) { return values; });
    const auto inspect = node([](In<TSL<TS<i64>, 2>> values) {
        return (values[0].valid() ? i64{100} : i64{}) + values[1].value();
    });
    const auto wrapped = graph([&] {
        const auto captured = try_except(identity, Literal{{0, literal::INVALID}, {1, i64{2}}});
        return inspect(operators::getattr(captured, util::symbol{"out"}));
    });

    CHECK(run_graph(wrapped).equals<i64>({2}));
}

TEST_CASE("try_except forwards root invalid literals to the declared time-series type",
          "[feature:try-except][feature:nested-graph][series:value][transition:invalidation]") {
    const auto identity = graph([](wp<TS<i64>> value) { return value; });
    const auto is_valid = node([](In<TS<i64>, optional> value) { return value.valid(); });
    const auto wrapped = graph([&] {
        const auto captured = try_except(identity, Literal(literal::INVALID));
        return is_valid(operators::getattr(captured, util::symbol{"out"}));
    });

    CHECK(run_graph(wrapped).equals<bool>({false}));
}

TEST_CASE("try_except forwards named string arguments and omitted graph defaults",
          "[feature:try-except][feature:nested-graph][feature:wiring-defaults][scalar:string]"
          "[validity:optional][schema:named]") {
    using namespace hg::literals;

    const auto add_arguments = node([](i64 value, std::string label, std::optional<i64> offset) {
        return value + static_cast<i64>(label.size()) + offset.value_or(0);
    });
    const auto child = graph(
        {"input"_n, "label"_n = std::string{"default"}, "offset"_n = std::optional<i64>{}},
        [&](wp<TS<i64>> input, std::string label, std::optional<i64> offset) {
            return add_arguments(input, std::move(label), offset);
        });
    const auto wrapped = [&](wp<TS<i64>> input) {
        const auto captured = try_except(child, input, "label"_n = std::string{"xy"});
        return operators::getattr(captured, util::symbol{"out"});
    };

    CHECK(run_graph(wrapped, {1, 2}).equals<i64>({3, 4}));
}

TEST_CASE("try_except captures a sink failure and keeps each child instance stopped",
          "[feature:try-except][feature:nested-graph][series:tsb][shape:sink]"
          "[transition:update][transition:stop]") {
    auto evaluations = std::size_t{};
    const auto fail = node([&](i64 value) {
        ++evaluations;
        if (value == 2) {
            throw std::runtime_error{"sink failure"};
        }
    });
    const auto observe = node([](In<TS<i64>> trigger, In<TS<NodeError>, optional> exception) {
        (void)trigger;
        if (!exception.valid()) {
            return i64{};
        }
        const auto fields = exception.value();
        return scalar_cast<string>(fields[0]).value() == "sink failure" ? i64{1} : i64{2};
    });
    const auto wrapped = [&](wp<TS<i64>> input) {
        return observe(input, try_except([&](wp<TS<i64>> value) { fail(value); }, input));
    };

    CHECK(run_graph(wrapped, {1, 2, 3}).equals<i64>({0, 1, 1}));
    CHECK(evaluations == 2);
}

struct graph_try_except_cancellable_aggregate {
    static inline auto cancellation_count = std::size_t{};
    static inline auto received_valid_context = false;
    static inline const RuntimeGraph *evaluation_graph{};
    static inline auto evaluation_node_index = std::size_t{};

    In<TS<i64>> input;

    void evaluate(EvaluationContext *context) const {
        evaluation_graph = &context->runtime_graph();
        evaluation_node_index = context->node_index();
        throw std::runtime_error{"aggregate evaluation failed"};
    }

    void cancel_evaluation(EvaluationContext *context) const noexcept {
        ++cancellation_count;
        received_valid_context = context != nullptr && &context->runtime_graph() == evaluation_graph &&
                                 context->node_index() == evaluation_node_index;
    }
};

TEST_CASE("try_except invokes aggregate cancellation with the failed node context",
          "[feature:try-except][feature:node-api][feature:nested-graph][feature:scheduling]"
          "[transition:lifecycle]") {
    graph_try_except_cancellable_aggregate::cancellation_count = 0;
    graph_try_except_cancellable_aggregate::received_valid_context = false;
    graph_try_except_cancellable_aggregate::evaluation_graph = nullptr;
    graph_try_except_cancellable_aggregate::evaluation_node_index = 0;

    const auto throwing = node<graph_try_except_cancellable_aggregate>();
    const auto child = graph([&](wp<TS<i64>> input) {
        throwing(input);
    });
    const auto observe = node([](In<TS<NodeError>, optional> exception) { return exception.valid() ? 1 : 0; });
    const auto wrapped = [&](wp<TS<i64>> input) {
        const auto captured = try_except(child, input);
        return observe(captured);
    };

    CHECK(run_graph(wrapped, {1}).equals<i64>({1}));
    CHECK(graph_try_except_cancellable_aggregate::cancellation_count == 1);
    CHECK(graph_try_except_cancellable_aggregate::received_valid_context);
}

TEST_CASE("try_except forwards collection graph outputs by reference",
          "[feature:try-except][feature:nested-graph][series:tsd][shape:nested]"
          "[binding:reference-to-reference][transition:update]") {
    const auto child = graph([](wp<TSD<i64, TS<i64>>> values) { return values; });
    const auto wrapped = [&](wp<TSD<i64, TS<i64>>> values) {
        const auto captured = try_except(child, values);
        return operators::getattr(captured, util::symbol{"out"});
    };

    CHECK(run_graph(wrapped, {{{1, 10}, {2, 20}}, {{1, 11}}, {{2, literal::REMOVE}}})
              .equals({{{1, 10}, {2, 20}}, {{1, 11}}, {{2, literal::REMOVE}}}));
}

TEST_CASE("try_except forwards inherited context time series",
          "[feature:try-except][feature:nested-graph][feature:context-time-series]"
          "[binding:reference-to-reference][transition:update][shape:doubly-nested]") {
    using namespace hg::literals;

    const auto add_context = node(
        [](In<TS<i64>> value, In<TS<i64>, "offset"_n, context> offset) { return *value + *offset; });
    const auto child = graph([&](wp<TS<i64>> input) { return add_context(input); });
    const auto wrapped = [&](wp<TS<i64>> input, wp<TS<i64>> offset) {
        auto context_scope = with_context("offset"_n = offset);
        const auto captured = try_except(child, input);
        return operators::getattr(captured, util::symbol{"out"});
    };

    CHECK(run_graph(wrapped, {1, 2}, {10, 20}).equals<i64>({11, 22}));
}

TEST_CASE("try_except returns a TSD item reference across removal and re-addition",
          "[feature:try-except][feature:nested-graph][feature:reference][series:tsd]"
          "[transition:update][transition:invalidation][transition:revalidation]") {
    const auto select_item = graph([](wp<TSD<i64, TS<i64>>> values, wp<TS<i64>> key) {
        return values[key];
    });
    const auto wrapped = [&](wp<TSD<i64, TS<i64>>> values, wp<TS<i64>> key) {
        const auto captured = try_except(select_item, values, key);
        return operators::getattr(captured, util::symbol{"out"});
    };

    const auto actual = run_graph(wrapped, {{{1, 10}}, {{1, literal::REMOVE}}, {{1, 20}}}, {1, 1, 1});
    CHECK(actual.equals({10, literal::INVALID, 20}));
}

TEST_CASE("try_except returns an inherited context time series directly",
          "[feature:try-except][feature:nested-graph][feature:context-time-series]"
          "[transition:update][transition:invalidation][transition:revalidation]") {
    using namespace hg::literals;

    const auto child = graph("name"_n = "returned_context", [](wp<TS<i64>, "value"_n, context> value) {
        return value;
    });
    const auto wrapped = [&](wp<TS<i64>> value) {
        auto context_scope = with_context("value"_n = value);
        const auto captured = try_except(child);
        return operators::getattr(captured, util::symbol{"out"});
    };

    CHECK(run_graph(wrapped, {2, literal::INVALID, 8}).equals({2, literal::INVALID, 8}));
}

TEST_CASE("try_except forwards inherited service requirements",
          "[feature:try-except][feature:nested-graph][feature:service][transition:start]") {
    const auto service = reference_service<auto()->TS<i64>>{"base"};
    const auto implementation = graph([&] { return operators::const_(i64{40}); });
    auto catalogue = ServiceCatalogue{};
    catalogue.register_impl(service, implementation);

    const auto add = node([](i64 first, i64 second) { return first + second; });
    const auto child = graph([&](wp<TS<i64>> input) { return add(service(), input); });
    const auto wrapped = [&](wp<TS<i64>> input) {
        const auto captured = try_except(child, input);
        return operators::getattr(captured, util::symbol{"out"});
    };

    CHECK(run_graph(wrapped, GraphRunOptions{.services = &catalogue}, {1, 2}).equals<i64>({41, 42}));
}

TEST_CASE("try_except follows a retargeted and revalidated input reference",
          "[feature:try-except][feature:nested-graph][feature:switch][feature:reference]"
          "[transition:update][transition:invalidation][transition:revalidation]"
          "[binding:reference-to-reference]") {
    using namespace hg::literals;

    const auto identity = graph([](wp<TS<i64>> input) { return input; });
    const auto observe = node([](In<TS<bool>> selector, In<TS<i64>, optional> value) {
        (void)selector;
        return value.valid() ? value.value() : i64{-1};
    });
    const auto wrapped = [&](wp<TS<bool>> selector, wp<TS<i64>> first, wp<TS<i64>> second) {
        const auto selected = switch_(selector,
                                      cases{case_(true, [](auto first, auto) { return first; }),
                                            case_(false, [](auto, auto second) { return second; })},
                                      first, second);
        const auto captured = try_except(identity, selected.as<TS<i64>>());
        return observe(selector, operators::getattr(captured, util::symbol{"out"}));
    };

    CHECK(run_graph(wrapped, {true, false, false, true}, {10, 11, 12, 13},
                    {20, literal::INVALID, 22, 23})
              .equals<i64>({10, -1, 22, 13}));
}

TEST_CASE("try_except publishes invalidation after a later input retarget fails",
          "[feature:try-except][feature:nested-graph][feature:switch][feature:reference]"
          "[transition:update][transition:invalidation][binding:reference-to-reference]") {
    using namespace hg::literals;

    const auto fail_when_false = node([](bool selected) {
        if (!selected) {
            throw std::runtime_error{"selected invalid input"};
        }
        return i64{};
    });
    const auto child = graph([&](wp<TS<i64>> input, wp<TS<bool>> selector) {
        (void)fail_when_false(selector);
        return input;
    });
    const auto observe = node([](In<TS<bool>> selector, In<TS<i64>, optional> value,
                                 In<TS<NodeError>, optional> exception) {
        (void)selector;
        if (exception.valid()) {
            return value.valid() ? value.value() + 100 : i64{-100};
        }
        return value.valid() ? value.value() : i64{-1};
    });
    const auto wrapped = [&](wp<TS<bool>> selector, wp<TS<i64>> first, wp<TS<i64>> second) {
        const auto selected = switch_(selector,
                                      cases{case_(true, [](auto first, auto) { return first; }),
                                            case_(false, [](auto, auto second) { return second; })},
                                      first, second);
        const auto captured = try_except(child, selected.as<TS<i64>>(), selector);
        return observe(selector, operators::getattr(captured, util::symbol{"out"}),
                       operators::getattr(captured, util::symbol{"exception"}));
    };

    CHECK(run_graph(wrapped, {true, false}, {10, 11}, {20, literal::INVALID}).equals<i64>({10, -100}));
}

TEST_CASE("try_except preserves an input-validity check after a sibling failure",
          "[feature:try-except][feature:nested-graph][feature:reference][feature:invalidation]"
          "[series:tsd][transition:removal][transition:update]") {
    using namespace hg::literals;

    const auto fail_on_two = node([](i64 trigger) {
        if (trigger == 2) {
            throw std::runtime_error{"validity-check sibling failure"};
        }
    });
    const auto copy = node([](i64 value) { return value; });
    const auto child = graph([&](wp<TSD<i64, TS<i64>>> values, wp<TS<i64>> trigger) {
        fail_on_two(trigger);
        return copy(values[i64{1}]);
    });
    const auto observe = node([](In<TS<i64>> trigger, In<TS<i64>, optional> value,
                                 In<TS<NodeError>, optional> exception) {
        (void)trigger;
        return (value.valid() ? value.value() : i64{-1}) + (exception.valid() ? i64{100} : i64{});
    });
    const auto wrapped = [&](wp<TSD<i64, TS<i64>>> values, wp<TS<i64>> trigger) {
        const auto captured = try_except(child, values, trigger,
                                         "invalidate_output"_n = false, "keep_running"_n = true);
        return observe(trigger, operators::getattr(captured, util::symbol{"out"}),
                       operators::getattr(captured, util::symbol{"exception"}));
    };

    const auto actual = run_graph(wrapped, {{{1, 10}}, {{1, literal::REMOVE}}, literal::SKIP}, {1, 2, 3});
    CHECK(actual.equals<i64>({10, 99, 99}));
}

TEST_CASE("mapped try_except instances fail independently and restart after item removal",
          "[feature:try-except][feature:map][feature:nested-graph][feature:reference]"
          "[series:tsd][transition:update][transition:removal][transition:restart][shape:doubly-nested]") {
    const auto multiply_or_fail = node([](i64 value) {
        if (value == 99) {
            throw std::runtime_error{"mapped failure"};
        }
        return value * 10;
    });
    const auto child = graph([&](wp<TS<i64>> value) { return multiply_or_fail(value); });
    const auto capture = graph([&](wp<TS<i64>> value) {
        const auto result = try_except(child, value);
        return operators::getattr(result, util::symbol{"out"});
    });
    const auto copy = node([](In<TSD<i64, TS<i64>>> input, Out<TSD<i64, TS<i64>>> output) {
        output.copy_tick(input);
    });
    const auto wrapped = [&](wp<TSD<i64, TS<i64>>> values) { return copy(map(capture, values)); };

    const auto actual = run_graph(
        wrapped, {{{1, 1}, {2, 2}}, {{1, 99}, {2, 3}}, {{1, literal::REMOVE}, {2, 4}}, {{1, 5}, {2, 5}}});
    CHECK(actual.equals({{{1, 10}, {2, 20}}, {{1, literal::INVALID}, {2, 30}},
                         {{1, literal::REMOVE}, {2, 40}}, {{1, 50}, {2, 50}}}));
}

TEST_CASE("switch cases own independent try_except instances and recreate them on selection",
          "[feature:try-except][feature:switch][feature:nested-graph][feature:reference]"
          "[transition:update][transition:restart][shape:nested]") {
    const auto multiply_or_fail = node([](i64 value) {
        if (value == 99) {
            throw std::runtime_error{"selected branch failure"};
        }
        return value * 10;
    });
    const auto child = graph([&](wp<TS<i64>> value) { return multiply_or_fail(value); });
    const auto capture = graph([&](wp<TS<i64>> value) {
        const auto result = try_except(child, value);
        return operators::getattr(result, util::symbol{"out"});
    });
    const auto wrapped = [&](wp<TS<i64>> selector, wp<TS<i64>> value) {
        return switch_(selector, cases{case_(1, capture), case_(2, capture)}, value);
    };

    CHECK(run_graph(wrapped, {1, 2, 1, 2, 1}, {1, 2, 99, 3, 4})
              .equals<i64>({10, 20, std::nullopt, 30, 40}));
}

struct graph_try_except_start_failure {
    Out<TS<i64>> output;

    void start() const {
        output.set(1);
        throw std::runtime_error{"child start failure"};
    }
};

struct graph_try_except_pending_then_throw {
    static inline auto evaluations = std::size_t{};
    static inline auto cancellations = std::size_t{};

    void start(EvaluationContext *context) const { context->schedule_now(); }

    bool evaluate() const {
        ++evaluations;
        if (evaluations == 1) {
            return false;
        }
        throw std::runtime_error{"resumed child failure"};
    }

    void cancel_evaluation() const noexcept { ++cancellations; }
};

TEST_CASE("try_except cancels a resumed child callback exactly once when it throws",
          "[feature:try-except][feature:nested-graph][feature:scheduling]"
          "[transition:lifecycle][shape:nested]") {
    graph_try_except_pending_then_throw::evaluations = 0;
    graph_try_except_pending_then_throw::cancellations = 0;

    const auto child_node = node<graph_try_except_pending_then_throw>();
    const auto child = graph([&] { child_node(); });
    auto wiring = GraphWiring{};
    {
        auto wiring_context = WiringContext{wiring};
        (void)try_except(child);
    }
    wiring.finalize();
    const auto compiled = CompiledGraph{wiring};
    auto global_state = GlobalState{};
    auto runtime = RuntimeGraph{compiled, global_state};
    const auto evaluation_time = MIN_DT + std::chrono::microseconds{1};
    auto scratch = details::EvaluationScratch{runtime.allocation().memory_resource()};
    auto global_context = runtime.make_global_evaluation_context(global_state, scratch, SystemWallClock::instance());
    auto context = EvaluationContext{global_context, evaluation_time, runtime};

    runtime.start(context);
    CHECK_FALSE(runtime.evaluate(context));
    CHECK(runtime.evaluate(context));
    CHECK(graph_try_except_pending_then_throw::evaluations == 2);
    CHECK(graph_try_except_pending_then_throw::cancellations == 1);
    runtime.stop(context);
    runtime.finalize(context);
}

TEST_CASE("try_except leaves child startup failures outside the capture boundary",
          "[feature:try-except][feature:nested-graph][feature:lifecycle][transition:start]") {
    const auto child_node = node<graph_try_except_start_failure>();
    const auto child = graph([&] { return child_node(); });
    const auto wrapped = [&] {
        const auto captured = try_except(child);
        return operators::getattr(captured, util::symbol{"out"});
    };

    CHECK_THROWS_AS(run_graph(wrapped), std::runtime_error);
}

struct graph_try_except_invalidation_failure {
    In<TS<i64>> input;
    Out<TS<i64>> output;

    void evaluate() const { output.set(input.value()); }
    void on_invalidation() const { throw std::runtime_error{"child invalidation failure"}; }
};

TEST_CASE("try_except captures child invalidation failures",
          "[feature:try-except][feature:nested-graph][feature:invalidation]"
          "[transition:invalidation][transition:update]") {
    using namespace hg::literals;

    const auto child_node = node<graph_try_except_invalidation_failure>();
    const auto child = graph([&](wp<TS<i64>> input) { return child_node(input); });
    const auto observe = node([](In<TS<i64>, optional> trigger, In<TS<NodeError>, optional> exception) {
        (void)trigger;
        return exception.valid() ? i64{1} : i64{};
    });
    const auto wrapped = [&](wp<TS<i64>> input) {
        const auto captured = try_except(child, input);
        return observe(input, operators::getattr(captured, util::symbol{"exception"}));
    };

    CHECK(run_graph(wrapped, {1, literal::INVALID}).equals<i64>({0, 1}));
}

TEST_CASE("try_except catches child evaluation failure and does not restart the graph",
          "[feature:try-except][feature:nested-graph][series:tsb][shape:nested][transition:update]") {
    using namespace hg::literals;

    auto evaluations = std::size_t{};
    const auto sometimes_fails = node([&](i64 value) {
        ++evaluations;
        if (value == 2) {
            throw std::runtime_error{"child evaluation failed"};
        }
        return value * 10;
    });
    const auto observe = node([](In<TS<i64>> trigger, i64 value, In<TS<NodeError>, optional> exception) {
        (void)trigger;
        if (!exception.valid()) {
            return value;
        }

        const auto fields = exception.value();
        const auto message = scalar_cast<string>(fields[0]).value();
        const auto path = scalar_cast<string>(fields[1]).value();
        return value + (message == "child evaluation failed" && !path.empty() ? 100 : 1000);
    });
    const auto wrapped = graph([&](wp<TS<i64>> input) {
        const auto captured = try_except([&](wp<TS<i64>> value) { return sometimes_fails(value); }, input,
                                         "invalidate_output"_n = false);
        return observe(input, operators::getattr(captured, util::symbol{"out"}),
                       operators::getattr(captured, util::symbol{"exception"}));
    });

    CHECK(run_graph(wrapped, {1, 2, 3}).equals<i64>({10, 110, 110}));
    CHECK(evaluations == 2);
}

struct GraphTryExceptKeepRunningNode {
    static constexpr bool uses_timed_scheduling = true;

    static inline auto evaluations = std::vector<std::pair<EvaluationTime, i64>>{};
    static inline auto starts = std::size_t{};
    static inline auto stops = std::size_t{};

    In<TS<i64>> input;
    Out<TS<i64>> output;

    void start(EvaluationContext *context) const {
        ++starts;
        context->schedule_at(context->evaluation_time() + std::chrono::microseconds{4});
    }

    void evaluate(EvaluationContext *context) const {
        const auto value = input.value();
        evaluations.emplace_back(context->evaluation_time(), value);
        if (value == 2) {
            throw std::runtime_error{"kept child failure"};
        }
        output.set(value);
    }

    void stop() const noexcept { ++stops; }
};

TEST_CASE("try_except invalidates graph output by default and keeps a requested graph running",
          "[feature:try-except][feature:nested-graph][feature:invalidation][feature:timed-scheduling]"
          "[series:reference][transition:update][transition:invalidation][transition:revalidation]") {
    using namespace hg::literals;

    GraphTryExceptKeepRunningNode::evaluations.clear();
    GraphTryExceptKeepRunningNode::starts = 0;
    GraphTryExceptKeepRunningNode::stops = 0;
    const auto risky_node = node<GraphTryExceptKeepRunningNode>();
    const auto observe = node([](In<TS<i64>> trigger, In<TS<i64>, optional> output,
                                 In<TS<NodeError>, optional> exception) {
        (void)trigger;
        return (output.valid() ? output.value() : i64{-1}) + (exception.valid() ? i64{100} : i64{});
    });
    const auto wrapped = [&](wp<TS<i64>> input) {
        const auto captured = try_except([&](wp<TS<i64>> value) { return risky_node(value); }, input,
                                         "keep_running"_n = true);
        return observe(input, operators::getattr(captured, util::symbol{"out"}),
                       operators::getattr(captured, util::symbol{"exception"}));
    };

    const auto start_time = MIN_DT + std::chrono::microseconds{10};
    const auto actual = run_graph(wrapped, GraphRunOptions{.start_time = start_time},
                                  {1, 2, 3, 4, literal::SKIP});

    CHECK(actual.equals<i64>({1, 99, 103, 104, 104}));
    CHECK(GraphTryExceptKeepRunningNode::starts == 1);
    CHECK(GraphTryExceptKeepRunningNode::stops == 1);
    REQUIRE(GraphTryExceptKeepRunningNode::evaluations.size() == 5);
    CHECK(GraphTryExceptKeepRunningNode::evaluations[1] ==
          std::pair{start_time + std::chrono::microseconds{1}, i64{2}});
    CHECK(GraphTryExceptKeepRunningNode::evaluations.back() ==
          std::pair{start_time + std::chrono::microseconds{4}, i64{4}});
}

TEST_CASE("try_except propagates a nested branch startup failure past its ancestor node callback",
          "[feature:try-except][feature:map][feature:nested-graph][feature:lifecycle]"
          "[transition:start][shape:doubly-nested]") {
    using namespace hg::literals;

    auto later_evaluations = std::size_t{};
    const auto branch_start_failure = node<graph_try_except_start_failure>();
    const auto branch = graph([&](wp<TS<i64>> value) {
        (void)branch_start_failure();
        return value;
    });
    const auto evaluate_later = node([&](i64 value) {
        ++later_evaluations;
        return value;
    });
    const auto child = graph([&](wp<TSD<i64, TS<i64>>> values, wp<TS<i64>> trigger) {
        (void)map(branch, values);
        return evaluate_later(trigger);
    });
    const auto observe = node([](In<TS<i64>> trigger, In<TS<i64>, optional> value,
                                 In<TS<NodeError>, optional> exception) {
        (void)trigger;
        return (value.valid() ? value.value() : i64{-1}) + (exception.valid() ? i64{100} : i64{});
    });
    const auto wrapped = [&](wp<TSD<i64, TS<i64>>> values, wp<TS<i64>> trigger) {
        const auto captured = try_except(child, values, trigger, "keep_running"_n = true);
        return observe(trigger, operators::getattr(captured, util::symbol{"out"}),
                       operators::getattr(captured, util::symbol{"exception"}));
    };

    const auto actual = run_graph(wrapped, {{{1, 42}}, {{1, 43}}}, {7, 8});
    CAPTURE(actual);
    CHECK(actual.equals<i64>({99, 99}));
    CHECK(later_evaluations == 1);
}

TEST_CASE("try_except reports the first failure when it keeps evaluating sibling nodes",
          "[feature:try-except][feature:nested-graph][transition:update]") {
    using namespace hg::literals;

    auto first_evaluations = std::size_t{};
    auto second_evaluations = std::size_t{};
    const auto fail_first = node([&](i64) {
        ++first_evaluations;
        throw std::runtime_error{"first failure"};
    });
    const auto fail_second = node([&](i64) {
        ++second_evaluations;
        throw std::runtime_error{"second failure"};
    });
    const auto child = graph([&](wp<TS<i64>> input) {
        fail_first(input);
        fail_second(input);
        return input;
    });
    const auto observe = node([](In<TS<NodeError>, optional> exception) {
        if (!exception.valid()) {
            return i64{};
        }
        const auto fields = exception.value();
        return scalar_cast<string>(fields[0]).value() == "first failure" ? i64{1} : i64{-1};
    });
    const auto wrapped = [&](wp<TS<i64>> input) {
        const auto captured = try_except(child, input, "keep_running"_n = true);
        return observe(operators::getattr(captured, util::symbol{"exception"}));
    };

    CHECK(run_graph(wrapped, {7}).equals<i64>({1}));
    CHECK(first_evaluations == 1);
    CHECK(second_evaluations == 1);
}

TEST_CASE("try_except leaves a graph output unpublished when a later sibling fails",
          "[feature:try-except][feature:nested-graph][feature:reference][series:tsb]"
          "[shape:nested][transition:first-tick][transition:invalidation]") {
    using namespace hg::literals;

    auto events = std::vector<std::string>{};
    const auto output = node([&](i64 value) {
        events.emplace_back("output");
        return value * 10;
    });
    const auto fail = node([&](i64 value) {
        (void)value;
        events.emplace_back("fail");
        throw std::runtime_error{"sibling failure"};
    });
    const auto child = graph([&](wp<TS<i64>> input) {
        const auto result = output(input);
        fail(input);
        return result;
    });
    const auto observe = node([](In<TS<i64>> trigger, In<TS<i64>, optional> value,
                                 In<TS<NodeError>, optional> exception) {
        (void)trigger;
        if (!exception.valid()) {
            return value.valid() ? value.value() : i64{-1000};
        }
        return value.valid() ? value.value() + 100 : i64{-1000};
    });
    const auto wrapped = [&](wp<TS<i64>> input) {
        const auto captured = try_except(child, input, "invalidate_output"_n = false);
        return observe(input, operators::getattr(captured, util::symbol{"out"}),
                       operators::getattr(captured, util::symbol{"exception"}));
    };

    const auto actual = run_graph(wrapped, {1});
    CAPTURE(actual);
    CHECK(actual.equals<i64>({-1000}));
    CHECK(events == std::vector<std::string>{"output", "fail"});
}

struct graph_try_except_output_then_failure {
    In<TS<i64>> input;
    Out<TS<i64>> output;

    void evaluate() const {
        output.set(input.value());
        if (*input == 2) {
            throw std::runtime_error{"output update before failure"};
        }
    }
};

TEST_CASE("try_except retains output mutation made before a producing node throws",
          "[feature:try-except][feature:nested-graph][feature:reference][series:tsb]"
          "[shape:nested][transition:update]") {
    using namespace hg::literals;

    const auto child_node = node<graph_try_except_output_then_failure>();
    const auto child = graph([&](wp<TS<i64>> input) { return child_node(input); });
    const auto observe = node([](In<TS<i64>> trigger, In<TS<i64>, optional> value,
                                 In<TS<NodeError>, optional> exception) {
        (void)trigger;
        return value.value() + (exception.valid() ? 100 : 0);
    });
    const auto wrapped = [&](wp<TS<i64>> input) {
        const auto captured = try_except(child, input, "invalidate_output"_n = false);
        return observe(input, operators::getattr(captured, util::symbol{"out"}),
                       operators::getattr(captured, util::symbol{"exception"}));
    };

    CHECK(run_graph(wrapped, {1, 2, 3}).equals<i64>({1, 102, 102}));
}

TEST_CASE("try_except graph definitions retain distinct output policies",
          "[feature:try-except][feature:nested-graph][feature:invalidation][series:reference]"
          "[transition:invalidation]") {
    using namespace hg::literals;

    const auto sometimes_fails = node([](i64 value) {
        if (value == 2) {
            throw std::runtime_error{"child evaluation failed"};
        }
        return value * 10;
    });
    const auto child = graph([&](wp<TS<i64>> input) { return sometimes_fails(input); });
    const auto observe = node([](In<TS<i64>, optional> preserved, In<TS<i64>, optional> invalidated) {
        return (preserved.valid() ? 1 : 0) + (invalidated.valid() ? 2 : 0);
    });
    const auto wrapped = graph([&](wp<TS<i64>> input) {
        const auto preserved = try_except(child, input, "invalidate_output"_n = false);
        const auto invalidated = try_except(child, input, "invalidate_output"_n = true);
        return observe(operators::getattr(preserved, util::symbol{"out"}),
                       operators::getattr(invalidated, util::symbol{"out"}));
    });

    CHECK(run_graph(wrapped, {1, 2}).equals<i64>({3, 1}));
}

TEST_CASE("graph try_except can invalidate a const output reference and accepts sink output",
          "[feature:try-except][feature:nested-graph][feature:invalidation][feature:reference]"
          "[guarantee:const][shape:sink]") {
    using namespace hg::literals;

    const auto fail_on_two = node([](i64 value) {
        if (value == 2) {
            throw std::runtime_error{"const output failure"};
        }
    });
    const auto const_output = graph([&](wp<TS<i64>> input) {
        fail_on_two(input);
        return operators::const_(i64{42});
    });
    const auto observe = node([](In<TS<i64>> trigger, In<TS<i64>, optional> value) {
        (void)trigger;
        return value.valid() ? value.value() : i64{-1};
    });
    const auto with_const_output = [&](wp<TS<i64>> input) {
        const auto captured = try_except(const_output, input, "invalidate_output"_n = true);
        return observe(input, operators::getattr(captured, util::symbol{"out"}));
    };

    CHECK(run_graph(with_const_output, {1, 2}).equals<i64>({42, -1}));

    const auto sink = node([](In<TS<i64>>) {});
    const auto sink_graph = graph([&](wp<TS<i64>> input) { sink(input); });
    const auto invalidate_sink = [&](wp<TS<i64>> input) {
        return try_except(sink_graph, input, "invalidate_output"_n = true);
    };

    CHECK(run_graph(invalidate_sink, {1}).equals<NodeError>({std::nullopt}));
}

TEST_CASE("graph try_except resumes a pending mesh dependency before publishing output",
          "[feature:try-except][feature:mesh][feature:nested-graph][feature:operator]"
          "[series:tsd][shape:nested][transition:update]") {
    using namespace hg::literals;

    auto events = std::vector<int>{};
    const auto record_dependency_key = node(
        [&events](In<TS<i64, TimeSeriesGuarantee::const_>> key, In<TS<i64>> dependency_key,
                  Out<TS<i64>> output) {
            events.push_back(static_cast<int>(*key * 10 + 1));
            output.set(*dependency_key);
        });
    const auto record_completion = node(
        [&events](In<TS<i64, TimeSeriesGuarantee::const_>> key, In<TS<i64>> value,
                  In<TS<i64>, optional> dependency, Out<TS<i64>> output) {
            events.push_back(static_cast<int>(*key * 10 + 2));
            output.set(*key + *value * 0 + (dependency.valid() ? *dependency : 0));
        });
    const auto child = graph([&](wp<TSD<i64, TS<i64>>> values, wp<TSD<i64, TS<i64>>> dependencies) {
        const auto result = mesh(
            [&](auto key, auto value, auto dependency_key) {
                const auto recorded_key = record_dependency_key(key, dependency_key);
                return record_completion(key, value, mesh()[recorded_key]);
            },
            values, dependencies, "__key_arg__"_n = 0);
        return result[i64{2}];
    });
    const auto wrapped = [&](wp<TSD<i64, TS<i64>>> values, wp<TSD<i64, TS<i64>>> dependencies) {
        const auto captured = try_except(child, values, dependencies);
        return operators::getattr(captured, util::symbol{"out"});
    };

    CHECK(run_graph(wrapped, {{{2, 20}, {1, 10}}}, {{{2, 1}}}).equals<i64>({3}));
    CHECK(events == std::vector{21, 12, 22});
}

TEST_CASE("try_except output resumes inside a mesh branch after its dependency completes",
          "[feature:try-except][feature:mesh][feature:nested-graph][feature:operator]"
          "[series:tsd][shape:nested][transition:update]") {
    const auto add_dependency = node([](i64 value, std::optional<i64> dependency) {
        return value + dependency.value_or(0);
    });
    const auto child = graph([&](wp<TS<i64>> value, wp<TS<i64>> dependency_key) {
        return add_dependency(value, mesh()[dependency_key]);
    });
    const auto tested = [&](wp<TSD<i64, TS<i64>>> values, wp<TSD<i64, TS<i64>>> dependencies) {
        const auto result = mesh(
            [&](auto value, auto dependency_key) {
                const auto captured = try_except(child, value, dependency_key);
                return operators::getattr(captured, util::symbol{"out"}).template as<TS<i64>>();
            },
            values, dependencies);
        return result[i64{2}];
    };

    CHECK(run_graph(tested, {{{2, 10}, {1, 1}}, {{2, 30}, {1, 3}}}, {{{2, 1}}, {{2, 1}}})
              .equals<i64>({11, 33}));
}

struct graph_try_except_mesh_branch_lifecycle {
    static inline auto starts = std::size_t{};

    void start() const { ++starts; }
    void evaluate() const {}
};

struct graph_try_except_delayed_mesh_value {
    static constexpr bool uses_timed_scheduling = true;

    In<TS<i64>, passive> value;
    Out<TS<i64>> output;

    void start(EvaluationContext *context) const {
        context->schedule_at(context->evaluation_time() + std::chrono::microseconds{2});
    }

    void evaluate() const { output.set(*value); }
};

TEST_CASE("try_except resumes a mesh branch when its dependency branch timer fires",
          "[feature:try-except][feature:mesh][feature:nested-graph][feature:timed-scheduling]"
          "[series:tsd][shape:nested][transition:update]") {
    const auto delayed = node<graph_try_except_delayed_mesh_value>();
    const auto add_dependency = node([](i64 value, std::optional<i64> dependency) {
        return value + dependency.value_or(0);
    });
    const auto child = graph([&](wp<TS<i64>> value, wp<TS<i64>> dependency_key) {
        return add_dependency(delayed(value), mesh()[dependency_key]);
    });
    const auto tested = [&](wp<TSD<i64, TS<i64>>> values, wp<TSD<i64, TS<i64>>> dependencies) {
        const auto result = mesh(
            [&](auto value, auto dependency_key) {
                const auto captured = try_except(child, value, dependency_key);
                return operators::getattr(captured, util::symbol{"out"}).template as<TS<i64>>();
            },
            values, dependencies);
        return result[i64{2}];
    };

    CHECK(run_graph(tested, {{{2, 10}, {1, 1}}}, {{{2, 1}}})
              .equals({literal::SKIP, literal::SKIP, 11}));
}

struct graph_try_except_throw_then_timer_mesh_value {
    static constexpr bool uses_timed_scheduling = true;

    static inline auto starts = std::size_t{};
    static inline auto dependency_evaluations = std::size_t{};
    static inline auto events = std::vector<int>{};

    In<TS<i64, TimeSeriesGuarantee::const_>> key;
    In<TS<i64>> value;
    Out<TS<i64>> output;

    void start() const { ++starts; }

    void evaluate(EvaluationContext *context) const {
        if (*key == 2) {
            ++dependency_evaluations;
            if (dependency_evaluations == 1) {
                events.push_back(21);
                context->schedule_at(context->evaluation_time() + std::chrono::microseconds{2});
                throw std::runtime_error{"mesh dependency failed before its timer"};
            }
            events.push_back(22);
        } else {
            events.push_back(11);
        }
        output.set(value.value());
    }
};

TEST_CASE("try_except resumes a suspended mesh dependent after its dependency recovers on a timer",
          "[feature:try-except][feature:mesh][feature:nested-graph][feature:timed-scheduling]"
          "[series:tsd][shape:nested][transition:update][transition:invalidation][transition:revalidation]") {
    using namespace hg::literals;

    graph_try_except_throw_then_timer_mesh_value::starts = 0;
    graph_try_except_throw_then_timer_mesh_value::dependency_evaluations = 0;
    graph_try_except_throw_then_timer_mesh_value::events.clear();

    const auto evaluate_mesh_value = node<graph_try_except_throw_then_timer_mesh_value>();
    const auto add_dependency = node([](In<TS<i64, TimeSeriesGuarantee::const_>> key, i64 value,
                                        std::optional<i64> dependency) {
        graph_try_except_throw_then_timer_mesh_value::events.push_back(*key == 1 ? 13 : 23);
        return value + dependency.value_or(0);
    });
    const auto child = graph([&](wp<TSD<i64, TS<i64>>> values, wp<TSD<i64, TS<i64>>> dependencies) {
        const auto result = mesh(
            [&](auto key, auto value, auto dependency_key) {
                return add_dependency(key, evaluate_mesh_value(key, value), mesh()[dependency_key]);
            },
            values, dependencies, "__key_arg__"_n = 0);
        return result[i64{1}];
    });
    const auto observe = node([](In<TS<i64>, optional> value, In<TS<NodeError>, optional> exception) {
        return (value.valid() ? value.value() : i64{-1}) + (exception.valid() ? i64{100} : i64{});
    });
    const auto wrapped = [&](wp<TSD<i64, TS<i64>>> values, wp<TSD<i64, TS<i64>>> dependencies) {
        const auto captured = try_except(child, values, dependencies, "keep_running"_n = true);
        return observe(operators::getattr(captured, util::symbol{"out"}),
                       operators::getattr(captured, util::symbol{"exception"}));
    };

    const auto actual = run_graph(wrapped, {{{1, 10}, {2, 20}}}, {{{1, 2}}});
    CHECK(actual.equals<i64>({99, std::nullopt, 130}));
    CHECK(graph_try_except_throw_then_timer_mesh_value::events == std::vector{11, 21, 13, 22, 23, 13});
    CHECK(graph_try_except_throw_then_timer_mesh_value::starts == 2);
    CHECK(graph_try_except_throw_then_timer_mesh_value::dependency_evaluations == 2);
}

TEST_CASE("try_except cancels a suspended mesh branch after a sibling failure and recovers on update",
          "[feature:try-except][feature:mesh][feature:nested-graph][feature:reference]"
          "[series:tsd][shape:nested][transition:update][transition:invalidation][transition:revalidation]") {
    using namespace hg::literals;

    auto events = std::vector<int>{};
    graph_try_except_mesh_branch_lifecycle::starts = 0;
    const auto record_branch_start = node<graph_try_except_mesh_branch_lifecycle>();
    const auto fail_on_value = node([](In<TS<i64>> value) {
        if (*value == 99) {
            throw std::runtime_error{"mesh sibling failure"};
        }
        return value.value();
    });
    const auto record_dependency_key = node(
        [&events](In<TS<i64, TimeSeriesGuarantee::const_>> key, In<TS<i64>> dependency_key,
                  Out<TS<i64>> output) {
            events.push_back(static_cast<int>(*key * 10 + 1));
            output.set(*dependency_key);
        });
    const auto record_completion = node(
        [&events](In<TS<i64, TimeSeriesGuarantee::const_>> key, In<TS<i64>> value,
                  In<TS<i64>, optional> dependency, Out<TS<i64>> output) {
            events.push_back(static_cast<int>(*key * 10 + 2));
            output.set(*key + *value * 0 + (dependency.valid() ? *dependency : 0));
        });
    const auto mesh_graph = graph([&](wp<TSD<i64, TS<i64>>> values, wp<TSD<i64, TS<i64>>> dependencies) {
        return mesh(
            [&](auto key, auto value, auto dependency_key) {
                record_branch_start();
                const auto checked_value = fail_on_value(value);
                const auto recorded_key = record_dependency_key(key, dependency_key);
                return record_completion(key, checked_value, mesh()[recorded_key]);
            },
            values, dependencies, "__key_arg__"_n = 0);
    });
    const auto child = graph([&](wp<TSD<i64, TS<i64>>> values, wp<TSD<i64, TS<i64>>> dependencies) {
        return nested(mesh_graph, true, values, dependencies);
    });
    const auto copy = node([](In<TSD<i64, TS<i64>>> input, Out<TSD<i64, TS<i64>>> output) {
        output.copy_tick(input);
    });
    const auto wrapped = [&](wp<TSD<i64, TS<i64>>> values, wp<TSD<i64, TS<i64>>> dependencies) {
        const auto captured = try_except(child, values, dependencies, "keep_running"_n = true);
        return copy(operators::getattr(captured, util::symbol{"out"}).as<TSD<i64, TS<i64>>>());
    };

    const auto actual = run_graph(wrapped, {{{2, 20}, {1, 99}}, {{1, 10}}}, {{{2, 1}}, literal::SKIP});
    CHECK(actual.equals({literal::SKIP, {{1, 1}, {2, 3}}}));
    CHECK(events == std::vector{21, 22, 12, 22});
    CHECK(graph_try_except_mesh_branch_lifecycle::starts == 2);
}

TEST_CASE("an inner mesh failure does not invalidate an outer mesh fallback",
          "[feature:try-except][feature:mesh][feature:nested-graph][feature:validity]"
          "[series:tsd][shape:deeply-nested][transition:first-tick]") {
    using namespace hg::literals;

    const auto fail_on_two = node([](i64 value) {
        if (value == 2) {
            throw std::runtime_error{"inner mesh branch failure"};
        }
        return value;
    });
    auto fallback_values = std::vector<i64>{};
    const auto record_fallback = node([&](i64 value) {
        fallback_values.push_back(value);
        return value;
    });
    const auto inner_branch = graph([&](wp<TS<i64>> value) { return fail_on_two(value); });
    const auto outer_branch = graph([&](wp<TSD<i64, TS<i64>>> inner_values) {
        const auto inner = mesh(inner_branch, inner_values);
        return record_fallback(operators::default_(inner[i64{2}], i64{99}));
    });
    const auto child = graph([&](wp<TSD<i64, TSD<i64, TS<i64>>>> values) {
        return mesh(outer_branch, values);
    });
    const auto wrapped = [&](wp<TSD<i64, TSD<i64, TS<i64>>>> values) {
        const auto captured = try_except(child, values, "invalidate_output"_n = false,
                                         "keep_running"_n = true);
        const auto output = operators::getattr(captured, util::symbol{"out"}).template as<TSD<i64, TS<i64>>>();
        return operators::default_(output[i64{1}], i64{-1});
    };

    const auto actual = run_graph(wrapped, {{{1, {{1, 1}, {2, 2}}}}});
    INFO(actual);
    CHECK(actual.equals<i64>({99}));
    CHECK(fallback_values == std::vector<i64>{99});
}

TEST_CASE("try_except rejects preserving a graph reference output",
          "[feature:try-except][feature:nested-graph][series:reference][shape:nested]"
          "[transition:stop]") {
    using namespace hg::literals;

    const auto child = graph([](wp<TS<i64>> input) { return input; });
    const auto wrapped = [&](wp<TS<i64>> input) {
        const auto captured = try_except(child, input, "invalidate_output"_n = false);
        return operators::getattr(captured, util::symbol{"out"});
    };

    CHECK_THROWS_AS(run_graph(wrapped, {1}), WiringError);
}

struct graph_try_except_timed_failure {
    static constexpr bool uses_timed_scheduling = true;

    static inline std::size_t starts{};
    static inline std::size_t evaluations{};
    static inline std::size_t stops{};

    In<TS<i64>> input;
    Out<TS<i64>> output;

    void start(EvaluationContext *context) const {
        ++starts;
        context->schedule_at(context->evaluation_time() + std::chrono::microseconds{4});
    }

    void evaluate() const {
        ++evaluations;
        if (*input == 2) {
            throw std::runtime_error{"timed child failure"};
        }
        output.set(input.value());
    }

    void stop() const noexcept { ++stops; }
};

TEST_CASE("try_except stops a failed child once and cancels its timer",
          "[feature:try-except][feature:nested-graph][feature:timed-scheduling]"
          "[transition:update][transition:stop][shape:nested]") {
    using namespace hg::literals;

    graph_try_except_timed_failure::starts = 0;
    graph_try_except_timed_failure::evaluations = 0;
    graph_try_except_timed_failure::stops = 0;

    const auto child_node = node<graph_try_except_timed_failure>();
    const auto child = graph([&](wp<TS<i64>> input) { return child_node(input); });
    const auto observe = node([](In<TS<i64>> trigger, In<TS<i64>, optional> value) {
        (void)trigger;
        return value.valid() ? value.value() : i64{-1};
    });
    const auto wrapped = [&](wp<TS<i64>> input) {
        const auto captured = try_except(child, input, "invalidate_output"_n = false);
        return observe(input, operators::getattr(captured, util::symbol{"out"}));
    };

    const auto actual = run_graph(wrapped, {1, 2, 3});
    CHECK(actual.equals<i64>({1, 1, 1}));
    CHECK(actual.size() == 3);
    CHECK(graph_try_except_timed_failure::starts == 1);
    CHECK(graph_try_except_timed_failure::evaluations == 2);
    CHECK(graph_try_except_timed_failure::stops == 1);
}
