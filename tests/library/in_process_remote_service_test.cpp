#include <hg/graph.hpp>
#include <hg/graph/compiled_graph.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/runtime_graph.hpp>
#include <hg/library/operators.hpp>
#include <hg/protocol/in_process_transport.hpp>
#include <hg/queue_node.hpp>
#include <hg/remote_service.hpp>
#include <hg/remote_service_discovery.hpp>
#include <hg/run_graph.hpp>
#include <hg/scalar/opaque.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace hg;
using namespace hg::literals;
using namespace hg::operators;

namespace {

struct NativePayload {
    static constexpr bool supports_byte_copy_initialization = true;

    std::shared_ptr<i64> value;
};

} // namespace

TEST_CASE("in-process remote services share an address and replace it without resending old requests",
          "[feature:remote-service][feature:protocol][scalar:opaque][encoding:native]"
          "[transition:update][transition:revalidation]") {
    const auto server_echo_a = service<auto(TS<Opaque<NativePayload>>) -> TS<Opaque<NativePayload>>>{
        "server_echo_a", {"value"}};
    const auto server_echo_b = service<auto(TS<Opaque<NativePayload>>) -> TS<Opaque<NativePayload>>>{
        "server_echo_b", {"value"}};
    const auto client_echo_a = service<auto(TS<Opaque<NativePayload>>) -> TS<Opaque<NativePayload>>>{
        "client_echo_a", {"value"}};
    const auto client_echo_b = service<auto(TS<Opaque<NativePayload>>) -> TS<Opaque<NativePayload>>>{
        "client_echo_b", {"value"}};
    const auto client_echo_followup =
        service<auto(TS<Opaque<NativePayload>>) -> TS<Opaque<NativePayload>>>{"client_echo_followup", {"value"}};

    auto transports = RemoteTransports{};
    protocol::register_in_process_remote_transport(
        transports, protocol::ReconnectOptions{.initial_delay = std::chrono::microseconds{1},
                                               .max_delay = std::chrono::microseconds{4}});

    auto server_catalogue = ServiceCatalogue{};
    const auto echo = graph([](wp<TSD<service_client_id_t, TS<Opaque<NativePayload>>>, "value"_n> value) {
        return value;
    });
    server_catalogue.register_impl(server_echo_a, echo);
    server_catalogue.register_impl(server_echo_b, echo);

    auto published = RemoteServices{};
    published.publish("opaque_echo_a", server_echo_a);
    published.publish("opaque_echo_b", server_echo_b);
    const auto service_handler = remote_service_handler(published, transports, symbol{"inproc"});
    auto first_handler_clients = i64{};
    auto second_handler_clients = i64{};
    const auto count_first_handler = node([&](i64 clients) { first_handler_clients = clients; });
    const auto count_second_handler = node([&](i64 clients) { second_handler_clients = clients; });
    const auto first_handler = graph([&](wp<TSD<i64, TSD<i64, TSB<ReceivedMessage>>>> clients) {
        count_first_handler(len_(clients));
        return service_handler(clients);
    });
    const auto second_handler = graph([&](wp<TSD<i64, TSD<i64, TSB<ReceivedMessage>>>> clients) {
        count_second_handler(len_(clients));
        return service_handler(clients);
    });

    auto server_wiring = GraphWiring{};
    {
        const auto context = WiringContext{server_wiring};
        protocol::in_process_handler("inproc://opaque-first", first_handler)();
        protocol::in_process_handler("inproc://opaque-second", second_handler)();
    }
    server_wiring.finalize(server_catalogue);
    const auto server_compiled = CompiledGraph{server_wiring};
    auto server_global_state = GlobalState{};
    auto server_runtime = RuntimeGraph{server_compiled, server_global_state};

    auto client_catalogue = ServiceCatalogue{};
    transports.register_services(client_catalogue);
    remote_service(client_catalogue, client_echo_a, "inproc://opaque-first", "opaque_echo_a", transports);
    remote_service(client_catalogue, client_echo_followup, "inproc://opaque-first", "opaque_echo_a", transports);

    auto directory_writer = Queue{};
    auto request_a_writer = Queue{};
    auto request_b_writer = Queue{};
    auto replies_a = std::vector<NativePayload>{};
    auto replies_b = std::vector<NativePayload>{};
    auto followup_replies = std::vector<NativePayload>{};
    auto invalidations_b = std::size_t{};

    auto client_wiring = GraphWiring{};
    {
        const auto context = WiringContext{client_wiring};
        const auto addresses = queue<TSD<symbol, TS<string>>>(
            start = [&](Queue queue) { directory_writer = std::move(queue); })();
        const auto request_a = queue<TS<Opaque<NativePayload>>>(
            start = [&](Queue queue) { request_a_writer = std::move(queue); })();
        const auto request_b = queue<TS<Opaque<NativePayload>>>(
            start = [&](Queue queue) { request_b_writer = std::move(queue); })();

        client_catalogue.register_impl(discover_service, remote_service_discovery_impl(addresses));
        const auto identity_b = remote_service_identity("opaque_echo_b", client_echo_b);
        remote_service(client_catalogue, client_echo_b,
                       discover_service(const_(identity_b)).as<TS<string>>(), "opaque_echo_b", transports,
                       retain_replies);
        const auto record_a = node([&](In<TS<Opaque<NativePayload>>> input) {
            if (input.modified() && input.valid()) {
                replies_a.push_back(input.value());
            }
        });
        const auto record_b = node([&](In<TS<Opaque<NativePayload>>, optional> input) {
            if (!input.modified()) {
                return;
            }
            if (input.valid()) {
                replies_b.push_back(input.value());
            } else {
                ++invalidations_b;
            }
        });
        const auto reply_a = client_echo_a("value"_n = request_a);
        const auto record_followup = node([&](In<TS<Opaque<NativePayload>>> input) {
            if (input.modified() && input.valid()) {
                followup_replies.push_back(input.value());
            }
        });
        record_a(reply_a);
        record_followup(client_echo_followup("value"_n = reply_a));
        record_b(client_echo_b("value"_n = request_b));
    }
    client_wiring.finalize(client_catalogue);
    const auto client_compiled = CompiledGraph{client_wiring};
    auto client_global_state = GlobalState{};
    auto client_runtime = RuntimeGraph{client_compiled, client_global_state};

    auto server_time = MIN_DT + EvaluationTime::duration{1};
    auto client_time = MIN_DT + EvaluationTime::duration{1};
    client_runtime.start(client_time);

    auto value_a = std::make_shared<i64>(101);
    auto value_b = std::make_shared<i64>(202);
    const auto identity_b = remote_service_identity("opaque_echo_b", client_echo_b);
    REQUIRE(directory_writer.write(literal::TimeSeriesLiteral({{identity_b, "unknown://unregistered"}})));
    REQUIRE(request_a_writer.write(
        literal::TimeSeriesLiteral(ScalarValue<Opaque<NativePayload>>{NativePayload{value_a}})));
    REQUIRE(request_b_writer.write(
        literal::TimeSeriesLiteral(ScalarValue<Opaque<NativePayload>>{NativePayload{value_b}})));

    const auto evaluate_next = [](RuntimeGraph &runtime, EvaluationTime &time) {
        if (const auto next = runtime.next_scheduled_time(); next && *next > time) {
            time = *next;
        } else {
            time += EvaluationTime::duration{1};
        }
        runtime.evaluate(time);
    };
    const auto evaluate_client = [&](std::size_t cycles) {
        for (auto cycle = std::size_t{}; cycle < cycles; ++cycle) {
            evaluate_next(client_runtime, client_time);
        }
    };
    const auto evaluate_both = [&](std::size_t cycles) {
        for (auto cycle = std::size_t{}; cycle < cycles; ++cycle) {
            evaluate_next(client_runtime, client_time);
            evaluate_next(server_runtime, server_time);
        }
    };

    evaluate_client(3);
    REQUIRE(replies_a.empty());
    REQUIRE(replies_b.empty());

    REQUIRE(directory_writer.write(literal::TimeSeriesLiteral({{identity_b, "inproc://opaque-first"}})));
    evaluate_client(3);
    REQUIRE(replies_a.empty());
    REQUIRE(replies_b.empty());

    server_runtime.start(server_time);
    evaluate_both(32);

    REQUIRE(replies_a.size() == 1);
    REQUIRE(replies_b.size() == 1);
    CHECK(first_handler_clients == 1);
    CHECK(second_handler_clients == 0);
    REQUIRE(followup_replies.size() == 1);
    CHECK(replies_a.front().value == value_a);
    CHECK(replies_b.front().value == value_b);
    CHECK(followup_replies.front().value == value_a);

    REQUIRE(directory_writer.write(literal::TimeSeriesLiteral({{identity_b, "inproc://opaque-second"}})));
    evaluate_both(8);
    CHECK(replies_a.size() == 1);
    CHECK(replies_b.size() == 1);
    CHECK(invalidations_b == 0);

    auto next_value_b = std::make_shared<i64>(203);
    REQUIRE(request_b_writer.write(
        literal::TimeSeriesLiteral(ScalarValue<Opaque<NativePayload>>{NativePayload{next_value_b}})));
    evaluate_both(8);

    REQUIRE(replies_a.size() == 1);
    REQUIRE(replies_b.size() == 2);
    CHECK(second_handler_clients >= 1);
    CHECK(invalidations_b == 0);
    CHECK(replies_b.back().value == next_value_b);

    client_runtime.stop();
    server_runtime.stop();
}
