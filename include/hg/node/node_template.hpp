#pragma once

#include <hg/allocator.hpp>
#include <hg/graph/evaluation_function.hpp>
#include <hg/graph/output_notification.hpp>
#include <hg/graph/wiring_template.hpp>
#include <hg/node/invalidation.hpp>
#include <hg/node/node_template_identity.hpp>
#include <hg/node/state_layout.hpp>
#include <hg/queue_mode.hpp>
#include <hg/time_series/item_id.hpp>
#include <hg/time_series/time_series_runtime_type.hpp>
#include <hg/type/signature.hpp>

#include <cstddef>
#include <optional>
#include <utility>
#include <vector>

namespace hg {

class ScalarType;

struct NodeExceptionCapture {
    const TimeSeriesType *published_type;
    const TimeSeriesRuntimeType *published_runtime_type;
    item_id_t implementation_output_item;
    bool invalidate_output_on_exception;

    bool operator==(const NodeExceptionCapture &) const noexcept = default;
};

using CompiledNodeDataDestructionFunction = void (*)(void *) noexcept;

struct CompiledNodeDataLayout {
    std::size_t size{};
    std::size_t alignment{1};
    CompiledNodeDataDestructionFunction destruction_function{};
};

// A TS value output whose value is one scalar parameter and never changes.
struct ConstantOutput {
    std::size_t scalar_parameter;
};

// A TS value output that the compiler can lower to a source and constant fallback input binding.
struct DefaultOutput {
    std::size_t source_parameter;
    std::size_t fallback_parameter;
};

class NodeWiringDefinition : public WiringDefinition {
  public:
    explicit NodeWiringDefinition(NodeTemplateIdentity identity = NodeTemplateIdentity::unique())
        : definition_identity_{std::move(identity)} {}

    ~NodeWiringDefinition() override = default;

    virtual NodeTemplateIdentity definition_identity() const { return definition_identity_; }
    [[nodiscard]] std::optional<WiringPoint>
    wire(const WiringTemplate &caller, GraphWiring &wiring, ResolvedSignature signature,
         const WiringArguments &argument_view, std::span<const WiringArgument> arguments) const override;

    // The returned value remains valid after this template object is destroyed.
    virtual bool deduplicate_wiring() const noexcept { return true; }
    // Custom templates must declare that evaluate() cannot pause before using borrowed evaluation.
    virtual bool may_pend_evaluation(const ResolvedSignature &) const noexcept { return true; }
    virtual bool schedule_on_start(const ResolvedSignature &) const noexcept { return false; }
    virtual EvaluationFunction evaluation_function(const ResolvedSignature &) const noexcept { return nullptr; }
    virtual NodeFunction cancel_evaluation_function(const ResolvedSignature &) const noexcept { return nullptr; }
    virtual NodeFunction start_function(const ResolvedSignature &) const noexcept { return nullptr; }
    virtual NodeFunction stop_function(const ResolvedSignature &) const noexcept { return nullptr; }
    virtual InvalidationBehavior invalidation_behavior(const ResolvedSignature &) const noexcept { return {}; }
    virtual bool uses_time_series_input_runtime_type(const ResolvedSignature &, std::size_t) const noexcept {
        return false;
    }
    virtual bool uses_scalar_input_runtime_type(const ResolvedSignature &, std::size_t) const noexcept { return false; }
    virtual bool uses_output_runtime_type() const noexcept { return false; }
    virtual const TimeSeriesRuntimeType *output_runtime_type(const WiringArguments &) const { return nullptr; }
    // Retains parameter names, resolved types, and runtime activity-index lookup for inspection APIs.
    virtual bool uses_node_invocation_parameters() const noexcept { return false; }
    // Enables CompiledNode::input_node_index and stores one index per parameter on this compiled node.
    virtual bool uses_input_node_indices() const noexcept { return false; }
    virtual bool uses_timed_scheduling() const noexcept { return false; }
    virtual bool uses_cycle_callbacks() const noexcept { return false; }
    virtual bool uses_queue() const noexcept { return false; }
    virtual QueueMode queue_mode() const noexcept { return QueueMode::standard; }
    virtual InputNotification input_notification(std::size_t) const noexcept { return {}; }
    virtual NodeStateLayout state_layout(const ResolvedSignature &, std::span<const ScalarRuntimeType *const>,
                                         std::span<const ScalarType *const>) const {
        return {};
    }
    virtual void construct_initial_state(const NodeStateLayout &, void *) const noexcept {}
    virtual NodeFunction state_destruction_function(const ResolvedSignature &) const noexcept { return nullptr; }

    [[nodiscard]] virtual std::vector<const TimeSeriesType *> dynamic_input_types(const TypeMap &) const {
        return {};
    }

    [[nodiscard]] virtual std::vector<const ScalarType *> resolve_state_types(const TypeMap &) const { return {}; }

    void resolve_additional_types(const TypeMap &type_map) const override {
        (void)resolve_state_types(type_map);
        (void)dynamic_input_types(type_map);
    }

    virtual CompiledNodeDataLayout compiled_data_layout(const ResolvedSignature &) const noexcept { return {}; }
    virtual void construct_compiled_data(const ResolvedSignature &, void *, allocator &) const {}
    virtual std::optional<ConstantOutput> constant_output(const ResolvedSignature &) const noexcept {
        return std::nullopt;
    }
    virtual std::optional<DefaultOutput> default_output(const ResolvedSignature &) const noexcept {
        return std::nullopt;
    }
    virtual bool produces_nothing(const ResolvedSignature &) const noexcept { return false; }

  private:
    NodeTemplateIdentity definition_identity_;
};

class NodeTemplate : public WiringTemplate {
  public:
    explicit NodeTemplate(std::shared_ptr<NodeWiringDefinition> definition)
        : WiringTemplate(std::move(definition)) {}
    explicit NodeTemplate(const WiringTemplate &wiring_template);

    NodeTemplateIdentity definition_identity() const {
        return node_definition().definition_identity();
    }
    bool deduplicate_wiring() const noexcept { return node_definition().deduplicate_wiring(); }
    bool may_pend_evaluation(const ResolvedSignature &signature) const noexcept {
        return node_definition().may_pend_evaluation(signature);
    }
    bool schedule_on_start(const ResolvedSignature &signature) const noexcept {
        return node_definition().schedule_on_start(signature);
    }
    EvaluationFunction evaluation_function(const ResolvedSignature &signature) const noexcept {
        return node_definition().evaluation_function(signature);
    }
    NodeFunction cancel_evaluation_function(const ResolvedSignature &signature) const noexcept {
        return node_definition().cancel_evaluation_function(signature);
    }
    NodeFunction start_function(const ResolvedSignature &signature) const noexcept {
        return node_definition().start_function(signature);
    }
    NodeFunction stop_function(const ResolvedSignature &signature) const noexcept {
        return node_definition().stop_function(signature);
    }
    InvalidationBehavior invalidation_behavior(const ResolvedSignature &signature) const noexcept {
        return node_definition().invalidation_behavior(signature);
    }
    bool uses_time_series_input_runtime_type(const ResolvedSignature &signature,
                                             std::size_t parameter_index) const noexcept {
        return node_definition().uses_time_series_input_runtime_type(signature, parameter_index);
    }
    bool uses_scalar_input_runtime_type(const ResolvedSignature &signature,
                                        std::size_t parameter_index) const noexcept {
        return node_definition().uses_scalar_input_runtime_type(signature, parameter_index);
    }
    bool uses_output_runtime_type() const noexcept { return node_definition().uses_output_runtime_type(); }
    const TimeSeriesRuntimeType *output_runtime_type(const WiringArguments &arguments) const {
        return node_definition().output_runtime_type(arguments);
    }
    bool uses_node_invocation_parameters() const noexcept {
        return node_definition().uses_node_invocation_parameters();
    }
    bool uses_input_node_indices() const noexcept { return node_definition().uses_input_node_indices(); }
    bool uses_timed_scheduling() const noexcept { return node_definition().uses_timed_scheduling(); }
    bool uses_cycle_callbacks() const noexcept { return node_definition().uses_cycle_callbacks(); }
    bool uses_queue() const noexcept { return node_definition().uses_queue(); }
    QueueMode queue_mode() const noexcept { return node_definition().queue_mode(); }
    InputNotification input_notification(std::size_t index) const noexcept {
        return node_definition().input_notification(index);
    }
    NodeStateLayout state_layout(const ResolvedSignature &signature,
                                 std::span<const ScalarRuntimeType *const> parameter_runtime_types,
                                 std::span<const ScalarType *const> state_types) const {
        return node_definition().state_layout(signature, parameter_runtime_types, state_types);
    }
    void construct_initial_state(const NodeStateLayout &layout, void *storage) const noexcept {
        node_definition().construct_initial_state(layout, storage);
    }
    NodeFunction state_destruction_function(const ResolvedSignature &signature) const noexcept {
        return node_definition().state_destruction_function(signature);
    }
    std::vector<const TimeSeriesType *> dynamic_input_types(const TypeMap &type_map) const {
        return node_definition().dynamic_input_types(type_map);
    }
    std::vector<const ScalarType *> resolve_state_types(const TypeMap &type_map) const {
        return node_definition().resolve_state_types(type_map);
    }
    CompiledNodeDataLayout compiled_data_layout(const ResolvedSignature &signature) const noexcept {
        return node_definition().compiled_data_layout(signature);
    }
    void construct_compiled_data(const ResolvedSignature &signature, void *storage, allocator &alloc) const {
        node_definition().construct_compiled_data(signature, storage, alloc);
    }
    std::optional<ConstantOutput> constant_output(const ResolvedSignature &signature) const noexcept {
        return node_definition().constant_output(signature);
    }
    std::optional<DefaultOutput> default_output(const ResolvedSignature &signature) const noexcept {
        return node_definition().default_output(signature);
    }
    bool produces_nothing(const ResolvedSignature &signature) const noexcept {
        return node_definition().produces_nothing(signature);
    }

    // Engine-facing concrete wiring path for a node call retained by GraphWiring.
    [[nodiscard]] std::optional<WiringPoint> bind(GraphWiring &wiring, ResolvedSignature signature,
                                                  const TypeMap &type_map,
                                                  std::span<const WiringArgument> arguments,
                                                  const TimeSeriesRuntimeType *output_runtime_type,
                                                  std::optional<NodeExceptionCapture> exception_capture = std::nullopt) const;

  public:
    const NodeWiringDefinition &node_definition() const noexcept {
        return static_cast<const NodeWiringDefinition &>(*shared_definition());
    }
};

} // namespace hg
