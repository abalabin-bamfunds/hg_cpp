#include <hg/evaluation_context.hpp>
#include <hg/graph.hpp>
#include <hg/library/operators.hpp>
#include <hg/literal/value.hpp>
#include <hg/map.hpp>
#include <hg/node.hpp>
#include <hg/protocol.hpp>
#include <hg/protocol/connection.hpp>
#include <hg/protocol/framing.hpp>
#include <hg/scalar/list/scalar.hpp>
#include <hg/scalar/value.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/tsd/tsd_input.hpp>
#include <hg/util/hash_set.hpp>

#include <array>
#include <cstddef>
#include <exception>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace hg::protocol {
using namespace hg::literals;

namespace {

struct SymbolHash {
    std::size_t operator()(symbol value) const noexcept { return value.id(); }
};

using SentSymbols = util::hash_set<symbol, SymbolHash>;
using OpenedClients = util::hash_set<i64>;

struct ProtocolSender {
    In<TSD<i64, TSB<operators::SerialisedMessage>>, optional> outgoing;
    In<TS<bool>, optional> reset;
    In<TSD<i64, TSB<operators::SerialisedMessage>>, optional> initial;
    State<SentSymbols> sent_symbols;
    // A client with no valid initial is opened without an opener until the next connection reset.
    State<OpenedClients> opened_clients;
    Out<TSB<SenderOutput>> output;

    void evaluate(EvaluationContext *context) const {
        auto memory = context->runtime_graph().allocation();
        const auto connection_reset = reset.modified() && reset.valid();
        if (connection_reset) {
            sent_symbols->release(memory.memory_resource());
            opened_clients->release(memory.memory_resource());
            output->error.invalidate();
        }
        if (output->error.valid() ||
            (!connection_reset && !outgoing.modified() && !initial.modified())) {
            return;
        }

        try {
            auto frames = std::vector<ScalarValue<List<buffer>>>{};

            const auto withdraw_client = [&](i64 client_id) {
                if ((outgoing.valid() && outgoing.contains(client_id)) ||
                    (initial.valid() && initial.contains(client_id))) {
                    return;
                }
                if (opened_clients->erase(client_id, memory.memory_resource())) {
                    frames.push_back(encode_removal(client_id));
                }
            };
            outgoing.for_each_removed([&](const auto &client_id) { withdraw_client(client_id.value()); });
            initial.for_each_removed([&](const auto &client_id) { withdraw_client(client_id.value()); });

            const auto append_message = [&](i64 client_id, const In<TSB<operators::SerialisedMessage>> &message,
                                            bool require_modified) {
                if (!message.valid() || !message->buffers.valid() ||
                    (require_modified && !message->buffers.modified()) || !message->symbols.valid()) {
                    return;
                }

                message->symbols.value_view().for_each([&](const auto &symbol_value) {
                    const auto value = symbol_value.value();
                    if (sent_symbols->contains(value)) {
                        return;
                    }

                    frames.push_back(encode_symbol_definition(value.id(), value.text()));
                    (void)sent_symbols->insert(value, memory.memory_resource());
                });
                frames.push_back(encode_data(client_id, message->buffers.value_view()));
            };

            const auto append_initial = [&](i64 client_id) {
                if (!opened_clients->insert(client_id, memory.memory_resource()).second) {
                    return;
                }
                if (initial.valid() && initial.contains(client_id)) {
                    append_message(client_id, initial[client_id], false);
                }
            };

            if (connection_reset) {
                if (initial.valid()) {
                    initial.for_each_key([&](const auto &client_id) { append_initial(client_id.value()); });
                }
                if (outgoing.valid()) {
                    outgoing.for_each_key([&](const auto &client_id) { append_initial(client_id.value()); });
                }
            } else if (initial.valid()) {
                initial.for_each_added([&](const auto &client_id) { append_initial(client_id.value()); });
                initial.for_each_updated([&](const auto &client_id) { append_initial(client_id.value()); });
            }

            if (outgoing.valid()) {
                outgoing.for_each_added([&](const auto &client_id) {
                    append_initial(client_id.value());
                    append_message(client_id.value(), outgoing[client_id], true);
                });
                outgoing.for_each_updated([&](const auto &client_id) {
                    append_initial(client_id.value());
                    append_message(client_id.value(), outgoing[client_id], true);
                });
            }

            if (!frames.empty()) {
                output->messages.set_value(ScalarValue<List<List<buffer>>>{frames});
            }
        } catch (const std::exception &error) {
            sent_symbols->release(memory.memory_resource());
            opened_clients->release(memory.memory_resource());
            output->error.set(std::string{error.what()});
        } catch (...) {
            sent_symbols->release(memory.memory_resource());
            opened_clients->release(memory.memory_resource());
            output->error.set("protocol sender failed");
        }
    }

    void stop(EvaluationContext *context) const noexcept { release_state(*context); }
    void finalize(EvaluationContext *context) const noexcept { release_state(*context); }

  private:
    void release_state(EvaluationContext &context) const noexcept {
        const auto memory = context.runtime_graph().allocation();
        sent_symbols->release(memory.memory_resource());
        opened_clients->release(memory.memory_resource());
    }
};

struct ProtocolReceiver {
    In<TS<List<buffer>>, optional> incoming;
    In<TS<bool>, optional> reset;
    Out<TSB<ReceiverOutput>> output;

    void evaluate() const {
        if (reset.modified() && reset.valid()) {
            output->clients.clear();
            output->symbols.clear();
            output->error.invalidate();
        }
        if (output->error.valid() || !incoming.modified() || !incoming.valid()) {
            return;
        }

        try {
            std::visit([&](auto &&record) { process(std::move(record)); }, decode(incoming.value_view()));
        } catch (const std::exception &error) {
            output->error.set(std::string{error.what()});
        } catch (...) {
            output->error.set("protocol receiver failed");
        }
    }

  private:
    void process(SymbolDefinition definition) const {
        const auto key = static_cast<i64>(definition.id);
        const auto value = symbol{definition.text};
        if (output->symbols.contains(key)) {
            const auto existing = output->symbols[key];
            if (!existing.valid() || existing.value() != value) {
                throw std::invalid_argument{"protocol symbol ID was redefined with different text"};
            }
            return;
        }

        output->symbols[key].set(value);
    }

    void process(ClientData data) const {
        output->clients[data.client_id].set_value(std::move(data.payload));
    }

    void process(ClientRemoval removal) const { (void)output->clients.erase(removal.client_id); }
};

const auto protocol_sender_node = node<ProtocolSender>();
const auto protocol_receiver_node = node<ProtocolReceiver>();

} // namespace

const auto protocol_client_defaults = std::array{WiringParameter{"initial", Literal(literal::INVALID)}};
const service<auto(TSB<operators::SerialisedMessage>, symbol, TSB<operators::SerialisedMessage>)
                  -> TSB<operators::ReceivedMessage>>
    protocol_client{"protocol_client", {"request", "endpoint", "initial"},
                    std::span<const WiringParameter>{protocol_client_defaults}};

const reference_service<auto(symbol)->TS<bool>> connection_ready{"protocol_connection_ready", {"endpoint"}};

wp<TSB<SenderOutput>> protocol_sender(wp<TSD<i64, TSB<operators::SerialisedMessage>>> outgoing,
                                      wp<TS<bool>> reset) {
    return protocol_sender(std::move(outgoing), std::move(reset),
                           operators::nothing[type<TSD<i64, TSB<operators::SerialisedMessage>>>]()
                               .as<TSD<i64, TSB<operators::SerialisedMessage>>>());
}

wp<TSB<SenderOutput>> protocol_sender(wp<TSD<i64, TSB<operators::SerialisedMessage>>> outgoing,
                                      wp<TS<bool>> reset,
                                      wp<TSD<i64, TSB<operators::SerialisedMessage>>> initial) {
    return protocol_sender_node(std::move(outgoing), std::move(reset), std::move(initial));
}

wp<TSB<ReceiverOutput>> protocol_receiver(wp<TS<List<buffer>>> incoming, wp<TS<bool>> reset) {
    return protocol_receiver_node(std::move(incoming), std::move(reset));
}

wp<TSD<i64, TSB<operators::ReceivedMessage>>>
protocol_received_messages(wp<TSD<i64, TS<List<buffer>>>> clients,
                           wp<TSD<i64, TS<symbol>>> symbols) {
    const auto make_message = graph([](wp<TS<List<buffer>>> buffers,
                                       wp<TSD<i64, TS<symbol>>, optional> shared_symbols) {
        return bundle<operators::ReceivedMessage>("buffers"_n = buffers, "symbols"_n = shared_symbols);
    });
    return map(make_message, std::move(clients), pass_through(std::move(symbols)))
        .as<TSD<i64, TSB<operators::ReceivedMessage>>>();
}

} // namespace hg::protocol
