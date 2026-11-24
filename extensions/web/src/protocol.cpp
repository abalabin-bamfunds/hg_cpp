#include <hg/graph.hpp>
#include <hg/library.hpp>
#include <hg/library/operators.hpp>
#include <hg/literal/value.hpp>
#include <hg/operators.hpp>
#include <hg/protocol.hpp>
#include <hg/protocol/connection.hpp>
#include <hg/remote_transports.hpp>
#include <hg/service.hpp>
#include <hg/time_series/tsd/tsd_type.hpp>
#include <hg/web/protocol.hpp>
#include <hg/web/websocket_client.hpp>

#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

namespace hg::web {
namespace {

using namespace hg::literals;
using namespace hg::operators;

template <template <typename, auto...> typename Field> struct WebSocketConnectionState {
    Field<TS<service_client_id_t, TimeSeriesGuarantee::const_>> client_id;
    Field<TS<bool>> disconnect;
    Field<TS<bool>> connection_reset;
    Field<TS<bool>> receive_reset;
    Field<TS<bool>> ready;
    Field<TS<Bundle<WebSocketConnectRequest>>> connect_request;
    Field<TS<List<List<buffer>>>> messages;
};

template <template <typename, auto...> typename Field> struct WebSocketReceiveOutput {
    Field<TSD<service_client_id_t, TSB<ReceivedMessage>>> replies;
    Field<TS<string>> error;
};

template <template <typename, auto...> typename Field> struct WebSocketConnectionOutput {
    Field<TS<bool>> connected;
    Field<TSD<service_client_id_t, TSB<ReceivedMessage>>> replies;
};

auto make_websocket_connection_setup(ReconnectOptions reconnect_options) {
    const auto websocket_client_buffers =
        websocket_client[type<WEBSOCKET_PAYLOAD> = type<List<buffer>>];

    return graph(
        [websocket_client_buffers, reconnect_options](wp<TS<string>> address) {
            const auto client_id = service_client_id();
            const auto websocket_reply = websocket_client_buffers.client_replies(client_id)
                                             .as<TSB<WebSocketClientReply<List<buffer>>::schema>>();
            const auto status = getattr(websocket_reply->connect_response, symbol{"status"}).as<TS<i64>>();
            const auto connected = status == i64{101};
            const auto disconnect = sample(websocket_reply->close, const_(true)).as<TS<bool>>();
            const auto failures = merge(if_true(status != i64{101}), disconnect).as<TS<bool>>();
            const auto successes = if_true(connected).as<TS<bool>>();
            const auto connection_reset = merge(failures, successes);
            const auto receive_reset = successes.as<TS<bool>>();
            const auto retry = protocol::retry_with_backoff(failures, successes, reconnect_options);
            const auto ready = connected && !valid(websocket_reply->close);

            const auto empty_headers = const_[type<SCALAR> = type<List<Tuple<string, string>>>](Literal{});
            const auto connect_value = combine[type<TS<Bundle<WebSocketConnectRequest>>>](
                "url"_n = address, "headers"_n = empty_headers);
            const auto frozen_connect_request = freeze(const_(true), connect_value);
            const auto connect_request = merge(frozen_connect_request,
                                               sample(retry, frozen_connect_request));

            return bundle<WebSocketConnectionState>(
                "client_id"_n = client_id, "disconnect"_n = disconnect,
                "connection_reset"_n = connection_reset, "receive_reset"_n = receive_reset, "ready"_n = ready,
                "connect_request"_n = connect_request, "messages"_n = websocket_reply->messages);
        });
}

auto websocket_protocol_receive_graph() {
    return graph([](wp<TS<List<List<buffer>>>> messages, wp<TS<bool>> receive_reset) {
        const auto receiver = protocol::protocol_receiver(
            emit(messages, "reset"_n = receive_reset).as<TS<List<buffer>>>(), receive_reset);
        log_(receiver->error);
        const auto replies = protocol::protocol_received_messages(
            receiver->clients, receiver->symbols.as<TSD<i64, TS<symbol>>>());
        return bundle<WebSocketReceiveOutput>("replies"_n = replies, "error"_n = receiver->error);
    });
}

auto websocket_send_requests_graph() {
    const auto websocket_client_buffers =
        websocket_client[type<WEBSOCKET_PAYLOAD> = type<List<buffer>>];

    return graph([websocket_client_buffers](wp<TSB<WebSocketConnectionState>> state,
                                             wp<TSD<service_client_id_t, TSB<SerialisedMessage>>> requests,
                                             wp<TSD<service_client_id_t, TSB<SerialisedMessage>>> initial,
                                             wp<TS<string>> receiver_error) {
        const auto initial_outgoing = getattr(if_(state->ready, initial), symbol{"true_value"})
                                          .as<TSD<i64, TSB<SerialisedMessage>>>();
        const auto sender = protocol::protocol_sender(
            gate(state->ready, requests, "reset"_n = state->disconnect).as<TSD<i64, TSB<SerialisedMessage>>>(),
            state->connection_reset, initial_outgoing);
        log_(sender->error);
        const auto error = if_true(valid(sender->error) || valid(receiver_error));
        const auto close_value = const_[type<SCALAR> = type<Bundle<WebSocketClose>>](
            Literal{{"code", i64{1002}}, {"reason", std::string{"protocol error"}}});
        const auto request = bundle<WebSocketClientRequest<List<buffer>>::schema>(
            "connect_request"_n = state->connect_request,
            "message"_n = emit(sender->messages, "reset"_n = merge(state->connection_reset, error)),
            "close"_n = sample(error, close_value));
        websocket_client_buffers.client_requests(state->client_id, request);
    });
}

auto websocket_protocol_connection_graph(ReconnectOptions reconnect_options) {
    const auto setup = make_websocket_connection_setup(reconnect_options);
    const auto decode = websocket_protocol_receive_graph();
    const auto send = websocket_send_requests_graph();

    return graph(
        "name"_n = "websocket_protocol_connection",
        [setup, decode, send](wp<TS<string>> address,
                              wp<TSD<service_client_id_t, TSB<SerialisedMessage>>> requests,
                              wp<TSD<service_client_id_t, TSB<SerialisedMessage>>> initial) {
            const auto state = setup(address).as<TSB<WebSocketConnectionState>>();
            const auto received = decode(state->messages, state->receive_reset).as<TSB<WebSocketReceiveOutput>>();
            send(state, requests, initial, received->error);
            return bundle<WebSocketConnectionOutput>("connected"_n = state->ready, "replies"_n = received->replies);
        });
}

auto websocket_remote_connection_graph(ReconnectOptions reconnect_options) {
    const auto setup = make_websocket_connection_setup(reconnect_options);
    const auto decode = websocket_protocol_receive_graph();
    const auto send_requests = websocket_send_requests_graph();
    const auto receive = [decode](wp<TS<string, TimeSeriesGuarantee::const_>> address,
                                  wp<REF<TSB<WebSocketConnectionState>>> state_reference,
                                  wp<TSD<string, TS<List<List<buffer>>>>> ingresses) {
        const auto state = state_reference.as<TSB<WebSocketConnectionState>>();
        const auto messages = getitem(ingresses, address).as<TS<List<List<buffer>>>>();
        return decode(messages, state->receive_reset).as<TSB<WebSocketReceiveOutput>>();
    };
    const auto send = [send_requests](
                          wp<TS<string, TimeSeriesGuarantee::const_>> address,
                          wp<REF<TSB<WebSocketConnectionState>>> state_reference,
                          wp<TSD<string, TSD<service_client_id_t, TSB<SerialisedMessage>>>> request_sets,
                          wp<TSD<string, TSD<service_client_id_t, TSB<SerialisedMessage>>>> initial_sets,
                          wp<TSD<string, TS<string>>> receiver_errors) {
        const auto state = state_reference.as<TSB<WebSocketConnectionState>>();
        send_requests(state, getitem(request_sets, address), getitem(initial_sets, address),
                      getitem(receiver_errors, address));
    };

    return graph(
        "name"_n = "websocket_remote_transport",
        [setup, receive, send](wp<TSS<string>> addresses,
                               wp<TSD<string, TSD<service_client_id_t, TSB<SerialisedMessage>>>> requests,
                               wp<TSD<string, TSD<service_client_id_t, TSB<SerialisedMessage>>>> initial) {
            const auto states =
                map(setup, addresses, "__key_arg__"_n = 0).as<TSD<string, REF<TSB<WebSocketConnectionState>>>>();
            const auto ingresses = map(getattr, states, symbol{"messages"}).as<TSD<string, TS<List<List<buffer>>>>>();
            const auto received = map(receive, states, pass_through(ingresses), "__key_arg__"_n = 0)
                                      .as<TSD<string, REF<TSB<WebSocketReceiveOutput>>>>();
            const auto receiver_errors = map(getattr, received, symbol{"error"}).as<TSD<string, TS<string>>>();
            map(send, states, pass_through(requests), pass_through(initial), pass_through(receiver_errors),
                "__key_arg__"_n = 0);

            const auto connected = map(getattr, states, symbol{"ready"}).as<TSD<string, TS<bool>>>();
            const auto replies = map(getattr, received, symbol{"replies"})
                                     .as<TSD<string, TSD<service_client_id_t, TSB<ReceivedMessage>>>>();
            return bundle<RemoteTransportOutput>("connected"_n = connected, "replies"_n = replies);
        });
}

} // namespace

void register_remote_transport(RemoteTransports &transports, ReconnectOptions reconnect_options) {
    reconnect_options.validate();
    const auto connection = websocket_remote_connection_graph(reconnect_options);
    transports.register_transport(symbol{"ws"}, connection, operators::serialise, operators::deserialise);
    transports.register_transport(symbol{"wss"}, connection, operators::serialise, operators::deserialise);
}

void register_websocket_protocol_client(ServiceCatalogue &catalogue, symbol endpoint, std::string url,
                                        ReconnectOptions reconnect_options) {
    reconnect_options.validate();
    const auto connection = websocket_protocol_connection_graph(reconnect_options);
    auto implementation = graph(
        "name"_n = "websocket_protocol_client_impl",
        [url = std::move(url), endpoint, connection] {
            const auto service_requests = protocol::protocol_client.implementation_requests(endpoint);
            const auto requests = getattr(service_requests, symbol{"request"})
                                      .as<TSD<service_client_id_t, TSB<SerialisedMessage>>>();
            const auto initial = getattr(service_requests, symbol{"initial"})
                                     .as<TSD<service_client_id_t, TSB<SerialisedMessage>>>();
            const auto state = connection(const_(url), requests, initial).as<TSB<WebSocketConnectionOutput>>();
            protocol::protocol_client.implementation_replies(state->replies, endpoint);
            protocol::connection_ready.implementation_replies(state->connected, endpoint);
        });

    auto registration = catalogue.register_multiservice(implementation);
    registration.register_impl(protocol::protocol_client, "endpoint"_n = endpoint);
    registration.register_impl(protocol::connection_ready, "endpoint"_n = endpoint);
}

} // namespace hg::web
