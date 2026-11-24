#include <hg/remote_transports.hpp>

#include <hg/graph.hpp>
#include <hg/feedback.hpp>
#include <hg/library/details/wiring_point_operators.hpp>
#include <hg/library/operators.hpp>
#include <hg/literal/value.hpp>
#include <hg/map.hpp>
#include <hg/nested.hpp>
#include <hg/protocol/connection.hpp>
#include <hg/reduce.hpp>
#include <hg/scalar/value.hpp>
#include <hg/service_catalogue.hpp>
#include <hg/time_series/tsl/tsl.hpp>
#include <hg/util/to_vector_emplace.hpp>

#include <algorithm>
#include <array>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace hg::details {

struct RemoteTransportDefinition {
    util::symbol scheme;
    WiringTemplate connection_graph;
    WiringTemplate encoder;
    WiringTemplate decoder;
};

struct RemoteTransportRegistry {
    std::vector<RemoteTransportDefinition> transports;

    const RemoteTransportDefinition &for_scheme(util::symbol scheme) const {
        const auto found = std::ranges::find(transports, scheme, &RemoteTransportDefinition::scheme);
        if (found == transports.end()) {
            throw std::invalid_argument{"no remote transport is registered for scheme " +
                                        std::string{scheme.text()}};
        }
        return *found;
    }
};

} // namespace hg::details

namespace hg {
namespace {

const auto protocol_client_defaults =
    std::array{WiringParameter{"initial", Literal(literal::INVALID)}};

auto make_remote_transport_manager(std::shared_ptr<details::RemoteTransportRegistry> registry,
                                   RemoteTransports::Connection connection,
                                   RemoteTransports::ProtocolClient protocol_client) {
    using namespace hg::literals;
    using namespace hg::operators;

    return graph("name"_n = "remote_transport_manager",
                 [registry = std::move(registry), connection = std::move(connection),
                  protocol_client = std::move(protocol_client)] {
                     const auto connection_requests = connection.implementation_requests();
                     const auto connection_addresses =
                         feedback(getattr(connection_requests, util::symbol{"address"}))
                             .as<TSD<service_client_id_t, TS<string>>>();

                     const auto protocol_requests = protocol_client.implementation_requests();
                     const auto request_values =
                         getattr(protocol_requests, util::symbol{"request"})
                             .as<TSD<service_client_id_t, TSB<operators::SerialisedMessage>>>();
                     const auto protocol_addresses =
                         getattr(protocol_requests, util::symbol{"address"})
                             .as<TSD<service_client_id_t, TS<string>>>();
                     const auto initial_values =
                         getattr(protocol_requests, util::symbol{"initial"})
                             .as<TSD<service_client_id_t, TSB<operators::SerialisedMessage>>>();

                     const auto connection_wanted_addresses =
                         keys_(flip(connection_addresses, false)).as<TSS<string>>();
                     const auto scheme_of = graph([](wp<TS<string>> address) {
                         return getitem(split[type<TS<List<string>>>](address, ":", i64{1}), i64{0});
                     });
                     const auto schemes = map(scheme_of, connection_wanted_addresses, "__key_arg__"_n = 0);
                     const auto addresses_by_scheme = flip(schemes, false);

                     const auto requests_by_address = partition(request_values, protocol_addresses);
                     const auto initial_by_address = partition(initial_values, protocol_addresses);

                     const auto outputs_by_scheme = util::to_vector_emplace<WiringPoint>(
                         registry->transports | std::views::transform([&](const auto &transport) {
                             const auto scheme = std::string{transport.scheme.text()};
                             const auto addresses = getitem(addresses_by_scheme, const_(scheme)).as<TSS<string>>();
                             const auto requests = getitem(requests_by_address, addresses)
                                                       .as<TSD<string,
                                                               TSD<service_client_id_t,
                                                                   TSB<operators::SerialisedMessage>>>>();
                             const auto initial = getitem(initial_by_address, addresses)
                                                      .as<TSD<string,
                                                              TSD<service_client_id_t,
                                                                  TSB<operators::SerialisedMessage>>>>();
                             return std::tuple{transport.connection_graph(addresses, requests, initial).value()};
                         }));
                     const auto merge_client_replies =
                         [](wp<TSD<service_client_id_t, TSB<operators::ReceivedMessage>>> left,
                            wp<TSD<service_client_id_t, TSB<operators::ReceivedMessage>>> right) {
                             return merge("values"_n = tsl(left, right), "disjoint"_n = true);
                         };
                     const auto connected_by_scheme = util::to_vector_emplace<WiringPoint>(
                         std::views::transform(outputs_by_scheme, [](const WiringPoint &output) {
                             return std::tuple{static_cast<WiringPoint>(
                                 output.as<TSB<RemoteTransportOutput>>()->connected)};
                         }));
                     const auto replies_by_scheme = util::to_vector_emplace<WiringPoint>(
                         std::views::transform(outputs_by_scheme, [&](const WiringPoint &output) {
                             return std::tuple{static_cast<WiringPoint>(
                                 reduce(merge_client_replies,
                                        output.as<TSB<RemoteTransportOutput>>()->replies))};
                         }));

                     const auto connected = [&] {
                         if (connected_by_scheme.empty()) {
                             return nothing[type<TSD<string, TS<bool>>>]().as<TSD<string, TS<bool>>>();
                         }
                         return merge("values"_n = tsl(std::span<const WiringPoint>{connected_by_scheme}),
                                      "disjoint"_n = true)
                             .as<TSD<string, TS<bool>>>();
                     }();
                     const auto replies = [&] {
                         if (replies_by_scheme.empty()) {
                             return nothing[type<TSD<service_client_id_t,
                                                     TSB<operators::ReceivedMessage>>>]()
                                 .as<TSD<service_client_id_t, TSB<operators::ReceivedMessage>>>();
                         }
                         return merge("values"_n = tsl(std::span<const WiringPoint>{replies_by_scheme}),
                                      "disjoint"_n = true)
                             .as<TSD<service_client_id_t, TSB<operators::ReceivedMessage>>>();
                     }();

                     const auto make_session = graph(
                         [](wp<TS<string, TimeSeriesGuarantee::const_>, "key"_n> address, wp<TS<bool>> connected) {
                             const auto session_id = nested(graph([] { return service_client_id(); }), connected)
                                                         .as<TS<service_client_id_t>>();
                             return bundle<ConnectionSession>("address"_n = address, "id"_n = session_id);
                         });
                     const auto sessions = map(make_session, connected, "__key_arg__"_n = 0)
                                               .as<TSD<string, TSB<ConnectionSession>>>();

                     connection.implementation_replies(
                         map(getitem, pass_through(sessions), connection_addresses));

                     protocol_client.implementation_replies(replies);
                 });
}

} // namespace

RemoteTransports::RemoteTransports()
    : connection{"remote_transport_connection", {"address"}},
      protocol_client{"remote_transport_protocol_client", {"request", "address", "initial"},
                      std::span<const WiringParameter>{protocol_client_defaults}},
      registry_{std::make_shared<details::RemoteTransportRegistry>()} {}

void RemoteTransports::register_transport(util::symbol scheme, WiringTemplate connection_graph,
                                          WiringTemplate encoder, WiringTemplate decoder) {
    if (!scheme.has_value() || scheme.text().empty()) {
        throw std::invalid_argument{"a remote transport requires a non-empty URI scheme"};
    }

    const auto registered = std::ranges::find(registry_->transports, scheme, &details::RemoteTransportDefinition::scheme);
    if (registered != registry_->transports.end()) {
        throw std::invalid_argument{"a remote transport is already registered for scheme " +
                                    std::string{scheme.text()}};
    }
    registry_->transports.emplace_back(details::RemoteTransportDefinition{
        scheme, std::move(connection_graph), std::move(encoder), std::move(decoder)});
}

std::vector<util::symbol> RemoteTransports::schemes() const {
    auto result = std::vector<util::symbol>{};
    result.reserve(registry_->transports.size());
    for (const auto &transport : registry_->transports) {
        result.push_back(transport.scheme);
    }
    return result;
}

WiringTemplate RemoteTransports::encoder_for(util::symbol scheme) const {
    return registry_->for_scheme(scheme).encoder;
}

WiringTemplate RemoteTransports::decoder_for(util::symbol scheme) const {
    return registry_->for_scheme(scheme).decoder;
}

void RemoteTransports::register_services(ServiceCatalogue &catalogue) const {
    const auto implementation = make_remote_transport_manager(registry_, connection, protocol_client);
    auto registration = catalogue.register_multiservice(implementation);
    registration.register_impl(connection);
    registration.register_impl(protocol_client);
}

} // namespace hg
