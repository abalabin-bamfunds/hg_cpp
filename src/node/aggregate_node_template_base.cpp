#include <hg/node/details/aggregate_node_template_base.hpp>

#include <hg/graph/wiring_arguments.hpp>

namespace hg::details {

const Signature &AggregateNodeDefinitionBase::signature() const {
    return *descriptor_->signature;
}

bool AggregateNodeDefinitionBase::deduplicate_wiring() const noexcept {
    return descriptor_->deduplicate_wiring;
}

bool AggregateNodeDefinitionBase::may_pend_evaluation(const ResolvedSignature &) const noexcept {
    return descriptor_->may_pend_evaluation;
}

bool AggregateNodeDefinitionBase::schedule_on_start(const ResolvedSignature &) const noexcept {
    return descriptor_->schedule_on_start;
}

RequirementResult AggregateNodeDefinitionBase::check_requirements(const WiringArguments &arguments) const {
    return descriptor_->requirement == nullptr ? accept : descriptor_->requirement(arguments);
}

EvaluationFunction AggregateNodeDefinitionBase::evaluation_function(const ResolvedSignature &) const noexcept {
    return descriptor_->evaluation_function;
}

NodeFunction AggregateNodeDefinitionBase::start_function(const ResolvedSignature &) const noexcept {
    return descriptor_->start_function;
}

NodeFunction AggregateNodeDefinitionBase::stop_function(const ResolvedSignature &) const noexcept {
    return descriptor_->stop_function;
}

NodeFunction AggregateNodeDefinitionBase::cancel_evaluation_function(const ResolvedSignature &) const noexcept {
    return descriptor_->cancel_evaluation_function;
}

InvalidationBehavior AggregateNodeDefinitionBase::invalidation_behavior(const ResolvedSignature &) const noexcept {
    return descriptor_->invalidation_behavior;
}

bool AggregateNodeDefinitionBase::uses_time_series_input_runtime_type(const ResolvedSignature &signature,
                                                                    std::size_t parameter_index) const noexcept {
    const auto uses = descriptor_->parameter_runtime_type_uses[parameter_index];
    return signature.parameters[parameter_index].type->is_time_series() &&
           (uses == AggregateRuntimeTypeUse::time_series || uses == AggregateRuntimeTypeUse::either);
}

bool AggregateNodeDefinitionBase::uses_scalar_input_runtime_type(const ResolvedSignature &signature,
                                                               std::size_t parameter_index) const noexcept {
    const auto uses = descriptor_->parameter_runtime_type_uses[parameter_index];
    return signature.parameters[parameter_index].type->is_scalar() &&
           (uses == AggregateRuntimeTypeUse::scalar || uses == AggregateRuntimeTypeUse::either);
}

bool AggregateNodeDefinitionBase::uses_output_runtime_type() const noexcept {
    return descriptor_->uses_output_runtime_type;
}

bool AggregateNodeDefinitionBase::uses_input_node_indices() const noexcept {
    return descriptor_->uses_input_node_indices;
}

bool AggregateNodeDefinitionBase::uses_timed_scheduling() const noexcept {
    return descriptor_->uses_timed_scheduling;
}

bool AggregateNodeDefinitionBase::uses_cycle_callbacks() const noexcept {
    return descriptor_->uses_cycle_callbacks;
}

NodeStateLayout
AggregateNodeDefinitionBase::state_layout(const ResolvedSignature &signature,
                                        std::span<const ScalarRuntimeType *const> parameter_runtime_types,
                                        std::span<const ScalarType *const> state_types) const {
    if (descriptor_->state_layout == nullptr) {
        return {};
    }
    return descriptor_->state_layout(signature, parameter_runtime_types, state_types);
}

void AggregateNodeDefinitionBase::construct_initial_state(const NodeStateLayout &layout, void *storage) const noexcept {
    if (descriptor_->construct_initial_state != nullptr) {
        descriptor_->construct_initial_state(layout, storage);
    }
}

NodeFunction AggregateNodeDefinitionBase::state_destruction_function(const ResolvedSignature &) const noexcept {
    return descriptor_->state_destruction_function;
}

std::vector<const TimeSeriesType *>
AggregateNodeDefinitionBase::dynamic_input_types(const TypeMap &type_map) const {
    if (descriptor_->dynamic_input_types == nullptr) {
        return {};
    }
    return descriptor_->dynamic_input_types(type_map);
}

std::vector<const ScalarType *> AggregateNodeDefinitionBase::resolve_state_types(const TypeMap &type_map) const {
    if (descriptor_->resolve_state_types == nullptr) {
        return {};
    }
    return descriptor_->resolve_state_types(type_map);
}

} // namespace hg::details
