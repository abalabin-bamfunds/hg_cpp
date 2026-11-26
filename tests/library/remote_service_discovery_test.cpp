#include <hg/graph.hpp>
#include <hg/library/operators.hpp>
#include <hg/protocol/in_process_transport.hpp>
#include <hg/queue_node.hpp>
#include <hg/remote_service.hpp>
#include <hg/remote_service_discovery.hpp>
#include <hg/remote_transports.hpp>
#include <hg/run_graph.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <string>
#include <utility>
#include <vector>

using namespace hg;
using namespace hg::literals;
using namespace hg::operators;

namespace {

template <template <typename, auto...> typename Field> struct DirectoryRegistration {
    Field<TSD<symbol, TS<string>>> addresses;
};

template <template <typename, auto...> typename Field> struct DirectoryColumns {
    Field<TSD<service_client_id_t, TSD<symbol, TS<string>>>> addresses;
};

} // namespace

TEST_CASE("remote service identity uses the public resolved service binding",
          "[feature:remote-service][feature:service][scalar:symbol][declaration:concrete]") {
    const auto declaration_a = service<auto(TS<i64>) -> TS<i64>>{"local_declaration_a", {"value"}};
    const auto declaration_b = service<auto(TS<i64>) -> TS<i64>>{"local_declaration_b", {"value"}};

    CHECK(remote_service_identity("public_echo", declaration_a) ==
          remote_service_identity("public_echo", declaration_b));
    CHECK(remote_service_identity("other_name", declaration_a) !=
          remote_service_identity("public_echo", declaration_a));

    using VALUE = ScalarVariable<"REMOTE_DISCOVERY_VALUE">;
    const auto generic = service<VALUE, auto(TS<VALUE>) -> TS<VALUE>>{"generic_echo", {"value"}};
    const auto integer_echo = generic[type<VALUE> = type<i64>];
    const auto string_echo = generic[type<VALUE> = type<string>];
    CHECK(remote_service_identity("generic_echo", integer_echo) !=
          remote_service_identity("generic_echo", string_echo));

    const auto configured = service<auto(TS<i64>, symbol) -> TS<i64>>{"configured_echo", {"value", "route"}};
    const auto route_a = remote_service_identity("configured_echo", configured, "route"_n = symbol{"a"});
    const auto route_b = remote_service_identity("configured_echo", configured, "route"_n = symbol{"b"});
    CHECK(route_a != route_b);
}

TEST_CASE("remote service discovery follows address updates and directory validity",
          "[feature:remote-service][feature:service][feature:getitem][feature:reference]"
          "[series:tsd][series:reference][transition:update][transition:invalidation]"
          "[transition:revalidation][transition:removal]") {
    const auto echo = service<auto(TS<i64>) -> TS<i64>>{"local_echo", {"value"}};
    const auto identity_a = remote_service_identity("public_echo", echo);

    auto catalogue = ServiceCatalogue{};
    const auto tested = [&](wp<TSD<symbol, TS<string>>> addresses, wp<TS<symbol>> identity) {
        catalogue.register_impl(discover_service, remote_service_discovery_impl(addresses));
        return discover_service(identity);
    };

    const auto actual = run_graph(
        tested, GraphRunOptions{.services = &catalogue},
        input<TSD<symbol, TS<string>>>({literal::SKIP, {}, {{identity_a, "inproc://first"}},
                                        {{identity_a, "inproc://second"}},
                                        {{identity_a, literal::INVALID}},
                                        {{identity_a, "inproc://third"}},
                                        {{identity_a, literal::REMOVE}}}),
        input<TS<symbol>>({identity_a}));

    CHECK(actual.equals({literal::SKIP, literal::SKIP, "inproc://first", "inproc://second",
                         literal::INVALID, "inproc://third", literal::INVALID}));
}

TEST_CASE("remote service discovery switches identity and keeps clients isolated",
          "[feature:remote-service][feature:service][feature:map][series:tsd][transition:update]") {
    const auto echo = service<auto(TS<i64>) -> TS<i64>>{"local_echo", {"value"}};
    const auto identity_a = remote_service_identity("public_echo", echo);
    const auto identity_b = remote_service_identity("other_echo", echo);

    auto catalogue = ServiceCatalogue{};
    auto observed = std::vector<std::pair<std::string, std::string>>{};
    const auto observe = node([&](In<TS<string>> first, In<TS<string>> second) {
        observed.emplace_back(*first, *second);
    });
    const auto tested = [&](wp<TSD<symbol, TS<string>>> addresses, wp<TS<symbol>> first_identity,
                            wp<TS<symbol>> second_identity) {
        catalogue.register_impl(discover_service, remote_service_discovery_impl(addresses));
        observe(discover_service(first_identity), discover_service(second_identity));
    };

    run_graph(tested, GraphRunOptions{.services = &catalogue, .capture_output = false},
        input<TSD<symbol, TS<string>>>({{{identity_a, "inproc://first"}, {identity_b, "inproc://second"}}}),
        input<TS<symbol>>({identity_a, identity_b}), input<TS<symbol>>({identity_b, identity_a}));

    CHECK(observed == std::vector<std::pair<std::string, std::string>>{
                          {"inproc://first", "inproc://second"}, {"inproc://second", "inproc://first"}});
}

TEST_CASE("remote service directory keeps the first active publisher and fails over",
          "[feature:remote-service][feature:service][feature:multiservice][series:tsd]"
          "[transition:invalidation][transition:revalidation][transition:removal]") {
    const auto echo = service<auto(TS<i64>) -> TS<i64>>{"directory_lifecycle_echo", {"value"}};
    const auto identity = remote_service_identity("directory_lifecycle_echo", echo);
    auto directory = ServiceCatalogue{};
    auto implementations = directory.register_multiservice(remote_service_directory_impl());
    implementations.register_impl(register_services);
    implementations.register_impl(discover_service);

    auto acknowledgements = i64{};
    const auto count_acknowledgement = node([&](In<TS<bool>> accepted) {
        if (accepted.modified() && accepted.valid() && *accepted) {
            ++acknowledgements;
        }
    });
    const auto tested = [&](wp<TSD<symbol, TS<string>>> earlier_id_late_registration,
                            wp<TSD<symbol, TS<string>>> later_id_early_registration,
                            wp<TS<symbol>> requested_identity) {
        count_acknowledgement(register_services(earlier_id_late_registration));
        count_acknowledgement(register_services(later_id_early_registration));
        return discover_service(requested_identity);
    };

    const auto actual = run_graph(
        tested, GraphRunOptions{.services = &directory},
        input<TSD<symbol, TS<string>>>({{{identity, literal::INVALID}}, literal::SKIP,
                                        {{identity, "inproc://first"}}, {{identity, "inproc://first-updated"}},
                                        literal::SKIP, literal::SKIP, {{identity, literal::REMOVE}}, literal::SKIP,
                                        literal::SKIP, literal::SKIP, {{identity, "inproc://tie-first"}},
                                        {{identity, literal::REMOVE}}}),
        input<TSD<symbol, TS<string>>>({{{identity, "inproc://second"}},
                                        {{identity, "inproc://second-updated"}}, literal::SKIP, literal::SKIP,
                                        {{identity, literal::INVALID}}, {{identity, "inproc://second-again"}},
                                        literal::SKIP, {{identity, literal::REMOVE}},
                                        {{identity, "inproc://second-restored"}}, {{identity, literal::INVALID}},
                                        {{identity, "inproc://tie-second"}}, literal::SKIP}),
        input<TS<symbol>>({identity}));

    CHECK(actual.equals({"inproc://second", "inproc://second-updated", literal::SKIP, literal::SKIP,
                         "inproc://first-updated", literal::SKIP, "inproc://second-again",
                         literal::INVALID, "inproc://second-restored", literal::INVALID,
                         "inproc://tie-second", literal::SKIP}));
    CHECK(acknowledgements == 2);
}

TEST_CASE("native tick replay preserves combined nested directory registration deltas",
          "[feature:remote-service][feature:time-series-storage][feature:sampling][series:tsd]"
          "[transition:start]") {
    const auto identity = symbol{"directory_restart_echo"};
    const auto round_trip = graph([identity](wp<TSD<service_client_id_t, TSD<symbol, TS<string>>>> addresses) {
        const auto columns = bundle<DirectoryColumns>("addresses"_n = addresses);
        const auto registrations = combine(columns).as<TSD<service_client_id_t, TSB<DirectoryRegistration>>>();
        const auto encoded = serialise(registrations, "encoding"_n = native_tick)
                                 .as<TSB<SerialisedMessage>>();
        const auto message = bundle<ReceivedMessage>(
            "buffers"_n = encoded->buffers,
            "symbols"_n = nothing[type<TSD<i64, TS<symbol, TimeSeriesGuarantee::final>>>]());
        const auto replayed = deserialise[type<TSD<service_client_id_t, TSB<DirectoryRegistration>>>](
                                  message, "encoding"_n = native_tick)
                                  .as<TSD<service_client_id_t, TSB<DirectoryRegistration>>>();
        const auto registration = replayed[const_(service_client_id_t{1})].as<TSB<DirectoryRegistration>>();
        return registration->addresses[const_(identity)].as<TS<string>>();
    });

    const auto inserted_and_updated = run_graph(
        round_trip,
        input<TSD<service_client_id_t, TSD<symbol, TS<string>>>>(
            {{}, {{1, {{identity, "inproc://publisher"}}}}, {{1, {{identity, "inproc://publisher-updated"}}}}}));
    CHECK(inserted_and_updated.equals({literal::SKIP, "inproc://publisher", "inproc://publisher-updated"}));

    const auto select_registered_clients = graph([&](wp<TSD<service_client_id_t, TSD<symbol, TS<string>>>> addresses,
                                                     wp<TSS<service_client_id_t>> selected_clients) {
        return round_trip(addresses[selected_clients]
                              .as<TSD<service_client_id_t, TSD<symbol, TS<string>>>>());
    });
    const auto selected_existing_address = run_graph(
        select_registered_clients,
        input<TSD<service_client_id_t, TSD<symbol, TS<string>>>>(
            {{{1, {{identity, "inproc://publisher"}}}}, literal::SKIP}),
        input<TSS<service_client_id_t>>({{}, {1}}));
    CHECK(selected_existing_address.equals({literal::SKIP, "inproc://publisher"}));
}

TEST_CASE("remote service discovery can itself use the remote transport",
          "[feature:remote-service][feature:service][feature:protocol][shape:nested]") {
    const auto echo = service<auto(TS<i64>) -> TS<i64>>{"client_echo", {"value"}};
    auto published = RemoteServices{};
    published.publish("public_echo", echo);

    auto transports = RemoteTransports{};
    protocol::register_in_process_remote_transport(transports);
    auto catalogue = ServiceCatalogue{};
    transports.register_services(catalogue);
    register_remote_directory(catalogue, "inproc://directory", transports);
    remote_service(catalogue, echo, "public_echo", transports);

    auto wiring = GraphWiring{};
    {
        const auto context = WiringContext{wiring};
        advertise_services(published, "inproc://echo-server");
        const auto observe = node([](In<TS<i64>>) {});
        observe(echo("value"_n = const_(i64{1})));
    }
    wiring.finalize(catalogue);
    const auto compiled = CompiledGraph{wiring};
    CHECK(compiled.node_count() > 0);
}

TEST_CASE("publisher registration and discovery recover after a directory restart",
          "[feature:remote-service][feature:service][feature:protocol][transition:restart]") {
    const auto echo = service<auto(TS<i64>) -> TS<i64>>{"directory_restart_echo", {"value"}};
    const auto reconnect_options =
        protocol::ReconnectOptions{.initial_delay = std::chrono::microseconds{1},
                                   .max_delay = std::chrono::microseconds{4}};
    auto directory_transports = RemoteTransports{};
    protocol::register_in_process_remote_transport(directory_transports, reconnect_options);

    auto directory_catalogue = ServiceCatalogue{};
    auto directory_implementations = directory_catalogue.register_multiservice(remote_service_directory_impl());
    directory_implementations.register_impl(discover_service);
    directory_implementations.register_impl(register_services);
    auto directory_services = RemoteServices{};
    directory_services.publish("discover_service", discover_service);
    directory_services.publish("register_services", register_services);
    const auto directory_handler =
        remote_service_handler(directory_services, directory_transports, symbol{"inproc"});
    auto directory_wiring = GraphWiring{};
    {
        const auto context = WiringContext{directory_wiring};
        protocol::in_process_handler("inproc://service-directory", directory_handler)();
    }
    directory_wiring.finalize(directory_catalogue);
    const auto directory_compiled = CompiledGraph{directory_wiring};
    auto directory_global_state = GlobalState{};
    auto directory_runtime = RuntimeGraph{directory_compiled, directory_global_state};

    auto server_catalogue = ServiceCatalogue{};
    auto server_transports = RemoteTransports{};
    protocol::register_in_process_remote_transport(server_transports, reconnect_options);
    server_transports.register_services(server_catalogue);
    register_remote_directory(server_catalogue, "inproc://service-directory", server_transports);
    server_catalogue.register_impl(
        echo, graph([](wp<TSD<service_client_id_t, TS<i64>>, "value"_n> value) { return value; }));
    auto published = RemoteServices{};
    published.publish("directory_restart_echo", echo);
    const auto service_handler = remote_service_handler(published, server_transports, symbol{"inproc"});
    auto advertised_address_writer = Queue{};
    auto server_wiring = GraphWiring{};
    {
        const auto context = WiringContext{server_wiring};
        protocol::in_process_handler("inproc://directory-restart-echo", service_handler)();
        const auto advertised_address = queue<TS<string>>(
            start = [&](Queue queue) { advertised_address_writer = std::move(queue); })();
        advertise_services(published, advertised_address);
    }
    server_wiring.finalize(server_catalogue);
    const auto server_compiled = CompiledGraph{server_wiring};
    auto server_global_state = GlobalState{};
    auto server_runtime = RuntimeGraph{server_compiled, server_global_state};

    auto client_catalogue = ServiceCatalogue{};
    auto client_transports = RemoteTransports{};
    protocol::register_in_process_remote_transport(client_transports, reconnect_options);
    client_transports.register_services(client_catalogue);
    register_remote_directory(client_catalogue, "inproc://service-directory", client_transports);
    remote_service(client_catalogue, echo, "directory_restart_echo", client_transports);
    auto request_writer = Queue{};
    auto replies = std::vector<i64>{};
    auto discovered_address_is_valid = false;
    auto client_wiring = GraphWiring{};
    {
        const auto context = WiringContext{client_wiring};
        const auto requests = queue<TS<i64>>(
            start = [&](Queue queue) { request_writer = std::move(queue); })();
        const auto record_reply = node([&](In<TS<i64>> reply) {
            if (reply.modified() && reply.valid()) {
                replies.push_back(*reply);
            }
        });
        const auto record_address = node([&](In<TS<string>, optional> address) {
            if (address.modified()) {
                discovered_address_is_valid = address.valid();
            }
        });
        record_address(discover_service(const_(remote_service_identity("directory_restart_echo", echo))));
        record_reply(echo("value"_n = requests));
    }
    client_wiring.finalize(client_catalogue);
    const auto client_compiled = CompiledGraph{client_wiring};
    auto client_global_state = GlobalState{};
    auto client_runtime = RuntimeGraph{client_compiled, client_global_state};

    auto directory_time = MIN_DT + EvaluationTime::duration{1};
    auto server_time = directory_time;
    auto client_time = directory_time;
    directory_runtime.start(directory_time);
    client_runtime.start(client_time);
    const auto evaluate = [](RuntimeGraph &runtime, EvaluationTime &evaluation_time) {
        if (const auto next = runtime.next_scheduled_time(); next && *next > evaluation_time) {
            evaluation_time = *next;
        } else {
            evaluation_time += EvaluationTime::duration{1};
        }
        runtime.evaluate(evaluation_time);
    };
    const auto evaluate_directory_and_client = [&](RuntimeGraph &directory, std::size_t cycles) {
        for (auto cycle = std::size_t{}; cycle < cycles; ++cycle) {
            evaluate(directory, directory_time);
            evaluate(client_runtime, client_time);
        }
    };
    const auto evaluate_all = [&](RuntimeGraph &directory, std::size_t cycles) {
        for (auto cycle = std::size_t{}; cycle < cycles; ++cycle) {
            evaluate(directory, directory_time);
            evaluate(server_runtime, server_time);
            evaluate(client_runtime, client_time);
        }
    };

    REQUIRE(request_writer.write(literal::TimeSeriesLiteral(i64{41})));
    evaluate_directory_and_client(directory_runtime, 32);
    CHECK(replies.empty());
    CHECK_FALSE(discovered_address_is_valid);

    server_runtime.start(server_time);
    evaluate_all(directory_runtime, 24);
    CHECK(replies.empty());
    CHECK_FALSE(discovered_address_is_valid);

    REQUIRE(advertised_address_writer.write(
        literal::TimeSeriesLiteral(std::string{"inproc://directory-restart-echo"})));
    evaluate_all(directory_runtime, 48);
    CHECK(discovered_address_is_valid);
    REQUIRE(replies == std::vector<i64>{41});
    REQUIRE(discovered_address_is_valid);

    directory_runtime.stop();
    for (auto cycle = std::size_t{}; cycle < 8; ++cycle) {
        evaluate(server_runtime, server_time);
        evaluate(client_runtime, client_time);
    }
    CHECK_FALSE(discovered_address_is_valid);
    auto restarted_directory_global_state = GlobalState{};
    auto restarted_directory = RuntimeGraph{directory_compiled, restarted_directory_global_state};
    restarted_directory.start(directory_time);
    evaluate_all(restarted_directory, 64);

    REQUIRE(request_writer.write(literal::TimeSeriesLiteral(i64{42})));
    evaluate_all(restarted_directory, 48);
    CHECK(replies == std::vector<i64>{41, 42});
    CHECK(discovered_address_is_valid);

    REQUIRE(advertised_address_writer.write(literal::TimeSeriesLiteral(literal::INVALID)));
    evaluate_all(restarted_directory, 16);
    CHECK_FALSE(discovered_address_is_valid);

    REQUIRE(advertised_address_writer.write(
        literal::TimeSeriesLiteral(std::string{"inproc://directory-restart-echo"})));
    evaluate_all(restarted_directory, 32);
    CHECK(discovered_address_is_valid);

    server_runtime.stop();
    evaluate_directory_and_client(restarted_directory, 16);
    CHECK_FALSE(discovered_address_is_valid);

    client_runtime.stop();
    restarted_directory.stop();
}
