#include <hg/graph.hpp>
#include <hg/library.hpp>
#include <hg/library/operators.hpp>
#include <hg/node.hpp>
#include <hg/operators.hpp>
#include <hg/queue_node.hpp>
#include <hg/run_graph.hpp>
#include <hg/scalar/bundle/value.hpp>
#include <hg/scalar/list/scalar.hpp>
#include <hg/scalar/tuple/scalar.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/util/scope_exit.hpp>
#include <hg/web/client_auth.hpp>
#include <hg/web/http_server.hpp>
#include <hg/web/websocket_client.hpp>

#include "../src/websocket_client_output.hpp"
#include "../src/websocket_client_runtime.hpp"
#include "../src/websocket_client_source_replies.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include <cstdlib>

using namespace hg;
using namespace hg::literals;
using namespace hg::web;

namespace {

using Header = Tuple<string, string>;
using HeaderValues = std::vector<std::pair<std::string, std::string>>;

struct WebSocketRuntimeSource {
    Scalar<Opaque<WebSocketClientOptions>> options;
    State<WebSocketClientRuntime *> runtime_state;
    Out<TSB<hg::web::details::WebSocketClientOutput>> output;

    static constexpr bool uses_queue = true;
    static constexpr bool deduplicate_wiring = false;

    void start(EvaluationContext *context) const {
        auto output_queue = context->runtime_graph().make_queue(context->node_index());
        auto runtime = std::make_unique<WebSocketClientRuntime>(options.value(), std::move(output_queue));
        output->runtime.set(runtime.get());
        *runtime_state = runtime.release();
    }

    void stop() const noexcept { delete std::exchange(*runtime_state, nullptr); }
    void finalize() const noexcept { delete std::exchange(*runtime_state, nullptr); }
};

const auto websocket_runtime_source = node<WebSocketRuntimeSource>();

const auto discard_websocket_runtime_messages = node([](In<TSD<i64, TSD<i64, TS<List<bytes>>>>>) {});

ScalarValue<Bundle<WebSocketConnectRequest>> make_connect_request(std::string url) {
    const auto headers = ScalarValue<List<Header>>{HeaderValues{{"Sec-WebSocket-Protocol", "chat"}}};
    auto memory = allocator{};
    return bundle<WebSocketConnectRequest>(memory, "url"_n = url, "headers"_n = headers.view());
}

ScalarValue<Bundle<WebSocketClose>> make_close(i64 code, std::string_view reason) {
    auto memory = allocator{};
    return bundle<WebSocketClose>(memory, "code"_n = code, "reason"_n = reason);
}

ScalarValue<Bundle<HttpResponse>> make_http_response(i64 status, HeaderValues headers, std::string_view body) {
    const auto header_values = ScalarValue<List<Header>>{headers};
    const auto body_bytes = std::span<const std::byte>{reinterpret_cast<const std::byte *>(body.data()), body.size()};
    const auto body_value = ScalarValue<bytes>{body_bytes};
    auto memory = allocator{};
    return bundle<HttpResponse>(memory, "status"_n = status, "headers"_n = header_values.view(),
                                "body"_n = body_value.view());
}

std::vector<std::byte> copy_bytes(Scalar<bytes> value) {
    const auto bytes = value.value();
    return {bytes.begin(), bytes.end()};
}

std::string test_data_file(std::string_view filename) {
    return (std::filesystem::path{__FILE__}.parent_path() / "data" / filename).string();
}

int set_environment_variable(const char *name, const char *value) {
#if defined(_WIN32)
    return _putenv_s(name, value ? value : "");
#else
    return value ? setenv(name, value, 1) : unsetenv(name);
#endif
}

struct WssResult {
    i64 status{};
    std::string failure;
    std::vector<std::byte> message;
};

WssResult run_wss_attempt(WebSocketClientOptions options, std::string_view host) {
    auto catalogue = ServiceCatalogue{};
    register_http_server(catalogue, ServerOptions{.tls = ServerTlsOptions{
                                    test_data_file("test_server_cert.pem"),
                                    test_data_file("test_server_key.pem")}});
    catalogue.register_impl(websocket_client, websocket_client_impl(std::move(options)), {});

    auto writer = Queue{};
    const auto requests = queue<TSB<BinaryWebSocketClientRequest>>(
        start = [&](Queue queue) { writer = std::move(queue); });
    const auto handler = graph([](wp<TSB<WebSocketServerRequest<bytes>::schema>> request) {
        const auto handshake = make_http_response(101, {}, {});
        return bundle<WebSocketResponse<bytes>::schema>(
            "connect_response"_n = operators::const_(handshake.view()),
            "message"_n = operators::emit(request->messages),
            "close"_n = operators::nothing[type<TS<Bundle<WebSocketClose>>>]());
    });
    const auto route = websocket_handler("/socket", handler);

    auto stop = std::stop_source{};
    auto submitted = false;
    auto result = WssResult{};
    const auto submit = node([&](In<TS<i64>> port) {
        if (submitted) return;
        submitted = true;
        const auto url = "wss://" + std::string{host} + ":" + std::to_string(*port) + "/socket";
        const auto request = make_connect_request(url);
        const auto message = std::array{std::byte{0x6a}};
        if (!writer.write(literal::TimeSeriesLiteral{{"connect_request", request.view()},
                                                     {"message", literal::ScalarLiteral(
                                                                     std::span<const std::byte>{message})}})) {
            throw std::runtime_error{"could not queue the WSS connection request"};
        }
    });
    const auto collect = node([&](In<TSB<BinaryWebSocketClientReply>> reply) {
        if (reply->connect_response.valid() && reply->connect_response.modified()) {
            const auto response = reply->connect_response.value();
            result.status = scalar_cast<i64>(response[0]).value();
            if (result.status != 101) {
                const auto body = scalar_cast<bytes>(response[2]).value();
                result.failure.assign(reinterpret_cast<const char *>(body.data()), body.size());
                stop.request_stop();
            }
        }
        if (reply->messages.valid() && reply->messages.modified()) {
            const auto messages = reply->messages.value_view();
            if (messages.size() != 0) result.message = copy_bytes(messages[0]);
            stop.request_stop();
        }
    });

    run_graph(
        [&] {
            (void)route();
            const auto port = http_server();
            submit(port);
            collect(websocket_client(requests()));
        },
        GraphRunOptions{.services = &catalogue,
                        .engine = EvaluationEngine::realtime,
                        .run_time = std::chrono::seconds{3},
                        .stop_token = stop.get_token()});
    return result;
}

} // namespace

TEST_CASE("WSS verifies certificates and hostnames and exchanges messages", "[feature:websocket][feature:tls]") {
    const auto unknown_by_system = run_wss_attempt(WebSocketClientOptions{}, "localhost");
    CHECK(unknown_by_system.status == 599);

    const auto trusted = WebSocketClientOptions{.ca_file = test_data_file("test_server_cert.pem")};
    const auto connected = run_wss_attempt(trusted, "localhost");
    CHECK(connected.status == 101);
    CHECK(connected.message == std::vector<std::byte>{std::byte{0x6a}});

    const auto wrong_host = run_wss_attempt(trusted, "127.0.0.1");
    CHECK(wrong_host.status == 599);
    CHECK(wrong_host.failure.find("certificate") != std::string::npos);

    const auto wrong_dns_name = run_wss_attempt(trusted, "localhost.");
    CHECK(wrong_dns_name.status == 599);
    CHECK(wrong_dns_name.failure.find("certificate") != std::string::npos);

    const auto untrusted = WebSocketClientOptions{.ca_file = test_data_file("test_wrong_ca.pem")};
    const auto unknown_ca = run_wss_attempt(untrusted, "localhost");
    CHECK(unknown_ca.status == 599);
    CHECK(unknown_ca.failure.find("certificate") != std::string::npos);
}

TEST_CASE("WSS uses system CA paths by default and excludes them for ca_file", "[feature:websocket][feature:tls]") {
    const auto previous = std::getenv("SSL_CERT_FILE");
    const auto previous_value = previous ? std::optional<std::string>{previous} : std::nullopt;
    const auto trusted_ca = test_data_file("test_server_cert.pem");
    REQUIRE(set_environment_variable("SSL_CERT_FILE", trusted_ca.c_str()) == 0);
    const auto restore = util::scope_exit{[&]() noexcept {
        (void)set_environment_variable("SSL_CERT_FILE", previous_value ? previous_value->c_str() : nullptr);
    }};
    const auto trusted_by_system = run_wss_attempt(WebSocketClientOptions{}, "localhost");
    CHECK(trusted_by_system.status == 101);

    const auto explicitly_untrusted = run_wss_attempt(
        WebSocketClientOptions{.ca_file = test_data_file("test_wrong_ca.pem")}, "localhost");
    CHECK(explicitly_untrusted.status == 599);
}

TEST_CASE("WebSocket client runtime rejects a base-only authentication value",
          "[feature:websocket][feature:auth]") {
    auto memory = allocator{};
    const auto auth = bundle<Auth>(memory);
    auto stop = std::stop_source{};
    auto status = i64{};
    auto body = std::string{};
    auto active_sequence = i64{};
    auto submitted = false;
    constexpr auto client_id = service_client_id_t{42};

    const auto submit = node([&](In<TS<Opaque<WebSocketClientRuntime *>>> runtime) {
        if (submitted) return;
        const auto request = make_connect_request("ws://127.0.0.1:9/socket");
        active_sequence = runtime.value()->next_connection_sequence();
        runtime.value()->begin_connect(client_id, active_sequence, cpp_scalar_runtime_type<bytes>());
        runtime.value()->update(
            client_id, active_sequence,
            std::optional<ScalarValue<Bundle<WebSocketConnectRequest>>>{
                ScalarValue<Bundle<WebSocketConnectRequest>>{request.view()}},
            std::nullopt, std::nullopt,
            std::optional<ScalarValue<Bundle<Auth>>>{ScalarValue<Bundle<Auth>>{auth.view()}});
        submitted = true;
    });
    const auto collect = node([&](In<TSD<i64, TSD<i64, TS<Bundle<HttpResponse>>>>> responses) {
        if (!responses.valid() || !responses.modified() || !responses.contains(client_id)) return;
        const auto client_responses = responses[client_id];
        if (!client_responses.valid() || !client_responses.contains(active_sequence)) return;
        const auto response = client_responses[active_sequence];
        if (!response.valid() || !response.modified()) return;
        status = scalar_cast<i64>(response.value()[0]).value();
        const auto bytes = scalar_cast<hg::bytes>(response.value()[2]).value();
        body.assign(reinterpret_cast<const char *>(bytes.data()), bytes.size());
        stop.request_stop();
    });

    run_graph(
        [&] {
            const auto source = websocket_runtime_source(WebSocketClientOptions{});
            const auto websocket_bytes = websocket_client[type<WEBSOCKET_PAYLOAD> = type<bytes>];
            discard_websocket_runtime_messages(hg::web::details::websocket_client_messages<bytes>(
                websocket_bytes.effective_type_map(), source->runtime));
            submit(source->runtime);
            collect(source->connect_responses);
        },
        GraphRunOptions{.engine = EvaluationEngine::realtime,
                        .run_time = std::chrono::seconds{3},
                        .stop_token = stop.get_token()});

    CHECK(submitted);
    CHECK(status == 599);
    CHECK(body == "WebSocket authentication schema is not supported");
}

TEST_CASE("WebSocket client runtime sends typed Basic authentication", "[feature:websocket][feature:auth]") {
    auto stop = std::stop_source{};
    auto catalogue = ServiceCatalogue{};
    register_http_server(catalogue);

    auto memory = allocator{};
    const auto basic = bundle<BasicAuth>(memory, "username"_n = std::string{"alice"},
                                         "password"_n = std::string{"secret"});
    const auto auth = ScalarValue<Bundle<Auth>>{basic.view()};
    auto observed_authorization = std::string{};
    auto response_status = i64{};
    auto active_sequence = i64{};
    auto submitted = false;
    constexpr auto client_id = service_client_id_t{42};

    const auto inspect_handshake = node([&](In<TS<Bundle<HttpServerRequest>>> server_request) {
        const auto headers = scalar_cast<List<Header>>(server_request.value()[4]);
        for (auto index = std::size_t{}; index < headers.size(); ++index) {
            const auto header = headers[index];
            if (scalar_cast<string>(header.template get<0>()).value() == "Authorization") {
                observed_authorization = scalar_cast<string>(header.template get<1>()).value();
            }
        }
    });
    const auto handler = graph([&](wp<TSB<WebSocketServerRequest<bytes>::schema>> request) {
        const auto connect = request->connect_request;
        inspect_handshake(connect);

        const auto handshake = make_http_response(101, { {"Sec-WebSocket-Protocol", "chat"} }, {});
        const auto no_message = operators::nothing[type<TS<bytes>>]();
        const auto no_close = operators::nothing[type<TS<Bundle<WebSocketClose>>>]();
        return bundle<WebSocketResponse<bytes>::schema>(
            "connect_response"_n = operators::const_(handshake.view()),
            "message"_n = no_message,
            "close"_n = no_close);
    });
    const auto route = websocket_handler("/socket", handler);
    const auto submit = node([&](In<TS<i64>> port, In<TS<Opaque<WebSocketClientRuntime *>>, passive> runtime) {
        if (submitted) return;
        const auto request = make_connect_request("ws://127.0.0.1:" + std::to_string(*port) + "/socket");
        active_sequence = runtime.value()->next_connection_sequence();
        runtime.value()->begin_connect(client_id, active_sequence, cpp_scalar_runtime_type<bytes>());
        runtime.value()->update(
            client_id, active_sequence,
            std::optional<ScalarValue<Bundle<WebSocketConnectRequest>>>{
                ScalarValue<Bundle<WebSocketConnectRequest>>{request.view()}},
            std::nullopt, std::nullopt,
            std::optional<ScalarValue<Bundle<Auth>>>{ScalarValue<Bundle<Auth>>{auth.view()}});
        submitted = true;
    });
    const auto collect = node([&](In<TSD<i64, TSD<i64, TS<Bundle<HttpResponse>>>>> responses) {
        if (!responses.valid() || !responses.modified() || !responses.contains(client_id)) return;
        const auto client_responses = responses[client_id];
        if (!client_responses.valid() || !client_responses.contains(active_sequence)) return;
        const auto response = client_responses[active_sequence];
        if (!response.valid() || !response.modified()) return;
        response_status = scalar_cast<i64>(response.value()[0]).value();
        stop.request_stop();
    });

    run_graph(
        [&] {
            (void)route();
            const auto port = http_server();
            const auto source = websocket_runtime_source(WebSocketClientOptions{});
            const auto websocket_bytes = websocket_client[type<WEBSOCKET_PAYLOAD> = type<bytes>];
            discard_websocket_runtime_messages(hg::web::details::websocket_client_messages<bytes>(
                websocket_bytes.effective_type_map(), source->runtime));
            submit(port, source->runtime);
            collect(source->connect_responses);
        },
        GraphRunOptions{.services = &catalogue,
                        .engine = EvaluationEngine::realtime,
                        .run_time = std::chrono::seconds{4},
                        .stop_token = stop.get_token()});

    CHECK(submitted);
    CHECK(response_status == 101);
    CHECK(observed_authorization == "Basic YWxpY2U6c2VjcmV0");
}

TEST_CASE("WebSocket client transport waits for origin credentials before handshake",
          "[feature:websocket][feature:auth][feature:service]") {
    auto stop = std::stop_source{};
    auto catalogue = ServiceCatalogue{};
    register_http_server(catalogue);
    register_client_transports(catalogue, "websocket-auth");

    auto credential_ready_writer = Queue{};
    const auto credential_ready = queue<TS<bool>>(
        start = [&](Queue queue) { credential_ready_writer = std::move(queue); });
    const auto credentials = graph([](wp<TS<string>> origin, wp<TS<bool>, "ready"_n> ready) {
        (void)origin;
        const auto credential = node([](In<TS<bool>> ready, Out<TS<Bundle<BearerAuth>>> output) {
            if (!ready.valid() || !*ready) {
                output.invalidate();
                return;
            }
            auto memory = allocator{};
            const auto bearer = bundle<BearerAuth>(memory, "token"_n = "websocket-token");
            output.set_value(bearer.view());
        })(ready);
        return credential;
    });
    auto observed_authorization = std::string{};
    auto observed_target = std::string{};
    auto response_status = i64{};
    auto pending_close_status = i64{};
    auto handshake_count = std::size_t{};
    auto echoed_messages = std::vector<std::vector<std::byte>>{};
    auto request_writer = Queue{};
    const auto requests = queue<TSB<BinaryWebSocketClientRequest>>(
        start = [&](Queue queue) { request_writer = std::move(queue); });

    const auto inspect_handshake = node([&](In<TS<Bundle<HttpServerRequest>>> request) {
        ++handshake_count;
        observed_target = std::string{scalar_cast<string>(request.value()[1]).value()};
        const auto headers = scalar_cast<List<Header>>(request.value()[4]);
        for (auto index = std::size_t{}; index < headers.size(); ++index) {
            const auto header = headers[index];
            if (scalar_cast<string>(header.template get<0>()).value() == "Authorization") {
                observed_authorization = std::string{scalar_cast<string>(header.template get<1>()).value()};
            }
        }
    });
    const auto handler = graph([&](wp<TSB<WebSocketServerRequest<bytes>::schema>> request) {
        inspect_handshake(request->connect_request);
        const auto handshake = make_http_response(101, {}, {});
        const auto messages = operators::emit(request->messages);
        return bundle<WebSocketResponse<bytes>::schema>(
            "connect_response"_n = operators::const_(handshake.view()),
            "message"_n = messages,
            "close"_n = operators::nothing[type<TS<Bundle<WebSocketClose>>>]());
    });
    const auto route = websocket_handler("/auth", handler);
    const auto first_message = std::array{std::byte{0x41}};
    const auto second_message = std::array{std::byte{0x42}};
    const auto third_message = std::array{std::byte{0x43}};
    auto post_handshake_update_sent = false;
    auto pending_close_sent = false;
    auto bound_port_value = i64{};

    run_graph(
        [&] {
            (void)route();
            const auto port = http_server();
            register_client_auth("websocket-auth", ClientAuthRegex{"ws://127[.]0[.]0[.]1:[0-9]+"}, credentials,
                                 "ready"_n = credential_ready());
            const auto reply = websocket_client(requests());
            (void)node([&](In<TS<i64>> bound_port) {
                bound_port_value = *bound_port;
                const auto origin = "ws://127.0.0.1:" + std::to_string(*bound_port);
                const auto first_request = make_connect_request(origin + "/auth?connection=old");
                const auto replacement_request = make_connect_request(origin + "/auth?connection=replacement");
                if (!request_writer.write(literal::TimeSeriesLiteral{
                        {"connect_request", first_request.view()},
                        {"message", literal::ScalarLiteral(std::span<const std::byte>{first_message})}}) ||
                    !request_writer.write(literal::TimeSeriesLiteral{
                        {"connect_request", replacement_request.view()},
                        {"message", literal::ScalarLiteral(std::span<const std::byte>{second_message})}}) ||
                    !credential_ready_writer.write(literal::TimeSeriesLiteral(true))) {
                    throw std::runtime_error{"could not queue the authenticated WebSocket connection"};
                }
            })(port);
            (void)node([&](In<TSB<BinaryWebSocketClientReply>> value) {
                if (value->connect_response.valid() && value->connect_response.modified()) {
                    const auto status = scalar_cast<i64>(value->connect_response.value()[0]).value();
                    if (status == 101 && !post_handshake_update_sent) {
                        response_status = status;
                        post_handshake_update_sent = true;
                        if (!credential_ready_writer.write(literal::TimeSeriesLiteral(false)) ||
                            !request_writer.write(literal::TimeSeriesLiteral{
                                {"message", literal::ScalarLiteral(std::span<const std::byte>{third_message})}})) {
                            throw std::runtime_error{"could not queue the post-handshake WebSocket update"};
                        }
                    }
                    if (status == 599 && pending_close_sent) {
                        pending_close_status = status;
                        stop.request_stop();
                    }
                }
                if (!value->messages.valid() || !value->messages.modified()) return;
                const auto received = value->messages.value_view();
                for (auto index = std::size_t{}; index < received.size(); ++index) {
                    echoed_messages.push_back(copy_bytes(received[index]));
                }
                if (echoed_messages.size() >= 2 && !pending_close_sent) {
                    pending_close_sent = true;
                    const auto request = make_connect_request(
                        "ws://127.0.0.1:" + std::to_string(bound_port_value) + "/auth?connection=closed");
                    const auto close = make_close(1000, "cancel pending handshake");
                    if (!request_writer.write(literal::TimeSeriesLiteral{{"connect_request", request.view()},
                                                                         {"close", close.view()}}) ||
                        !credential_ready_writer.write(literal::TimeSeriesLiteral(true))) {
                        throw std::runtime_error{"could not queue the pending WebSocket close"};
                    }
                }
            })(reply);
        },
        GraphRunOptions{.services = &catalogue,
                        .engine = EvaluationEngine::realtime,
                        .run_time = std::chrono::seconds{4},
                        .stop_token = stop.get_token()});

    CHECK(response_status == 101);
    CHECK(pending_close_status == 599);
    CHECK(observed_authorization == "Bearer websocket-token");
    CHECK(observed_target == "/auth?connection=replacement");
    CHECK(handshake_count == 1);
    CHECK(echoed_messages == std::vector<std::vector<std::byte>>{
                                 {std::byte{0x42}}, {std::byte{0x43}}});
}

TEST_CASE("WebSocket client keeps waiting when matched credentials stay invalid",
          "[feature:websocket][feature:auth][feature:service]") {
    auto stop = std::stop_source{};
    auto catalogue = ServiceCatalogue{};
    register_client_transports(catalogue, "websocket-auth-timeout", HttpClientOptions{},
                               WebSocketClientOptions{.handshake_timeout = std::chrono::milliseconds{20}});
    const auto credentials = graph([](wp<TS<string>> origin) {
        (void)origin;
        return operators::nothing[type<TS<Bundle<BearerAuth>>>]();
    });
    auto request_writer = Queue{};
    const auto requests = queue<TSB<BinaryWebSocketClientRequest>>(
        start = [&](Queue queue) { request_writer = std::move(queue); });
    auto response_status = i64{};
    auto response_body = std::string{};

    run_graph(
        [&] {
            register_client_auth("websocket-auth-timeout", "ws://127.0.0.1:9", credentials);
            const auto reply = websocket_client(requests());
            (void)node([&](Out<TS<i64>> output) {
                const auto request = make_connect_request("ws://127.0.0.1:9/socket");
                if (!request_writer.write(literal::TimeSeriesLiteral{{"connect_request", request.view()}})) {
                    throw std::runtime_error{"could not queue the waiting WebSocket connection"};
                }
                output.set(1);
            })();
            (void)node([&](In<TSB<BinaryWebSocketClientReply>> value) {
                if (!value->connect_response.valid() || !value->connect_response.modified()) return;
                const auto response = value->connect_response.value();
                response_status = scalar_cast<i64>(response[0]).value();
                const auto body = scalar_cast<bytes>(response[2]).value();
                response_body.assign(reinterpret_cast<const char *>(body.data()), body.size());
                stop.request_stop();
            })(reply);
        },
        GraphRunOptions{.services = &catalogue,
                        .engine = EvaluationEngine::realtime,
                        .run_time = std::chrono::seconds{3},
                        .stop_token = stop.get_token()});

    CHECK(response_status == 599);
    CHECK(response_body == "WebSocket connection timed out waiting for credentials");
}

TEST_CASE("WebSocket client exchanges binary messages before close and returns handshake metadata",
          "[feature:websocket][feature:service][feature:realtime]") {
    const auto first_message = std::array{std::byte{0}, std::byte{0x62}, std::byte{0xff}, std::byte{0}};
    const auto finished_bytes = std::array{std::byte{0x7f}};
    auto stop = std::stop_source{};
    auto server_received_final_message = false;
    auto catalogue = ServiceCatalogue{};
    register_http_server(catalogue);
    catalogue.register_impl(websocket_client, websocket_client_impl(), std::span<const WiringArgument>{});

    auto request_writer = Queue{};
    const auto requests = queue<TSB<BinaryWebSocketClientRequest>>(
        start = [&](Queue queue) { request_writer = std::move(queue); });
    const auto echo = graph([finished_bytes, &server_received_final_message](
                                wp<TSB<WebSocketServerRequest<bytes>::schema>> request) {
        const auto messages = request->messages;
        (void)node([&server_received_final_message, finished_bytes](In<TS<List<bytes>>> values) {
            if (!values.valid() || !values.modified()) return;
            const auto messages = values.value_view();
            for (auto index = std::size_t{}; index < messages.size(); ++index) {
                if (copy_bytes(messages[index]) ==
                    std::vector<std::byte>{finished_bytes.begin(), finished_bytes.end()}) {
                    server_received_final_message = true;
                }
            }
        })(messages);
        const auto finished_value = ScalarValue<bytes>{std::span<const std::byte>{finished_bytes}};
        const auto message = operators::emit(messages);
        const auto finished = message == operators::const_(finished_value.view());
        const auto no_message = operators::nothing[type<TS<bytes>>]();
        const auto response_message = operators::if_then_else(finished, no_message, message);
        const auto close_value = make_close(1000, "finished");
        const auto close = operators::const_(close_value.view());
        const auto no_close = operators::nothing[type<TS<Bundle<WebSocketClose>>>]();

        const auto response_headers = ScalarValue<List<Header>>{HeaderValues{{"Sec-WebSocket-Protocol", "chat"}}};
        const auto empty_body = ScalarValue<bytes>{std::span<const std::byte>{}};
        auto memory = allocator{};
        const auto handshake = bundle<HttpResponse>(memory, "status"_n = i64{101},
                                                    "headers"_n = response_headers.view(),
                                                    "body"_n = empty_body.view());
        const auto response = operators::const_(handshake.view());
        return bundle<WebSocketResponse<bytes>::schema>(
            "connect_response"_n = response, "message"_n = response_message,
            "close"_n = operators::if_then_else(finished, close, no_close));
    });
    const auto route = websocket_handler("/socket", echo);

    auto handshake_status = i64{};
    auto selected_protocol = std::string{};
    auto echoes = std::vector<std::vector<std::byte>>{};
    auto close_code = i64{};
    auto close_count = std::size_t{};
    auto bound_port_value = i64{};
    auto connected = false;
    auto empty_sent = false;
    auto final_sent = false;
    auto reconnect_sent = false;

    const auto send_message = [&](std::span<const std::byte> message, bool include_close) {
        if (include_close) {
            const auto close = make_close(1000, "client complete");
            if (!request_writer.write(literal::TimeSeriesLiteral{{"message", literal::ScalarLiteral(message)},
                                                                 {"close", close.view()}})) {
                throw std::runtime_error{"could not queue a WebSocket client update"};
            }
            return;
        }
        if (!request_writer.write(literal::TimeSeriesLiteral{{"message", literal::ScalarLiteral(message)}})) {
            throw std::runtime_error{"could not queue a WebSocket client update"};
        }
    };

    run_graph(
        [&] {
            (void)route();
            const auto port = http_server();
            (void)node([&](In<TS<i64>> bound_port) {
                bound_port_value = *bound_port;
                const auto request = make_connect_request("ws://127.0.0.1:" + std::to_string(*bound_port) + "/socket");
                if (!request_writer.write(literal::TimeSeriesLiteral{{"connect_request", request.view()},
                                                                     {"message", literal::ScalarLiteral(
                                                                                     std::span<const std::byte>{
                                                                                         first_message})}})) {
                    throw std::runtime_error{"could not queue the WebSocket connection request"};
                }
            })(port);

            const auto reply = websocket_client(requests());
            (void)node([&](In<TSB<BinaryWebSocketClientReply>> value) {
                if (value->connect_response.valid() && value->connect_response.modified()) {
                    const auto response = value->connect_response.value();
                    handshake_status = scalar_cast<i64>(response[0]).value();
                    const auto headers = scalar_cast<List<Header>>(response[1]);
                    for (auto index = std::size_t{}; index < headers.size(); ++index) {
                        const auto header = headers[index];
                        if (scalar_cast<string>(header.template get<0>()).value() == "Sec-WebSocket-Protocol") {
                            selected_protocol = std::string{scalar_cast<string>(header.template get<1>()).value()};
                        }
                    }
                    connected = handshake_status == 101;
                    if (reconnect_sent && connected) {
                        const auto close = make_close(1000, "reconnected");
                        if (!request_writer.write(literal::TimeSeriesLiteral{{"close", close.view()}})) {
                            throw std::runtime_error{"could not queue the replacement connection close"};
                        }
                    }
                }

                if (value->messages.valid() && value->messages.modified()) {
                    const auto messages = value->messages.value_view();
                    for (auto index = std::size_t{}; index < messages.size(); ++index) {
                        echoes.push_back(copy_bytes(messages[index]));
                    }
                }

                if (connected && !empty_sent && !echoes.empty()) {
                    empty_sent = true;
                    send_message(std::span<const std::byte>{}, false);
                }
                if (empty_sent && !final_sent && echoes.size() >= 2) {
                    final_sent = true;
                    send_message(std::span<const std::byte>{finished_bytes}, true);
                }

                if (value->close.valid() && value->close.modified()) {
                    close_code = scalar_cast<i64>(value->close.value()[0]).value();
                    ++close_count;
                }
                if (close_count == 1 && !reconnect_sent) {
                    reconnect_sent = true;
                    const auto request = make_connect_request("ws://127.0.0.1:" +
                                                              std::to_string(bound_port_value) + "/socket");
                    if (!request_writer.write(literal::TimeSeriesLiteral{{"connect_request", request.view()}})) {
                        throw std::runtime_error{"could not queue the replacement WebSocket connection"};
                    }
                }
                if (close_count == 2) stop.request_stop();
            })(reply);
        },
        GraphRunOptions{.services = &catalogue,
                        .engine = EvaluationEngine::realtime,
                        .run_time = std::chrono::seconds{5},
                        .stop_token = stop.get_token()});

    CHECK(handshake_status == 101);
    CHECK(selected_protocol == "chat");
    CHECK(echoes == std::vector<std::vector<std::byte>>{
                        {std::byte{0}, std::byte{0x62}, std::byte{0xff}, std::byte{0}}, {}});
    CHECK(server_received_final_message);
    CHECK(close_code == 1000);
    CHECK(reconnect_sent);
    CHECK(close_count == 2);
}

TEST_CASE("WebSocket client preserves a rejected handshake response",
          "[feature:websocket][feature:service][failure]") {
    auto stop = std::stop_source{};
    auto catalogue = ServiceCatalogue{};
    register_http_server(catalogue);
    catalogue.register_impl(websocket_client, websocket_client_impl(), std::span<const WiringArgument>{});
    auto request_writer = Queue{};
    const auto requests = queue<TSB<BinaryWebSocketClientRequest>>(
        start = [&](Queue queue) { request_writer = std::move(queue); });
    const auto reject = graph([](wp<TSB<WebSocketServerRequest<bytes>::schema>>) {
        const auto response = make_http_response(403, {{"X-Rejection", "policy"}}, "denied");
        const auto no_message = operators::nothing[type<TS<bytes>>]();
        const auto no_close = operators::nothing[type<TS<Bundle<WebSocketClose>>>]();
        return bundle<WebSocketResponse<bytes>::schema>("connect_response"_n = operators::const_(response.view()),
                                                       "message"_n = no_message, "close"_n = no_close);
    });
    const auto route = websocket_handler("/reject", reject);

    auto status = i64{};
    auto response_body = std::vector<std::byte>{};
    auto rejection_header = std::string{};
    run_graph(
        [&] {
            (void)route();
            const auto port = http_server();
            (void)node([&](In<TS<i64>> bound_port) {
                const auto request = make_connect_request("ws://127.0.0.1:" + std::to_string(*bound_port) + "/reject");
                if (!request_writer.write(literal::TimeSeriesLiteral{{"connect_request", request.view()}})) {
                    throw std::runtime_error{"could not queue the rejected WebSocket connection"};
                }
            })(port);

            const auto reply = websocket_client(requests());
            (void)node([&](In<TSB<BinaryWebSocketClientReply>> value) {
                if (!value->connect_response.modified()) return;
                const auto response = value->connect_response.value();
                status = scalar_cast<i64>(response[0]).value();
                response_body = copy_bytes(scalar_cast<bytes>(response[2]));
                const auto headers = scalar_cast<List<Header>>(response[1]);
                for (auto index = std::size_t{}; index < headers.size(); ++index) {
                    const auto header = headers[index];
                    if (scalar_cast<string>(header.template get<0>()).value() == "X-Rejection") {
                        rejection_header = std::string{scalar_cast<string>(header.template get<1>()).value()};
                    }
                }
                stop.request_stop();
            })(reply);
        },
        GraphRunOptions{.services = &catalogue,
                        .engine = EvaluationEngine::realtime,
                        .run_time = std::chrono::seconds{4},
                        .stop_token = stop.get_token()});

    CHECK(status == 403);
    CHECK(response_body == std::vector<std::byte>{std::byte{'d'}, std::byte{'e'}, std::byte{'n'},
                                                  std::byte{'i'}, std::byte{'e'}, std::byte{'d'}});
    CHECK(rejection_header == "policy");
}

TEST_CASE("WebSocket close cancels a pending handshake before validating the close code",
          "[feature:websocket][feature:service][transition:lifecycle]") {
    auto stop = std::stop_source{};
    auto catalogue = ServiceCatalogue{};
    catalogue.register_impl(websocket_client, websocket_client_impl(), std::span<const WiringArgument>{});
    const auto requests = queue<TSB<BinaryWebSocketClientRequest>>(
        start = [](Queue queue) {
            const auto request = make_connect_request("ws://127.0.0.1:9/socket");
            const auto close = make_close(1005, "invalid while pending");
            if (!queue.write(literal::TimeSeriesLiteral{{"connect_request", request.view()},
                                                       {"close", close.view()}})) {
                throw std::runtime_error{"could not queue the pending WebSocket close"};
            }
        });

    auto status = i64{};
    auto body = std::string{};
    run_graph(
        [&] {
            const auto reply = websocket_client(requests());
            (void)node([&](In<TSB<BinaryWebSocketClientReply>> value) {
                if (!value->connect_response.modified()) return;
                const auto response = value->connect_response.value();
                status = scalar_cast<i64>(response[0]).value();
                const auto bytes = scalar_cast<hg::bytes>(response[2]).value();
                body.assign(reinterpret_cast<const char *>(bytes.data()), bytes.size());
                stop.request_stop();
            })(reply);
        },
        GraphRunOptions{.services = &catalogue,
                        .engine = EvaluationEngine::realtime,
                        .run_time = std::chrono::seconds{3},
                        .stop_token = stop.get_token()});

    CHECK(status == 599);
    CHECK(body == "WebSocket handshake canceled by close request");
}

TEST_CASE("WebSocket client restarts a removed branch without a stale handshake response",
          "[feature:websocket][feature:service][feature:lifecycle][transition:removal][transition:restart]") {
    const auto client_id = service_client_id_t{42};
    auto stop = std::stop_source{};
    auto catalogue = ServiceCatalogue{};
    catalogue.register_impl(websocket_client, websocket_client_impl(), std::span<const WiringArgument>{});

    auto request_writer = Queue{};
    const auto requests = queue<TSD<service_client_id_t, TSB<BinaryWebSocketClientRequest>>>(start = [&](Queue queue) {
        request_writer = queue;
        const auto request = make_connect_request("http://first.invalid/socket");
        if (!queue.write(literal::TimeSeriesLiteral{{client_id, { {"connect_request", request.view()} }}})) {
            throw std::runtime_error{"could not queue the first WebSocket branch request"};
        }
    });
    const auto client = graph([](wp<TSB<BinaryWebSocketClientRequest>> request) { return websocket_client(request); });

    auto response_statuses = std::vector<i64>{};
    auto response_bodies = std::vector<std::string>{};
    auto first_reply_seen = false;
    auto branch_removed = false;
    auto second_request_sent = false;
    run_graph(
        [&] {
            const auto replies = map(client, requests());
            (void)node([&](In<TSD<service_client_id_t, TSB<BinaryWebSocketClientReply>>> values) {
                if (!values.valid() || !values.modified()) return;
                if (!values.contains(client_id)) {
                    if (!first_reply_seen || second_request_sent) return;
                    branch_removed = true;
                    second_request_sent = true;
                    const auto request = make_connect_request("ws://bad%0dhost.invalid/socket");
                    if (!request_writer.write(
                            literal::TimeSeriesLiteral{{client_id, {{"connect_request", request.view()}}}})) {
                        throw std::runtime_error{"could not queue the replacement WebSocket branch request"};
                    }
                    return;
                }

                const auto reply = values[client_id];
                if (!reply.valid() || !reply->connect_response.valid() ||
                    !reply->connect_response.modified()) {
                    return;
                }
                const auto response = reply->connect_response.value();
                response_statuses.push_back(scalar_cast<i64>(response[0]).value());
                const auto body = scalar_cast<bytes>(response[2]).value();
                response_bodies.emplace_back(reinterpret_cast<const char *>(body.data()), body.size());
                if (!first_reply_seen) {
                    first_reply_seen = true;
                    if (!request_writer.write(literal::TimeSeriesLiteral{{client_id, literal::REMOVE}})) {
                        throw std::runtime_error{"could not remove the first WebSocket client branch"};
                    }
                    return;
                }
                stop.request_stop();
            })(replies);
        },
        GraphRunOptions{.services = &catalogue,
                        .engine = EvaluationEngine::realtime,
                        .run_time = std::chrono::seconds{5},
                        .stop_token = stop.get_token()});

    CHECK(response_statuses == std::vector<i64>{599, 599});
    CHECK(response_bodies == std::vector<std::string>{"WebSocket URL scheme must be ws or wss",
                                                       "WebSocket URL host contains a control character"});
    CHECK(branch_removed);
    CHECK(second_request_sent);
}

TEST_CASE("WebSocket client rejects duplicate subprotocol offers",
          "[feature:websocket][feature:service][failure]") {
    auto stop = std::stop_source{};
    auto catalogue = ServiceCatalogue{};
    catalogue.register_impl(websocket_client, websocket_client_impl(), std::span<const WiringArgument>{});
    const auto requests = queue<TSB<BinaryWebSocketClientRequest>>(
        start = [](Queue queue) {
            const auto headers = ScalarValue<List<Header>>{HeaderValues{{"Sec-WebSocket-Protocol", "chat, chat"}}};
            auto memory = allocator{};
            const auto request = bundle<WebSocketConnectRequest>(
                memory, "url"_n = std::string{"ws://127.0.0.1:9/socket"}, "headers"_n = headers.view());
            if (!queue.write(literal::TimeSeriesLiteral{{"connect_request", request.view()}})) {
                throw std::runtime_error{"could not queue the WebSocket connection request"};
            }
        });

    auto status = i64{};
    auto body = std::string{};
    run_graph(
        [&] {
            const auto reply = websocket_client(requests());
            (void)node([&](In<TSB<BinaryWebSocketClientReply>> value) {
                if (!value->connect_response.modified()) return;
                const auto response = value->connect_response.value();
                status = scalar_cast<i64>(response[0]).value();
                const auto bytes = scalar_cast<hg::bytes>(response[2]).value();
                body.assign(reinterpret_cast<const char *>(bytes.data()), bytes.size());
                stop.request_stop();
            })(reply);
        },
        GraphRunOptions{.services = &catalogue,
                        .engine = EvaluationEngine::realtime,
                        .run_time = std::chrono::seconds{3},
                        .stop_token = stop.get_token()});

    CHECK(status == 599);
    CHECK(body == "WebSocket subprotocol offer is invalid");
}

TEST_CASE("WebSocket client rejects control characters decoded from the URL host",
          "[feature:websocket][feature:service][failure]") {
    auto stop = std::stop_source{};
    auto catalogue = ServiceCatalogue{};
    catalogue.register_impl(websocket_client, websocket_client_impl(), std::span<const WiringArgument>{});
    const auto requests = queue<TSB<BinaryWebSocketClientRequest>>(
        start = [](Queue queue) {
            const auto request = make_connect_request("ws://bad%0dhost.invalid/socket");
            if (!queue.write(literal::TimeSeriesLiteral{{"connect_request", request.view()}})) {
                throw std::runtime_error{"could not queue the WebSocket connection request"};
            }
        });

    auto status = i64{};
    auto body = std::string{};
    run_graph(
        [&] {
            const auto reply = websocket_client(requests());
            (void)node([&](In<TSB<BinaryWebSocketClientReply>> value) {
                if (!value->connect_response.modified()) return;
                const auto response = value->connect_response.value();
                status = scalar_cast<i64>(response[0]).value();
                const auto bytes = scalar_cast<hg::bytes>(response[2]).value();
                body.assign(reinterpret_cast<const char *>(bytes.data()), bytes.size());
                stop.request_stop();
            })(reply);
        },
        GraphRunOptions{.services = &catalogue,
                        .engine = EvaluationEngine::realtime,
                        .run_time = std::chrono::seconds{3},
                        .stop_token = stop.get_token()});

    CHECK(status == 599);
    CHECK(body == "WebSocket URL host contains a control character");
}
