#include <hg/graph.hpp>
#include <hg/library.hpp>
#include <hg/map.hpp>
#include <hg/node.hpp>
#include <hg/operators.hpp>
#include <hg/protocol.hpp>
#include <hg/protocol/connection.hpp>
#include <hg/protocol/framing.hpp>
#include <hg/protocol/reconnect.hpp>
#include <hg/run_graph.hpp>
#include <hg/scalar/bundle/value.hpp>
#include <hg/scalar/list/scalar.hpp>
#include <hg/scalar/set/scalar.hpp>
#include <hg/scalar/value.hpp>
#include <hg/testing/test_wiring.hpp>
#include <hg/type/type_resolution_error.hpp>
#include <hg/util/buffer.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <utility>
#include <vector>

using namespace hg;
using namespace hg::literals;

namespace protocol_connection_test {

template <template <typename, auto...> typename Field> struct BaseValue {
    static constexpr auto schema_name = "tests.protocol.BaseValue";
    Field<i64> value;
};

template <template <typename, auto...> typename Field>
struct DerivedValue : schema_extends<BaseValue, Field> {
    static constexpr auto schema_name = "tests.protocol.DerivedValue";
    Field<i64> extra;
};

} // namespace protocol_connection_test

namespace {

const auto copy_integer_dictionary = node([](In<TSD<i64, TS<i64>>> input, Out<TSD<i64, TS<i64>>> output) {
    output.copy_tick(input);
});
const auto copy_symbol_dictionary = node([](In<TSD<i64, TS<symbol>>> input, Out<TSD<i64, TS<symbol>>> output) {
    output.copy_tick(input);
});

buffer gather(Scalar<List<buffer>> buffers) {
    auto size = std::size_t{};
    for (auto index = std::size_t{}; index < buffers.size(); ++index) {
        auto reader = util::buffer_reader{buffers[index].value()};
        while (true) {
            const auto bytes = reader.readable();
            if (bytes.empty()) {
                break;
            }
            size += bytes.size();
            reader.consume(bytes.size());
        }
    }

    auto storage = buffer::contiguous(size);
    auto result = storage;
    auto writer = util::buffer_writer{std::move(storage)};
    for (auto index = std::size_t{}; index < buffers.size(); ++index) {
        auto reader = util::buffer_reader{buffers[index].value()};
        while (true) {
            const auto bytes = reader.readable();
            if (bytes.empty()) {
                break;
            }
            writer.write_bytes(bytes);
            reader.consume(bytes.size());
        }
    }
    writer.commit();
    return result;
}

const auto serialise_symbols = graph([](wp<TS<symbol>> value) {
    return operators::serialise(value).as<TSB<operators::SerialisedMessage>>();
});
const auto serialise_integers = graph([](wp<TS<i64>> value) {
    return operators::serialise(value).as<TSB<operators::SerialisedMessage>>();
});
const auto serialise_base_values = graph([](wp<TS<Bundle<protocol_connection_test::BaseValue>>> value) {
    return operators::serialise(value).as<TSB<operators::SerialisedMessage>>();
});
auto publish_messages(std::vector<Scalar<List<buffer>>> messages) {
    return node([messages = std::move(messages)](In<TS<i64>> index, Out<TS<List<buffer>>> output) {
        const auto frame_index = static_cast<std::size_t>(index.value());
        if (frame_index < messages.size()) {
            output.set_value(messages[frame_index]);
        }
    });
}
const auto deserialise_symbols = graph([](wp<TSB<operators::ReceivedMessage>> message) {
    return operators::deserialise[type<TS<symbol>>](message);
});
const auto deserialise_integers = graph([](wp<TSB<operators::ReceivedMessage>> message) {
    return operators::deserialise[type<TS<i64>>](message);
});
const auto deserialise_base_values = graph([](wp<TSB<operators::ReceivedMessage>> message) {
    return operators::deserialise[type<TS<Bundle<protocol_connection_test::BaseValue>>>](message);
});

TEST_CASE("protocol sender defines each symbol once and orders definitions before client data",
          "[protocol][series:tsd][scalar:symbol]") {
    const auto first_symbol = symbol{"protocol.connection.first"};
    const auto second_symbol = symbol{"protocol.connection.second"};
    const auto send = [](wp<TSD<i64, TS<symbol>>> clients) {
        const auto outgoing = map(serialise_symbols, clients).as<TSD<i64, TSB<operators::SerialisedMessage>>>();
        return protocol::protocol_sender("outgoing"_n = outgoing, "reset"_n = operators::nothing[type<TS<bool>>]())
            ->messages;
    };

    const auto result = run_graph(
        send, input<TSD<i64, TS<symbol>>>({{{1, first_symbol}, {2, first_symbol}}, {{1, second_symbol}},
                                           {{2, literal::REMOVE}}}));

    REQUIRE(result.size() == 3);
    const auto initial_value = result[0];
    REQUIRE(initial_value.has_value());
    const auto initial = initial_value->view();
    REQUIRE(initial.size() == 3);
    const auto definition = std::get<protocol::SymbolDefinition>(protocol::decode(gather(initial[0])));
    CHECK(definition.id == first_symbol.id());
    CHECK(definition.text == first_symbol.text());
    CHECK(std::get<protocol::ClientData>(protocol::decode(gather(initial[1]))).client_id == 1);
    CHECK(std::get<protocol::ClientData>(protocol::decode(gather(initial[2]))).client_id == 2);

    const auto updated_value = result[1];
    REQUIRE(updated_value.has_value());
    const auto updated = updated_value->view();
    REQUIRE(updated.size() == 2);
    const auto next_definition = std::get<protocol::SymbolDefinition>(protocol::decode(gather(updated[0])));
    CHECK(next_definition.id == second_symbol.id());
    CHECK(std::get<protocol::ClientData>(protocol::decode(gather(updated[1]))).client_id == 1);

    const auto removed_value = result[2];
    REQUIRE(removed_value.has_value());
    const auto removed = removed_value->view();
    REQUIRE(removed.size() == 1);
    CHECK(std::get<protocol::ClientRemoval>(protocol::decode(gather(removed[0]))).client_id == 2);
}

TEST_CASE("protocol graph helpers reject incompatible input time series",
          "[feature:protocol][feature:wiring]") {
    CHECK_THROWS_AS(testing::test_wiring([] {
                         const auto reset = operators::nothing[type<TS<bool>>]();
                         (void)protocol::protocol_sender("outgoing"_n = operators::const_(i64{1}),
                                                         "reset"_n = reset);
                     }),
                     TypeResolutionError);
    CHECK_THROWS_AS(testing::test_wiring([] {
                         const auto reset = operators::nothing[type<TS<bool>>]();
                         (void)protocol::protocol_receiver("incoming"_n = operators::const_(i64{1}),
                                                           "reset"_n = reset);
                     }),
                     TypeResolutionError);
    CHECK_THROWS_AS(testing::test_wiring([] {
                         (void)protocol::protocol_received_messages(
                             "clients"_n = operators::nothing[type<TSD<i64, TS<i64>>>](),
                             "symbols"_n = operators::nothing[type<TSD<i64, TS<symbol>>>]());
                     }),
                     TypeResolutionError);
}

TEST_CASE("retry graph defaults options and validates them when wired",
          "[feature:protocol][feature:wiring][feature:wiring-defaults]") {
    testing::test_wiring([] {
        (void)protocol::retry_with_backoff("failures"_n = operators::const_(true),
                                           "success"_n = operators::const_(false));
    });
    CHECK_THROWS_AS(testing::test_wiring([&] {
                         (void)protocol::retry_with_backoff("failures"_n = operators::const_(i64{1}),
                                                            "success"_n = operators::const_(false));
                     }),
                     TypeResolutionError);
    CHECK_THROWS_WITH(testing::test_wiring([&] {
                          (void)protocol::retry_with_backoff(
                              "failures"_n = operators::const_(true), "success"_n = operators::const_(false),
                              "options"_n = protocol::ReconnectOptions{.initial_delay = timedelta_t{},
                                                                       .max_delay = std::chrono::seconds{1}});
                      }),
                      Catch::Matchers::ContainsSubstring("reconnect initial_delay must be positive"));
}

TEST_CASE("protocol sender emits an initial payload before same-cycle request data",
          "[protocol][series:tsd][scalar:symbol][transition:update]") {
    const auto opening_value = symbol{"protocol.connection.opening"};
    const auto first_request = symbol{"protocol.connection.first_request"};
    const auto second_request = symbol{"protocol.connection.second_request"};
    const auto send = [](wp<TSD<i64, TS<symbol>>> initial_values, wp<TSD<i64, TS<symbol>>> request_values) {
        const auto initial = map(serialise_symbols, initial_values)
                                 .as<TSD<i64, TSB<operators::SerialisedMessage>>>();
        const auto outgoing = map(serialise_symbols, request_values)
                                  .as<TSD<i64, TSB<operators::SerialisedMessage>>>();
        return protocol::protocol_sender(outgoing, operators::nothing[type<TS<bool>>](), initial)
            ->messages;
    };

    const auto result = run_graph(send, input<TSD<i64, TS<symbol>>>({{{1, opening_value}}, literal::SKIP}),
                                  input<TSD<i64, TS<symbol>>>({{{1, first_request}}, {{1, second_request}}}));
    REQUIRE(result.size() == 2);

    const auto opening_value_tick = result[0];
    REQUIRE(opening_value_tick.has_value());
    const auto opening = opening_value_tick->view();
    REQUIRE(opening.size() == 4);
    const auto opening_definition = std::get<protocol::SymbolDefinition>(protocol::decode(gather(opening[0])));
    CHECK(opening_definition.text == opening_value.text());
    CHECK(std::get<protocol::ClientData>(protocol::decode(gather(opening[1]))).client_id == 1);
    const auto request_definition = std::get<protocol::SymbolDefinition>(protocol::decode(gather(opening[2])));
    CHECK(request_definition.text == first_request.text());
    CHECK(std::get<protocol::ClientData>(protocol::decode(gather(opening[3]))).client_id == 1);

    const auto update_value = result[1];
    REQUIRE(update_value.has_value());
    const auto update = update_value->view();
    REQUIRE(update.size() == 2);
    const auto next_definition = std::get<protocol::SymbolDefinition>(protocol::decode(gather(update[0])));
    CHECK(next_definition.text == second_request.text());
    CHECK(std::get<protocol::ClientData>(protocol::decode(gather(update[1]))).client_id == 1);
}

TEST_CASE("protocol sender delivers initial and request symbols in order",
          "[protocol][series:tsd][scalar:symbol]") {
    const auto opening_value = symbol{"protocol.connection.roundtrip_opening"};
    const auto first_request = symbol{"protocol.connection.roundtrip_first_request"};
    const auto second_request = symbol{"protocol.connection.roundtrip_second_request"};
    const auto round_trip = [](wp<TSD<i64, TS<symbol>>> initial_values,
                               wp<TSD<i64, TS<symbol>>> request_values) {
        const auto initial = map(serialise_symbols, initial_values)
                                 .as<TSD<i64, TSB<operators::SerialisedMessage>>>();
        const auto outgoing = map(serialise_symbols, request_values)
                                  .as<TSD<i64, TSB<operators::SerialisedMessage>>>();
        const auto sent = protocol::protocol_sender("outgoing"_n = outgoing,
                                                    "reset"_n = operators::nothing[type<TS<bool>>](),
                                                    "initial"_n = initial);
        const auto received = protocol::protocol_receiver("incoming"_n = operators::emit(sent->messages),
                                                          "reset"_n = operators::nothing[type<TS<bool>>]());
        const auto messages = protocol::protocol_received_messages("clients"_n = received->clients,
                                                                   "symbols"_n = received->symbols);
        return copy_symbol_dictionary(map(deserialise_symbols, messages));
    };

    const auto actual = run_graph(round_trip, input<TSD<i64, TS<symbol>>>({{{1, opening_value}}, literal::SKIP}),
                                  input<TSD<i64, TS<symbol>>>({{{1, first_request}}, {{1, second_request}}}));
    CAPTURE(actual);
    CHECK(actual.equals({literal::SKIP, {{1, opening_value}}, literal::SKIP, {{1, first_request}},
                         literal::SKIP, {{1, second_request}}}));
}

TEST_CASE("protocol sender preserves symbol definitions across interleaved clients",
          "[protocol][series:tsd][scalar:symbol]") {
    const auto shared_value = symbol{"protocol.connection.shared_initial_request"};
    const auto send = [](wp<TSD<i64, TS<symbol>>> initial_values, wp<TSD<i64, TS<symbol>>> request_values) {
        const auto initial = map(serialise_symbols, initial_values)
                                 .as<TSD<i64, TSB<operators::SerialisedMessage>>>();
        const auto outgoing = map(serialise_symbols, request_values)
                                  .as<TSD<i64, TSB<operators::SerialisedMessage>>>();
        return protocol::protocol_sender(outgoing, operators::nothing[type<TS<bool>>](), initial)
            ->messages;
    };

    const auto result = run_graph(send, input<TSD<i64, TS<symbol>>>({{{2, shared_value}}}),
                                  input<TSD<i64, TS<symbol>>>({{{1, shared_value}}}));
    REQUIRE(result.size() == 1);
    const auto frames = result[0];
    REQUIRE(frames.has_value());
    const auto messages = frames->view();
    REQUIRE(messages.size() == 3);
    const auto definition = std::get<protocol::SymbolDefinition>(protocol::decode(gather(messages[0])));
    CHECK(definition.text == shared_value.text());
    const auto first_client = std::get<protocol::ClientData>(protocol::decode(gather(messages[1]))).client_id;
    const auto second_client = std::get<protocol::ClientData>(protocol::decode(gather(messages[2]))).client_id;
    CHECK(first_client != second_client);
    CHECK(first_client + second_client == 3);
}

TEST_CASE("protocol sender reopens clients after removal and readdition",
          "[protocol][series:tsd][scalar:symbol][transition:removal][transition:revalidation]") {
    const auto first_opening = symbol{"protocol.connection.first_opening"};
    const auto second_opening = symbol{"protocol.connection.second_opening"};
    const auto request = symbol{"protocol.connection.request"};
    const auto send = [](wp<TSD<i64, TS<symbol>>> initial_values, wp<TSD<i64, TS<symbol>>> request_values) {
        const auto initial = map(serialise_symbols, initial_values)
                                 .as<TSD<i64, TSB<operators::SerialisedMessage>>>();
        const auto outgoing = map(serialise_symbols, request_values)
                                  .as<TSD<i64, TSB<operators::SerialisedMessage>>>();
        return protocol::protocol_sender(outgoing, operators::nothing[type<TS<bool>>](), initial)
            ->messages;
    };

    const auto result = run_graph(
        send,
        input<TSD<i64, TS<symbol>>>({{{1, first_opening}, {2, second_opening}},
                                    {{1, literal::REMOVE}},
                                    {{1, first_opening}}}),
        input<TSD<i64, TS<symbol>>>({{{1, request}, {2, request}},
                                    {{1, literal::REMOVE}},
                                    {{1, request}}}));
    REQUIRE(result.size() == 3);

    const auto opened = result[0];
    REQUIRE(opened.has_value());
    const auto opened_frames = opened->view();
    REQUIRE(opened_frames.size() == 7);
    CHECK(std::get<protocol::ClientData>(protocol::decode(gather(opened_frames[1]))).client_id == 1);
    CHECK(std::get<protocol::ClientData>(protocol::decode(gather(opened_frames[3]))).client_id == 2);
    CHECK(std::get<protocol::ClientData>(protocol::decode(gather(opened_frames[5]))).client_id == 1);
    CHECK(std::get<protocol::ClientData>(protocol::decode(gather(opened_frames[6]))).client_id == 2);

    const auto removed = result[1];
    REQUIRE(removed.has_value());
    REQUIRE(removed->view().size() == 1);
    CHECK(std::get<protocol::ClientRemoval>(protocol::decode(gather(removed->view()[0]))).client_id == 1);

    const auto readded = result[2];
    REQUIRE(readded.has_value());
    const auto readded_frames = readded->view();
    REQUIRE(readded_frames.size() == 2);
    CHECK(std::get<protocol::ClientData>(protocol::decode(gather(readded_frames[0]))).client_id == 1);
    CHECK(std::get<protocol::ClientData>(protocol::decode(gather(readded_frames[1]))).client_id == 1);
}

TEST_CASE("protocol sender retains a client while either dictionary contains its key",
          "[protocol][series:tsd][scalar:symbol][transition:removal][transition:revalidation]") {
    const auto opening = symbol{"protocol.connection.union_opening"};
    const auto reopened = symbol{"protocol.connection.union_reopened"};
    const auto request = symbol{"protocol.connection.union_request"};
    const auto send = [](wp<TSD<i64, TS<symbol>>> initial_values, wp<TSD<i64, TS<symbol>>> request_values) {
        const auto initial = map(serialise_symbols, initial_values)
                                 .as<TSD<i64, TSB<operators::SerialisedMessage>>>();
        const auto outgoing = map(serialise_symbols, request_values)
                                  .as<TSD<i64, TSB<operators::SerialisedMessage>>>();
        return protocol::protocol_sender(outgoing, operators::nothing[type<TS<bool>>](), initial)
            ->messages;
    };

    const auto result = run_graph(
        send,
        input<TSD<i64, TS<symbol>>>({{{1, opening}}, {{1, literal::REMOVE}}, literal::SKIP, {{1, reopened}}}),
        input<TSD<i64, TS<symbol>>>({{{1, request}}, literal::SKIP, {{1, literal::REMOVE}}, literal::SKIP}));
    REQUIRE(result.size() == 4);
    REQUIRE(result[0].has_value());
    REQUIRE(result[0]->view().size() == 4);
    CHECK_FALSE(result[1].has_value());

    const auto removed = result[2];
    REQUIRE(removed.has_value());
    REQUIRE(removed->view().size() == 1);
    CHECK(std::get<protocol::ClientRemoval>(protocol::decode(gather(removed->view()[0]))).client_id == 1);

    const auto readded = result[3];
    REQUIRE(readded.has_value());
    const auto readded_frames = readded->view();
    REQUIRE(readded_frames.size() == 2);
    CHECK(std::get<protocol::SymbolDefinition>(protocol::decode(gather(readded_frames[0]))).text == reopened.text());
    CHECK(std::get<protocol::ClientData>(protocol::decode(gather(readded_frames[1]))).client_id == 1);
}

TEST_CASE("protocol sender replays only initial payloads after reset",
          "[protocol][series:tsd][scalar:symbol]") {
    const auto first_opening = symbol{"protocol.connection.reset_first_opening"};
    const auto latest_opening = symbol{"protocol.connection.reset_latest_opening"};
    const auto request_value = symbol{"protocol.connection.reset_request"};
    const auto send = [=](wp<TSD<i64, TS<symbol>>> initial_values, wp<TSD<i64, TS<symbol>>> request_values,
                          wp<TS<bool>> reset) {
        const auto initial = map(serialise_symbols, initial_values)
                                 .as<TSD<i64, TSB<operators::SerialisedMessage>>>();
        const auto outgoing = map(serialise_symbols, request_values)
                                  .as<TSD<i64, TSB<operators::SerialisedMessage>>>();
        return protocol::protocol_sender(outgoing, reset, initial)->messages;
    };

    const auto result = run_graph(send,
                                  input<TSD<i64, TS<symbol>>>({{{3, first_opening}}, {{3, latest_opening}},
                                                              literal::SKIP}),
                                  input<TSD<i64, TS<symbol>>>({{{3, request_value}}, literal::SKIP, literal::SKIP}),
                                  input<TS<bool>>({literal::SKIP, literal::SKIP, true}));
    REQUIRE(result.size() == 3);

    const auto initial_tick = result[0];
    REQUIRE(initial_tick.has_value());
    REQUIRE(initial_tick->view().size() == 4);
    CHECK_FALSE(result[1].has_value());

    const auto replay_tick = result[2];
    REQUIRE(replay_tick.has_value());
    const auto replay = replay_tick->view();
    REQUIRE(replay.size() == 2);
    const auto definition = std::get<protocol::SymbolDefinition>(protocol::decode(gather(replay[0])));
    CHECK(definition.text == latest_opening.text());
    CHECK(std::get<protocol::ClientData>(protocol::decode(gather(replay[1]))).client_id == 3);
    CHECK(request_value.text() != definition.text);
}

TEST_CASE("protocol sender waits until reset for an initial that becomes valid after activation",
          "[protocol][series:tsd][scalar:symbol]") {
    const auto opening = symbol{"protocol.connection.late_opening"};
    const auto request = symbol{"protocol.connection.late_initial_request"};
    const auto send = [=](wp<TSD<i64, TS<symbol>>> initial_values, wp<TSD<i64, TS<symbol>>> request_values,
                          wp<TS<bool>> reset) {
        const auto initial = map(serialise_symbols, initial_values)
                                 .as<TSD<i64, TSB<operators::SerialisedMessage>>>();
        const auto outgoing = map(serialise_symbols, request_values)
                                  .as<TSD<i64, TSB<operators::SerialisedMessage>>>();
        return protocol::protocol_sender(outgoing, reset, initial)->messages;
    };

    const auto result = run_graph(send,
                                  input<TSD<i64, TS<symbol>>>({literal::SKIP, {{3, opening}}, literal::SKIP}),
                                  input<TSD<i64, TS<symbol>>>({{{3, request}}, literal::SKIP, literal::SKIP}),
                                  input<TS<bool>>({literal::SKIP, literal::SKIP, true}));
    REQUIRE(result.size() == 3);

    const auto request_tick = result[0];
    REQUIRE(request_tick.has_value());
    const auto request_frames = request_tick->view();
    REQUIRE(request_frames.size() == 2);
    CHECK(std::get<protocol::SymbolDefinition>(protocol::decode(gather(request_frames[0]))).text == request.text());
    CHECK(std::get<protocol::ClientData>(protocol::decode(gather(request_frames[1]))).client_id == 3);
    CHECK_FALSE(result[1].has_value());

    const auto reset_tick = result[2];
    REQUIRE(reset_tick.has_value());
    const auto reset_frames = reset_tick->view();
    REQUIRE(reset_frames.size() == 2);
    CHECK(std::get<protocol::SymbolDefinition>(protocol::decode(gather(reset_frames[0]))).text == opening.text());
    CHECK(std::get<protocol::ClientData>(protocol::decode(gather(reset_frames[1]))).client_id == 3);
}

TEST_CASE("protocol sender ignores symbol-only updates to a serialized message",
          "[protocol][series:tsd][scalar:symbol][transition:update]") {
    const auto old_symbol = symbol{"protocol.connection.old"};
    const auto new_symbol = symbol{"protocol.connection.new"};
    const auto payload_value = ScalarValue<List<buffer>>{std::array{buffer{}}};
    const auto payload = payload_value.view();
    const auto old_symbols_value = ScalarValue<Set<symbol>>{std::array{old_symbol}};
    const auto old_symbols = old_symbols_value.view();
    const auto new_symbols_value = ScalarValue<Set<symbol>>{std::array{new_symbol}};
    const auto new_symbols = new_symbols_value.view();
    const auto outgoing = node([=](In<TS<i64>> cycle, Out<TSD<i64, TSB<operators::SerialisedMessage>>> output) {
        if (cycle.value() == 0) {
            output[1]->buffers.set_value(payload);
            output[1]->symbols.set_value(old_symbols);
            return;
        }

        output[1]->symbols.set_value(new_symbols);
    });
    const auto send = [&](wp<TS<i64>> cycle) {
        return protocol::protocol_sender(outgoing(cycle), operators::nothing[type<TS<bool>>]())
            ->messages;
    };

    const auto result = run_graph(send, input<TS<i64>>({0, 1}));
    REQUIRE(result.size() == 2);

    const auto first = result[0];
    REQUIRE(first.has_value());
    CHECK(first->view().size() == 2);

    const auto second = result[1];
    CHECK_FALSE(second.has_value());
}

TEST_CASE("protocol round trip handles payloads before any symbol definition",
          "[protocol][series:tsd][series:value]") {
    const auto round_trip = [](wp<TSD<i64, TS<i64>>> values) {
        const auto outgoing = map(serialise_integers, values).as<TSD<i64, TSB<operators::SerialisedMessage>>>();
        const auto sent = protocol::protocol_sender(outgoing, operators::nothing[type<TS<bool>>]());
        const auto incoming = operators::emit(sent->messages);
        const auto received = protocol::protocol_receiver(incoming, operators::nothing[type<TS<bool>>]());
        const auto messages = protocol::protocol_received_messages(
            received->clients, received->symbols);
        return copy_integer_dictionary(map(deserialise_integers, messages));
    };

    CHECK(run_graph(round_trip, input<TSD<i64, TS<i64>>>({{{1, 42}}})).equals({{{1, 42}}}));
}

TEST_CASE("protocol round trip shares symbol definitions with client payloads",
          "[protocol][series:tsd][scalar:symbol]") {
    const auto value = symbol{"protocol.connection.roundtrip"};
    const auto round_trip = [](wp<TSD<i64, TS<symbol>>> values) {
        const auto outgoing = map(serialise_symbols, values).as<TSD<i64, TSB<operators::SerialisedMessage>>>();
        const auto sent = protocol::protocol_sender(outgoing, operators::nothing[type<TS<bool>>]());
        const auto incoming = operators::emit(sent->messages);
        const auto received = protocol::protocol_receiver(incoming, operators::nothing[type<TS<bool>>]());
        const auto messages = protocol::protocol_received_messages(
            received->clients, received->symbols);
        return copy_symbol_dictionary(map(deserialise_symbols, messages));
    };

    const auto actual = run_graph(round_trip, input<TSD<i64, TS<symbol>>>({{{1, value}}}));
    CAPTURE(actual);
    CHECK(actual.equals({literal::SKIP, {{1, value}}}));
}

TEST_CASE("protocol round trip preserves a derived hierarchical scalar schema",
          "[protocol][scalar:hierarchical][schema:named][declaration:derived]") {
    using namespace protocol_connection_test;

    auto memory = allocator{};
    const auto derived_value = bundle<DerivedValue>(memory, i64{42}, i64{99});
    const auto derived_scalar = derived_value.view();
    const auto base_value = Scalar<Bundle<BaseValue>>::from(derived_scalar);
    const auto make_client = node([base_value](Out<TSD<i64, TS<Bundle<BaseValue>>>> clients) {
        clients[1].set_value(base_value);
    });
    const auto read_extra = node([](In<TS<Bundle<BaseValue>>> value) {
        const auto derived = scalar_cast<Bundle<DerivedValue>>(value.value_view());
        return scalar_cast<i64>(derived[1]).value();
    });
    const auto round_trip = [&] {
        const auto outgoing = map(serialise_base_values, make_client())
                                  .as<TSD<i64, TSB<operators::SerialisedMessage>>>();
        const auto sent = protocol::protocol_sender(outgoing, operators::nothing[type<TS<bool>>]());
        const auto incoming = operators::emit(sent->messages);
        const auto received = protocol::protocol_receiver(incoming, operators::nothing[type<TS<bool>>]());
        const auto messages = protocol::protocol_received_messages(
            received->clients, received->symbols);
        return read_extra(operators::getitem(map(deserialise_base_values, messages), i64{1}));
    };

    const auto actual = run_graph(round_trip);
    auto found_derived_field = false;
    for (auto index = std::size_t{}; index < actual.size(); ++index) {
        const auto value = actual[index];
        if (value.has_value()) {
            found_derived_field = true;
            CHECK(value->view().value() == 99);
        }
    }
    CHECK(found_derived_field);
}

TEST_CASE("protocol receiver maintains shared symbols, clients, and removals",
          "[protocol][series:tsd][scalar:symbol][transition:removal]") {
    const auto remote_symbol = symbol{"protocol.connection.remote"};
    const auto definition_value = protocol::encode_symbol_definition(19, remote_symbol.text());
    const auto payload_bytes = std::array{std::byte{0x21}, std::byte{0x22}};
    auto payload_storage = buffer::contiguous(payload_bytes.size());
    auto payload = payload_storage;
    auto payload_writer = util::buffer_writer{std::move(payload_storage)};
    payload_writer.write_bytes(payload_bytes);
    payload_writer.commit();
    const auto data_value = ScalarValue<List<buffer>>{std::array{payload}};
    const auto data_value_framed = protocol::encode_data(41, data_value.view());
    const auto removal_value = protocol::encode_removal(41);

    const auto client_count = [&](wp<TS<i64>> index) {
        const auto incoming = publish_messages(
            {definition_value.view(), data_value_framed.view(), removal_value.view()})(index);
        const auto output = protocol::protocol_receiver(incoming, operators::nothing[type<TS<bool>>]());
        return operators::len_(output->clients);
    };
    const auto symbol_count = [&](wp<TS<i64>> index) {
        const auto incoming = publish_messages(
            {definition_value.view(), data_value_framed.view(), removal_value.view()})(index);
        const auto output = protocol::protocol_receiver(incoming, operators::nothing[type<TS<bool>>]());
        return operators::len_(output->symbols);
    };

    const auto input_frames = input<TS<i64>>({0, 1, 2});
    const auto clients = run_graph(client_count, input_frames);
    const auto symbols = run_graph(symbol_count, input_frames);
    CAPTURE(clients, symbols);
    CHECK(clients.equals<i64>({std::nullopt, 1, 0}));
    CHECK(symbols.equals<i64>({1, std::nullopt, std::nullopt}));
}

TEST_CASE("protocol receiver reset clears state without replaying unchanged input",
          "[protocol][transition:reset]") {
    const auto payload = ScalarValue<List<buffer>>{std::array{buffer{}}};
    const auto data_value = protocol::encode_data(8, payload.view());
    const auto receive = [&](wp<TS<i64>> index, wp<TS<bool>> reset) {
        const auto incoming = publish_messages({data_value.view()})(index);
        const auto output = protocol::protocol_receiver(incoming, reset);
        return operators::len_(output->clients);
    };

    const auto count = run_graph(receive, input<TS<i64>>({0, 1}), input<TS<bool>>({literal::SKIP, true}));
    CHECK(count.equals<i64>({1, 0}));
}

TEST_CASE("protocol receiver reports malformed input and waits for reset",
          "[protocol][transition:failure][transition:reset]") {
    const auto invalid_record = buffer::contiguous(1);
    auto malformed_buffer = invalid_record;
    auto writer = util::buffer_writer{std::move(invalid_record)};
    const auto tag = std::array{std::byte{0xff}};
    writer.write_bytes(tag);
    writer.commit();
    const auto malformed = ScalarValue<List<buffer>>{std::array{malformed_buffer}};

    const auto payload = ScalarValue<List<buffer>>{std::array{buffer{}}};
    const auto valid_record_value = protocol::encode_data(8, payload.view());
    const auto receive = [&](wp<TS<i64>> index, wp<TS<bool>> reset) {
        const auto incoming = publish_messages({malformed.view(), valid_record_value.view()})(index);
        return protocol::protocol_receiver(incoming, reset)->error;
    };

    const auto error = run_graph(receive, input<TS<i64>>({0, 1}),
                                 input<TS<bool>>({literal::SKIP, literal::SKIP}));
    CAPTURE(error);
    CHECK(error.equals<string>({"protocol record has an unknown tag", std::nullopt}));

    const auto reset_error = run_graph(receive, input<TS<i64>>({0, 1}),
                                       input<TS<bool>>({literal::SKIP, true}));
    CHECK(reset_error.equals<string>({"protocol record has an unknown tag", std::nullopt}));
}

} // namespace
