#include <hg/browser/adaptor.hpp>

#include <algorithm>
#include <stdexcept>

namespace hg::browser {

const PortDescription &AdaptorDescription::port(std::uint32_t slot) const {
    const auto found = std::ranges::find(ports_, slot, &PortDescription::slot);
    if (found == ports_.end()) {
        throw std::out_of_range{"browser port slot was not declared"};
    }
    return *found;
}

Adaptor::Adaptor(std::shared_ptr<const AdaptorDescription> description) : description_{std::move(description)} {
    if (description_ == nullptr) {
        throw std::invalid_argument{"browser adaptor description is null"};
    }
}

Adaptor::~Adaptor() = default;

void Adaptor::attach(const PortDescription &port, Queue queue) {
    if (port.direction != PortDirection::queue) {
        throw std::invalid_argument{"browser queue attachment requires a queue port"};
    }
    if (!queues_.emplace(port.id, std::move(queue)).second) {
        throw std::logic_error{"browser queue port is already attached"};
    }
}

void Adaptor::detach(std::uint32_t id) noexcept { queues_.erase(id); }

bool Adaptor::is_open(std::uint32_t id) const noexcept {
    const auto found = queues_.find(id);
    return found != queues_.end() && found->second.is_open();
}

bool Adaptor::write(std::uint32_t id, const literal::TimeSeriesLiteral &value) {
    const auto found = queues_.find(id);
    return found != queues_.end() && found->second.write(value);
}

void Adaptor::begin_cycle(CycleOutputs &cycle_outputs) noexcept { cycle_outputs_ = &cycle_outputs; }

void Adaptor::end_cycle() noexcept { cycle_outputs_ = nullptr; }

} // namespace hg::browser
