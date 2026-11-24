#include <hg/graph.hpp>
#include <hg/graph/compiled_graph.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/runtime_graph.hpp>
#include <hg/graph/runtime_graph_evaluator.hpp>
#include <hg/graph/runtime_graph_input.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/details/evaluation_scratch.hpp>
#include <hg/node.hpp>
#include <hg/operators.hpp>
#include <hg/queue_node.hpp>
#include <hg/run_graph.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/tsl/tsl.hpp>
#include <hg/time_series/time_series_runtime_type.hpp>
#include <hg/try_except.hpp>
#include <hg/wall_clock.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <concepts>
#include <cstddef>
#include <array>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using namespace hg;

static_assert(std::derived_from<decltype(try_except), Operator>);

template <template <typename, auto...> typename Field> struct try_except_single_field_bundle {
    Field<TS<i64>> value;
};

TEST_CASE("try_except publishes partial output and a diagnostic, then keeps running",
          "[feature:try-except][series:tsb][transition:update]") {
    const auto update = node([](i64 value, Out<TS<i64>> output) {
        output.set(value * 2);
        if (value == 2) {
            throw std::runtime_error{"expected failure"};
        }
    });
    const auto observe = node([](In<TS<i64>> value, In<TS<NodeError>, optional> error,
                                 date_time_t failure_time) {
        if (!error.valid()) {
            return *value;
        }

        const auto fields = error.value();
        const auto message = scalar_cast<string>(fields[0]).value();
        const auto path = scalar_cast<string>(fields[1]).value();
        const auto evaluation_time = scalar_cast<date_time_t>(fields[2]).value();
        const auto diagnostic_matches = message == "expected failure" && !path.empty() &&
                                       evaluation_time == failure_time;
        return *value + (diagnostic_matches ? 100 : 0);
    });

    const auto start_time = MIN_DT + std::chrono::microseconds{1};
    const auto failure_time = start_time + std::chrono::microseconds{1};
    const auto graph = [&](wp<TS<i64>> input) {
        const auto captured = try_except(update, input);
        return observe(operators::getattr(captured, util::symbol{"out"}),
                       operators::getattr(captured, util::symbol{"exception"}), failure_time);
    };

    CHECK(hg::run_graph(graph, GraphRunOptions{.start_time = start_time}, {1, 2, 3}).equals({2, 104, 106}));
}

TEST_CASE("try_except does not reuse its implementation as an ordinary node",
          "[feature:try-except][feature:wiring][series:tsb]") {
    auto evaluation_count = std::size_t{};
    const auto source = node([&](i64 value) {
        ++evaluation_count;
        return value;
    });
    const auto sum = node([](i64 ordinary, i64 captured) { return ordinary + captured; });
    const auto graph = [&](wp<TS<i64>> input) {
        const auto ordinary = source(input);
        const auto captured = try_except(source, input);
        return sum(ordinary, operators::getattr(captured, util::symbol{"out"}));
    };

    CHECK(hg::run_graph(graph, {5}).equals<i64>({10}));
    CHECK(evaluation_count == 2);
}

TEST_CASE("try_except reuses identical captured calls and preserves the output field",
          "[feature:try-except][feature:wiring][series:tsb]") {
    auto evaluation_count = std::size_t{};
    const auto source = node([&](i64 value) {
        ++evaluation_count;
        return value;
    });
    const auto sum = node([](i64 first, i64 second) { return first + second; });
    const auto graph = [&](wp<TS<i64>> input) {
        const auto first = try_except(source, input);
        const auto second = try_except(source, input);
        return sum(operators::getattr(first, util::symbol{"out"}),
                   operators::getattr(second, util::symbol{"out"}));
    };

    CHECK(hg::run_graph(graph, {4}).equals<i64>({8}));
    CHECK(evaluation_count == 1);
}

TEST_CASE("try_except completes the output field without replacing its published root",
          "[feature:try-except][feature:wiring][series:tsb]") {
    const auto source = node([](i64 value) { return value; });
    auto wiring = GraphWiring{};
    auto completed_output = WiringPoint{};
    {
        auto context = WiringContext{wiring};
        const auto input = wiring.borrowed_input(TS<i64>::type());
        const auto captured = try_except(source, input);
        const auto output = operators::getattr(captured, util::symbol{"out"});
        completed_output = wiring.complete_pending_wiring(output);
    }

    CHECK(&completed_output.type() == &TS<i64>::type());
    const auto output_index = wiring.output_index(completed_output);
    const auto &output = wiring.outputs()[output_index];
    REQUIRE(output.parent != WiredOutput::npos);
    const auto &root = wiring.outputs()[output.parent];
    CHECK(root.parent == WiredOutput::npos);
    CHECK(root.node_index == output.node_index);
    CHECK(output.item == 0);
}

TEST_CASE("try_except does not reuse calls with different output invalidation policies",
          "[feature:try-except][feature:wiring][series:tsb]") {
    using namespace hg::literals;

    auto evaluation_count = std::size_t{};
    const auto source = node([&](i64 value) {
        ++evaluation_count;
        return value;
    });
    const auto sum = node([](i64 first, i64 second) { return first + second; });
    const auto graph = [&](wp<TS<i64>> input) {
        const auto preserve = try_except(source, input);
        const auto invalidate = try_except(source, input, "invalidate_output"_n = true);
        return sum(operators::getattr(preserve, util::symbol{"out"}),
                   operators::getattr(invalidate, util::symbol{"out"}));
    };

    CHECK(hg::run_graph(graph, {6}).equals<i64>({12}));
    CHECK(evaluation_count == 2);
}

TEST_CASE("try_except forwards a wrapped input named node_template",
          "[feature:try-except][feature:wiring][schema:named]") {
    using namespace hg::literals;

    const auto pass = node({WiringParameter{"node_template"}}, [](i64 node_template) { return node_template; });
    const auto graph = [&](wp<TS<i64>> input) {
        const auto captured = try_except(pass, "node_template"_n = input);
        return operators::getattr(captured, util::symbol{"out"});
    };

    CHECK(hg::run_graph(graph, {1, 2, 3}).equals<i64>({1, 2, 3}));
}

TEST_CASE("try_except preserves an absent scalar before later positional arguments",
          "[feature:try-except][feature:wiring][scalar:i64][validity:optional]") {
    const auto source = node([](std::optional<i64> first, i64 second) { return first.value_or(0) + second; });
    const auto graph = [&] {
        const auto captured = try_except(source, std::optional<i64>{}, i64{7});
        return operators::getattr(captured, util::symbol{"out"});
    };

    CHECK(hg::run_graph(graph).equals<i64>({7}));
}

TEST_CASE("try_except publishes only the exception before output is valid",
          "[feature:try-except][series:tsb][transition:first-tick][transition:update]") {
    std::vector<std::pair<bool, bool>> output_changes;
    std::vector<std::string> messages;
    std::vector<std::string> wiring_paths;
    std::vector<date_time_t> evaluation_times;
    std::vector<bool> all_valid_evaluations;

    const auto update = node([](i64 value, Out<TS<i64>> output) {
        if (value == 2) {
            throw 42;
        }
        output.set(value);
    });
    const auto observe_output = node([&](In<TS<i64>, optional> output) {
        output_changes.emplace_back(output.valid(), output.modified());
    });
    const auto observe_exception = node([&](In<TS<NodeError>> error) {
        const auto fields = error.value();
        messages.emplace_back(scalar_cast<string>(fields[0]).value());
        wiring_paths.emplace_back(scalar_cast<string>(fields[1]).value());
        evaluation_times.push_back(scalar_cast<date_time_t>(fields[2]).value());
    });
    const auto observe_all_valid = node([&](In<TS_T, all_valid> output) {
        all_valid_evaluations.push_back(output.all_valid());
    });

    const auto start_time = MIN_DT + std::chrono::microseconds{10};
    const auto graph = [&](wp<TS<i64>> input) {
        const auto captured = try_except(update, input);
        observe_output(operators::getattr(captured, util::symbol{"out"}));
        observe_exception(operators::getattr(captured, util::symbol{"exception"}));
        observe_all_valid(captured);
    };

    hg::run_graph(graph, GraphRunOptions{.capture_output = false, .start_time = start_time}, {2, 3});

    CHECK(output_changes == std::vector<std::pair<bool, bool>>{{true, true}});
    CHECK(messages == std::vector<std::string>{"non-standard exception"});
    REQUIRE(wiring_paths.size() == 1);
    CHECK_FALSE(wiring_paths.front().empty());
    CHECK(evaluation_times == std::vector<date_time_t>{start_time});
    CHECK(all_valid_evaluations == std::vector<bool>{true});
}

TEST_CASE("try_except synchronizes TSD removals before publishing an exception",
          "[feature:try-except][series:tsd][transition:removal][transition:update]") {
    const auto update = node([](i64 command, Out<TSD<i64, TS<i64>>> output) {
        if (command == 1) {
            output[1].set(10);
            return;
        }
        if (command == 2) {
            output.erase(1);
            throw std::runtime_error{"removed key"};
        }
        output[2].set(20);
    });
    const auto graph = [&](wp<TS<i64>> command) {
        const auto captured = try_except(update, command);
        return operators::getattr(captured, util::symbol{"out"});
    };

    CHECK(hg::run_graph(graph, {1, 2, 3}).equals({{{1, 10}}, {{1, literal::REMOVE}}, {{2, 20}}}));
}

TEST_CASE("try_except releases a retained TSD reference when its item is removed",
          "[feature:try-except][series:tsd][series:reference][binding:reference-to-reference]"
          "[transition:addition][transition:removal][transition:resurrection][transition:update]") {
    const auto target = node([](i64 value) { return value * 10; });
    const auto update = node([](i64 command, In<REF<TS<i64>>> target, Out<TSD<i64, REF<TS<i64>>>> output) {
        if (command == 1 || command == 3) {
            output[1].copy(target);
            return;
        }
        if (command == 2) {
            output.erase(1);
            throw std::runtime_error{"removed retained reference"};
        }
    });
    const auto sample = node([](In<TSD<i64, TS<i64>>> values) {
        return values.contains(i64{1}) ? *values[i64{1}] : i64{};
    });
    const auto graph = [&](wp<TS<i64>> command) {
        const auto captured = try_except(update, command, target(command));
        const auto references = operators::getattr(captured, util::symbol{"out"})
                                    .as<TSD<i64, REF<TS<i64>>>>();
        return sample(references.as<TSD<i64, TS<i64>>>());
    };

    CHECK(hg::run_graph(graph, {1, 2, 3, 4}).equals({10, 0, 30, 40}));
}

TEST_CASE("try_except can invalidate a mutable value output when evaluation throws",
          "[feature:try-except][series:tsb][transition:invalidation][transition:revalidation]") {
    using namespace hg::literals;

    const auto update = node([](i64 value, Out<TS<i64>> output) {
        output.set(value);
        if (value == 2) {
            throw std::runtime_error{"invalidated output"};
        }
    });
    const auto graph = [&](wp<TS<i64>> input) {
        const auto captured = try_except(update, input, "invalidate_output"_n = true);
        return operators::getattr(captured, util::symbol{"out"});
    };

    CHECK(hg::run_graph(graph, {1, 2, 3}).equals({1, literal::INVALID, 3}));
}

TEST_CASE("try_except forwards required-input invalidation and revalidation for a direct output",
          "[feature:try-except][feature:validity][series:tsb][transition:invalidation]"
          "[transition:revalidation][validity:required]") {
    const auto source = node([](i64 value) { return value * 2; });
    const auto graph = [&](wp<TS<i64>> input) {
        const auto captured = try_except(source, input);
        return operators::getattr(captured, util::symbol{"out"});
    };

    CHECK(hg::run_graph(graph, {1, literal::INVALID, 3}).equals({2, literal::INVALID, 6}));
}

TEST_CASE("try_except binds direct TSB inputs to the implementation record",
          "[feature:try-except][feature:node-api][series:tsb][transition:update][binding:direct]") {
    using namespace hg::literals;

    const auto source = node([](Out<TS<i64>>) {});
    auto template_wiring = GraphWiring{};
    const auto template_context = WiringContext{template_wiring};
    const auto bundle = hg::bundle<TSB<try_except_single_field_bundle>>("value"_n = source());
    const auto materialized_bundle = template_wiring.complete_pending_wiring(bundle);
    template_wiring.finalize();
    const auto &bundle_template =
        template_wiring.nodes()[template_wiring.output_node_index(materialized_bundle)].node_template();

    const auto graph = [&](wp<TS<i64>> input) {
        const auto captured = try_except(bundle_template, "value"_n = input);
        return operators::getattr(operators::getattr(captured, util::symbol{"out"}), util::symbol{"value"});
    };
    CHECK(hg::run_graph(graph, {1, 2, 3}).equals<i64>({1, 2, 3}));
}

TEST_CASE("try_except binds reference-to-value TSB inputs to the implementation record",
          "[feature:try-except][feature:node-api][series:tsb][transition:update]"
          "[binding:reference-to-value]") {
    using namespace hg::literals;

    const auto source = node([](Out<TS<i64>>) {});
    auto template_wiring = GraphWiring{};
    const auto template_context = WiringContext{template_wiring};
    const auto bundle = hg::bundle<TSB<try_except_single_field_bundle>>("value"_n = source());
    const auto materialized_bundle = template_wiring.complete_pending_wiring(bundle);
    template_wiring.finalize();
    const auto &bundle_template =
        template_wiring.nodes()[template_wiring.output_node_index(materialized_bundle)].node_template();

    const auto reference_graph = [&](wp<TS<i64>> input) {
        const auto captured = try_except(bundle_template, "value"_n = input.as<REF<TS<i64>>>());
        return operators::getattr(operators::getattr(captured, util::symbol{"out"}), util::symbol{"value"});
    };
    CHECK(hg::run_graph(reference_graph, {1, 2, 3}).equals<i64>({1, 2, 3}));
}

TEST_CASE("try_except binds defaulted TSB inputs to the implementation record",
          "[feature:try-except][feature:node-api][feature:wiring-defaults][series:tsb]"
          "[transition:update][transition:invalidation]") {
    using namespace hg::literals;

    const auto source = node([](Out<TS<i64>>) {});
    auto template_wiring = GraphWiring{};
    const auto template_context = WiringContext{template_wiring};
    const auto bundle = hg::bundle<TSB<try_except_single_field_bundle>>("value"_n = source());
    const auto materialized_bundle = template_wiring.complete_pending_wiring(bundle);
    template_wiring.finalize();
    const auto &bundle_template =
        template_wiring.nodes()[template_wiring.output_node_index(materialized_bundle)].node_template();

    const auto default_graph = [&](wp<TS<i64>> input) {
        const auto captured = try_except(bundle_template, "value"_n = operators::default_(input, i64{9}));
        return operators::getattr(operators::getattr(captured, util::symbol{"out"}), util::symbol{"value"});
    };
    CHECK(hg::run_graph(default_graph, {1, literal::INVALID, 3}).equals<i64>({1, 9, 3}));
}

TEST_CASE("try_except binds TSL input notifications to the implementation record",
          "[feature:try-except][feature:node-api][series:fixed-tsl][transition:update]") {
    const auto source = node([](Out<TS<i64>>) {});
    const auto sum_items = node([](In<TSL<TS<i64>, 2>> values) { return *values[0] + *values[1]; });
    auto template_wiring = GraphWiring{};
    const auto template_context = WiringContext{template_wiring};
    const auto list = tsl(source(), source());
    const auto materialized_list = template_wiring.complete_pending_wiring(list);
    template_wiring.finalize();
    const auto &list_template =
        template_wiring.nodes()[template_wiring.output_node_index(materialized_list)].node_template();

    const auto graph = [&](wp<TS<i64>> input) {
        const auto captured = try_except(list_template, input, input);
        const auto values = operators::getattr(captured, util::symbol{"out"}).as<TSL<TS<i64>, 2>>();
        return sum_items(values);
    };

    CHECK(hg::run_graph(graph, {1, 2, 3}).equals<i64>({2, 4, 6}));
}

namespace {

struct try_except_compiled_data {
    inline static std::size_t live_instances{};

    explicit try_except_compiled_data(i64 scale) : scale{scale} { ++live_instances; }
    try_except_compiled_data(try_except_compiled_data &&other) noexcept : scale{other.scale} { ++live_instances; }
    try_except_compiled_data(const try_except_compiled_data &) = delete;
    ~try_except_compiled_data() { --live_instances; }

    i64 scale;
};

struct try_except_runtime_state {
    static constexpr bool supports_byte_copy_initialization = true;
    inline static std::size_t destructions{};

    ~try_except_runtime_state() noexcept { ++destructions; }

    std::size_t evaluations{};
};

struct try_except_runtime_signature_definition {
    using compiled_data_type = try_except_compiled_data;
    using state_type = try_except_runtime_state;
    using Invocation = NodeInvocation<compiled_data_type, state_type>;

    try_except_runtime_signature_definition()
        : signature_{util::symbol{"try_except runtime signature"},
                     {{util::symbol{"input"}, &TS<i64>::type()}, {util::symbol{"label"}, &string_type()}},
                     TS<i64>::type()} {}

    const Signature &signature() const noexcept { return signature_; }
    compiled_data_type compile(const ResolvedSignature &, allocator &) const { return compiled_data_type{2}; }

    static void evaluate(Invocation invocation) {
        const auto input = invocation.input<In<TS<i64>>>(0);
        const auto label = scalar_cast<string>(invocation.scalar(1).value()).value();
        const auto parameters = invocation.inputs();
        const auto metadata_matches = invocation.parameter_count() == 2 &&
                                      invocation.parameter_is_time_series(0) &&
                                      (*parameters.begin()).parameter_name() == util::symbol{"input"} &&
                                      &(*parameters.begin()).parameter_type() == &TS<i64>::type() && label == "xy";
        try_except_runtime_signature_definition::metadata_matches = metadata_matches;
        invocation.output<TS<i64>>().set(*input * invocation.compiled_data().scale +
                                          static_cast<i64>(label.size()) +
                                          static_cast<i64>(++invocation.state().evaluations));
    }

    static void destroy_state(Invocation invocation) noexcept { std::destroy_at(&invocation.state()); }

    Signature signature_;
    inline static bool metadata_matches{};
};

} // namespace

TEST_CASE("try_except retains runtime metadata and destroys implementation state and data once",
          "[feature:try-except][feature:node-api][feature:lifecycle][definition:runtime]"
          "[series:tsb][scalar:string]") {
    try_except_compiled_data::live_instances = 0;
    try_except_runtime_state::destructions = 0;
    try_except_runtime_signature_definition::metadata_matches = false;

    const auto source = node(try_except_runtime_signature_definition{});
    const auto graph = [&](wp<TS<i64>> input) {
        const auto captured = try_except(source, input, std::string{"xy"});
        return operators::getattr(captured, util::symbol{"out"});
    };

    CHECK(hg::run_graph(graph, {1, 2}).equals<i64>({5, 8}));
    CHECK(try_except_runtime_signature_definition::metadata_matches);
    CHECK(try_except_runtime_state::destructions == 1);
    CHECK(try_except_compiled_data::live_instances == 0);
}

TEST_CASE("try_except preserves default scalar inputs on the captured node",
          "[feature:try-except][feature:wiring-defaults][scalar:integer][series:tsb]") {
    using namespace hg::literals;

    const auto source = node({"input"_n, "bias"_n = i64{4}},
                             eval = [](In<TS<i64>> input, i64 bias, Out<TS<i64>> output) {
                                 output.set(*input + bias);
                             });
    const auto graph = [&](wp<TS<i64>> input) {
        const auto captured = try_except(source, input);
        return operators::getattr(captured, util::symbol{"out"});
    };

    CHECK(hg::run_graph(graph, {1, 2}).equals<i64>({5, 6}));
}

namespace {

struct try_except_final_output_definition {
    Out<TS<i64, TimeSeriesGuarantee::final>> output;

    void evaluate() const {
        output.set(1);
        throw std::runtime_error{"final output failure"};
    }
};

struct try_except_start_only_final_output_definition {
    Out<TS<i64, TimeSeriesGuarantee::final>> output;

    void start() const { output.set(7); }
};

} // namespace

TEST_CASE("try_except rejects output invalidation when the output guarantee forbids it",
          "[feature:try-except][feature:wiring][feature:invalidation]"
          "[guarantee:final][transition:invalidation]") {
    using namespace hg::literals;

    const auto source = node<try_except_final_output_definition>();
    const auto graph = [&] { return try_except(source, "invalidate_output"_n = true); };

    CHECK_THROWS_AS(hg::run_graph(graph), WiringError);
}

TEST_CASE("try_except validates a start-only output policy before selecting a callback",
          "[feature:try-except][feature:wiring][feature:invalidation]"
          "[guarantee:final][transition:start]") {
    using namespace hg::literals;

    const auto source = node<try_except_start_only_final_output_definition>();
    const auto graph = [&] { return try_except(source, "invalidate_output"_n = true); };

    CHECK_THROWS_AS(hg::run_graph(graph), WiringError);
}

TEST_CASE("try_except rejects output invalidation for a sink",
          "[feature:try-except][feature:wiring][feature:invalidation][shape:sink]") {
    using namespace hg::literals;

    const auto sink = node([](i64) {});
    const auto sink_graph = [&](wp<TS<i64>> input) {
        (void)try_except(sink, input, "invalidate_output"_n = true);
    };
    CHECK_THROWS_AS(hg::run_graph(sink_graph, {1}), WiringError);
}

namespace {

template <template <typename, auto...> typename Field> struct TryExceptFinalFieldBundle {
    Field<TS<i64, TimeSeriesGuarantee::final>> value;
};

template <template <typename, auto...> typename Field> struct TryExceptConstFieldBundle {
    Field<TS<i64, TimeSeriesGuarantee::const_>> value;
};

struct try_except_downstream_invalidation_failure_definition {
    In<TS<i64>> input;

    void evaluate() const {}
    void on_invalidation() const { throw std::runtime_error{"downstream invalidation failure"}; }
};

} // namespace

TEST_CASE("try_except rejects invalidation when a contained final field cannot be invalidated",
          "[feature:try-except][feature:wiring][feature:invalidation][series:tsb][guarantee:final]") {
    using namespace hg::literals;

    const auto source = node([](Out<TSB<TryExceptFinalFieldBundle>>) {});
    const auto graph = [&] { (void)try_except(source, "invalidate_output"_n = true); };

    CHECK_THROWS_AS(hg::run_graph(graph), WiringError);
}

TEST_CASE("try_except rejects invalidation when a contained const field cannot be invalidated",
          "[feature:try-except][feature:wiring][feature:invalidation][series:tsb][guarantee:const]") {
    using namespace hg::literals;

    const auto source = node([](Out<TSB<TryExceptConstFieldBundle>>) {});
    const auto graph = [&] { (void)try_except(source, "invalidate_output"_n = true); };

    CHECK_THROWS_AS(hg::run_graph(graph), WiringError);
}

TEST_CASE("try_except does not capture a downstream input invalidation failure",
          "[feature:try-except][feature:invalidation][feature:validity][series:value]"
          "[transition:invalidation][shape:chain]") {
    const auto source = node([](i64 value) { return value; });
    const auto downstream = node<try_except_downstream_invalidation_failure_definition>();
    const auto graph = [&](wp<TS<i64>> input) {
        const auto captured = try_except(source, input);
        downstream(operators::getattr(captured, util::symbol{"out"}));
    };

    CHECK_THROWS_AS(hg::run_graph(graph, {1, literal::INVALID}), std::runtime_error);
}

TEST_CASE("try_except rejects a root reference output",
          "[feature:try-except][feature:wiring][series:reference][shape:source]") {
    const auto source = node([](Out<REF<TS<i64>>>) {});
    const auto graph = [&] { (void)try_except(source); };

    CHECK_THROWS_AS(hg::run_graph(graph), WiringError);
}

namespace {

struct try_except_start_failure_definition {
    Out<TS<i64>> output;

    void start() const {
        output.set(1);
        throw std::runtime_error{"start failure"};
    }
};

struct try_except_invalidation_failure_definition {
    In<TS<i64>> input;
    Out<TS<i64>> output;

    void evaluate() const { output.set(input.value()); }
    void on_invalidation() const { throw std::runtime_error{"invalidation failure"}; }
};

} // namespace

TEST_CASE("try_except does not capture start failures",
          "[feature:try-except][feature:lifecycle][transition:start][series:tsb]") {
    const auto source = node<try_except_start_failure_definition>();
    const auto graph = [&] {
        const auto captured = try_except(source);
        return operators::getattr(captured, util::symbol{"out"});
    };

    CHECK_THROWS_AS(hg::run_graph(graph), std::runtime_error);
}

TEST_CASE("try_except does not capture invalidation failures",
          "[feature:try-except][feature:invalidation][transition:invalidation][series:tsb]") {
    using namespace hg::literals;

    const auto source = node<try_except_invalidation_failure_definition>();
    const auto graph = [&](wp<TS<i64>> input) {
        const auto captured = try_except(source, input);
        return operators::getattr(captured, util::symbol{"out"});
    };

    CHECK_THROWS_AS(hg::run_graph(graph, {1, literal::INVALID}), std::runtime_error);
}

TEST_CASE("try_except does not capture queue start failures",
          "[feature:try-except][feature:lifecycle][feature:time-series-storage][series:value]"
          "[transition:start]") {
    const auto queued = queue<TS<i64>>(start = [](Queue) { throw std::runtime_error{"queue start failure"}; });
    const auto graph = [&] { return try_except(queued); };

    CHECK_THROWS_AS(hg::run_graph(graph), std::runtime_error);
}

namespace {

struct try_except_queued_source_definition {
    static constexpr bool uses_queue = true;

    Out<TS<i64>> output;

    void start(EvaluationContext *context) const {
        auto queue = context->runtime_graph().make_queue(context->node_index());
        if (!queue.write(literal::TimeSeriesLiteral(i64{23}))) {
            throw std::logic_error{"queue write was rejected during start"};
        }
    }

    void evaluate() const {}
};

} // namespace

TEST_CASE("try_except publishes a queued update through its combined output",
          "[feature:try-except][feature:time-series-storage][series:tsb][transition:update]") {
    const auto source = node<try_except_queued_source_definition>();
    const auto observe = node([](In<TS<i64>> output, In<TS<NodeError>, optional> error) {
        return *output + (error.valid() ? 100 : 0);
    });
    const auto graph = [&] {
        const auto captured = try_except(source);
        return observe(operators::getattr(captured, util::symbol{"out"}),
                       operators::getattr(captured, util::symbol{"exception"}));
    };

    CHECK(hg::run_graph(graph).equals({23}));
}

namespace {

struct try_except_callback_definition {
    static inline extension::InvocationEndRegistration registration;
    static inline std::size_t callback_count{};

    In<TS<i64>> input;
    Out<TS<i64>> output;

    void evaluate(EvaluationContext *context) const {
        output.set(input.value());
        context->add_invocation_end_callback(registration, &callback_count, [](void *receiver, EvaluationContext &) {
            ++*static_cast<std::size_t *>(receiver);
            throw std::runtime_error{"callback failure"};
        });
    }
};

} // namespace

TEST_CASE("try_except captures invocation-end callback exceptions",
          "[feature:try-except][feature:evaluation-context][series:tsb][transition:update]") {
    try_except_callback_definition::callback_count = 0;
    const auto update = node<try_except_callback_definition>();
    const auto observe = node([](In<TS<i64>> value, In<TS<NodeError>, optional> error) {
        if (!error.valid()) {
            return *value;
        }
        const auto message = scalar_cast<string>(error.value()[0]).value();
        return *value + (message == "callback failure" ? 100 : 0);
    });
    const auto graph = [&](wp<TS<i64>> input) {
        const auto captured = try_except(update, input);
        return observe(operators::getattr(captured, util::symbol{"out"}),
                       operators::getattr(captured, util::symbol{"exception"}));
    };

    CHECK(hg::run_graph(graph, {1, 2}).equals({101, 102}));
    CHECK(try_except_callback_definition::callback_count == 2);
}

namespace {

struct try_except_callback_cancellation_definition {
    static inline extension::InvocationEndRegistration pending_registration;
    static inline extension::InvocationEndRegistration throwing_registration;
    static inline std::size_t pending_callback_count{};
    static inline std::size_t throwing_callback_count{};

    In<TS<i64>> input;
    Out<TS<i64>> output;

    void evaluate(EvaluationContext *context) const {
        const auto value = input.value();
        output.set(value);
        context->add_invocation_end_callback(pending_registration, &pending_callback_count,
                                             [](void *receiver, EvaluationContext &) {
                                                 ++*static_cast<std::size_t *>(receiver);
                                             });
        if (value != 3) {
            context->add_invocation_end_callback(throwing_registration, &throwing_callback_count,
                                                 [](void *receiver, EvaluationContext &) {
                                                     ++*static_cast<std::size_t *>(receiver);
                                                     throw std::runtime_error{"first callback failure"};
                                                 });
        }
    }
};

} // namespace

TEST_CASE("try_except cancels callbacks remaining after a callback throws",
          "[feature:try-except][feature:evaluation-context][series:tsb][transition:update]") {
    try_except_callback_cancellation_definition::pending_callback_count = 0;
    try_except_callback_cancellation_definition::throwing_callback_count = 0;

    const auto update = node<try_except_callback_cancellation_definition>();
    const auto observe = node([](In<TS<i64>> output, In<TS<NodeError>, optional> error) {
        return *output + (error.valid() ? 100 : 0);
    });
    const auto graph = [&](wp<TS<i64>> input) {
        const auto captured = try_except(update, input);
        return observe(operators::getattr(captured, util::symbol{"out"}),
                       operators::getattr(captured, util::symbol{"exception"}));
    };

    CHECK(hg::run_graph(graph, {1, 2, 3}).equals({101, 102, 103}));
    CHECK(try_except_callback_cancellation_definition::throwing_callback_count == 2);
    CHECK(try_except_callback_cancellation_definition::pending_callback_count == 1);
    try_except_callback_cancellation_definition::pending_registration.cancel();
    try_except_callback_cancellation_definition::throwing_registration.cancel();
}

TEST_CASE("identical protected sinks remain separate calls",
          "[feature:try-except][feature:wiring][shape:multiple][transition:update]") {
    auto sink_evaluations = std::size_t{};
    auto diagnostic_evaluations = std::size_t{};
    const auto sink = node([&](i64) {
        ++sink_evaluations;
        throw std::runtime_error{"sink failure"};
    });
    const auto observe = node([&](In<TS<NodeError>>) { ++diagnostic_evaluations; });
    const auto graph = [&](wp<TS<i64>> input) {
        const auto first = try_except(sink, input);
        const auto second = try_except(sink, input);
        observe(first);
        observe(second);
    };

    hg::run_graph(graph, {1, 2});
    CHECK(sink_evaluations == 4);
    CHECK(diagnostic_evaluations == 4);
}

namespace {

struct try_except_pending_definition {
    static inline extension::InvocationEndRegistration registration;
    static inline auto cancellations = std::size_t{};

    void start(EvaluationContext *context) const { context->schedule_now(); }
    bool evaluate(EvaluationContext *context) const {
        context->add_invocation_end_callback(registration, nullptr, [](void *, EvaluationContext &) {});
        return false;
    }
    void cancel_evaluation() const noexcept { ++cancellations; }
};

} // namespace

TEST_CASE("try_except leaves the pending callback contract fatal",
          "[feature:try-except][feature:evaluation-context][shape:sink]") {
    try_except_pending_definition::cancellations = 0;
    const auto source = node<try_except_pending_definition>();
    const auto graph = [&] { (void)try_except(source); };

    CHECK_THROWS_AS(hg::run_graph(graph, GraphRunOptions{.capture_output = false}), std::logic_error);
    CHECK(try_except_pending_definition::cancellations == 1);
    try_except_pending_definition::registration.cancel();
}

namespace {

struct try_except_pending_invalidation_definition {
    In<TS<i64>, all_valid> input;
    Out<TS<i64>> output;

    void start(EvaluationContext *context) const { context->schedule_now(); }
    bool evaluate() const {
        output.set(input.value());
        return false;
    }

    void cancel_evaluation() const noexcept { output.invalidate(); }
    void on_invalidation() const noexcept {}
};

struct try_except_invalidation_observation {
    bool root_valid;
    bool root_all_valid;
    bool output_valid;
    bool exception_valid;
};

struct try_except_invalidation_observer {
    In<TS<i64>> trigger;
    In<TS_T, optional> root;
    In<TS<i64>, optional> output;
    In<TS<NodeError>, optional> exception;

    void evaluate() const {
        observations.push_back({root.valid(), root.all_valid(), output.valid(), exception.valid()});
    }

    inline static std::vector<try_except_invalidation_observation> observations;
};

} // namespace

TEST_CASE("try_except synchronizes output fields when a pending node is cancelled",
          "[feature:try-except][feature:validity][feature:scheduling][series:tsb]"
          "[transition:invalidation][validity:all-valid]") {
    try_except_invalidation_observer::observations.clear();

    auto wiring = GraphWiring{};
    const auto input = wiring.borrowed_input(TS<i64>::type());
    const auto trigger = wiring.borrowed_input(TS<i64>::type());
    const auto pending = node<try_except_pending_invalidation_definition>();
    const auto observer = node<try_except_invalidation_observer>();
    {
        auto context = WiringContext{wiring};
        const auto captured = try_except(pending, input);
        observer(trigger, captured, operators::getattr(captured, util::symbol{"out"}),
                 operators::getattr(captured, util::symbol{"exception"}));
    }
    wiring.finalize();

    const auto compiled = CompiledGraph{wiring};
    auto global_state = GlobalState{};
    auto runtime = RuntimeGraph{compiled, global_state};
    const auto evaluation_time = MIN_DT + std::chrono::microseconds{1};
    auto input_state = TimeSeriesState{evaluation_time};
    auto trigger_state = TimeSeriesState{evaluation_time};
    auto input_value = i64{71};
    auto trigger_value = i64{1};
    const auto &runtime_type = resolve_time_series_runtime_type(TS<i64>::type());
    auto inputs = std::array{RuntimeGraphInput{&input_state, &input_value, &runtime_type,
                                               RuntimeGraphInputChange::update},
                             RuntimeGraphInput{&trigger_state, &trigger_value, &runtime_type,
                                               RuntimeGraphInputChange::update}};
    auto scratch = details::EvaluationScratch{runtime.allocation().memory_resource()};
    auto global_context = runtime.make_global_evaluation_context(global_state, scratch,
                                                                  SystemWallClock::instance());
    auto context = EvaluationContext{global_context, evaluation_time, runtime, inputs.data()};

    runtime.start(context, inputs.data());
    CHECK_FALSE(runtime.evaluate(context, inputs.data()));

    input_state.invalidate(evaluation_time);
    inputs[0].change = RuntimeGraphInputChange::invalidation;
    trigger_value = 2;
    inputs[1].change = RuntimeGraphInputChange::update;
    CHECK(runtime.evaluate(context, inputs.data()));

    REQUIRE(try_except_invalidation_observer::observations.size() == 1);
    const auto observation = try_except_invalidation_observer::observations.front();
    CHECK_FALSE(observation.root_valid);
    CHECK_FALSE(observation.root_all_valid);
    CHECK_FALSE(observation.output_valid);
    CHECK_FALSE(observation.exception_valid);

    runtime.stop(context, inputs.data());
    runtime.finalize(context);
}

namespace {

struct try_except_resume_observation {
    inline static std::size_t count{};
    inline static std::size_t all_valid_count{};
    inline static std::size_t count_before_resume{};
    inline static i64 value{};
    inline static bool error_valid{true};
};

struct try_except_pending_source_definition {
    inline static std::size_t evaluation_count{};

    Out<TS<i64>> output;

    void start(EvaluationContext *context) const { context->schedule_now(); }

    bool evaluate() const {
        ++evaluation_count;
        output.set(static_cast<i64>(evaluation_count));
        if (evaluation_count == 1) {
            return false;
        }
        if (evaluation_count == 2) {
            try_except_resume_observation::count_before_resume = try_except_resume_observation::count;
        }
        return true;
    }
};

struct try_except_resume_runtime_state {
    static constexpr bool supports_byte_copy_initialization = true;

    RuntimeGraphEvaluator evaluator;
    RuntimeGraph *runtime_graph{};
};

struct try_except_resume_controller_definition {
    inline static const CompiledGraph *inner_graph{};
    inline static std::size_t stop_count{};

    State<try_except_resume_runtime_state> state;

    void start(EvaluationContext *context) const {
        auto &parent = context->runtime_graph();
        state->evaluator.bind_owner(parent, context->node_index());
        state->runtime_graph = parent.allocation().new_object<RuntimeGraph>(
            *inner_graph, parent.allocation(), state->evaluator, 0);
        auto inner_context = context->child(*state->runtime_graph, nullptr);
        state->runtime_graph->start(inner_context);
        context->schedule_now();
    }

    bool evaluate(EvaluationContext *context) const {
        auto inner_context = context->child(*state->runtime_graph, nullptr);
        if (state->runtime_graph->evaluate(inner_context)) {
            return true;
        }
        return state->runtime_graph->evaluate(inner_context);
    }

    void stop(EvaluationContext *context) const noexcept {
        ++stop_count;
        if (state->runtime_graph == nullptr) {
            return;
        }

        auto inner_context = context->child(*state->runtime_graph, nullptr);
        state->runtime_graph->stop(inner_context);
        state->runtime_graph->finalize(inner_context);
        context->runtime_graph().allocation().delete_object(state->runtime_graph);
        state->runtime_graph = nullptr;
    }
};

} // namespace

TEST_CASE("try_except publishes one valid output after a pending evaluation resumes",
          "[feature:try-except][feature:nested-graph][feature:validity][series:tsb]"
          "[shape:nested][transition:update][validity:required]") {
    try_except_pending_source_definition::evaluation_count = 0;
    try_except_resume_observation::count = 0;
    try_except_resume_observation::all_valid_count = 0;
    try_except_resume_observation::count_before_resume = 0;
    try_except_resume_observation::value = 0;
    try_except_resume_observation::error_valid = true;

    const auto source = node<try_except_pending_source_definition>();
    const auto observe = node([](In<TS<i64>> output, In<TS<NodeError>, optional> error) {
        ++try_except_resume_observation::count;
        try_except_resume_observation::value = *output;
        try_except_resume_observation::error_valid = error.valid();
    });
    const auto observe_all_valid = node([](In<TS_T, all_valid>) {
        ++try_except_resume_observation::all_valid_count;
    });

    auto inner_wiring = GraphWiring{};
    {
        auto context = WiringContext{inner_wiring};
        const auto captured = try_except(source);
        observe(operators::getattr(captured, util::symbol{"out"}),
                operators::getattr(captured, util::symbol{"exception"}));
        observe_all_valid(captured);
    }
    inner_wiring.finalize();
    const auto inner_graph = CompiledGraph{inner_wiring};
    try_except_resume_controller_definition::inner_graph = &inner_graph;
    try_except_resume_controller_definition::stop_count = 0;

    const auto controller = node<try_except_resume_controller_definition>();
    hg::run_graph([&] { (void)controller(); });

    try_except_resume_controller_definition::inner_graph = nullptr;
    CHECK(try_except_resume_controller_definition::stop_count == 1);
    CHECK(try_except_pending_source_definition::evaluation_count == 2);
    CHECK(try_except_resume_observation::count_before_resume == 0);
    CHECK(try_except_resume_observation::count == 1);
    CHECK(try_except_resume_observation::all_valid_count == 0);
    CHECK(try_except_resume_observation::value == 2);
    CHECK_FALSE(try_except_resume_observation::error_valid);
}

namespace {

struct try_except_constant_output_definition final : NodeWiringDefinition {
    const Signature &signature() const override {
        static const auto signature = Signature{
            util::symbol{"try_except constant output"}, {{util::symbol{"value"}, &SCALAR::type()}},
            TS<SCALAR, TimeSeriesGuarantee::const_>::type()};
        return signature;
    }

    std::optional<ConstantOutput> constant_output(const ResolvedSignature &) const noexcept override {
        return ConstantOutput{0};
    }
};

struct try_except_default_output_definition final : NodeWiringDefinition {
    const Signature &signature() const override {
        static const auto signature = Signature{
            util::symbol{"try_except default output"},
            {{util::symbol{"value"}, &TS<SCALAR>::type(), active, optional},
             {util::symbol{"fallback"}, &TS<SCALAR, TimeSeriesGuarantee::const_>::type()}},
            TS<SCALAR>::type()};
        return signature;
    }

    std::optional<DefaultOutput> default_output(const ResolvedSignature &) const noexcept override {
        return DefaultOutput{0, 1};
    }
};

struct try_except_nothing_output_definition final : NodeWiringDefinition {
    const Signature &signature() const override {
        static const auto signature = Signature{util::symbol{"try_except nothing output"}, {},
                                                TS<i64, TimeSeriesGuarantee::final>::type()};
        return signature;
    }

    bool produces_nothing(const ResolvedSignature &) const noexcept override { return true; }
};

struct try_except_sink_definition final : NodeWiringDefinition {
    const Signature &signature() const override {
        static const auto signature = Signature{util::symbol{"try_except sink"}, {}};
        return signature;
    }
};

} // namespace

TEST_CASE("try_except preserves compiler-lowered constant and default outputs",
          "[feature:try-except][feature:graph-compilation][feature:constant][series:tsb]"
          "[transition:first-tick][validity:optional]") {
    const auto constant_output = NodeTemplate{std::make_shared<try_except_constant_output_definition>()};
    const auto default_output = NodeTemplate{std::make_shared<try_except_default_output_definition>()};
    const auto observe = node([](In<TS<i64>> output, In<TS<NodeError>, optional> error) {
        return *output + (error.valid() ? 100 : 0);
    });
    const auto constant_graph = [&] {
        const auto captured = try_except(constant_output, i64{42});
        return observe(operators::getattr(captured, util::symbol{"out"}),
                       operators::getattr(captured, util::symbol{"exception"}));
    };
    CHECK(hg::run_graph(constant_graph).equals({42}));

    const auto default_graph = [&] {
        const auto captured = try_except(default_output, operators::nothing[type<TS<i64>>](),
                                         operators::const_(i64{17}));
        return observe(operators::getattr(captured, util::symbol{"out"}),
                       operators::getattr(captured, util::symbol{"exception"}));
    };
    CHECK(hg::run_graph(default_graph).equals({17}));
}

TEST_CASE("try_except returns invalid fields for a lowered nothing output",
          "[feature:try-except][feature:graph-compilation][series:value]"
          "[validity:optional][transition:first-tick]") {
    const auto nothing_output = NodeTemplate{std::make_shared<try_except_nothing_output_definition>()};
    const auto observe = node([](In<TS<i64>, optional> output, In<TS<NodeError>, optional> error, bool trigger) {
        return !output.valid() && !error.valid() && trigger;
    });
    const auto graph = [&](wp<TS<bool>> trigger) {
        const auto captured = try_except(nothing_output);
        return observe(operators::getattr(captured, util::symbol{"out"}),
                       operators::getattr(captured, util::symbol{"exception"}), trigger);
    };

    CHECK(hg::run_graph(graph, {true, false}).equals({true, false}));
}

TEST_CASE("try_except returns an invalid diagnostic for a lowered outputless node",
          "[feature:try-except][feature:graph-compilation][series:value]"
          "[validity:optional][transition:first-tick]") {
    const auto sink = NodeTemplate{std::make_shared<try_except_sink_definition>()};
    const auto observe = node([](In<TS<NodeError>, optional> error, bool trigger) {
        return !error.valid() && trigger;
    });
    const auto graph = [&](wp<TS<bool>> trigger) { return observe(try_except(sink), trigger); };

    CHECK(hg::run_graph(graph, {true, false}).equals({true, false}));
}

namespace {

struct try_except_start_only_definition {
    Out<TS<i64>> output;

    void start() const { output.set(7); }
};

} // namespace

TEST_CASE("try_except synchronizes output from a start-only node",
          "[feature:try-except][feature:lifecycle][transition:start][series:tsb]") {
    const auto start_only = node<try_except_start_only_definition>();
    const auto graph = [&] {
        const auto captured = try_except(start_only);
        return operators::getattr(captured, util::symbol{"out"});
    };
    CHECK(hg::run_graph(graph).equals({7}));
}
