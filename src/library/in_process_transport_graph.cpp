#include <hg/graph.hpp>
#include <hg/feedback.hpp>
#include <hg/library/details/wiring_point_operators.hpp>
#include <hg/library/operators.hpp>
#include <hg/map.hpp>
#include <hg/node.hpp>
#include <hg/protocol.hpp>
#include <hg/protocol/connection.hpp>
#include <hg/protocol/details/in_process_transport.hpp>
#include <hg/protocol/in_process_transport.hpp>
#include <hg/protocol/reconnect.hpp>
#include <hg/remote_transports.hpp>
#include <hg/scalar/opaque.hpp>
#include <hg/scalar/value.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/tsd/tsd_type.hpp>
#include <hg/time_series/tss/tss_type.hpp>

#include <memory>
#include <string>
#include <utility>

namespace hg::protocol {
namespace {

using namespace hg::literals;
using namespace hg::operators;
using details::InProcessDestination;
using details::InProcessTransport;

template <template <typename, auto...> typename Field> struct InProcessConnectionOutput {
    Field<TS<i64>> connection_id;
    Field<TS<bool>> connected;
    Field<TS<bool>> failures;
    Field<TS<bool>> successes;
};

template <template <typename, auto...> typename Field> struct InProcessReceiveOutput {
    Field<TSD<service_client_id_t, TSB<ReceivedMessage>>> replies;
    Field<TS<string>> error;
};

struct InProcessConnectionNode {
    Scalar<Opaque<InProcessTransport *>> transport;
    In<TS<string, TimeSeriesGuarantee::const_>> address;
    In<TS<bool>, optional> start_attempt;
    In<TS<bool>, optional> retry_attempt;
    In<TSS<i64>, optional> incoming_connections;
    State<i64> current_connection_id;
    Out<TSB<InProcessConnectionOutput>> output;

    static constexpr bool deduplicate_wiring = false;

    void evaluate() const {
        if (*current_connection_id != 0 && incoming_connections.modified()) {
            incoming_connections.for_each_removed([&](const auto &connection_id) {
                if (connection_id.value() != *current_connection_id) {
                    return;
                }

                transport.value()->release_destination(*current_connection_id);
                *current_connection_id = 0;
                output->connection_id.invalidate();
                output->connected.invalidate();
                output->failures.set(true);
            });

            incoming_connections.for_each_added([&](const auto &connection_id) {
                if (connection_id.value() != *current_connection_id) {
                    return;
                }

                output->connected.set(true);
                output->successes.set(true);
            });
        }

        const auto start = start_attempt.modified() && start_attempt.valid() && start_attempt.value();
        const auto retry = retry_attempt.modified() && retry_attempt.valid() && retry_attempt.value();
        if ((!start && !retry) || *current_connection_id != 0) {
            return;
        }

        const auto connection_id = transport.value()->connect(address.value());
        if (!connection_id) {
            output->failures.set(true);
            return;
        }

        *current_connection_id = *connection_id;
        output->connection_id.set(*connection_id);
    }

    void stop() const noexcept {
        if (*current_connection_id != 0) {
            transport.value()->disconnect(*current_connection_id);
            *current_connection_id = 0;
        }
    }

};

struct InProcessTransportWriterNode {
    Scalar<Opaque<InProcessTransport *>> transport;
    In<TS<i64>, optional> connection_id;
    In<TS<bool>, optional> connected;
    In<TS<List<List<buffer>>>, optional> frames;
    In<TS<bool>, optional> protocol_error;
    State<i64> cached_connection_id;
    State<InProcessDestination *> destination;

    static constexpr bool deduplicate_wiring = false;

    void evaluate() const {
        if (protocol_error.modified() && protocol_error.valid() && *protocol_error) {
            if (connection_id.valid()) {
                transport.value()->disconnect(connection_id.value());
            }
            clear_destination();
            return;
        }

        if (!connection_id.valid()) {
            clear_destination();
            return;
        }

        const auto current_id = connection_id.value();
        if (current_id != *cached_connection_id) {
            clear_destination();
            *cached_connection_id = current_id;
            if (const auto current = transport.value()->destination(current_id)) {
                *destination = new InProcessDestination{*current};
            }
        }

        if (!connected.valid() || !*connected || !frames.modified() || !frames.valid() || *destination == nullptr) {
            return;
        }

        const auto values = frames.value_view();
        for (auto index = std::size_t{}; index < values.size(); ++index) {
            if (!(*destination)->write(values[index])) {
                transport.value()->disconnect(*cached_connection_id);
                clear_destination();
                return;
            }
        }
    }

    void stop() const noexcept { clear_destination(); }
    void finalize() const noexcept { clear_destination(); }

  private:
    void clear_destination() const noexcept {
        delete std::exchange(*destination, nullptr);
        *cached_connection_id = 0;
    }
};

const auto in_process_connection_node = node<InProcessConnectionNode>();
const auto in_process_transport_writer_node = node<InProcessTransportWriterNode>();

auto in_process_client_connection_graph(std::shared_ptr<InProcessTransport> transport, ReconnectOptions reconnect_options) {
    return graph(
        [transport = std::move(transport), reconnect_options](
            wp<TSS<string>> addresses,
            wp<TSD<string, TSD<service_client_id_t, TSB<SerialisedMessage>>>> requests,
            wp<TSD<string, TSD<service_client_id_t, TSB<SerialisedMessage>>>> initial) {
            const auto incoming = details::in_process_transport_input(transport)
                                      .as<TSD<i64, TS<List<buffer>>>>();
            const auto incoming_connections = keys_(incoming).as<TSS<i64>>();
            const auto connection_for_address = graph(
                [transport, reconnect_options](
                    wp<TS<string, TimeSeriesGuarantee::const_>, "key"_n> address,
                    wp<TSS<i64>> incoming_connections) {
                    auto retry = feedback<TS<bool>>();
                    wp<TS<bool>> retry_signal = retry;
                    const auto state = in_process_connection_node(
                        transport.get(), address, const_(true), retry_signal, incoming_connections);
                    retry = retry_with_backoff(state->failures, state->successes, reconnect_options);
                    return state;
                });
            const auto connections =
                map(connection_for_address, addresses, pass_through(incoming_connections), "__key_arg__"_n = 0)
                    .as<TSD<string, TSB<InProcessConnectionOutput>>>();

            const auto receive = [](wp<TSB<InProcessConnectionOutput>> connection,
                                    wp<TSD<i64, TS<List<buffer>>>> incoming_messages) {
                const auto received_frames = getitem(incoming_messages, connection->connection_id);
                const auto data_frames =
                    filter_(len_(received_frames) > i64{0}, received_frames).as<TS<List<buffer>>>();
                const auto receiver = protocol_receiver(data_frames, connection->successes);
                const auto replies = protocol_received_messages(
                    receiver->clients, receiver->symbols.as<TSD<i64, TS<symbol>>>());
                log_(receiver->error);
                return bundle<InProcessReceiveOutput>("replies"_n = replies, "error"_n = receiver->error);
            };
            const auto received =
                map(receive, connections, pass_through(incoming))
                    .as<TSD<string, TSB<InProcessReceiveOutput>>>();

            const auto send = graph(
                [transport](wp<TS<string, TimeSeriesGuarantee::const_>, "key"_n> address,
                            wp<TSB<InProcessConnectionOutput>> connection,
                            wp<TSD<string, TSD<service_client_id_t, TSB<SerialisedMessage>>>> request_sets,
                            wp<TSD<string, TSD<service_client_id_t, TSB<SerialisedMessage>>>> initial_sets,
                            wp<TSD<string, TS<string>>> receiver_errors) {
                    const auto outgoing =
                        getitem(request_sets, address).as<TSD<service_client_id_t, TSB<SerialisedMessage>>>();
                    const auto initial =
                        getitem(initial_sets, address).as<TSD<service_client_id_t, TSB<SerialisedMessage>>>();
                    const auto receiver_error = getitem(receiver_errors, address);
                    const auto gated_requests = gate(connection->connected, outgoing,
                                                     "reset"_n = connection->failures)
                                                    .as<TSD<service_client_id_t, TSB<SerialisedMessage>>>();
                    const auto sender = protocol_sender(gated_requests, connection->successes, initial);
                    const auto protocol_error = valid(sender->error) || valid(receiver_error);
                    in_process_transport_writer_node(transport.get(),
                                                 connection->connection_id, connection->connected,
                                                 sender->messages, protocol_error);
                    log_(sender->error);
                });
            const auto receiver_errors = map(getattr, received, symbol{"error"}).as<TSD<string, TS<string>>>();
            map(send, connections, pass_through(requests), pass_through(initial),
                pass_through(receiver_errors), "__key_arg__"_n = 0);

            const auto connected = map(getattr, connections, symbol{"connected"}).as<TSD<string, TS<bool>>>();
            const auto replies = map(getattr, received, symbol{"replies"})
                                     .as<TSD<string, TSD<service_client_id_t, TSB<ReceivedMessage>>>>();
            return bundle<RemoteTransportOutput>("connected"_n = connected, "replies"_n = replies);
        });
}

const auto native_encoder = graph<TS_T>([](wp<TS_T> value) {
    return serialise(value, "encoding"_n = native_tick).as<TSB<SerialisedMessage>>();
});

const auto native_decoder = graph<OUT>([](const WiringArguments &arguments, wp<TSB<ReceivedMessage>> message) {
    return deserialise[arguments.type_map()](message, "encoding"_n = native_tick).as<OUT>();
});

} // namespace

void register_in_process_remote_transport(RemoteTransports &transports, ReconnectOptions reconnect_options) {
    reconnect_options.validate();
    auto transport = std::make_shared<InProcessTransport>();
    transports.register_transport(symbol{"inproc"}, in_process_client_connection_graph(transport, reconnect_options),
                                  native_encoder, native_decoder);
}

WiringTemplate in_process_handler(std::string address, WiringTemplate process_requests) {
    auto transport = std::make_shared<InProcessTransport>(std::move(address));
    return graph(
        "name"_n = "in_process_protocol_handler",
        [transport = std::move(transport), process_requests = std::move(process_requests)] {
            const auto incoming = details::in_process_transport_input(transport)
                                      .as<TSD<i64, TS<List<buffer>>>>();
            const auto receive = graph([](wp<TS<i64, TimeSeriesGuarantee::const_>, "key"_n> connection_id,
                                          wp<TSD<i64, TS<List<buffer>>>> incoming_messages) {
                const auto frames = getitem(incoming_messages, connection_id);
                const auto data_frames = filter_(len_(frames) > i64{0}, frames).as<TS<List<buffer>>>();
                const auto receiver = protocol_receiver(
                    data_frames, nothing[type<TS<bool>>]().as<TS<bool>>());
                return bundle("messages"_n = protocol_received_messages(
                                  receiver->clients, receiver->symbols.as<TSD<i64, TS<symbol>>>()),
                              "error"_n = receiver->error);
            });
            const auto received = map(receive, "__keys__"_n = keys_(incoming), pass_through(incoming),
                                      "__key_arg__"_n = 0);
            const auto requests = map(getattr, received, symbol{"messages"})
                                      .as<TSD<i64, TSD<i64, TSB<ReceivedMessage>>>>();
            const auto receiver_errors = map(getattr, received, symbol{"error"})
                                             .as<TSD<i64, TS<string>>>();
            const auto replies = process_requests(requests)
                                     ->as<TSD<i64, TSD<i64, TSB<SerialisedMessage>>>>();

            const auto send = graph(
                [transport](wp<TS<i64, TimeSeriesGuarantee::const_>, "key"_n> connection_id,
                            wp<TSD<i64, TSD<i64, TSB<SerialisedMessage>>>> replies_by_connection,
                            wp<TSD<i64, TS<string>>> receiver_errors) {
                    const auto outgoing = getitem(replies_by_connection, connection_id)
                                              .as<TSD<i64, TSB<SerialisedMessage>>>();
                    const auto sender = protocol_sender(outgoing, nothing[type<TS<bool>>]().as<TS<bool>>());
                    const auto protocol_error = valid(sender->error) ||
                                                valid(getitem(receiver_errors, connection_id));
                    in_process_transport_writer_node(transport.get(),
                                                 connection_id, const_(true), sender->messages, protocol_error);
                    log_(sender->error);
                    log_(getitem(receiver_errors, connection_id));
                });
            map(send, "__keys__"_n = keys_(incoming), pass_through(replies), pass_through(receiver_errors),
                "__key_arg__"_n = 0);
        });
}

} // namespace hg::protocol
