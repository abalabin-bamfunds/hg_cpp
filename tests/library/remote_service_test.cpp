#include <hg/graph.hpp>
#include <hg/library/operators.hpp>
#include <hg/nested.hpp>
#include <hg/protocol.hpp>
#include <hg/remote_service.hpp>
#include <hg/run_graph.hpp>
#include <hg/service.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>

#include <array>
#include <stdexcept>
#include <string>

using namespace hg;
using namespace hg::literals;
using namespace hg::operators;

TEST_CASE("remote service proxy wiring preserves scalar filters", "[feature:remote-service][feature:service]") {
    const auto echo = service<auto(string, TS<i64>)->TS<i64>>{"remote_echo", {"label", "value"}};
    auto catalogue = ServiceCatalogue{};

    const auto protocol_stub = graph(
        "name"_n = "remote_service_protocol_stub",
        [](wp<TSD<i64, TSB<SerialisedMessage>>, "request"_n>,
           wp<TSD<i64, TSB<SerialisedMessage>>, "initial"_n>, symbol endpoint) {
            return nothing[type<TSD<i64, TSB<ReceivedMessage>>>]();
        });
    catalogue.register_impl(protocol::protocol_client, protocol_stub, "endpoint"_n = symbol{"loopback"});
    catalogue.register_impl(protocol::connection_ready,
                            graph([](symbol) { return const_(true); }),
                            "endpoint"_n = symbol{"loopback"});

    remote_service(catalogue, echo, "loopback", "public_echo", "label"_n = std::string{"west"});

    const auto increment = node([](i64 value) { return value + 1; });
    const auto client = graph("name"_n = "remote_echo_client", [&](wp<TS<i64>> value) {
        const auto first = echo("label"_n = std::string{"west"}, "value"_n = value);
        return echo("label"_n = std::string{"west"}, "value"_n = increment(first));
    });

    CHECK_NOTHROW(run_graph(client, GraphRunOptions{.services = &catalogue}, {1}));
}

TEST_CASE("connection-scoped tick replay samples current dictionary state after restart",
          "[feature:remote-service][feature:protocol][series:tsd][transition:restart]") {
    const auto round_trip = graph([](wp<TSD<i64, TS<i64>>> requests) {
        const auto encoded = serialise(requests).as<TSB<SerialisedMessage>>();
        const auto message = bundle<ReceivedMessage>(
            "buffers"_n = encoded->buffers,
            "symbols"_n = nothing[type<TSD<i64, TS<symbol, TimeSeriesGuarantee::final>>>]());
        return deserialise[type<TSD<i64, TS<i64>>>](message).as<TSD<i64, TS<i64>>>();
    });
    const auto tested = [&](wp<TSD<i64, TS<i64>>> requests, wp<TS<bool>> ready) {
        return nested(round_trip, ready, requests).as<TSD<i64, TS<i64>>>();
    };

    const auto actual = run_graph(
        tested,
        input<TSD<i64, TS<i64>>>({{{1, 10}, {2, 20}, {4, 40}}, {{1, 11}},
                                  {{1, 12}, {2, literal::REMOVE}, {3, 30}}, literal::SKIP}),
        input<TS<bool>>({true, true, false, true}));

    CHECK(actual.equals({{{1, 10}, {2, 20}, {4, 40}}, {{1, 11}}, literal::INVALID,
                         {{1, 12}, {3, 30}, {4, 40}}}));
}

TEST_CASE("remote service binding identity includes scalar arguments", "[feature:remote-service][feature:service]") {
    const auto echo = service<auto(TS<i64>, string)->TS<i64>>{"remote_echo", {"value", "label"}};
    auto published = RemoteServices{};
    published.publish("public_echo", echo, std::string{"east"});
    CHECK_NOTHROW(published.publish("public_echo", echo, "label"_n = std::string{"west"}));
    CHECK_THROWS_AS(published.publish("public_echo", echo, "label"_n = std::string{"east"}),
                    std::invalid_argument);

    CHECK_NOTHROW((void)remote_service_handler(published));
}

TEST_CASE("remote service handler rejects later publications through shared registry handles",
          "[feature:remote-service][feature:service][feature:wiring]") {
    const auto echo = service<auto(TS<i64>)->TS<i64>>{"remote_echo", {"value"}};
    auto published = RemoteServices{};
    auto shared = published;
    published.publish("first", echo);

    CHECK_NOTHROW((void)remote_service_handler(published));
    CHECK_THROWS_WITH(published.publish("second", echo),
                      "publish() must be called before remote_service_handler()");
    CHECK_THROWS_WITH(shared.publish("third", echo),
                      "publish() must be called before remote_service_handler()");
    CHECK_NOTHROW((void)remote_service_handler(shared));
}

TEST_CASE("empty remote service handler failure allows later publication",
          "[feature:remote-service][feature:service][feature:wiring]") {
    const auto echo = service<auto(TS<i64>)->TS<i64>>{"remote_echo", {"value"}};
    auto published = RemoteServices{};

    CHECK_THROWS_WITH(remote_service_handler(published),
                      "remote_service_handler requires at least one published service");
    CHECK_NOTHROW(published.publish("first", echo));
    CHECK_NOTHROW((void)remote_service_handler(published));
}

TEST_CASE("remote service scalar bindings normalize names, defaults, and types",
          "[feature:remote-service][feature:service]") {
    const auto defaults = std::array{WiringParameter{"label", std::string{"east"}},
                                     WiringParameter{"limit", i64{7}}};
    const auto echo = service<auto(TS<i64>, string, i64)->TS<i64>>{
        "remote_echo", {"value", "label", "limit"}, defaults};
    const auto supplied = std::array{WiringArgument{"limit"_n = i64{9}},
                                     WiringArgument{"label"_n = std::string{"west"}}};
    const auto entry = details::make_remote_service_entry(util::symbol{"public_echo"}, echo, supplied);

    REQUIRE(entry->scalar_arguments.size() == 2);
    CHECK(scalar_cast<string>(entry->scalar_arguments[0]).value() == "west");
    CHECK(scalar_cast<i64>(entry->scalar_arguments[1]).value() == 9);
    CHECK(entry->binding.text() ==
          "\"public_echo\"(value: TS<i64>, label: string, limit: i64) -> TS<i64> [string \"west\", i64 9]");

    const auto default_entry = details::make_remote_service_entry(util::symbol{"default_echo"}, echo, {});
    REQUIRE(default_entry->scalar_arguments.size() == 2);
    CHECK(scalar_cast<string>(default_entry->scalar_arguments[0]).value() == "east");
    CHECK(scalar_cast<i64>(default_entry->scalar_arguments[1]).value() == 7);
    CHECK(default_entry->binding.text() ==
          "\"default_echo\"(value: TS<i64>, label: string, limit: i64) -> TS<i64> [string \"east\", i64 7]");

    const auto invalid = std::array{WiringArgument{"label"_n = i64{1}}};
    CHECK_THROWS(details::make_remote_service_entry(util::symbol{"invalid_echo"}, echo, invalid));
}

TEST_CASE("remote service scalar collection identity ignores insertion order",
          "[feature:remote-service][feature:service][scalar:set][scalar:dict]") {
    const auto set_echo = service<auto(TS<i64>, Set<i64>)->TS<i64>>{"set_echo", {"value", "filters"}};
    const auto first_set = ScalarValue<Set<i64>>{std::vector<i64>{3, 1, 2}};
    const auto second_set = ScalarValue<Set<i64>>{std::vector<i64>{2, 3, 1}};
    auto set_services = RemoteServices{};
    set_services.publish("public_set_echo", set_echo, first_set);
    CHECK_THROWS_AS(set_services.publish("public_set_echo", set_echo, second_set), std::invalid_argument);

    const auto dictionary_echo = service<auto(TS<i64>, Dict<i64, string>)->TS<i64>>{
        "dictionary_echo", {"value", "filters"}};
    const auto first_dictionary = ScalarValue<Dict<i64, string>>{
        std::vector<std::pair<i64, std::string_view>>{{2, "two"}, {1, "one"}}};
    const auto second_dictionary = ScalarValue<Dict<i64, string>>{
        std::vector<std::pair<i64, std::string_view>>{{1, "one"}, {2, "two"}}};
    auto dictionary_services = RemoteServices{};
    dictionary_services.publish("public_dictionary_echo", dictionary_echo, first_dictionary);
    CHECK_THROWS_AS(dictionary_services.publish("public_dictionary_echo", dictionary_echo, second_dictionary),
                    std::invalid_argument);
}

TEST_CASE("remote service binding identity includes resolved generic types",
          "[feature:remote-service][feature:service][declaration:generic]") {
    using VALUE = ScalarVariable<"REMOTE_VALUE">;
    const auto echo = service<VALUE, auto(TS<VALUE>)->TS<VALUE>>{"generic_remote_echo", {"value"}};
    auto published = RemoteServices{};

    published.publish("public_echo", echo[type<VALUE> = type<i64>]);
    CHECK_NOTHROW(published.publish("public_echo", echo[type<VALUE> = type<float>]));
    CHECK_THROWS_AS(published.publish("public_echo", echo[type<VALUE> = type<i64>]), std::invalid_argument);

    CHECK_NOTHROW((void)remote_service_handler(published));
}
