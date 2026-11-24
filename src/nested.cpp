#include <hg/details/evaluation_context.hpp>
#include <hg/graph/context.hpp>
#include <hg/graph/details/nested.hpp>
#include <hg/graph/details/normalized_wiring_arguments.hpp>
#include <hg/graph/details/variadic_wiring_record.hpp>
#include <hg/graph/details/wiring_record_overlay.hpp>

#include <hg/graph/compiled_graph.hpp>
#include <hg/graph/compiled_node.hpp>
#include <hg/graph/details/compiled_graph_builder.hpp>
#include <hg/graph/details/graph_wiring_structure.hpp>
#include <hg/graph/details/nested_graph_context.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/runtime_graph_evaluator.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/node.hpp>
#include <hg/node/input.hpp>
#include <hg/node/output.hpp>
#include <hg/node/runtime_signature_node_template.hpp>
#include <hg/scalar/runtime_type.hpp>
#include <hg/time_series/ref/ref_runtime_type.hpp>
#include <hg/time_series/time_series_runtime_type.hpp>
#include <hg/time_series/time_series_variable.hpp>
#include <hg/type/scalar_variable.hpp>
#include <hg/type/guarantee_variable_instance.hpp>
#include <hg/type/time_series_reference_type.hpp>
#include <hg/type/time_series_value_type.hpp>
#include <hg/type/type.hpp>

#include <memory>
#include <stdexcept>
#include <utility>

namespace hg::details {

CompiledNestedGraph NestedGraphWiring::compile(allocator &memory) const {
    auto node_indices = std::vector<std::size_t>{};
    if (output_node) {
        node_indices.push_back(*output_node);
    }
    node_indices.insert(node_indices.end(), input_nodes.begin(), input_nodes.end());
    auto compiled = CompiledNestedGraph{
        .graph = compile_graph(*wiring, memory, node_indices),
        .input_nodes = std::pmr::vector<std::size_t>{&memory.memory_resource()},
        .constant_input_nodes = std::pmr::vector<std::size_t>{&memory.memory_resource()},
        .parent_service_binding_indices = std::pmr::vector<std::uint32_t>{&memory.memory_resource()},
        .output_node = output_node ? std::optional{node_indices.front()} : std::nullopt,
    };
    const auto input_node_start = output_node ? std::size_t{1} : std::size_t{};
    compiled.input_nodes.assign(node_indices.begin() + static_cast<std::ptrdiff_t>(input_node_start),
                                node_indices.end());
    for (const auto &requirement : wiring->service_binding_requirements()) {
        compiled.parent_service_binding_indices.push_back(static_cast<std::uint32_t>(*requirement.parent_requirement));
    }
    return compiled;
}

NestedGraphPreparation prepare_nested_graph(const WiringTemplate &graph, const TypeMap *seed_type_map,
                                            std::span<const WiringArgument> supplied) {
    auto &outer_wiring = WiringContext::current().wiring();
    auto temporary_captures = WiringRecordOverlay{outer_wiring};
    auto normalized_result = normalize_wiring_arguments(graph.signature(), supplied, outer_wiring.allocation(),
                                                        temporary_captures, nullptr, seed_type_map);
    auto &normalized = normalized_result.arguments;
    const auto &signature = graph.signature();
    auto parameters = std::vector<ResolvedParameter>{};
    parameters.reserve(signature.parameter_count());
    for (auto index = std::size_t{}; index < signature.parameter_count(); ++index) {
        const auto &parameter = signature.parameter(index);
        parameters.push_back({.name = parameter.name,
                              .type = &normalized[index].type(),
                              .activity = parameter.activity,
                              .validity = parameter.validity,
                              .accepts_absent_scalar = parameter.accepts_absent_scalar,
                              .variadic_mode = parameter.variadic_mode,
                              .context = parameter.context,
                              .dynamic_activity = parameter.dynamic_activity,
                              .valid_items = parameter.valid_items});
    }
    auto input_signature = ResolvedSignature{signature.name(), std::move(parameters), nullptr};

    const auto outer_diagnostics = WiringDiagnosticContext::current(outer_wiring);
    auto inner_wiring = std::make_shared<GraphWiring>(outer_wiring);
    auto diagnostics = WiringDiagnosticContext{*inner_wiring, outer_diagnostics};
    auto input_boundaries = std::vector<WiringPoint>{};
    auto flattened_parameters = std::vector<ResolvedParameter>{};
    flattened_parameters.reserve(input_signature.parameters.size());
    auto boundary_output = std::optional<WiringPoint>{};
    {
        auto context = WiringContext{*inner_wiring};
        auto context_scopes = ContextScopes::activate_context_parameters(input_signature, normalized);
        auto inner_arguments = std::vector<WiringArgument>{};
        inner_arguments.reserve(normalized.size());
        for (auto index = std::size_t{}; index < input_signature.parameters.size(); ++index) {
            if (input_signature.parameters[index].context) {
                continue;
            }
            if (input_signature.parameters[index].variadic_mode != VariadicMode::none) {
                const auto &record = *variadic_wiring_record(normalized[index].time_series());
                if (const auto direct = record.direct_collection()) {
                    const auto &type = static_cast<const TimeSeriesType &>(direct->type());
                    const auto *reference = type_cast<TimeSeriesReferenceType>(&type);
                    const auto &input_reference = reference != nullptr
                                                      ? *reference
                                                      : time_series_reference_type(type,
                                                                                   TimeSeriesGuarantee::const_);
                    const auto input = wire_nested_input(input_reference);
                    input_boundaries.push_back(input);
                    auto parameter = input_signature.parameters[index];
                    parameter.type = &input.type();
                    parameter.variadic_mode = VariadicMode::none;
                    flattened_parameters.push_back(parameter);
                    auto argument = WiringArgument{input};
                    argument.set_variadic_name(input_signature.parameters[index].name,
                                               input_signature.parameters[index].variadic_mode);
                    inner_arguments.push_back(std::move(argument));
                    continue;
                }

                for (auto item = std::size_t{}; item < record.size(); ++item) {
                    auto argument = record.argument(item);
                    inner_arguments.push_back(WiringArgument::borrow(argument));
                    if (!argument.is_time_series()) {
                        continue;
                    }

                    const auto &type = static_cast<const TimeSeriesType &>(argument.type());
                    const auto *reference = type_cast<TimeSeriesReferenceType>(&type);
                    const auto &input_reference = reference != nullptr
                                                      ? *reference
                                                      : time_series_reference_type(type,
                                                                                   TimeSeriesGuarantee::const_);
                    const auto input = wire_nested_input(input_reference);
                    input_boundaries.push_back(input);
                    inner_arguments.back().replace_time_series(input);
                    flattened_parameters.push_back({.name = *argument.name(),
                                                    .type = &input.type(),
                                                    .activity = active,
                                                    .validity = optional,
                                                    .valid_items = argument.annotations().valid_items});
                }
                continue;
            }

            inner_arguments.push_back(WiringArgument::borrow(normalized[index]));
            if (!normalized[index].type().is_time_series()) {
                flattened_parameters.push_back(input_signature.parameters[index]);
                continue;
            }

            const auto &type = static_cast<const TimeSeriesType &>(normalized[index].type());
            const auto *reference = type_cast<TimeSeriesReferenceType>(&type);
            const auto &input_reference = reference != nullptr
                                              ? *reference
                                              : time_series_reference_type(type, TimeSeriesGuarantee::const_);
            const auto input = wire_nested_input(input_reference);
            input_boundaries.push_back(input);
            inner_arguments.back().replace_time_series(input);
            auto parameter = input_signature.parameters[index];
            parameter.type = &input.type();
            flattened_parameters.push_back(parameter);
        }

        const auto result = inner_wiring->invoke(graph, inner_arguments, seed_type_map);
        if (result) {
            boundary_output = wire_nested_output(*result, result->type());
            input_signature.output = &result->type();
        }
    }

    inner_wiring->finalize();
    auto input_nodes = std::vector<std::size_t>{};
    input_nodes.reserve(input_boundaries.size());
    for (const auto input : input_boundaries) {
        input_nodes.push_back(inner_wiring->output_node_index(input));
    }
    const auto output_node = boundary_output
                                 ? std::optional{inner_wiring->output_node_index(*boundary_output)}
                                 : std::nullopt;
    auto flattened = ResolvedSignature{input_signature.name, std::move(flattened_parameters), input_signature.output};
    auto arguments = std::vector<WiringArgument>{};
    arguments.reserve(normalized.size() + inner_wiring->inherited_requirements().size());
    for (auto index = std::size_t{}; index < normalized.size(); ++index) {
        if (input_signature.parameters[index].context) {
            continue;
        }
        if (input_signature.parameters[index].variadic_mode != VariadicMode::none) {
            const auto &record = *variadic_wiring_record(normalized[index].time_series());
            if (const auto collection = record.direct_collection()) {
                arguments.emplace_back(*collection);
                continue;
            }
            for (auto item = std::size_t{}; item < record.size(); ++item) {
                const auto argument = record.argument(item);
                if (argument.is_scalar()) {
                    continue;
                }
                arguments.push_back(argument);
                arguments.back().clear_name();
            }
            continue;
        }
        arguments.push_back(normalized[index]);
    }
    for (const auto &requirement : inner_wiring->inherited_requirements()) {
        flattened.parameters.push_back({requirement.name, &requirement.boundary_input_type(), passive, optional});
        arguments.emplace_back(requirement.provider);
    }

    return {
        .wiring = {.wiring = std::move(inner_wiring), .input_nodes = std::move(input_nodes),
                   .output_node = output_node},
        .signature = std::move(flattened),
        .arguments = std::move(arguments),
    };
}

namespace {

inline constexpr auto G = guarantee_variable<"G">;

struct NestedInput {
    static constexpr bool deduplicate_wiring = false;

    Out<REF<TS_T, G>> output;

    void evaluate() const noexcept {}
};

struct NestedOutput {
    In<REF<TS_T>, active, optional> value;
    Out<REF<TS_T, G>> output;

    void evaluate() const {
        const auto &reference_type = type_cast<TimeSeriesReferenceType>(output.runtime_type().type());
        if (reference_type.guarantee().value() == TimeSeriesGuarantee::const_ && output.valid()) {
            return;
        }
        output.copy(value);
    }
};

struct ValidityFilteredNestedOutput {
    In<REF<TS_T>, active, optional> value;
    In<TimeSeriesVariable<"SIGNAL">, dynamic_activity> target;
    Out<REF<TS_T, TimeSeriesGuarantee::ordinary>> output;

    void evaluate() const {
        output.copy(value);
        target.make_passive();
    }

    void on_invalidation() const {
        output.invalidate();
        target.make_active();
    }
};

struct NestedConstantInput {
    static constexpr bool deduplicate_wiring = false;

    Out<TS<SCALAR, TimeSeriesGuarantee::const_>> output;

    void evaluate() const noexcept {}
};

const auto nested_input_node = node<NestedInput>();
const auto nested_constant_input_node = node<NestedConstantInput>();
const auto nested_output_node = node<NestedOutput>();
const auto validity_filtered_nested_output_node = node<ValidityFilteredNestedOutput>();

struct NestedNodeState {
    static constexpr bool supports_byte_copy_initialization = true;

    RuntimeGraphEvaluator evaluator;
    NestedGraph graph;
};

class NestedNodeDefinition {
  public:
    using compiled_data_type = CompiledNestedGraph;
    using state_type = NestedNodeState;

    static constexpr bool uses_cycle_callbacks = true;
    NestedNodeDefinition(NestedGraphWiring wiring, const ResolvedSignature &graph_signature)
        : wiring_{std::move(wiring)}, output_type_{&static_cast<const TimeSeriesType &>(*graph_signature.output)} {
        const auto inherited_count = wiring_.wiring->inherited_requirements().size();
        if (inherited_count > graph_signature.parameters.size()) {
            throw std::invalid_argument{"a nested graph has too many inherited time series"};
        }
        const auto inherited_parameter_start = graph_signature.parameters.size() - inherited_count;

        auto parameters = std::vector<Parameter>{};
        parameters.reserve(graph_signature.parameters.size() + 1);
        parameters.push_back({util::symbol{"run"}, &TS<bool>::type(), active, required});

        for (auto parameter_index = std::size_t{}; parameter_index < graph_signature.parameters.size();
             ++parameter_index) {
            const auto &parameter = graph_signature.parameters[parameter_index];
            if (parameter.type->is_time_series()) {
                if (parameter_index >= inherited_parameter_start) {
                    parameters.push_back({.name = parameter.name,
                                          .type = parameter.type,
                                          .activity = passive,
                                          .validity = optional,
                                          .valid_items = parameter.valid_items});
                    continue;
                }
                parameters.push_back({.name = parameter.name,
                                      .type = parameter.type,
                                      .activity = active,
                                      .validity = optional,
                                      .valid_items = parameter.valid_items});
            } else {
                parameters.push_back({parameter.name, parameter.type, parameter.activity, parameter.validity,
                                      parameter.accepts_absent_scalar, details::VariadicMode::none, nullptr, false});
            }
        }

        reference_output_ = &time_series_reference_type(output_type_->target_type(),
                                                        TimeSeriesGuarantee::deduplicated);
        signature_ = std::make_unique<Signature>(util::symbol{"nested"}, std::move(parameters), *reference_output_);
    }

    const Signature &signature() const { return *signature_; }

    NodeTemplateIdentity definition_identity() const {
        auto structure = graph_wiring_structure(*wiring_.wiring, wiring_.input_nodes, wiring_.output_node);
        return NodeTemplateIdentity::from_value(std::move(structure));
    }

    [[nodiscard]] compiled_data_type compile(const ResolvedSignature &, allocator &memory) const {
        return wiring_.compile(memory);
    }

    static bool evaluate(NodeInvocation<compiled_data_type, state_type> invocation) {
        auto &state = invocation.state();
        if (state.graph.evaluation_pending()) {
            return resume(invocation);
        }

        const auto inputs = invocation.inputs();
        auto input = inputs.begin();
        const auto run_input = (*input).value();
        const auto run = *run_input.visit(
            [](const In<TS<SCALAR>> *value) { return scalar_cast<bool>(value->value_view()).value(); }, ddv::noop);
        if (!run) {
            state.graph.stop(invocation.context());
            invocation.output().invalidate();
            return true;
        }

        auto values = std::vector<NestedGraphInput>{};
        values.reserve(invocation.compiled_data().input_nodes.size());
        for (auto index = std::size_t{}; index < invocation.compiled_data().input_nodes.size(); ++index) {
            ++input;
            const auto value = (*input).value();
            const auto reference = *value.visit([](const In<REF<TS_T>> *item) { return item->value(); }, ddv::noop);
            values.push_back({value.valid() ? reference : nullptr});
        }

        const auto graph_inputs = std::span<const NestedGraphInput>{values};

        auto &graph = state.graph;
        if (!graph.running()) {
            if (!state.evaluator.owner_bound()) {
                state.evaluator.bind_owner(invocation.context().runtime_graph(), invocation.context().node_index());
            }
            const auto inherited_count = invocation.compiled_data().graph->inherited_time_series_count();
            auto startup_context =
                NestedGraphStartupContext{invocation, invocation.compiled_data(),
                                          invocation.parameter_count() - inherited_count, inherited_count};
            graph.start(invocation.compiled_data(), state.evaluator, startup_context.context(), graph_inputs);
        } else {
            graph.update_inputs(invocation.compiled_data(), graph_inputs, invocation.context());
        }
        return resume(invocation);
    }

    static bool resume(NodeInvocation<compiled_data_type, state_type> invocation) {
        auto &state = invocation.state();
        if (!state.graph.evaluate(invocation.context())) {
            return false;
        }

        auto output = invocation.output();
        output.visit(
            [&](Out<REF<TS_T>> *reference) { reference->set_value(state.graph.output(invocation.compiled_data())); },
            ddv::noop);
        return true;
    }

    static void on_invalidation(NodeInvocation<compiled_data_type, state_type> invocation) {
        auto &state = invocation.state();
        state.graph.stop(invocation.context());
        invocation.output().invalidate();
    }

    static void cancel_evaluation(NodeInvocation<compiled_data_type, state_type> invocation) noexcept {
        invocation.state().graph.cancel_evaluation(invocation.context());
    }

    static void stop(NodeInvocation<compiled_data_type, state_type> invocation) noexcept {
        auto &state = invocation.state();
        state.graph.stop(invocation.context());
    }

    static void destroy_state(NodeInvocation<compiled_data_type, state_type> invocation) noexcept {
        invocation.state().graph.stop_and_destroy(invocation.context());
    }

  private:
    NestedGraphWiring wiring_;
    const TimeSeriesType *output_type_;
    const TimeSeriesReferenceType *reference_output_{};
    std::unique_ptr<Signature> signature_;
};

} // namespace

WiringPoint wire_nested_input(const TimeSeriesReferenceType &type) {
    auto type_map = TypeMap{};
    type_map.set(TimeSeriesVariableInstance<TS_T>::get(), &type.target_type());
    type_map.set(guarantee_variable_instance<G>(), *type.guarantee().value());
    return static_cast<WiringPoint>(nested_input_node(type_map));
}

WiringPoint wire_nested_constant_input(const TimeSeriesType &type) {
    const auto &value = type_cast<TimeSeriesValueType>(type);
    auto type_map = TypeMap{};
    type_map.set(ScalarVariableInstance<SCALAR>::get(), &value.value_type());
    return static_cast<WiringPoint>(nested_constant_input_node(type_map));
}

WiringPoint wire_nested_output(WiringPoint output, const TimeSeriesType &type) {
    auto *resolution_type = &type;
    auto guarantee = TimeSeriesGuarantee::const_;
    if (const auto *reference = type_cast<TimeSeriesReferenceType>(&output.type())) {
        guarantee = *reference->guarantee().value();
        resolution_type = &time_series_reference_type(type.target_type(), *reference->guarantee().value());
    }

    auto type_map = TypeMap{};
    type_map.set(guarantee_variable_instance<G>(), guarantee);
    auto argument = WiringArgument{output};
    argument.set_resolution_type(*resolution_type);
    return static_cast<WiringPoint>(nested_output_node(type_map, std::move(argument)));
}

WiringPoint wire_validity_filtered_nested_output(WiringPoint output, const TimeSeriesType &type) {
    const auto *reference = type_cast<TimeSeriesReferenceType>(&type);
    const auto &target_type = reference == nullptr ? type : reference->target_type();
    const auto &reference_type = time_series_reference_type(target_type, TimeSeriesGuarantee::ordinary);

    auto type_map = TypeMap{};
    type_map.set(TimeSeriesVariableInstance<TS_T>::get(), &target_type);
    auto reference_argument = WiringArgument{output};
    reference_argument.set_resolution_type(reference_type);
    auto target_argument = WiringArgument{std::move(output)};
    target_argument.set_resolution_type(target_type);
    return static_cast<WiringPoint>(
        validity_filtered_nested_output_node(type_map, std::move(reference_argument), std::move(target_argument)));
}

NodeTemplate make_nested_node(NestedGraphWiring wiring, const ResolvedSignature &graph_signature) {
    return NodeTemplate{RuntimeSignatureNodeTemplate<NestedNodeDefinition>{
        NestedNodeDefinition{std::move(wiring), graph_signature}}};
}

} // namespace hg::details
