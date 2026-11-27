#include <hg/graph.hpp>
#include <hg/graph/compiled_graph.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/library/operators.hpp>
#include <hg/map.hpp>
#include <hg/operators.hpp>
#include <hg/protocol.hpp>
#include <hg/protocol/framing.hpp>
#include <hg/remote_service.hpp>
#include <hg/remote_service_discovery.hpp>
#include <hg/run_graph.hpp>
#include <hg/service.hpp>
#include <hg/service_catalogue.hpp>
#include <hg/service_feedback.hpp>
#include <hg/web/client_auth.hpp>
#include <hg/web/http_server.hpp>
#include <hg/web/protocol.hpp>
#include <hg/web/websocket_client.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <exception>
#include <future>
#include <functional>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

using namespace hg;
using namespace hg::literals;
using namespace hg::operators;

namespace {

struct protocol_connection_observer {
    In<TSD<i64, TSB<ReceivedMessage>>> requests;
    State<bool> counted;
    Out<TS<bool>> connection_started;

    void evaluate() const {
        if (*counted) return;
        *counted = true;
        connection_started.set(true);
    }
};

const auto serialise_request = graph([](wp<TSB<ReceivedMessage>> message) {
    const auto value = deserialise[type<TS<symbol>>](message);
    return serialise(value).as<TSB<SerialisedMessage>>();
});

const auto process_protocol_clients = graph([](wp<TSD<i64, TSB<ReceivedMessage>>> requests) {
    return map(serialise_request, requests).as<TSD<i64, TSB<SerialisedMessage>>>();
});

const auto process_requests = graph([](wp<TSD<i64, TSD<i64, TSB<ReceivedMessage>>>> requests) {
    return map(process_protocol_clients, requests)
        .as<TSD<i64, TSD<i64, TSB<SerialisedMessage>>>>();
});

struct echo_protocol_websocket_client {
    In<TSB<web::WebSocketClientRequest<List<buffer>>::schema>> request;
    Out<TSB<web::WebSocketClientReply<List<buffer>>::schema>> reply;

    void evaluate() const {
        if (request->connect_request.valid() && request->connect_request.modified()) {
            const auto headers = ScalarValue<List<Tuple<string, string>>>{
                std::vector<std::pair<std::string, std::string>>{}};
            const auto body = ScalarValue<bytes>{std::span<const std::byte>{}};
            auto memory = allocator{};
            const auto response = bundle<web::HttpResponse>(
                memory, "status"_n = i64{101}, "headers"_n = headers.view(), "body"_n = body.view());
            reply->connect_response.set_value(response.view());
        }

        if (!request->message.valid() || !request->message.modified()) return;

        const auto message = request->message.value_view();
        reply->messages.set_value(ScalarValue<List<List<buffer>>>{std::array{message}});
        if (std::holds_alternative<protocol::ClientData>(protocol::decode(message))) {
            auto memory = allocator{};
            const auto close = bundle<web::WebSocketClose>(
                memory, "code"_n = i64{1000}, "reason"_n = std::string{"scripted close"});
            reply->close.set_value(close.view());
        }
    }
};

const auto echo_protocol_websocket_client_node = node<echo_protocol_websocket_client>();

struct no_protocol_server_setup {
    void operator()(ServiceCatalogue &) const noexcept {}
};

template <typename ClientGraph, typename ProcessingGraph = decltype(process_requests),
          typename ServerSetup = no_protocol_server_setup>
void run_protocol_loopback(bool reject_first_handshake, std::size_t close_after_client_data, ClientGraph client_graph,
                           web::ReconnectOptions reconnect_options, std::atomic<int> &connections, int &handshakes,
                           std::chrono::seconds client_run_time = std::chrono::seconds{5},
                           ProcessingGraph processing_graph = process_requests, ServerSetup server_setup = {},
                           std::function<bool()> should_close = {}) {
    auto server_catalogue = ServiceCatalogue{};
    server_setup(server_catalogue);
    web::register_http_server(server_catalogue);
    auto url_promise = std::promise<std::string>{};
    auto url_future = url_promise.get_future();
    auto url_published = false;
    auto server_failure = std::exception_ptr{};
    auto received_client_data = std::size_t{};
    const auto observe_connection = node<protocol_connection_observer>();
    const auto observed_process_requests = graph(
        [&, processing_graph](wp<TSD<i64, TSD<i64, TSB<ReceivedMessage>>>> requests) {
            const auto observe_connection_graph = graph([&](wp<TSD<i64, TSB<ReceivedMessage>>> clients) {
                const auto connection_started = observe_connection(clients);
                node([&](bool) { ++connections; })(connection_started);
            });
            map(observe_connection_graph, requests);
            return processing_graph(requests);
        });
    const auto protocol_response = web::protocol_handler(observed_process_requests);
    const auto server_handler = graph([&, reject_first_handshake, close_after_client_data, should_close](
                                          wp<TSD<i64, TSB<web::WebSocketServerRequest<List<buffer>>::schema>>> requests) {
        const auto responses = protocol_response(requests);
        const auto adjust_response = graph(
            [&, reject_first_handshake, close_after_client_data, should_close](
                wp<TSB<web::WebSocketServerRequest<List<buffer>>::schema>> request,
                wp<TSB<web::WebSocketResponse<List<buffer>>::schema>> response) {
                const auto reject_handshake = node([&handshakes, reject_first_handshake](
                                                        In<TS<Bundle<web::HttpServerRequest>>> connect_request,
                                                        Out<TS<bool>> reject) {
                    if (!connect_request.modified()) return;
                    const auto first_handshake = handshakes++ == 0;
                    reject.set(reject_first_handshake && first_handshake);
                })(request->connect_request).template as<TS<bool>>();
                const auto rejected_handshake = const_[type<SCALAR> = type<Bundle<web::HttpResponse>>](
                    Literal{{"status", i64{503}}, {"headers", {}}, {"body", std::span<const std::byte>{}}});
                const auto connect_response =
                    if_then_else(reject_handshake, rejected_handshake, response->connect_response);

                const auto close_value = const_[type<SCALAR> = type<Bundle<web::WebSocketClose>>](
                    Literal{{"code", i64{1000}}, {"reason", std::string{"test disconnect"}}});
                const auto close_after_data = node([&, close_after_client_data, should_close](
                                                       In<TS<List<buffer>>> frame, Out<TS<bool>> close) {
                    if (!frame.modified()) return;
                    if (should_close) {
                        if (should_close()) close.set(true);
                        return;
                    }
                    if (!close_after_client_data) return;
                    if (std::holds_alternative<protocol::ClientData>(protocol::decode(frame.value_view()))) {
                        if (++received_client_data == close_after_client_data) close.set(true);
                    }
                })(response->message).template as<TS<bool>>();
                const auto close = merge(response->close, sample(close_after_data, close_value));
                return bundle<web::WebSocketResponse<List<buffer>>::schema>(
                    "connect_response"_n = connect_response, "message"_n = response->message, "close"_n = close);
            });
        return map(adjust_response, requests, responses)
            .template as<TSD<i64, TSB<web::WebSocketResponse<List<buffer>>::schema>>>();
    });

    auto server = std::jthread([&](std::stop_token stop_token) {
        try {
            run_graph(
                [&] {
                    (void)web::websocket_handler("/protocol", server_handler)();
                    node([&](In<TS<string>> url) {
                        if (url_published) return;
                        url_published = true;
                        url_promise.set_value(std::string{url.value()});
                    })(web::websocket_server_url("/protocol"));
                },
                GraphRunOptions{.services = &server_catalogue,
                                .engine = EvaluationEngine::realtime,
                                .run_time = std::chrono::seconds{10},
                                .stop_token = stop_token});
        } catch (...) {
            server_failure = std::current_exception();
            if (!url_published) {
                url_published = true;
                url_promise.set_exception(server_failure);
            }
        }
    });

    if (url_future.wait_for(std::chrono::seconds{5}) != std::future_status::ready) {
        server.request_stop();
        server.join();
        throw std::runtime_error{"WebSocket server did not publish its URL"};
    }
    const auto url = url_future.get();

    auto client_catalogue = ServiceCatalogue{};
    web::register_client_transports(client_catalogue, "protocol-test");
    const auto endpoint = symbol{url};
    web::register_websocket_protocol_client(client_catalogue, endpoint, url, reconnect_options);
    auto client_stop = std::stop_source{};
    run_graph([&] { client_graph(endpoint, client_stop, client_catalogue); },
              GraphRunOptions{.services = &client_catalogue,
                              .engine = EvaluationEngine::realtime,
                              .run_time = client_run_time,
                              .stop_token = client_stop.get_token()});
    server.request_stop();
    server.join();
    if (server_failure) std::rethrow_exception(server_failure);
}

TEST_CASE("protocol handler composes with a WebSocket route",
          "[protocol][feature:websocket][feature:service][series:tsd]") {
    auto catalogue = ServiceCatalogue{};
    web::register_http_server(catalogue);

    auto wiring = GraphWiring{};
    {
        const auto context = WiringContext{wiring};
        (void)web::websocket_handler("/protocol", web::protocol_handler(process_requests))();
    }

    wiring.finalize(catalogue);
    const auto compiled = CompiledGraph{wiring};
    CHECK(compiled.node_count() > 0);
}

TEST_CASE("protocol client processes a reply-driven second request", "[protocol][feature:websocket][feature:service]") {
    auto connections = std::atomic<int>{};
    auto handshakes = 0;
    const auto value = symbol{"protocol.websocket.roundtrip"};
    auto received = std::optional<symbol>{};
    const auto client_graph = [&](symbol endpoint, std::stop_source &client_stop, ServiceCatalogue &) {
        const auto first_request = serialise(const_(value));
        const auto first_reply = protocol::protocol_client(first_request, endpoint);
        const auto next_request = serialise(deserialise[type<TS<symbol>>](first_reply));
        const auto second_reply = protocol::protocol_client(next_request, endpoint);
        node([&](symbol reply) {
            received = reply;
            client_stop.request_stop();
        })(deserialise[type<TS<symbol>>](second_reply));
    };

    run_protocol_loopback(false, false, client_graph, {}, connections, handshakes);

    REQUIRE(received.has_value());
    CHECK(*received == value);
    CHECK(connections.load() == 1);
}

TEST_CASE("remote service routes scalar bindings over one protocol connection",
          "[protocol][feature:websocket][feature:remote-service][feature:service]") {
    const auto echo = service<auto(string, TS<i64>)->TS<i64>>{"remote_web_echo", {"region", "value"}};
    const auto east = std::string{"east"};
    const auto west = std::string{"west"};
    auto published = RemoteServices{};
    published.publish("public_echo", echo, "region"_n = east);
    published.publish("public_echo", echo, "region"_n = west);
    const auto handler = remote_service_handler(published);

    const auto add_one = node([](i64 value) { return value + 1; });
    const auto east_implementation = graph(
        "name"_n = "remote_web_echo_east",
        [&](wp<TSD<service_client_id_t, TS<i64>>, "value"_n> requests,
            std::string_view region) { return map(add_one, requests); });
    const auto add_ten = node([](i64 value) { return value + 10; });
    const auto west_implementation = graph(
        "name"_n = "remote_web_echo_west",
        [&](wp<TSD<service_client_id_t, TS<i64>>, "value"_n> requests,
            std::string_view region) { return map(add_ten, requests); });

    auto connections = std::atomic<int>{};
    auto handshakes = 0;
    auto received = std::optional<i64>{};
    const auto client_graph = [&](symbol endpoint, std::stop_source &client_stop, ServiceCatalogue &catalogue) {
        remote_service(catalogue, echo, endpoint.text(), "public_echo", "region"_n = east);
        remote_service(catalogue, echo, endpoint.text(), "public_echo", "region"_n = west);

        const auto first = echo("region"_n = east, "value"_n = const_(i64{1}));
        const auto second = echo("region"_n = east, "value"_n = add_one(first));
        const auto third = echo("region"_n = west, "value"_n = add_one(second));
        node([&](i64 value) {
            received = value;
            client_stop.request_stop();
        })(third);
    };
    const auto server_setup = [&](ServiceCatalogue &catalogue) {
        catalogue.register_impl(echo, east_implementation, "region"_n = east);
        catalogue.register_impl(echo, west_implementation, "region"_n = west);
    };

    run_protocol_loopback(false, false, client_graph, {}, connections, handshakes, std::chrono::seconds{5}, handler,
                          server_setup);

    REQUIRE(received.has_value());
    CHECK(*received == 15);
    CHECK(connections.load() == 1);
}

TEST_CASE("remote transport routes WebSocket service replies",
          "[protocol][feature:websocket][feature:remote-service][feature:service]") {
    const auto echo = service<auto(TS<i64>)->TS<i64>>{"remote_web_transport_echo", {"value"}};
    auto published = RemoteServices{};
    published.publish("public_web_transport_echo", echo);

    auto server_transports = RemoteTransports{};
    web::register_remote_transport(server_transports);
    const auto handler = remote_service_handler(published, server_transports, symbol{"ws"});

    auto client_transports = RemoteTransports{};
    web::register_remote_transport(client_transports,
                                   {.initial_delay = std::chrono::milliseconds{1},
                                    .max_delay = std::chrono::milliseconds{4}});

    auto connections = std::atomic<int>{};
    auto handshakes = 0;
    auto received = std::optional<i64>{};
    const auto client_graph = [&](symbol address, std::stop_source &client_stop, ServiceCatalogue &catalogue) {
        client_transports.register_services(catalogue);
        remote_service(catalogue, echo, address.text(), "public_web_transport_echo", client_transports);
        const auto first = echo("value"_n = const_(i64{42}));
        node([&](i64 value) {
            received = value;
            client_stop.request_stop();
        })(echo("value"_n = first));
    };
    const auto add_one = node([](i64 value) { return value + 1; });
    const auto server_setup = [&](ServiceCatalogue &catalogue) {
        const auto implementation = graph([add_one](wp<TSD<service_client_id_t, TS<i64>>, "value"_n> requests) {
            return map(add_one, requests);
        });
        catalogue.register_impl(echo, implementation);
    };

    run_protocol_loopback(false, false, client_graph, {}, connections, handshakes, std::chrono::seconds{5}, handler,
                          server_setup);

    REQUIRE(received.has_value());
    CHECK(*received == 44);
    CHECK(connections.load() == 1);
}

TEST_CASE("remote transport routes reply-driven service calls with request resending",
          "[protocol][feature:websocket][feature:remote-service][feature:service]") {
    const auto echo = service<auto(TS<i64>) -> TS<i64>>{"remote_web_reconnect_echo", {"value"}};
    auto published = RemoteServices{};
    published.publish("public_web_reconnect_echo", echo);

    auto server_transports = RemoteTransports{};
    web::register_remote_transport(server_transports);
    const auto handler = remote_service_handler(published, server_transports, symbol{"ws"});

    auto client_transports = RemoteTransports{};
    web::register_remote_transport(client_transports,
                                   {.initial_delay = std::chrono::milliseconds{1},
                                    .max_delay = std::chrono::milliseconds{4}});

    auto connections = std::atomic<int>{};
    auto handshakes = 0;
    auto first_replies = std::vector<i64>{};
    auto received = std::optional<i64>{};
    const auto client_graph = [&](symbol address, std::stop_source &client_stop, ServiceCatalogue &catalogue) {
        client_transports.register_services(catalogue);
        remote_service(catalogue, echo, address.text(), "public_web_reconnect_echo", client_transports,
                       resend_requests);
        const auto first = echo("value"_n = const_(i64{42}));
        const auto second = echo("value"_n = first);
        node([&](i64 value) { first_replies.push_back(value); })(first);
        node([&](i64 value) {
            received = value;
            client_stop.request_stop();
        })(second);
    };

    auto server_requests = std::vector<i64>{};
    const auto add_one = node([&](i64 value) {
        server_requests.push_back(value);
        return value + 1;
    });
    const auto implementation = graph([add_one](wp<TSD<service_client_id_t, TS<i64>>, "value"_n> requests) {
        return map(add_one, requests);
    });
    const auto server_setup = [&](ServiceCatalogue &catalogue) { catalogue.register_impl(echo, implementation); };

    run_protocol_loopback(false, 0, client_graph,
                          {.initial_delay = std::chrono::milliseconds{1},
                           .max_delay = std::chrono::milliseconds{4}},
                          connections, handshakes, std::chrono::seconds{5}, handler, server_setup,
                          {});

    REQUIRE_FALSE(first_replies.empty());
    CHECK(first_replies.front() == 43);
    CHECK(server_requests == std::vector<i64>{42, 43});
    REQUIRE(received.has_value());
    CHECK(*received == 44);
    CHECK(connections.load() == 1);
    CHECK(handshakes == 1);
}

TEST_CASE("remote service resends its current request after reconnect",
          "[protocol][feature:websocket][feature:remote-service][feature:service][transition:restart]") {
    const auto echo = service<auto(TS<i64>)->TS<i64>>{"remote_reconnect_echo", {"value"}};
    auto published = RemoteServices{};
    published.publish("public_echo", echo);
    const auto handler = remote_service_handler(published);

    auto reply_sequence = i64{};
    auto server_request_ids = std::vector<i64>{};
    auto server_requests = std::vector<i64>{};
    const auto respond = node([&](i64 request, In<TS<service_client_id_t, TimeSeriesGuarantee::const_>> id) {
        server_request_ids.push_back(id.value());
        server_requests.push_back(request);
        return request + ++reply_sequence;
    });
    const auto implementation = graph(
        "name"_n = "remote_reconnect_echo_implementation",
        [&](wp<TSD<service_client_id_t, TS<i64>>, "value"_n> requests) {
            return map(respond, requests, "__key_arg__"_n = 1);
        });
    auto connections = std::atomic<int>{};
    auto handshakes = 0;
    auto replies = std::vector<i64>{};
    const auto client_graph = [&](symbol endpoint, std::stop_source &client_stop, ServiceCatalogue &catalogue) {
        remote_service(catalogue, echo, endpoint.text(), "public_echo", resend_requests);
        const auto reply = echo("value"_n = const_(i64{7}));
        node([&](i64 value) {
            replies.push_back(value);
            if (value == 9) client_stop.request_stop();
        })(reply);
    };
    const auto server_setup = [&](ServiceCatalogue &catalogue) { catalogue.register_impl(echo, implementation); };

    run_protocol_loopback(false, 1, client_graph,
                          {.initial_delay = std::chrono::milliseconds{100},
                           .max_delay = std::chrono::milliseconds{100}},
                          connections, handshakes, std::chrono::seconds{5}, handler, server_setup);

    CHECK((replies == std::vector<i64>{9} || replies == std::vector<i64>{8, 9}));
    REQUIRE(server_request_ids.size() == 2);
    CHECK(server_requests == std::vector<i64>{7, 7});
    CHECK(server_request_ids[0] != server_request_ids[1]);
    CHECK(connections.load() >= 2);
    CHECK(handshakes >= 2);
}

namespace {

struct retained_remote_reply_observer {
    In<TS<i64>> input;
    Out<TS<i64>> output;

    void evaluate() const { output.copy(input); }
    void on_invalidation() const {
        ++invalidation_count;
        output.invalidate();
    }

    inline static int invalidation_count{};
};

} // namespace

TEST_CASE("remote service retains one client's reply while another receives a reconnect reply",
          "[protocol][feature:websocket][feature:remote-service][feature:service][transition:restart]") {
    const auto echo = service<auto(TS<i64>)->TS<i64>>{"remote_retained_reply", {"value"}};
    auto published = RemoteServices{};
    published.publish("public_retained_reply", echo);
    const auto handler = remote_service_handler(published);

    for (const auto resend : {false, true}) {
        auto requests = std::vector<i64>{};
        auto second_request_count = std::size_t{};
        const auto respond = node([&](i64 request, In<TS<service_client_id_t, TimeSeriesGuarantee::const_>>) {
            requests.push_back(request);
            if (request == 71) return ++second_request_count == 1 ? i64{80} : i64{81};
            return i64{70};
        });
        const auto implementation = graph(
            "name"_n = "remote_retained_reply_implementation",
            [&](wp<TSD<service_client_id_t, TS<i64>>, "value"_n> values) {
                return map(respond, values, "__key_arg__"_n = 1);
            });

        auto connections = std::atomic<int>{};
        auto handshakes = 0;
        auto replies = std::vector<i64>{};
        auto retained_replies = std::vector<i64>{};
        auto disconnected_after_first_followup = false;
        retained_remote_reply_observer::invalidation_count = 0;
        const auto observe_retained_reply = node<retained_remote_reply_observer>();
        const auto client_graph = [&](symbol endpoint, std::stop_source &client_stop, ServiceCatalogue &catalogue) {
            if (resend) {
                remote_service(catalogue, echo, endpoint.text(), "public_retained_reply", retain_replies,
                               resend_requests);
            } else {
                remote_service(catalogue, echo, endpoint.text(), "public_retained_reply", retain_replies);
            }
            const auto ready_count = count(if_true(protocol::connection_ready(endpoint)));
            const auto reconnect_tick =
                delay(if_true(ready_count == i64{2}), timedelta_t{100'000});
            const auto request = merge(
                const_(i64{7}), sample(reconnect_tick, const_(i64{7})));
            const auto first = echo("value"_n = request);
            const auto second = echo("value"_n = first + i64{1});
            node([&](i64 value) { retained_replies.push_back(value); })(observe_retained_reply(first));
            node([&](i64 value) {
                replies.push_back(value);
                if (value == 81) client_stop.request_stop();
            })(second);
        };
        const auto server_setup = [&](ServiceCatalogue &catalogue) { catalogue.register_impl(echo, implementation); };
        const auto close_after_first_followup = [&] {
            if (disconnected_after_first_followup || second_request_count != 1) return false;
            disconnected_after_first_followup = true;
            return true;
        };

        run_protocol_loopback(false, 0, client_graph,
                              {.initial_delay = std::chrono::milliseconds{100},
                               .max_delay = std::chrono::milliseconds{100}},
                              connections, handshakes, std::chrono::seconds{5}, handler, server_setup,
                              close_after_first_followup);

        INFO("resend_requests=" << resend);
        REQUIRE((replies == std::vector<i64>{81} || replies == std::vector<i64>{80, 81}));
        REQUIRE(!retained_replies.empty());
        CHECK(retained_replies.front() == 70);
        CHECK(replies.back() == 81);
        CHECK(retained_remote_reply_observer::invalidation_count == 0);
        CHECK(std::ranges::count(requests, i64{71}) >= 2);
        CHECK(connections.load() >= 2);
        CHECK(handshakes >= 2);
    }
}

namespace {

struct reconnecting_collection_request {
    In<TS<bool>, optional> disconnected;
    In<TS<bool>, optional> reconnected;
    Out<TSD<i64, TS<i64>>> output;
    State<bool> updated_while_disconnected;
    State<bool> updated_after_reconnect;

    void start() const {
        output[1].set(10);
        output[2].set(20);
        output[4].set(40);
    }

    void evaluate() const {
        if (disconnected.modified() && !*updated_while_disconnected) {
            *updated_while_disconnected = true;
            output[1].set(15);
            output.erase(2);
            output[5].set(50);
        }
        if (!reconnected.modified() || *updated_after_reconnect) return;
        *updated_after_reconnect = true;
        output[1].set(11);
        output.erase(2);
        output[3].set(30);
        output.erase(5);
    }
};

} // namespace

TEST_CASE("remote service waits for a new collection tick after reconnect and sends its current state",
          "[protocol][feature:websocket][feature:remote-service][feature:service][series:tsd]"
          "[transition:restart][transition:addition][transition:removal]") {
    const auto lookup = service<auto(TSD<i64, TS<i64>>)->TS<i64>>{"remote_collection_reconnect", {"values"}};
    auto published = RemoteServices{};
    published.publish("public_collection", lookup);
    const auto handler = remote_service_handler(published);

    using Snapshot = std::vector<std::pair<i64, i64>>;
    auto requests = std::vector<std::pair<i64, Snapshot>>{};
    const auto respond = node([&](In<TSD<i64, TS<i64>>> values,
                                  In<TS<service_client_id_t, TimeSeriesGuarantee::const_>> client_id,
                                  Out<TS<i64>> reply) {
        if (!values.modified()) return;
        auto snapshot = Snapshot{};
        auto total = i64{};
        values.for_each_key([&](const auto &key) {
            const auto value = values[key];
            if (!value.valid()) return;
            snapshot.emplace_back(key.value(), value.value());
            total += value.value();
        });
        std::ranges::sort(snapshot);
        requests.emplace_back(client_id.value(), std::move(snapshot));
        reply.set(total);
    });
    const auto implementation = graph(
        "name"_n = "remote_collection_reconnect_implementation",
        [&](wp<TSD<service_client_id_t, TSD<i64, TS<i64>>>, "values"_n> values) {
            return map(respond, values, "__key_arg__"_n = 1);
        });

    auto connections = std::atomic<int>{};
    auto handshakes = 0;
    auto replies = std::vector<i64>{};
    const auto collection_source = node<reconnecting_collection_request>();
    const auto client_graph = [&](symbol endpoint, std::stop_source &client_stop, ServiceCatalogue &catalogue) {
        remote_service(catalogue, lookup, endpoint.text(), "public_collection");
        const auto ready = protocol::connection_ready(endpoint);
        const auto ready_count = count(if_true(ready));
        const auto disconnected = if_true(ready_count >= i64{1} && ready == false);
        const auto reconnect_tick = delay(if_true(ready_count == i64{2}), timedelta_t{100'000});
        const auto reply = lookup(collection_source(disconnected, reconnect_tick));
        node([&](i64 value) {
            replies.push_back(value);
            if (value == 81) client_stop.request_stop();
        })(reply);
    };
    const auto server_setup = [&](ServiceCatalogue &catalogue) { catalogue.register_impl(lookup, implementation); };

    run_protocol_loopback(false, 1, client_graph,
                          {.initial_delay = std::chrono::milliseconds{100},
                           .max_delay = std::chrono::milliseconds{100}},
                          connections, handshakes, std::chrono::seconds{5}, handler, server_setup);

    REQUIRE(requests.size() == 2);
    CHECK(requests[0].second == Snapshot{{1, 10}, {2, 20}, {4, 40}});
    CHECK(requests[1].second == Snapshot{{1, 11}, {3, 30}, {4, 40}});
    CHECK(requests[0].first != requests[1].first);
    CHECK((replies == std::vector<i64>{81} || replies == std::vector<i64>{70, 81}));
    CHECK(connections.load() >= 2);
    CHECK(handshakes >= 2);
}

TEST_CASE("protocol client decodes final data arriving with disconnect",
          "[protocol][feature:websocket][feature:service][scalar:symbol][transition:disconnect]") {
    auto catalogue = ServiceCatalogue{};
    const auto binary_websocket_client =
        web::websocket_client[type<web::WEBSOCKET_PAYLOAD> = type<List<buffer>>];
    const auto implementation = graph(
        "name"_n = "echo_protocol_websocket_client",
        [](wp<TSD<service_client_id_t, TSB<web::WebSocketClientRequest<List<buffer>>::schema>>, "request"_n>
               requests) {
            return map(echo_protocol_websocket_client_node, requests)
                .as<TSD<service_client_id_t, TSB<web::WebSocketClientReply<List<buffer>>::schema>>>();
        });
    catalogue.register_impl(binary_websocket_client,
                            feedback_service_implementation(binary_websocket_client, implementation));

    const auto endpoint = symbol{"scripted-protocol-client"};
    web::register_websocket_protocol_client(catalogue, endpoint, "ws://example.test/protocol",
                                             {.initial_delay = std::chrono::milliseconds{100},
                                              .max_delay = std::chrono::milliseconds{100}});

    const auto expected = symbol{"protocol.websocket.final_reply"};
    auto received = std::optional<symbol>{};
    auto stop = std::stop_source{};
    run_graph(
        [&] {
            const auto request = serialise(const_(expected));
            const auto reply = protocol::protocol_client(request, endpoint);
            node([&](symbol value) {
                received = value;
                stop.request_stop();
            })(deserialise[type<TS<symbol>>](reply));
        },
        GraphRunOptions{.services = &catalogue,
                        .run_time = std::chrono::seconds{2},
                        .stop_token = stop.get_token()});

    REQUIRE(received.has_value());
    CHECK(*received == expected);
}

TEST_CASE("protocol client retries a rejected handshake and resets symbols after disconnect",
          "[protocol][feature:websocket][feature:service][series:tsd][scalar:symbol]") {
    auto connections = std::atomic<int>{};
    auto handshakes = 0;
    auto received = std::vector<symbol>{};
    const auto opening = symbol{"protocol.websocket.reconnect_opening"};
    const auto request = symbol{"protocol.websocket.reconnect_request"};
    const auto client_graph = [&](symbol endpoint, std::stop_source &client_stop, ServiceCatalogue &) {
        const auto initial = serialise(const_(opening));
        const auto outgoing = serialise(const_(request));
        const auto replies = protocol::protocol_client(outgoing, endpoint, "initial"_n = initial);
        const auto decoded = deserialise[type<TS<symbol>>](replies);
        node([&](symbol reply) {
            received.push_back(reply);
        })(decoded);
        (void)client_stop;
    };

    run_protocol_loopback(true, 2, client_graph,
                          {.initial_delay = std::chrono::milliseconds{100},
                           .max_delay = std::chrono::milliseconds{100}},
                          connections, handshakes, std::chrono::seconds{2});

    REQUIRE(received.size() >= 3);
    CHECK(received[0] == opening);
    CHECK(received[1] == request);
    CHECK(received[2] == opening);
    CHECK(received.size() == 3);
    CHECK(handshakes >= 3);
    CHECK(connections.load() >= 2);
}

TEST_CASE("WebSocket server URL is published through remote service discovery",
          "[feature:protocol][feature:websocket][feature:remote-service][feature:service]") {
    const auto echo = service<auto(TS<i64>) -> TS<i64>>{"websocket_discovery_echo", {"value"}};
    const auto identity = remote_service_identity("websocket_discovery_echo", echo);
    auto published = RemoteServices{};
    published.publish("websocket_discovery_echo", echo);

    auto catalogue = ServiceCatalogue{};
    web::register_http_server(catalogue);
    auto directory = catalogue.register_multiservice(remote_service_directory_impl());
    directory.register_impl(register_services);
    directory.register_impl(discover_service);

    const auto capture = node([](In<TS<bool>> registered, In<TS<string>, optional> address) {
        return registered.valid() && *registered && address.valid() &&
               address.value().starts_with("ws://127.0.0.1:") && address.value().ends_with("/protocol");
    });
    const auto advertised = graph([&] {
        const auto registered = advertise_services(published, web::websocket_server_url("/protocol"));
        const auto address = discover_service(const_(identity));
        return capture(registered, address);
    });
    const auto actual = run_graph(advertised,
                                  GraphRunOptions{.services = &catalogue,
                                                  .engine = EvaluationEngine::simulation});

    auto found_ready_address = false;
    for (auto index = std::size_t{}; index < actual.size(); ++index) {
        const auto result = actual[index];
        if (result && scalar_cast<bool>(result->view()).value()) {
            found_ready_address = true;
            break;
        }
    }
    CHECK(found_ready_address);
}

TEST_CASE("protocol WebSocket client validates reconnect delays", "[protocol][feature:websocket]") {
    auto catalogue = ServiceCatalogue{};
    const auto endpoint = symbol{"protocol-test"};
    CHECK_THROWS_AS(web::register_websocket_protocol_client(
                        catalogue, endpoint, "ws://localhost", {.initial_delay = timedelta_t{}}),
                    std::invalid_argument);
    CHECK_THROWS_AS(web::register_websocket_protocol_client(
                        catalogue, endpoint, "ws://localhost",
                        {.initial_delay = std::chrono::milliseconds{200},
                         .max_delay = std::chrono::milliseconds{100}}),
                    std::invalid_argument);
}

} // namespace
