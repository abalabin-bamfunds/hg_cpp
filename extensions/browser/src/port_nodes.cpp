#include "port_nodes.hpp"

#include <hg/graph/runtime_graph.hpp>
#include <hg/queue.hpp>
#include <hg/scalar/opaque.hpp>
#include <hg/scalar/value.hpp>
#include <hg/time_series/time_series_runtime_type.hpp>
#include <hg/util/scope_exit.hpp>

#include <string>
#include <vector>

namespace hg::browser::internal {

util::symbol global_state_key(util::symbol adaptor_key) {
    auto key = std::string{"__hg_browser_adaptor/"};
    key.append(adaptor_key.text());
    return util::symbol{key};
}

std::shared_ptr<Adaptor> adaptor_for(EvaluationContext &context, util::symbol key) {
    auto adaptor = std::shared_ptr<Adaptor>{};
    context.global_state().read([&](const GlobalState::ReadAccess &state) {
        adaptor = scalar_cast<Opaque<std::shared_ptr<Adaptor>>>(state.at(global_state_key(key))).value();
    });
    if (adaptor == nullptr) {
        throw std::logic_error{"browser adaptor is not bound to this graph run"};
    }
    return adaptor;
}

QueuePortDefinition::QueuePortDefinition(util::symbol key, std::uint32_t slot, const TimeSeriesType &type,
                                         QueueMode mode)
    : key_{key}, slot_{slot}, type_{&type}, mode_{mode},
      signature_{util::symbol{"browser_queue_port"}, {}, type} {}

const TimeSeriesRuntimeType &QueuePortDefinition::output_runtime_type(const WiringArguments &arguments) const {
    const auto &runtime_type = resolve_time_series_runtime_type(*arguments.resolved_output_type());
    hg::details::validate_queue_output_type(runtime_type, mode_);
    return runtime_type;
}

void QueuePortDefinition::start(NodeInvocation<PortBinding, PortNodeState> invocation) {
    const auto binding = invocation.compiled_data();
    auto queue = invocation.context().runtime_graph().make_queue(invocation.context().node_index());
    auto &state = invocation.state();
    state.bind(adaptor_for(invocation.context(), binding.adaptor_key));
    auto release_on_failure = util::scope_exit{[&]() noexcept { state.release(); }};
    state.port = &state.cached_adaptor->description().port(binding.slot);
    if (state.port->direction != PortDirection::queue || state.port->type != binding.type) {
        throw std::logic_error{"browser queue port binding does not match its adaptor description"};
    }
    state.cached_adaptor->attach(*state.port, std::move(queue));
    release_on_failure.release();
}

void QueuePortDefinition::stop(NodeInvocation<PortBinding, PortNodeState> invocation) noexcept {
    auto &state = invocation.state();
    if (state.adaptor != nullptr && state.port != nullptr) {
        state.cached_adaptor->detach(state.port->id);
    }
    state.release();
}

void QueuePortDefinition::destroy_state(NodeInvocation<PortBinding, PortNodeState> invocation) noexcept {
    invocation.state().release();
    std::destroy_at(&invocation.state());
}

SinkPortDefinition::SinkPortDefinition(util::symbol key, std::uint32_t slot, const TimeSeriesType &type)
    : key_{key}, slot_{slot}, type_{&type},
      signature_{util::symbol{"browser_sink_port"},
                 {{util::symbol{"input"}, &type, active, required, false}}, std::vector<VariableResolver>{}} {}

void SinkPortDefinition::start(NodeInvocation<PortBinding, PortNodeState> invocation) {
    const auto binding = invocation.compiled_data();
    auto &state = invocation.state();
    state.bind(adaptor_for(invocation.context(), binding.adaptor_key));
    auto release_on_failure = util::scope_exit{[&]() noexcept { state.release(); }};
    state.port = &state.cached_adaptor->description().port(binding.slot);
    if (state.port->direction != PortDirection::sink || state.port->type != binding.type) {
        throw std::logic_error{"browser sink port binding does not match its adaptor description"};
    }
    release_on_failure.release();
}

void SinkPortDefinition::stop(NodeInvocation<PortBinding, PortNodeState> invocation) noexcept {
    invocation.state().release();
}

void SinkPortDefinition::destroy_state(NodeInvocation<PortBinding, PortNodeState> invocation) noexcept {
    invocation.state().release();
    std::destroy_at(&invocation.state());
}

void SinkPortDefinition::evaluate(NodeInvocation<PortBinding, PortNodeState> invocation) {
    capture(std::move(invocation));
}

void SinkPortDefinition::on_invalidation(NodeInvocation<PortBinding, PortNodeState> invocation) {
    capture(std::move(invocation));
}

void SinkPortDefinition::capture(NodeInvocation<PortBinding, PortNodeState> invocation) {
    const auto &state = invocation.state();
    const auto input = (*invocation.inputs().begin()).value();
    if (state.adaptor == nullptr || state.port == nullptr) {
        throw std::logic_error{"browser sink port is not bound to an adaptor"};
    }
    state.cached_adaptor->capture(*state.port, input, invocation.context().evaluation_time());
}

} // namespace hg::browser::internal
