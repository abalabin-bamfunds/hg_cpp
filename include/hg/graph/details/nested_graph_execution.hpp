#pragma once

#include <hg/graph/details/nested.hpp>
#include <hg/graph/details/nested_graph_context.hpp>
#include <hg/graph/runtime_graph_evaluator.hpp>
#include <hg/graph/runtime_graph_input.hpp>
#include <hg/node/node_invocation.hpp>
#include <hg/time_series/details/input_data.hpp>
#include <hg/util/scope_exit.hpp>

#include <memory>

namespace hg::details {

// Execution state for an ordinary node that owns one full nested graph. The node owns its output and stop policy.
struct NestedGraphExecution {
    static constexpr bool supports_byte_copy_initialization = true;

    using compiled_data_type = CompiledNestedGraph;

    RuntimeGraphEvaluator evaluator;
    NestedGraph graph;

    // first_parameter is a parameter index. Only the compiled explicit time-series inputs are gathered.
    template <typename Invocation>
    bool evaluate(const CompiledNestedGraph &compiled, Invocation invocation, std::size_t first_parameter = 0) {
        auto &context = invocation.context();
        if (graph.evaluation_pending()) {
            return graph.evaluate(context);
        }

        const auto count = compiled.input_nodes.size();
        auto &scratch = context.scratch();
        auto *inputs = static_cast<NestedGraphInput *>(scratch.allocate(count * sizeof(NestedGraphInput),
                                                                        alignof(NestedGraphInput)));
        auto release = util::scope_exit{[&]() noexcept {
            scratch.release_last(inputs, count * sizeof(NestedGraphInput));
        }};
        auto input = invocation.inputs().begin();
        for (auto index = std::size_t{}; index < count; ++index, ++input) {
            while ((*input).parameter_index() < first_parameter) {
                ++input;
            }
            const auto value = (*input).value();
            auto reference = Reference{};
            if (value.valid()) {
                reference = *value.visit([](const In<REF<TS_T>> *item) { return item->value(); }, ddv::noop);
            }
            std::construct_at(inputs + index, NestedGraphInput{reference});
        }
        const auto supplied = std::span<const NestedGraphInput>{inputs, count};
        if (!graph.running()) {
            if (!evaluator.owner_bound()) {
                evaluator.bind_owner(context.runtime_graph(), context.node_index());
            }
            const auto inherited_count = compiled.graph->inherited_time_series_count();
            auto startup = NestedGraphStartupContext{invocation, compiled,
                                                     invocation.parameter_count() - inherited_count,
                                                     inherited_count};
            graph.start(compiled, evaluator, startup.context(), supplied);
        } else {
            graph.update_inputs(compiled, supplied, context);
        }
        return graph.evaluate(context);
    }

    void cancel_evaluation(EvaluationContext &context) noexcept { graph.cancel_evaluation(context); }
    void stop(EvaluationContext &context) noexcept { graph.stop(context); }
    void destroy(const CompiledNestedGraph &, EvaluationContext &context) noexcept { graph.stop_and_destroy(context); }

    template <typename Invocation>
    std::optional<TimeSeriesInputData> result(const CompiledNestedGraph &compiled, Invocation invocation) const {
        const auto resolved = ResolvedTimeSeries::resolve(graph.output(compiled));
        if (resolved.runtime_type == nullptr) {
            return std::nullopt;
        }
        return TimeSeriesInputData{*resolved.runtime_type, resolved.last_updated, resolved.storage,
                                   resolved.last_updated.time() == invocation.context().evaluation_time()};
    }
};

// Owns compact storage and profiling lifetime. Input activity and result handling belong to the ordinary owner node.
struct CompactGraphExecution {
    using compiled_data_type = CompactNestedGraphWiring;

    std::byte *storage{};
    GraphInstanceId graph_id{};
    std::optional<CompiledGraph::ScheduleWord> input_validity;
    EvaluationProfile *profile{};
    bool profile_started{};

    void start(const CompactNestedGraphWiring &compiled, EvaluationContext &context);
    void stop(EvaluationContext &context) noexcept;
    void destroy(const CompactNestedGraphWiring &compiled, EvaluationContext &context) noexcept;

    template <typename Invocation>
    bool evaluate(const CompactNestedGraphWiring &compiled, Invocation invocation) {
        auto &context = invocation.context();
        auto &scratch = context.scratch();
        const auto count = compiled.input_indices.size();
        const auto source_bytes = count * sizeof(TimeSeriesInputData);
        auto *sources = static_cast<TimeSeriesInputData *>(scratch.allocate(source_bytes, alignof(TimeSeriesInputData)));
        auto release_sources = util::scope_exit{[&]() noexcept { scratch.release_last(sources, source_bytes); }};
        const auto input_count = compiled.graph->borrowed_input_bindings().size();
        const auto input_bytes = input_count * sizeof(RuntimeGraphInput);
        auto *inputs = static_cast<RuntimeGraphInput *>(scratch.allocate(input_bytes, alignof(RuntimeGraphInput)));
        auto release_inputs = util::scope_exit{[&]() noexcept { scratch.release_last(inputs, input_bytes); }};
        std::uninitialized_value_construct_n(inputs, input_count);

        const auto storage_size = RuntimeGraph::borrowed_storage_size(*compiled.graph);
        auto *source_validity = storage + storage_size;
        auto input = invocation.inputs().begin();
        for (auto index = std::size_t{}; index < count; ++index, ++input) {
            const auto source = invocation.template input<In<TS_T, dynamic_activity>>((*input).parameter_index());
            const auto &data = *std::construct_at(sources + index, source.input_data());
            const auto was_valid = source_validity[index] != std::byte{};
            auto change = RuntimeGraphInputChange::unchanged;
            if (was_valid != data.valid()) {
                change = data.valid() ? RuntimeGraphInputChange::revalidation : RuntimeGraphInputChange::invalidation;
            } else if (data.modified()) {
                change = RuntimeGraphInputChange::update;
            }
            inputs[compiled.input_indices[index]] = {&data.last_updated_ref(), data.data(), &data.runtime_type(), change};
            source_validity[index] = data.valid() ? std::byte{1} : std::byte{};
        }
        auto runtime = RuntimeGraph{*compiled.graph, context.runtime_graph().allocation(), {storage, storage_size},
                                    context.global_state(), graph_id, input_validity};
        const auto completed = compiled.graph->node_count() == 1
            ? runtime.evaluate_only_node(context, inputs)
            : runtime.evaluate(context, inputs);
        if (!completed) {
            throw std::logic_error{"a compact graph cannot pend evaluation"};
        }
        input_validity = runtime.input_validity();
        return true;
    }

    template <typename Invocation>
    std::optional<TimeSeriesInputData> result(const CompactNestedGraphWiring &compiled, Invocation invocation) const {
        if (compiled.output_input) {
            auto input = invocation.inputs().begin();
            for (auto index = std::size_t{}; index < *compiled.output_input; ++index) {
                ++input;
            }
            return invocation.template input<In<TS_T, dynamic_activity>>((*input).parameter_index()).input_data();
        }
        const auto output = Node{compiled.graph->node(*compiled.output_node), storage};
        return TimeSeriesInputData{*compiled.output_runtime_type, output.output_last_updated(), output.output_value(),
                                   output.output_last_updated().time() == invocation.context().evaluation_time()};
    }
};

} // namespace hg::details
