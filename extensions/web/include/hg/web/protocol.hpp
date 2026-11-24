#pragma once

#include <hg/graph.hpp>
#include <hg/graph/wiring_template.hpp>
#include <hg/literal/value.hpp>
#include <hg/library.hpp>
#include <hg/library/operators.hpp>
#include <hg/operators.hpp>
#include <hg/protocol/connection.hpp>
#include <hg/protocol/reconnect.hpp>
#include <hg/remote_transports.hpp>
#include <hg/service_catalogue.hpp>
#include <hg/scalar/builtins.hpp>
#include <hg/web/export.hpp>
#include <hg/web/types.hpp>

#include <chrono>
#include <concepts>
#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <type_traits>
#include <utility>

namespace hg::web {

using ReconnectOptions = hg::protocol::ReconnectOptions;

// Registers ws and wss transports that share one WebSocket connection per address.
HG_WEB_EXPORT void register_remote_transport(RemoteTransports &transports,
                                             ReconnectOptions reconnect_options = {});

// Registers one WebSocket connection shared by protocol clients for endpoint.
HG_WEB_EXPORT void register_websocket_protocol_client(ServiceCatalogue &catalogue, symbol endpoint, std::string url,
                                                        ReconnectOptions reconnect_options = {});

// Composes protocol framing and request processing for all WebSocket connections.
// The processor maps nested logical client requests to nested logical client replies.
template <typename ProcessRequests>
    requires std::derived_from<std::remove_cvref_t<ProcessRequests>, WiringTemplate>
auto protocol_handler(ProcessRequests &&process_requests) {
    using namespace hg::literals;

    return graph(
        "name"_n = "websocket_protocol_handler",
        [process_requests = std::forward<ProcessRequests>(process_requests)](
            wp<TSD<i64, TSB<WebSocketServerRequest<List<buffer>>::schema>>> requests) {
            const auto receive = graph([](wp<TSB<WebSocketServerRequest<List<buffer>>::schema>> request) {
                const auto frames = operators::emit(request->messages);
                const auto receiver = protocol::protocol_receiver(
                    frames.as<TS<List<buffer>>>(), operators::nothing[type<TS<bool>>]().as<TS<bool>>());
                const auto received = protocol::protocol_received_messages(
                    receiver->clients, receiver->symbols.as<TSD<i64, TS<symbol>>>());
                operators::log_(receiver->error);
                return bundle("received"_n = received, "error"_n = receiver->error);
            });
            const auto receiver_outputs = map(receive, requests);
            const auto received = map(operators::getattr, receiver_outputs, util::symbol{"received"});
            const auto receiver_errors = map(operators::getattr, receiver_outputs, util::symbol{"error"});
            const auto replies = process_requests(received).template as<
                TSD<i64, TSD<i64, TSB<operators::SerialisedMessage>>>>();

            const auto send = graph([](wp<TSB<WebSocketServerRequest<List<buffer>>::schema>> request,
                                       wp<TSD<i64, TSB<operators::SerialisedMessage>>> replies,
                                       wp<TS<string>> receiver_error) {
                (void)request;
                const auto sender = protocol::protocol_sender(
                    replies, operators::nothing[type<TS<bool>>]().as<TS<bool>>());
                operators::log_(sender->error);

                const auto sender_error = operators::valid(sender->error);
                const auto error = sender_error || operators::valid(receiver_error);
                const auto reset = operators::filter_(error, operators::sample(error, operators::const_(true)));
                const auto messages = operators::emit(sender->messages, "reset"_n = reset);
                const auto handshake = operators::const_[type<SCALAR> = type<Bundle<HttpResponse>>](
                    Literal{{"status", i64{101}}, {"headers", {}}, {"body", std::span<const std::byte>{}}});
                const auto close_value = operators::const_[type<SCALAR> = type<Bundle<WebSocketClose>>](
                    Literal{{"code", i64{1002}}, {"reason", std::string{"protocol error"}}});
                const auto close = operators::filter_(error, operators::sample(error, close_value));
                return bundle<WebSocketResponse<List<buffer>>::schema>(
                    "connect_response"_n = handshake, "message"_n = messages, "close"_n = close);
            });
            return map(send, requests, replies, receiver_errors, "__key_set_arg__"_n = 0)
                .template as<TSD<i64, TSB<WebSocketResponse<List<buffer>>::schema>>>();
        });
}

} // namespace hg::web
