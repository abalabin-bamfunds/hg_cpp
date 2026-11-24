#include <hg/graph.hpp>
#include <hg/library/operators.hpp>
#include <hg/protocol.hpp>
#include <hg/protocol/connection.hpp>
#include <hg/remote_service.hpp>
#include <hg/run_graph.hpp>
#include <hg/service.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <tuple>
#include <utility>
#include <vector>

using namespace hg;
using namespace hg::literals;
using namespace hg::operators;

namespace {

template <template <typename, auto...> typename Field> struct RemoteConnectionRequest {
    Field<float> final_value;
    Field<float> constant_value;
    Field<float> deduplicated_value;
};

} // namespace

TEST_CASE("remote service isolates a repeated protocol client ID by connection",
          "[feature:remote-service][feature:protocol][feature:map][series:tsd]"
          "[transition:addition][transition:removal]") {
    using VALUE = ScalarVariable<"REMOTE_CONNECTION_VALUE">;
    const auto sum = node([](float final_value, float constant_value, float deduplicated_value) {
        return final_value + constant_value + deduplicated_value + 1.0f;
    });
    const auto implementation = graph(
        "name"_n = "remote_connection_echo_impl",
        [&](wp<TSD<service_client_id_t, TS<float>>, "final_value"_n> final_values,
            wp<TSD<service_client_id_t, TS<float>>, "constant_value"_n> constant_values,
            wp<TSD<service_client_id_t, TS<float>>, "deduplicated_value"_n> deduplicated_values) {
            return map(sum, final_values, constant_values, deduplicated_values);
        });
    auto catalogue = ServiceCatalogue{};
    auto published = RemoteServices{};
    const auto entry = [&] {
        const auto echo = service<VALUE, auto(TS<VALUE, TimeSeriesGuarantee::final>,
                                              TS<VALUE, TimeSeriesGuarantee::const_>,
                                              TS<VALUE, TimeSeriesGuarantee::deduplicated>) -> TS<VALUE>>{
            "remote_connection_echo", {"final_value", "constant_value", "deduplicated_value"}};
        const auto resolved_echo = echo[type<VALUE> = type<float>];
        catalogue.register_impl(resolved_echo, implementation);
        published.publish("public_echo", resolved_echo);
        return details::make_remote_service_entry(util::symbol{"public_echo"}, resolved_echo, {});
    }();
    const auto binding = ScalarValue<symbol>{entry->binding};
    const auto assign_protocol_id = graph([](wp<TSB<RemoteConnectionRequest>>) {
        return const_(i64{1});
    });
    const auto identity = graph([](wp<TSB<SerialisedMessage>> message) { return message; });
    const auto receive_connection = graph(
        [&](wp<TSD<i64, TSB<RemoteConnectionRequest>>> requests) {
            const auto request_message = serialise(requests);
            const auto protocol_ids = keys_(flip(map(assign_protocol_id, requests)));
            const auto initial_message = serialise(const_(binding.view()));
            const auto outgoing = map(identity, pass_through(request_message), "__keys__"_n = protocol_ids)
                                      .template as<TSD<i64, TSB<SerialisedMessage>>>();
            const auto initial = map(identity, pass_through(initial_message), "__keys__"_n = protocol_ids)
                                     .template as<TSD<i64, TSB<SerialisedMessage>>>();
            const auto sender = protocol::protocol_sender(
                outgoing, nothing[type<TS<bool>>]().as<TS<bool>>(), initial);
            const auto receiver = protocol::protocol_receiver(
                emit(sender->messages).as<TS<List<buffer>>>(),
                nothing[type<TS<bool>>]().as<TS<bool>>());
            return protocol::protocol_received_messages(
                receiver->clients, receiver->symbols.as<TSD<i64, TS<symbol>>>());
        });

    const auto decode_reply = graph([](wp<TSB<ReceivedMessage>> message) {
        return deserialise[type<OUT> = type<TSD<i64, TS<float>>>](message);
    });
    const auto decode_connection = graph([decode_reply](wp<TSD<i64, TSB<SerialisedMessage>>> replies) {
        const auto sender = protocol::protocol_sender(replies, nothing[type<TS<bool>>]().as<TS<bool>>());
        const auto receiver = protocol::protocol_receiver(
            emit(sender->messages).as<TS<List<buffer>>>(),
            nothing[type<TS<bool>>]().as<TS<bool>>());
        const auto messages = protocol::protocol_received_messages(
            receiver->clients, receiver->symbols.as<TSD<i64, TS<symbol>>>());
        return map(decode_reply, messages).template as<TSD<i64, TSD<i64, TS<float>>>>();
    });
    auto replies_seen = std::vector<std::tuple<i64, i64, i64, float>>{};
    auto removed_connections = std::vector<i64>{};
    auto remaining_after_removal = std::vector<i64>{};
    const auto observe = node([&](In<TSD<i64, TSD<i64, TSD<i64, TS<float>>>>> input) {
        input.for_each_modified([&](const auto &connection_id) {
            const auto protocol_clients = input[connection_id];
            protocol_clients.for_each_modified([&](const auto &protocol_client_id) {
                const auto service_clients = protocol_clients[protocol_client_id];
                service_clients.for_each_modified([&](const auto &service_client_id) {
                    const auto value = service_clients[service_client_id];
                    if (value.valid()) {
                        replies_seen.emplace_back(connection_id.value(), protocol_client_id.value(),
                                                   service_client_id.value(), value.value());
                    }
                });
            });
        });
        input.for_each_removed([&](const auto &connection_id) {
            removed_connections.push_back(connection_id.value());
            remaining_after_removal.clear();
            input.for_each_key([&](const auto &remaining_connection_id) {
                remaining_after_removal.push_back(remaining_connection_id.value());
            });
        });
    });

    const auto handler = remote_service_handler(published);
    const auto tested = [&](wp<TSD<i64, TSD<i64, TSB<RemoteConnectionRequest>>>> requests) {
        const auto received = map(receive_connection, requests)
                                 .template as<TSD<i64, TSD<i64, TSB<ReceivedMessage>>>>();
        const auto replies = handler(received).template as<
            TSD<i64, TSD<i64, TSB<SerialisedMessage>>>>();
        return observe(map(decode_connection, replies));
    };

    const auto request_ticks = ticks({
        {{10,
          {{5, {{"final_value", 1.0f}, {"constant_value", 10.0f}, {"deduplicated_value", 100.0f}}}}},
         {20,
          {{5, {{"final_value", 2.0f}, {"constant_value", 20.0f}, {"deduplicated_value", 200.0f}}}}}},
        {{10, {{5, {{"deduplicated_value", 100.0f}}}}},
         {20, {{5, {{"deduplicated_value", 200.0f}}}}}},
        {{10, {{5, {{"deduplicated_value", 101.0f}}}}},
         {20, {{5, {{"deduplicated_value", 201.0f}}}}}},
        {{10, literal::REMOVE}},
    });
    auto requests = std::vector<literal::TimeSeriesLiteral>(request_ticks.ticks().begin(),
                                                          request_ticks.ticks().end());
    requests.insert(requests.end() - 1, 62, literal::TimeSeriesLiteral(literal::SKIP));
    run_graph(tested, GraphRunOptions{.services = &catalogue}, requests);

    REQUIRE(replies_seen.size() == 4);
    CHECK(std::find(replies_seen.begin(), replies_seen.end(), std::tuple{i64{10}, i64{1}, i64{5}, 112.0f}) !=
          replies_seen.end());
    CHECK(std::find(replies_seen.begin(), replies_seen.end(), std::tuple{i64{20}, i64{1}, i64{5}, 223.0f}) !=
          replies_seen.end());
    CHECK(std::find(replies_seen.begin(), replies_seen.end(), std::tuple{i64{10}, i64{1}, i64{5}, 113.0f}) !=
          replies_seen.end());
    CHECK(std::find(replies_seen.begin(), replies_seen.end(), std::tuple{i64{20}, i64{1}, i64{5}, 224.0f}) !=
          replies_seen.end());
    REQUIRE(removed_connections.size() == 1);
    CHECK(removed_connections.front() == 10);
    CHECK(remaining_after_removal == std::vector<i64>{20});
}
