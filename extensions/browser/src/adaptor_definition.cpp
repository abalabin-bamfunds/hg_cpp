#include <hg/browser/adaptor_definition.hpp>

#include "port_nodes.hpp"

#include <hg/node/runtime_signature_node_template.hpp>

#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

namespace hg::browser {

AdaptorDefinition::AdaptorDefinition(util::symbol key, util::symbol contract,
                                     std::optional<ScalarValue<>> config, std::string role,
                                     std::vector<AdaptorScalarArgument> arguments)
    : key_{key}, contract_{contract}, config_{std::move(config)}, role_{std::move(role)},
      arguments_{std::move(arguments)} {
    if (key_.text().empty() || contract_.text().empty()) {
        throw std::invalid_argument{"browser adaptor key and contract must not be empty"};
    }
}

WiringPoint AdaptorDefinition::queue(util::symbol name, const TimeSeriesType &type, QueueMode mode) {
    require_open();
    if (type.contains_reference()) {
        throw std::invalid_argument{"browser queue ports do not support time-series references"};
    }
    if (mode != QueueMode::standard && mode != QueueMode::elide && mode != QueueMode::batch) {
        throw std::invalid_argument{"browser queue mode is unsupported"};
    }
    add_port(name, PortDirection::queue, type, mode);
    const auto slot = ports_.back().slot;
    auto node = RuntimeSignatureNodeTemplate<internal::QueuePortDefinition>{
        internal::QueuePortDefinition{key_, slot, type, mode}};
    const auto output = std::move(node)();
    if (!output) {
        throw std::logic_error{"browser queue port did not produce an output"};
    }
    return *output;
}

void AdaptorDefinition::sink(util::symbol name, WiringPoint input) {
    if (!input) {
        throw std::invalid_argument{"browser sink input is empty"};
    }
    const auto &input_type = input.type().dereferenced_type();
    if (input_type.contains_reference()) {
        throw std::invalid_argument{"browser sink ports do not support nested time-series references"};
    }
    sink(name, input, input_type);
}

void AdaptorDefinition::sink(util::symbol name, WiringPoint input, const TimeSeriesType &type) {
    require_open();
    if (!input) {
        throw std::invalid_argument{"browser sink input is empty"};
    }
    if (type.contains_reference() || !type.is_resolved()) {
        throw std::invalid_argument{"browser sink port type must be resolved and reference-free"};
    }
    add_port(name, PortDirection::sink, type, QueueMode::standard);
    auto node = RuntimeSignatureNodeTemplate<internal::SinkPortDefinition>{
        internal::SinkPortDefinition{key_, ports_.back().slot, type}};
    (void)std::move(node)(input);
}

std::shared_ptr<const AdaptorDescription> AdaptorDefinition::freeze(const GraphWiring &wiring,
                                                                    std::uint32_t first_port_id) {
    require_open();
    if (!wiring.is_finalized()) {
        throw std::logic_error{"browser adaptor ports can be frozen only after graph wiring is finalized"};
    }
    const auto max_port_id = std::numeric_limits<std::uint32_t>::max() - 1;
    if (!ports_.empty() &&
        (first_port_id > max_port_id || ports_.size() - 1 > max_port_id - first_port_id)) {
        throw std::length_error{"browser adaptor port IDs exceed the queue target range"};
    }

    auto ports = std::vector<PortDescription>{};
    ports.reserve(ports_.size());
    for (std::size_t index = 0; index < ports_.size(); ++index) {
        const auto &port = ports_[index];
        ports.push_back(PortDescription{
            .id = first_port_id + static_cast<std::uint32_t>(index),
            .slot = port.slot,
            .name = std::string{port.name.text()},
            .direction = port.direction,
            .mode = port.mode,
            .type = port.type,
        });
    }

    auto description = std::make_shared<const AdaptorDescription>(key_, contract_, std::move(config_),
                                                                  std::move(ports), std::move(role_),
                                                                  std::move(arguments_));
    frozen_ = true;
    return description;
}

void AdaptorDefinition::require_open() const {
    if (frozen_) {
        throw std::logic_error{"browser adaptor definition is frozen"};
    }
}

void AdaptorDefinition::add_port(util::symbol name, PortDirection direction, const TimeSeriesType &type,
                                 QueueMode mode) {
    if (name.text().empty()) {
        throw std::invalid_argument{"browser port name must not be empty"};
    }
    for (const auto &port : ports_) {
        if (port.name == name && port.direction == direction) {
            throw std::invalid_argument{"browser adaptor port name is duplicated"};
        }
    }
    if (ports_.size() >= std::numeric_limits<std::uint32_t>::max()) {
        throw std::length_error{"browser adaptor has too many ports"};
    }
    ports_.push_back(PendingPort{name, direction, &type, static_cast<std::uint32_t>(ports_.size()), mode});
}

} // namespace hg::browser
