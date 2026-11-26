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
#include <hg/graph/details/nested_graph_execution.hpp>
#include <hg/graph/details/service_instance_registry.hpp>
#include <hg/graph/details/wiring_record.hpp>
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
namespace {

NestedGraphPreparation prepare_nested_graph_impl(const WiringTemplate &graph, const TypeMap *seed_type_map,
                                                 std::span<const WiringArgument> supplied,
                                                 NestedGraphOutput output_mode, NestedGraphInputs input_mode,
                                                 bool capture_structure);

} // namespace

GraphArgument NestedGraphPreparation::graph_argument() const {
    return GraphArgument{structure.value(), std::make_shared<NestedGraphPreparation>(*this)};
}

void NestedGraphPreparation::prepare_compact(const WiringTemplate &graph, const TypeMap *type_map,
                                             std::span<const WiringArgument> supplied) {
    const auto &full_structure = structure.value();
    if (!result || !wiring.wiring->inherited_requirements().empty() ||
        !wiring.wiring->service_binding_requirements().empty()) {
        return;
    }
    const auto *services = wiring.wiring->service_instances();
    if (services != nullptr && !services->instances().empty()) {
        return;
    }

    auto &outer = WiringContext::current().wiring();
    auto runtime_types = std::vector<const TimeSeriesRuntimeType *>{};
    for (const auto &argument : arguments) {
        if (!argument.is_time_series()) {
            continue;
        }
        if (type_cast<TimeSeriesReferenceType>(&argument.type()) != nullptr) {
            return;
        }
        const auto input = outer.complete_pending_wiring(argument.time_series());
        runtime_types.push_back(&outer.output_runtime_type(input));
    }

    auto candidate = NestedGraphPreparation{};
    try {
        candidate = prepare_nested_graph_impl(graph, type_map, supplied, NestedGraphOutput::value,
                                               NestedGraphInputs::borrowed, true);
    } catch (const WiringError &) {
        return;
    }
    const auto &candidate_wiring = *candidate.wiring.wiring;
    const auto *candidate_services = candidate_wiring.service_instances();
    if (!candidate_wiring.inherited_requirements().empty() ||
        !candidate_wiring.service_binding_requirements().empty() ||
        (candidate_services != nullptr && !candidate_services->instances().empty()) ||
        !full_structure.cacheable() || !(full_structure == candidate.structure.value())) {
        return;
    }

    auto input_indices = std::vector<std::size_t>{};
    for (const auto input : candidate.input_boundaries) {
        input_indices.push_back(input.record()->input_binding(input.type())->index());
    }
    auto output_node = std::optional<std::size_t>{};
    auto output_input = std::optional<std::size_t>{};
    const auto output = *candidate.result;
    const auto output_binding = output.record()->input_binding(output.type());
    if (output_binding && output_binding->is_borrowed()) {
        const auto found = std::ranges::find(input_indices, output_binding->index());
        output_input = static_cast<std::size_t>(found - input_indices.begin());
    } else {
        const auto &wired_output = candidate_wiring.outputs()[candidate_wiring.output_index(output)];
        if (wired_output.parent != WiredOutput::npos) {
            return;
        }
        output_node = candidate_wiring.output_node_index(output);
    }

    const auto *output_runtime_type = output_input ? &resolve_time_series_runtime_type(output.type())
                                                  : &candidate_wiring.output_runtime_type(output);
    auto nodes = std::vector<std::optional<std::size_t>>{};
    if (output_node) {
        nodes.push_back(*output_node);
    }
    auto compiled = compile_graph(candidate_wiring, allocator{}, nodes);
    if (!compiled->supports_borrowed_evaluation() || (output_node && !nodes.front())) {
        return;
    }
    const auto bindings = compiled->borrowed_input_bindings();
    for (auto index = std::size_t{}; index < input_indices.size(); ++index) {
        if (bindings[input_indices[index]].runtime_type != runtime_types[index]) {
            return;
        }
    }
    compact = CompactNestedGraphWiring{.graph = std::move(compiled),
                                       .structure = graph_wiring_structure(candidate_wiring,
                                                                           candidate.input_boundaries,
                                                                           candidate.result),
                                       .input_indices = std::move(input_indices),
                                       .output_node = output_node ? nodes.front() : std::nullopt,
                                       .output_input = output_input,
                                       .output_runtime_type = output_runtime_type};
}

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

namespace {

NestedGraphPreparation prepare_nested_graph_impl(const WiringTemplate &graph, const TypeMap *seed_type_map,
                                                 std::span<const WiringArgument> supplied,
                                                 NestedGraphOutput output_mode, NestedGraphInputs input_mode,
                                                 bool capture_structure) {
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
    auto logical_input_types = std::vector<const TimeSeriesType *>{};
    auto structure = std::optional<GraphWiringStructure>{};
    auto flattened_parameters = std::vector<ResolvedParameter>{};
    flattened_parameters.reserve(input_signature.parameters.size());
    auto boundary_output = std::optional<WiringPoint>{};
    auto result_output = std::optional<WiringPoint>{};
    {
        auto context = WiringContext{*inner_wiring};
        const auto wire_input = [&](const TimeSeriesType &type) {
            if (capture_structure) {
                logical_input_types.push_back(&type);
            }
            if (input_mode == NestedGraphInputs::borrowed) {
                return inner_wiring->borrowed_input(type);
            }
            const auto *reference = type_cast<TimeSeriesReferenceType>(&type);
            return wire_nested_input(reference != nullptr
                                         ? *reference
                                         : time_series_reference_type(type, TimeSeriesGuarantee::const_));
        };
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
                    const auto input = wire_input(type);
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
                    const auto input = wire_input(type);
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
            const auto input = wire_input(type);
            input_boundaries.push_back(input);
            inner_arguments.back().replace_time_series(input);
            auto parameter = input_signature.parameters[index];
            parameter.type = &input.type();
            flattened_parameters.push_back(parameter);
        }

        auto result = inner_wiring->invoke(graph, inner_arguments, seed_type_map);
        if (capture_structure) {
            if (result) {
                result = inner_wiring->complete_pending_wiring(*result);
            } else {
                (void)inner_wiring->complete_pending_wiring();
            }
            structure = graph_wiring_structure(*inner_wiring, input_boundaries, result, logical_input_types);
        }
        if (result) {
            if (output_mode == NestedGraphOutput::value &&
                type_cast<TimeSeriesReferenceType>(&result->type()) != nullptr) {
                static const auto forward = node([](In<TS_T> value, Out<TS_T> output) {
                    output.copy_tick(value);
                });
                result = static_cast<WiringPoint>(forward(*result));
            }
            if (capture_structure) {
                result = inner_wiring->complete_pending_wiring(*result);
            }
            result_output = *result;
            if (input_mode == NestedGraphInputs::references) {
                boundary_output = wire_nested_output(*result, result->type());
            }
            input_signature.output = &result->type();
        }
    }

    inner_wiring->finalize();
    auto input_nodes = std::vector<std::size_t>{};
    input_nodes.reserve(input_boundaries.size());
    if (input_mode == NestedGraphInputs::references) {
        for (const auto input : input_boundaries) {
            input_nodes.push_back(inner_wiring->output_node_index(input));
        }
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
        .input_boundaries = std::move(input_boundaries),
        .result = result_output,
        .structure = std::move(structure),
    };
}

} // namespace

NestedGraphPreparation prepare_nested_graph(const WiringTemplate &graph, const TypeMap *seed_type_map,
                                            std::span<const WiringArgument> supplied,
                                            NestedGraphOutput output_mode, NestedGraphInputs input_mode) {
    return prepare_nested_graph_impl(graph, seed_type_map, supplied, output_mode, input_mode, false);
}

NestedGraphPreparation prepare_nested_graph_argument(const WiringTemplate &graph, const TypeMap *seed_type_map,
                                                     std::span<const WiringArgument> supplied) {
    auto prepared = prepare_nested_graph_impl(graph, seed_type_map, supplied, NestedGraphOutput::value,
                                               NestedGraphInputs::references, true);
    prepared.prepare_compact(graph, seed_type_map, supplied);
    return prepared;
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

class NestedNodeDefinition {
  public:
    using compiled_data_type = CompiledNestedGraph;
    using state_type = NestedGraphExecution;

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
        auto &execution = invocation.state();
        if (!execution.graph.evaluation_pending()) {
            const auto run = invocation.input<In<TS<bool>>>(0);
            if (!*run) {
                execution.stop(invocation.context());
                invocation.output().invalidate();
                return true;
            }
        }
        if (!execution.evaluate(invocation.compiled_data(), invocation, 1)) {
            return false;
        }

        invocation.output<REF<TS_T>>().set_value(execution.graph.output(invocation.compiled_data()));
        return true;
    }

    static void on_invalidation(NodeInvocation<compiled_data_type, state_type> invocation) {
        auto &state = invocation.state();
        state.stop(invocation.context());
        invocation.output().invalidate();
    }

    static void cancel_evaluation(NodeInvocation<compiled_data_type, state_type> invocation) noexcept {
        invocation.state().cancel_evaluation(invocation.context());
    }

    static void stop(NodeInvocation<compiled_data_type, state_type> invocation) noexcept {
        auto &state = invocation.state();
        state.stop(invocation.context());
    }

    static void destroy_state(NodeInvocation<compiled_data_type, state_type> invocation) noexcept {
        invocation.state().destroy(invocation.compiled_data(), invocation.context());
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
    target_argument.set_resolution_type(type.dereferenced_type());
    return static_cast<WiringPoint>(
        validity_filtered_nested_output_node(type_map, std::move(reference_argument), std::move(target_argument)));
}

NodeTemplate make_nested_node(NestedGraphWiring wiring, const ResolvedSignature &graph_signature) {
    return NodeTemplate{RuntimeSignatureNodeTemplate<NestedNodeDefinition>{
        NestedNodeDefinition{std::move(wiring), graph_signature}}};
}

} // namespace hg::details
