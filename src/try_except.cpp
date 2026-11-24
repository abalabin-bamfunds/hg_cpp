#include <hg/details/try_except_wiring.hpp>
#include <hg/details/evaluation_exception_capture.hpp>

#include <hg/graph.hpp>
#include <hg/graph/details/nested.hpp>
#include <hg/graph/details/nested_graph_context.hpp>
#include <hg/graph/details/graph_wiring_structure.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/runtime_graph_evaluator.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/node/node_invocation.hpp>
#include <hg/node/node_error.hpp>
#include <hg/node/node_template.hpp>
#include <hg/node/runtime_signature_node_template.hpp>
#include <hg/operators.hpp>
#include <hg/scalar/details/allocation_context.hpp>
#include <hg/scalar/bundle/value.hpp>
#include <hg/scalar/value.hpp>
#include <hg/time_series/cpp_runtime_type.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/tsb/tsb_runtime_type.hpp>
#include <hg/time_series/tsb/tsb_type.hpp>
#include <hg/type/time_series_bundle_type.hpp>
#include <hg/type/time_series_reference_type.hpp>
#include <hg/type/time_series_variable.hpp>
#include <hg/type/type_map.hpp>
#include <hg/util/scope_exit.hpp>
#include <hg/try_except.hpp>

#include <array>
#include <exception>
#include <functional>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace hg {

operator_<auto(Opaque<const WiringTemplate *>, TSB<details::TRY_EXCEPT_POSITIONAL>,
              TSB<details::TRY_EXCEPT_NAMED>) -> TS_T,
          details::try_except_operator_implementation>
    try_except{"try_except", {"__try_except_node_template", "args", "kwargs"}};

namespace {

const auto register_try_except_graph = [] {
    auto implementation = graph(
        {WiringParameter{"__try_except_node_template"}, WiringParameter{"args"}, WiringParameter{"kwargs"}},
        [](Scalar<Opaque<const WiringTemplate *>> graph_template,
           wp<TSB<details::TRY_EXCEPT_POSITIONAL>, var_args, optional> positional,
           wp<TSB<details::TRY_EXCEPT_NAMED>, var_kwargs, optional> named) -> wp<TS_T> {
            auto supplied = std::vector<WiringArgument>{};
            details::append_wiring_arguments(supplied, args(positional));
            details::append_wiring_arguments(supplied, kwargs(named));
            const auto *graph = graph_template.value();
            if (const auto *node_template = dynamic_cast<const NodeTemplate *>(graph)) {
                return details::wire_try_except(*node_template, supplied);
            }
            return details::wire_try_except_graph(*graph, supplied);
        });
    try_except.overload(std::move(implementation));
    return true;
}();

} // namespace

namespace details {

namespace {

struct TryExceptGraphState {
    static constexpr bool supports_byte_copy_initialization = true;

    EvaluationExceptionCapture *exception_capture{};
    RuntimeGraphEvaluator evaluator;
    NestedGraph graph;
};

struct TryExceptGraphCompiledData {
    CompiledNestedGraph graph;
    bool invalidate_output{};
    bool keep_running{};
};

struct TryExceptGraphIdentity {
    GraphWiringStructure structure;
    bool invalidate_output{};
    bool keep_running{};

    bool cacheable() const noexcept { return structure.cacheable(); }

    std::size_t hash() const noexcept {
        const auto structure_hash = structure.hash();
        const auto invalidation_hash =
            std::hash<bool>{}(invalidate_output) + 0x9e3779b9 + (structure_hash << 6) + (structure_hash >> 2);
        return invalidation_hash ^ (std::hash<bool>{}(keep_running) + 0x9e3779b9 + (invalidation_hash << 6) +
                                    (invalidation_hash >> 2));
    }

    bool operator==(const TryExceptGraphIdentity &) const = default;
};

struct TryExceptArguments {
    bool invalidate_output{};
    bool keep_running{};
    std::vector<WiringArgument> arguments;
};

TryExceptArguments split_try_except_arguments(std::span<const WiringArgument> supplied,
                                              bool invalidate_output_default) {
    auto result = TryExceptArguments{};
    result.invalidate_output = invalidate_output_default;
    result.arguments.reserve(supplied.size());
    auto invalidate_output_seen = false;
    auto keep_running_seen = false;
    for (const auto &argument : supplied) {
        const auto name = argument.name();
        if (name != util::symbol{"invalidate_output"} && name != util::symbol{"keep_running"}) {
            result.arguments.push_back(WiringArgument::borrow(argument));
            continue;
        }

        if (&argument.type() != &cpp_scalar_type<bool>()) {
            throw WiringError{"try_except options must be bool values"};
        }
        if (name == util::symbol{"invalidate_output"}) {
            if (invalidate_output_seen) {
                throw WiringError{"try_except received invalidate_output more than once"};
            }
            invalidate_output_seen = true;
            if (argument.present()) {
                result.invalidate_output = scalar_cast<bool>(argument.scalar()).value();
            }
            continue;
        }

        if (keep_running_seen) {
            throw WiringError{"try_except received keep_running more than once"};
        }
        keep_running_seen = true;
        if (argument.present()) {
            result.keep_running = scalar_cast<bool>(argument.scalar()).value();
        }
    }
    return result;
}

class TryExceptGraphDefinition {
  public:
    using compiled_data_type = TryExceptGraphCompiledData;
    using state_type = TryExceptGraphState;

    static constexpr bool uses_cycle_callbacks = true;

    TryExceptGraphDefinition(NestedGraphWiring wiring, const ResolvedSignature &graph_signature,
                             bool invalidate_output, bool keep_running)
        : wiring_{std::move(wiring)}, invalidate_output_{invalidate_output}, keep_running_{keep_running} {
        auto parameters = std::vector<Parameter>{};
        parameters.reserve(graph_signature.parameters.size());
        const auto inherited_count = wiring_.wiring->inherited_requirements().size();
        const auto inherited_parameter_start = graph_signature.parameters.size() - inherited_count;
        for (auto index = std::size_t{}; index < graph_signature.parameters.size(); ++index) {
            const auto &parameter = graph_signature.parameters[index];
            if (!parameter.type->is_time_series()) {
                parameters.push_back({parameter.name, parameter.type, parameter.activity, parameter.validity,
                                      parameter.accepts_absent_scalar, details::VariadicMode::none, nullptr, false});
                continue;
            }

            parameters.push_back({.name = parameter.name,
                                  .type = parameter.type,
                                  .activity = index >= inherited_parameter_start ? passive : active,
                                  .validity = optional,
                                  .valid_items = parameter.valid_items});
        }

        const auto has_output = graph_signature.output != nullptr;
        const TimeSeriesType *output_type = &TS<NodeError>::type();
        if (has_output) {
            auto type_map = TypeMap{};
            type_map.set(TimeSeriesVariableInstance<TS_T>::get(), &graph_signature.output->target_type());
            const auto &bundle_type = type_cast<TimeSeriesBundleType>(
                TSB<details::TryCatchGraphBundle>::type().resolve(type_map));
            output_type = &bundle_type;
        }

        signature_ = std::make_unique<Signature>(util::symbol{"try_except"}, std::move(parameters), *output_type);
    }

    const Signature &signature() const noexcept { return *signature_; }
    NodeTemplateIdentity definition_identity() const {
        auto structure = graph_wiring_structure(*wiring_.wiring, wiring_.input_nodes, wiring_.output_node);
        return NodeTemplateIdentity::from_value(
            TryExceptGraphIdentity{std::move(structure), invalidate_output_, keep_running_});
    }
    compiled_data_type compile(const ResolvedSignature &, allocator &memory) const {
        return {.graph = wiring_.compile(memory), .invalidate_output = invalidate_output_,
                .keep_running = keep_running_};
    }
    bool schedule_on_start(const ResolvedSignature &) const noexcept { return true; }

    static bool evaluate(NodeInvocation<compiled_data_type, state_type> invocation) {
        auto &state = invocation.state();
        if (!state.graph.running()) {
            return true;
        }

        auto &graph = state.graph;
        const auto &compiled = invocation.compiled_data().graph;
        auto capture_section = EvaluationExceptionCaptureSection{*state.exception_capture,
                                                                 invocation.compiled_data().keep_running};
        auto capture_context = invocation.context().child(capture_section);
        bool complete{};
        try {
            if (!graph.evaluation_pending()) {
                state.exception_capture->reset_exception();
                const auto inputs = graph_inputs(invocation);
                graph.update_inputs(compiled, inputs, capture_context);
            }
            complete = graph.evaluate(capture_context);
        } catch (...) {
            const auto propagated_exception = std::current_exception();
            auto &global_context = invocation.context().global_context();

            auto exception = state.exception_capture->first_exception;
            if (!exception) {
                exception = propagated_exception;
                state.exception_capture->record(exception);
            }
            auto clear_exception = util::scope_exit{[&]() noexcept { state.exception_capture->reset_exception(); }};
            graph.stop_and_retain(invocation.context());
            global_context.exception_propagating = false;
            publish_output(invocation, true);
            publish_exception(invocation, exception);
            return true;
        }
        if (!complete) {
            return false;
        }

        const auto failed = static_cast<bool>(state.exception_capture->first_exception);
        if (failed) {
            const auto exception = state.exception_capture->first_exception;
            auto clear_exception = util::scope_exit{[&]() noexcept { state.exception_capture->reset_exception(); }};
            publish_output(invocation, true);
            publish_exception(invocation, exception);
            return true;
        }

        publish_output(invocation, false);
        return true;
    }

    static void start(NodeInvocation<compiled_data_type, state_type> invocation) {
        auto &state = invocation.state();
        auto &context = invocation.context();
        state.evaluator.bind_owner(context.runtime_graph(), context.node_index());

        auto memory = context.runtime_graph().allocation();
        auto *capture = memory.new_object<EvaluationExceptionCapture>();
        auto release_capture = util::scope_exit{[&]() noexcept {
            state.exception_capture = nullptr;
            memory.delete_object(capture);
        }};
        state.exception_capture = capture;

        const auto inputs = graph_inputs(invocation);

        const auto &compiled = invocation.compiled_data().graph;
        const auto inherited_count = compiled.graph->inherited_time_series_count();
        auto startup_context = NestedGraphStartupContext{invocation, compiled,
                                                         invocation.parameter_count() - inherited_count,
                                                         inherited_count};
        state.graph.start(compiled, state.evaluator, startup_context.context(), inputs);
        release_capture.release();
    }

    static void stop(NodeInvocation<compiled_data_type, state_type> invocation) noexcept {
        invocation.state().graph.stop(invocation.context());
    }

    static void cancel_evaluation(NodeInvocation<compiled_data_type, state_type> invocation) noexcept {
        invocation.state().graph.cancel_evaluation(invocation.context());
    }

    static void destroy_state(NodeInvocation<compiled_data_type, state_type> invocation) noexcept {
        auto &state = invocation.state();
        state.graph.stop_and_destroy(invocation.context());
        if (state.exception_capture != nullptr) {
            invocation.context().runtime_graph().allocation().delete_object(
                std::exchange(state.exception_capture, nullptr));
        }
    }

  private:
    static std::vector<NestedGraphInput> graph_inputs(NodeInvocation<compiled_data_type, state_type> invocation) {
        auto inputs = std::vector<NestedGraphInput>{};
        inputs.reserve(invocation.compiled_data().graph.input_nodes.size());
        auto input = invocation.inputs().begin();
        for (auto index = std::size_t{}; index < invocation.compiled_data().graph.input_nodes.size();
             ++index, ++input) {
            const auto value = (*input).value();
            const auto reference = *value.visit([](const In<REF<TS_T>> *item) { return item->value(); }, ddv::noop);
            inputs.push_back({value.valid() ? reference : nullptr});
        }
        return inputs;
    }

    static void publish_exception(NodeInvocation<compiled_data_type, state_type> invocation,
                                  std::exception_ptr exception) {
        auto message = std::string{};
        try {
            std::rethrow_exception(exception);
        } catch (const std::exception &error) {
            message = error.what();
        } catch (...) {
            message = "non-standard exception";
        }

        auto &context = invocation.context();
        const auto path = context.runtime_graph().compiled_graph().wiring_path(context.node_index()).text();
        auto error = bundle<NODE_ERROR>(details::current_scalar_allocator(), std::move(message), path,
                                        context.evaluation_time());
        if (invocation.compiled_data().graph.output_node) {
            invocation.output<TSB<details::TryCatchGraphBundle>>()->exception.set_value(std::move(error));
        } else {
            invocation.output<TS<NodeError>>().set_value(std::move(error));
        }
    }

    static void publish_output(NodeInvocation<compiled_data_type, state_type> invocation, bool failed) {
        const auto &compiled_data = invocation.compiled_data();
        if (!compiled_data.graph.output_node) {
            return;
        }

        auto output = invocation.output<TSB<details::TryCatchGraphBundle>>();
        const auto reference = invocation.state().graph.output(compiled_data.graph);
        output->out.set_value(reference);
        if (failed && compiled_data.invalidate_output) {
            output->out.invalidate();
        }
    }

    NestedGraphWiring wiring_;
    bool invalidate_output_;
    bool keep_running_;
    std::unique_ptr<Signature> signature_;
};

} // namespace

WiringPoint wire_try_except(const NodeTemplate &node_template, std::span<const WiringArgument> supplied) {
    using namespace hg::literals;

    auto options = split_try_except_arguments(supplied, false);
    if (options.keep_running) {
        throw WiringError{"try_except keep_running is supported only for graph definitions"};
    }
    const auto invalidate_output = options.invalidate_output;

    auto &wiring = WiringContext::current().wiring();
    const auto &error_type = TS<NodeError>::type();
    const auto &error_runtime_type = cpp_time_series_runtime_type<TS<NodeError>>();
    const auto capture_builder = [&](const ResolvedSignature &signature,
                                      const TimeSeriesRuntimeType *output_runtime_type)
        -> std::optional<NodeExceptionCapture> {
        const auto has_runtime_evaluation = node_template.evaluation_function(signature) != nullptr &&
                                           !node_template.constant_output(signature) &&
                                           !node_template.default_output(signature) &&
                                           !node_template.produces_nothing(signature);

        if (signature.output != nullptr && type_cast<TimeSeriesReferenceType>(signature.output) != nullptr) {
            throw WiringError{"try_except does not support root reference outputs"};
        }
        if (signature.output == nullptr && invalidate_output) {
            throw WiringError{"try_except cannot invalidate the output of a sink"};
        }
        if (signature.output != nullptr && invalidate_output &&
            (&signature.output->with_guarantee_limit(TimeSeriesGuarantee::deduplicated) != signature.output ||
             !signature.output->supports_invalidation())) {
            throw WiringError{"try_except cannot invalidate an output whose guarantee prohibits invalidation"};
        }
        if (!has_runtime_evaluation) {
            return std::nullopt;
        }
        if (signature.output == nullptr) {
            return NodeExceptionCapture{&error_type, &error_runtime_type, 0, false};
        }

        auto type_map = TypeMap{};
        type_map.set(TimeSeriesVariableInstance<TS_T>::get(), &signature.output->target_type());
        const auto &published_type = type_cast<TimeSeriesBundleType>(
            TSB<details::TryCatchBundle>::type().resolve(type_map));
        const auto &implementation_runtime_type = output_runtime_type != nullptr
                                                      ? *output_runtime_type
                                                      : resolve_time_series_runtime_type(*signature.output);
        const auto item_runtime_types = std::array{&implementation_runtime_type, &error_runtime_type};
        const auto &published_runtime_type =
            details::time_series_bundle_runtime_type(published_type, item_runtime_types);
        return NodeExceptionCapture{&published_type, &published_runtime_type, 0, invalidate_output};
    };

    const auto call = wiring.invoke_node(node_template, options.arguments, capture_builder);
    if (call.published_output) {
        return *call.published_output;
    }

    const auto diagnostic = operators::nothing[type<TS<NodeError>>]();
    if (!call.output) {
        return diagnostic;
    }
    return bundle("out"_n = *call.output, "exception"_n = diagnostic);
}

WiringPoint wire_try_except_graph(const WiringTemplate &graph, std::span<const WiringArgument> supplied) {
    auto &wiring = WiringContext::current().wiring();
    auto options = split_try_except_arguments(supplied, true);
    auto prepared = prepare_nested_graph(graph, nullptr, options.arguments);
    if (!options.invalidate_output && prepared.signature.output != nullptr &&
        type_cast<TimeSeriesReferenceType>(prepared.signature.output) != nullptr) {
        throw WiringError{"try_except cannot preserve a graph reference output when invalidate_output is false"};
    }
    auto inner_wiring = prepared.wiring.wiring;
    auto node_template = NodeTemplate{RuntimeSignatureNodeTemplate<TryExceptGraphDefinition>{
        TryExceptGraphDefinition{std::move(prepared.wiring), prepared.signature, options.invalidate_output,
                                 options.keep_running}}};
    auto call = wiring.invoke_node(node_template, prepared.arguments);
    wiring.register_nested_service_consumers(*inner_wiring, call.identity);
    return *call.output;
}

} // namespace details
} // namespace hg
