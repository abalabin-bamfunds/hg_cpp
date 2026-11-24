#include <hg/graph.hpp>
#include <hg/library/operators.hpp>
#include <hg/remote_transports.hpp>
#include <hg/run_graph.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <map>
#include <string>
#include <vector>

using namespace hg;
using namespace hg::literals;
using namespace hg::operators;

namespace {

struct TransportObservations {
    std::vector<std::map<i64, i64>> session_ids;
    std::vector<std::map<i64, i64>> replies;
    std::vector<std::vector<std::string>> wanted_addresses;
};

auto echo_transport(TransportObservations &observations) {
    const auto to_received = graph([](wp<TSB<SerialisedMessage>> message) {
        return bundle<ReceivedMessage>(
            "buffers"_n = message->buffers,
            "symbols"_n = nothing[type<TSD<i64, TS<symbol, TimeSeriesGuarantee::final>>>]());
    });

    return graph([to_received, &observations](
                     wp<TSS<string>> addresses,
                     wp<TSD<string, TSD<service_client_id_t, TSB<SerialisedMessage>>>> requests,
                     wp<TSD<string, TSD<service_client_id_t, TSB<SerialisedMessage>>>>) {
        const auto record_addresses = node([&](In<TSS<string>, optional> input) {
            auto current = std::vector<std::string>{};
            input.for_each([&](const auto &address) { current.emplace_back(address.value()); });
            std::ranges::sort(current);
            observations.wanted_addresses.push_back(std::move(current));
        });
        record_addresses(addresses);

        const auto connect = graph([](wp<TS<string, TimeSeriesGuarantee::const_>, "key"_n>) {
            return const_(true);
        });
        const auto connected = map(connect, "__keys__"_n = addresses, "__key_arg__"_n = 0)
                                   .as<TSD<string, TS<bool>>>();
        const auto receive = graph([to_received](
                                       wp<TS<string, TimeSeriesGuarantee::const_>, "key"_n> address,
                                       wp<TSD<string, TSD<service_client_id_t, TSB<SerialisedMessage>>>>
                                           requests) {
            const auto client_requests = getitem(requests, address)
                                             .as<TSD<service_client_id_t, TSB<SerialisedMessage>>>();
            return map(to_received, client_requests);
        });
        const auto replies = map(receive, "__keys__"_n = addresses, pass_through(requests), "__key_arg__"_n = 0)
                                 .as<TSD<string, TSD<service_client_id_t, TSB<ReceivedMessage>>>>();
        return bundle<RemoteTransportOutput>("connected"_n = connected, "replies"_n = replies);
    });
}

void register_echo_transport(RemoteTransports &transports, TransportObservations &observations) {
    const auto identity = graph([](wp<TS<i64>> value) { return value; });
    transports.register_transport(util::symbol{"echo"}, echo_transport(observations), identity, identity);
}

} // namespace

TEST_CASE("remote transport connection service shares addresses and follows address lifecycle",
          "[feature:remote-service][feature:protocol][feature:service][series:tsd]"
          "[transition:update][transition:removal][transition:revalidation]") {
    auto observations = TransportObservations{};
    auto transports = RemoteTransports{};
    register_echo_transport(transports, observations);

    auto catalogue = ServiceCatalogue{};
    transports.register_services(catalogue);

    const auto record_sessions = node([&](In<TSD<i64, TS<i64>>> sessions) {
        auto current = std::map<i64, i64>{};
        sessions.for_each_key([&](const auto &key) {
            if (sessions[key].valid()) {
                current.emplace(key.value(), sessions[key].value());
            }
        });
        observations.session_ids.push_back(std::move(current));
    });
    const auto tested = [&](wp<TSD<i64, TS<string>>> addresses) {
        const auto send = graph([&](wp<TS<service_client_id_t, TimeSeriesGuarantee::const_>, "key"_n> id,
                                    wp<TS<string>> address) {
            transports.connection.client_requests(id, address);
        });
        map(send, addresses, "__key_arg__"_n = 0);

        const auto receive = graph([&](wp<TS<service_client_id_t, TimeSeriesGuarantee::const_>, "key"_n> id) {
            return transports.connection.client_replies(id).as<TSB<ConnectionSession>>()->id;
        });
        record_sessions(map(receive, "__keys__"_n = keys_(addresses), "__key_arg__"_n = 0));
    };

    run_graph(tested, GraphRunOptions{.services = &catalogue},
              input<TSD<i64, TS<string>>>({{{1, "echo://shared"}, {2, "echo://shared"}},
                                           literal::SKIP,
                                           {{2, literal::REMOVE}},
                                           literal::SKIP,
                                           {{2, "echo://other"}},
                                           literal::SKIP,
                                           {{1, literal::REMOVE}},
                                           literal::SKIP,
                                           {{1, "echo://shared"}},
                                           literal::SKIP,
                                           {{1, literal::REMOVE}, {2, literal::REMOVE}},
                                           literal::SKIP,
                                           {{1, "echo://shared"}, {2, "echo://other"}}}));

    REQUIRE(observations.session_ids.size() == 11);
    CHECK(observations.session_ids[0].empty());
    REQUIRE(observations.session_ids[1].size() == 2);
    const auto shared_session = observations.session_ids[1].at(1);
    CHECK(observations.session_ids[1].at(2) == shared_session);
    REQUIRE(observations.session_ids[2].size() == 1);
    CHECK(observations.session_ids[2].at(1) == shared_session);
    REQUIRE(observations.session_ids[3].size() == 1);
    CHECK(observations.session_ids[3].at(1) == shared_session);
    REQUIRE(observations.session_ids[4].size() == 2);
    const auto other_session = observations.session_ids[4].at(2);
    CHECK(observations.session_ids[4].at(1) == shared_session);
    CHECK(other_session != shared_session);
    REQUIRE(observations.session_ids[5].size() == 1);
    CHECK(observations.session_ids[5].at(2) == other_session);
    REQUIRE(observations.session_ids[6].size() == 1);
    CHECK(observations.session_ids[6].at(2) == other_session);
    REQUIRE(observations.session_ids[7].size() == 2);
    const auto replacement_shared_session = observations.session_ids[7].at(1);
    CHECK(replacement_shared_session != shared_session);
    CHECK(observations.session_ids[7].at(2) == other_session);
    CHECK(observations.session_ids[8].empty());
    CHECK(observations.session_ids[9].empty());
    REQUIRE(observations.session_ids[10].size() == 2);
    CHECK(observations.session_ids[10].at(1) != replacement_shared_session);
    CHECK(observations.session_ids[10].at(2) != other_session);
    CHECK(observations.session_ids[10].at(1) != observations.session_ids[10].at(2));

    REQUIRE(observations.wanted_addresses.size() == 6);
    CHECK(observations.wanted_addresses[0] == std::vector<std::string>{"echo://shared"});
    CHECK(observations.wanted_addresses[1] == std::vector<std::string>{"echo://other", "echo://shared"});
    CHECK(observations.wanted_addresses[2] == std::vector<std::string>{"echo://other"});
    CHECK(observations.wanted_addresses[3] == std::vector<std::string>{"echo://other", "echo://shared"});
    CHECK(observations.wanted_addresses[4].empty());
    CHECK(observations.wanted_addresses[5] == std::vector<std::string>{"echo://other", "echo://shared"});
}

TEST_CASE("remote transport protocol service can request a connection and route its replies",
          "[feature:remote-service][feature:protocol][feature:service][series:tsd]") {
    auto observations = TransportObservations{};
    auto transports = RemoteTransports{};
    register_echo_transport(transports, observations);

    auto catalogue = ServiceCatalogue{};
    transports.register_services(catalogue);

    const auto record_replies = node([&](In<TSD<i64, TS<i64>>> replies) {
        auto current = std::map<i64, i64>{};
        replies.for_each_key([&](const auto &key) {
            if (replies[key].valid()) {
                current.emplace(key.value(), replies[key].value());
            }
        });
        observations.replies.push_back(std::move(current));
    });
    const auto send = graph([&](wp<TS<service_client_id_t, TimeSeriesGuarantee::const_>, "key"_n> id,
                                wp<TS<i64>> value, wp<TS<string>> address) {
        transports.connection.client_requests(id, address);
        transports.protocol_client.client_requests(id, serialise(value), address);
    });
    const auto tested = [&](wp<TSD<i64, TS<i64>>> values, wp<TSD<i64, TS<string>>> addresses) {
        map(send, values, addresses, "__key_arg__"_n = 0);

        const auto receive = graph([&](wp<TS<service_client_id_t, TimeSeriesGuarantee::const_>, "key"_n> id) {
            const auto received = transports.protocol_client.client_replies(id).as<TSB<ReceivedMessage>>();
            return deserialise[type<TS<i64>>](received);
        });
        record_replies(map(receive, "__keys__"_n = keys_(addresses), "__key_arg__"_n = 0));
    };

    run_graph(tested, GraphRunOptions{.services = &catalogue},
              input<TSD<i64, TS<i64>>>({literal::SKIP,
                                        {{10, 101}, {20, 202}},
                                        {{10, 111}, {20, 222}}}),
              input<TSD<i64, TS<string>>>({{{10, "echo://first"}, {20, "echo://second"}}}));

    REQUIRE(observations.replies.size() == 3);
    CHECK(observations.replies[0].empty());
    CHECK(observations.replies[1] == std::map<i64, i64>{{10, 101}, {20, 202}});
    CHECK(observations.replies[2] == std::map<i64, i64>{{10, 111}, {20, 222}});
    REQUIRE(observations.wanted_addresses.size() == 1);
    CHECK(observations.wanted_addresses[0] == std::vector<std::string>{"echo://first", "echo://second"});
}
