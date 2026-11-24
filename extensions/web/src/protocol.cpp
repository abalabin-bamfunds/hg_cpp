#include <hg/graph.hpp>
#include <hg/library.hpp>
#include <hg/library/operators.hpp>
#include <hg/literal/value.hpp>
#include <hg/operators.hpp>
#include <hg/protocol.hpp>
#include <hg/protocol/connection.hpp>
#include <hg/service.hpp>
#include <hg/time_series/tsd/tsd_type.hpp>
#include <hg/web/protocol.hpp>
#include <hg/web/websocket_client.hpp>

#include <bit>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

namespace hg::web {
namespace {

using namespace hg::literals;

const auto retry_with_backoff = graph([](wp<TS<bool>> failures, wp<TS<bool>> success,
                                         timedelta_t initial_delay, timedelta_t max_delay) -> wp<TS<bool>> {
    using namespace operators;
    using operators::pow;
    using operators::random;

    const auto max_power = static_cast<std::uint64_t>(max_delay.count() / initial_delay.count());
    const auto max_exponent = static_cast<i64>(std::bit_width(max_power) - 1U);
    const auto attempt = sums(sample(failures, const_(i64{1})), "reset"_n = success) - i64{1};
    const auto backoff = if_then_else(
        attempt > max_exponent, const_(max_delay),
        initial_delay * pow(2.0, convert[type<TS<double>>](clip(attempt, i64{0}, max_exponent))));
    return delay(failures, backoff * random(failures)).as<TS<bool>>();
});

} // namespace

void register_websocket_protocol_client(ServiceCatalogue &catalogue, symbol endpoint, std::string url,
                                        ReconnectOptions reconnect_options) {
    using namespace hg::literals;
    using namespace operators;

    if (reconnect_options.initial_delay <= timedelta_t{}) {
        throw std::invalid_argument{"reconnect initial_delay must be positive"};
    }
    if (reconnect_options.max_delay < reconnect_options.initial_delay) {
        throw std::invalid_argument{"reconnect max_delay must be at least initial_delay"};
    }

    auto implementation = graph(
        "name"_n = "websocket_protocol_client_impl",
        [url = std::move(url), reconnect_options, endpoint] {
            const auto websocket_client_buffers = websocket_client[type<WEBSOCKET_PAYLOAD> = type<List<buffer>>];
            const auto service_requests = protocol::protocol_client.implementation_requests(endpoint);
            const auto requests = getattr(service_requests, util::symbol{"request"})
                                      .as<TSD<service_client_id_t, TSB<SerialisedMessage>>>();
            const auto initial = getattr(service_requests, util::symbol{"initial"})
                                     .as<TSD<service_client_id_t, TSB<SerialisedMessage>>>();

            const auto websocket_client_id = service_client_id();
            const auto websocket_reply = websocket_client_buffers.client_replies(websocket_client_id)
                                             .as<TSB<WebSocketClientReply<List<buffer>>::schema>>();
            const auto status = getattr(websocket_reply->connect_response, symbol{"status"}).as<TS<i64>>();
            const auto connected = status == i64{101};
            const auto disconnect = sample(websocket_reply->close, const_(true)).as<TS<bool>>();
            const auto failures = merge(if_true(status != i64{101}), disconnect).as<TS<bool>>();
            const auto connection_reset = merge(failures, if_true(connected)).as<TS<bool>>();
            const auto receive_reset = if_true(connected).as<TS<bool>>();
            const auto retry = retry_with_backoff(
                failures, if_true(connected), reconnect_options.initial_delay, reconnect_options.max_delay);
            const auto ready = connected && !valid(websocket_reply->close);

            const auto receiver = protocol::protocol_receiver(
                emit(websocket_reply->messages, "reset"_n = receive_reset).as<TS<List<buffer>>>(), receive_reset);
            log_(receiver->error);

            const auto initial_outgoing = getattr(if_(ready, initial), symbol{"true_value"})
                                              .as<TSD<i64, TSB<SerialisedMessage>>>();
            const auto sender = protocol::protocol_sender(
                gate(ready, requests, "reset"_n = disconnect)
                    .as<TSD<i64, TSB<SerialisedMessage>>>(),
                connection_reset, initial_outgoing);
            log_(sender->error);
            const auto error = if_true(valid(sender->error) || valid(receiver->error));
            const auto close_value = const_[type<SCALAR> = type<Bundle<WebSocketClose>>](
                Literal{{"code", i64{1002}}, {"reason", std::string{"protocol error"}}});
            const auto connect_value = const_[type<SCALAR> = type<Bundle<WebSocketConnectRequest>>](
                Literal{{"url", url}, {"headers", {}}});
            const auto request = bundle<WebSocketClientRequest<List<buffer>>::schema>(
                "connect_request"_n = merge(connect_value, sample(retry, connect_value)),
                "message"_n = emit(sender->messages, "reset"_n = merge(connection_reset, error)),
                "close"_n = sample(error, close_value));
            websocket_client_buffers.client_requests(websocket_client_id, request);
            protocol::protocol_client.implementation_replies(
                protocol::protocol_received_messages(receiver->clients,
                                                     receiver->symbols.as<TSD<i64, TS<symbol>>>()),
                endpoint);
            protocol::connection_ready.implementation_replies(ready, endpoint);
        });

    auto registration = catalogue.register_multiservice(implementation);
    registration.register_impl(protocol::protocol_client, "endpoint"_n = endpoint);
    registration.register_impl(protocol::connection_ready, "endpoint"_n = endpoint);
}

} // namespace hg::web
