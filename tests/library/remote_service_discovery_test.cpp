#include <hg/graph.hpp>
#include <hg/library/operators.hpp>
#include <hg/protocol/in_process_transport.hpp>
#include <hg/remote_service.hpp>
#include <hg/remote_service_discovery.hpp>
#include <hg/remote_transports.hpp>
#include <hg/run_graph.hpp>

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <utility>
#include <vector>

using namespace hg;
using namespace hg::literals;
using namespace hg::operators;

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

TEST_CASE("remote service discovery can itself use the remote transport",
          "[feature:remote-service][feature:service][feature:protocol][shape:nested]") {
    const auto echo = service<auto(TS<i64>) -> TS<i64>>{"client_echo", {"value"}};
    const auto echo_identity = remote_service_identity("public_echo", echo);

    auto transports = RemoteTransports{};
    protocol::register_in_process_remote_transport(transports);
    auto catalogue = ServiceCatalogue{};
    transports.register_services(catalogue);
    remote_service(catalogue, discover_service, "inproc://directory", "public_directory", transports);

    auto wiring = GraphWiring{};
    {
        const auto context = WiringContext{wiring};
        remote_service(catalogue, echo, discover_service(const_(echo_identity)).as<TS<string>>(), "public_echo",
                       transports);
        const auto observe = node([](In<TS<i64>>) {});
        observe(echo("value"_n = const_(i64{1})));
    }
    wiring.finalize(catalogue);
    const auto compiled = CompiledGraph{wiring};
    CHECK(compiled.node_count() > 0);
}
