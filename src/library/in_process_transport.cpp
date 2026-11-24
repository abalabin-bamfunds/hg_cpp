#include <hg/protocol/details/in_process_transport.hpp>

#include <hg/library/operators.hpp>
#include <hg/node.hpp>
#include <hg/queue_node.hpp>
#include <hg/scalar/value.hpp>
#include <hg/time_series/tss/tss_input.hpp>

#include <memory_resource>
#include <mutex>
#include <stdexcept>
#include <utility>

namespace hg::details {
namespace {

struct InProcessTransportRegistry {
    std::mutex mutex;
    std::unordered_map<std::string, std::weak_ptr<InProcessTransport>> endpoints;
};

InProcessTransportRegistry &registry() {
    static auto value = InProcessTransportRegistry{};
    return value;
}

} // namespace

InProcessTransport::InProcessTransport(std::string address) : address_{std::move(address)} {}

void InProcessTransport::start(Queue ingress) {
    const auto self = shared_from_this();
    auto &endpoints = registry();
    const auto lock = std::scoped_lock{endpoints.mutex};

    if (started_) {
        throw std::logic_error{"in-process transport has already started"};
    }
    if (!address_.empty()) {
        if (const auto found = endpoints.endpoints.find(address_); found != endpoints.endpoints.end()) {
            if (!found->second.expired()) {
                throw std::invalid_argument{"in-process transport address is already registered: " + address_};
            }
            endpoints.endpoints.erase(found);
        }
    }

    ingress_ = std::move(ingress);
    started_ = true;
    if (!address_.empty()) {
        endpoints.endpoints.emplace(address_, self);
    }
}

void InProcessTransport::stop() noexcept {
    auto &endpoints = registry();
    const auto lock = std::scoped_lock{endpoints.mutex};
    if (!started_) {
        return;
    }

    for (auto &entry : destinations_) {
        auto &destination = entry.second;
        try {
            (void)destination.queue.write(
                ::literal::TimeSeriesLiteral{{destination.connection_id, ::literal::REMOVE}});
        } catch (...) {
        }
    }
    destinations_.clear();
    ingress_ = Queue{};
    started_ = false;

    if (!address_.empty()) {
        const auto found = endpoints.endpoints.find(address_);
        if (found != endpoints.endpoints.end()) {
            const auto registered = found->second.lock();
            if (registered.get() == this) {
                endpoints.endpoints.erase(found);
            }
        }
    }
}

std::optional<i64> InProcessTransport::connect(std::string_view address) {
    auto &endpoints = registry();
    const auto lock = std::scoped_lock{endpoints.mutex};
    if (!started_ || !ingress_.is_open()) {
        return std::nullopt;
    }

    const auto found = endpoints.endpoints.find(std::string{address});
    if (found == endpoints.endpoints.end()) {
        return std::nullopt;
    }
    const auto peer = found->second.lock();
    if (peer == nullptr) {
        endpoints.endpoints.erase(found);
        return std::nullopt;
    }
    if (!peer->started_ || !peer->ingress_.is_open()) {
        return std::nullopt;
    }

    const auto local_id = allocate_connection_id();
    const auto peer_id = peer->allocate_connection_id();
    destinations_.emplace(local_id, InProcessDestination{peer->ingress_, peer_id});
    peer->destinations_.emplace(peer_id, InProcessDestination{ingress_, local_id});

    auto local_queue = ingress_;
    auto peer_queue = peer->ingress_;
    const auto local_opened = write_open(local_queue, local_id);
    const auto peer_opened = write_open(peer_queue, peer_id);
    if (local_opened && peer_opened) {
        return local_id;
    }

    destinations_.erase(local_id);
    peer->destinations_.erase(peer_id);
    if (local_opened) {
        try {
            (void)local_queue.write(::literal::TimeSeriesLiteral{{local_id, ::literal::REMOVE}});
        } catch (...) {
        }
    }
    if (peer_opened) {
        try {
            (void)peer_queue.write(::literal::TimeSeriesLiteral{{peer_id, ::literal::REMOVE}});
        } catch (...) {
        }
    }
    return std::nullopt;
}

std::optional<InProcessDestination> InProcessTransport::destination(i64 connection_id) const {
    const auto lock = std::scoped_lock{registry().mutex};
    if (!started_) {
        return std::nullopt;
    }
    const auto found = destinations_.find(connection_id);
    if (found == destinations_.end() || !found->second.queue.is_open()) {
        return std::nullopt;
    }
    return found->second;
}

void InProcessTransport::disconnect(i64 connection_id) noexcept {
    const auto lock = std::scoped_lock{registry().mutex};
    const auto found = destinations_.find(connection_id);
    if (found == destinations_.end()) {
        return;
    }

    auto destination = std::move(found->second);
    destinations_.erase(found);

    try {
        (void)ingress_.write(::literal::TimeSeriesLiteral{{connection_id, ::literal::REMOVE}});
    } catch (...) {
    }
    try {
        (void)destination.queue.write(
            ::literal::TimeSeriesLiteral{{destination.connection_id, ::literal::REMOVE}});
    } catch (...) {
    }
}

void InProcessTransport::release_destination(i64 connection_id) noexcept {
    const auto lock = std::scoped_lock{registry().mutex};
    destinations_.erase(connection_id);
}

i64 InProcessTransport::allocate_connection_id() noexcept {
    return next_connection_id_++;
}

bool InProcessTransport::write_open(Queue &queue, i64 connection_id) {
    auto memory = allocator{*std::pmr::new_delete_resource()};
    auto payload = ScalarValue<List<buffer>>{std::vector<buffer>{}, memory};
    return queue.write(::literal::TimeSeriesLiteral{{connection_id, payload.view()}});
}

WiringPoint in_process_transport_input(std::shared_ptr<InProcessTransport> transport) {
    const auto input = queue<TSD<i64, TS<List<buffer>>>>(
        start = [transport](Queue ingress) { transport->start(std::move(ingress)); },
        stop = [transport]() noexcept { transport->stop(); });
    const auto messages = input();
    const auto release_removed = node([transport](In<TSS<i64>> connections) {
        connections.for_each_removed([&](const auto &connection_id) {
            transport->release_destination(*connection_id);
        });
    });
    release_removed(hg::operators::keys_(messages));
    return messages;
}

} // namespace hg::details
