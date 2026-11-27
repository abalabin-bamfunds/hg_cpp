#include <hg/graph.hpp>
#include <hg/graph/compiled_graph.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/runtime_graph.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/library.hpp>
#include <hg/literal/scalar_literal.hpp>
#include <hg/map.hpp>
#include <hg/map_argument.hpp>
#include <hg/node.hpp>
#include <hg/operators.hpp>
#include <hg/queue.hpp>
#include <hg/realtime_evaluation_engine.hpp>
#include <hg/run_graph.hpp>
#include <hg/scalar/bundle/value.hpp>
#include <hg/scalar/runtime_type.hpp>
#include <hg/scalar/list/scalar.hpp>
#include <hg/scalar/tuple/scalar.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/web/binary_websocket_server.hpp>
#include <hg/web/http_server.hpp>
#include <hg/web/auth.hpp>
#include <hg/wall_clock.hpp>

#include "../src/http_server_internal.hpp"
#include "../src/websocket_payload.hpp"
#include "test_data.hpp"

#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/beast.hpp>
#include <boost/beast/ssl.hpp>
#include <boost/system/system_error.hpp>
#include <hg/util/buffer.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>

using namespace hg;
using namespace hg::literals;
using namespace hg::web;
using hg::web::test::test_data_file;

namespace {

template <typename Handler> struct Route {
    Route(std::string path, Handler handler)
        : handler{http_handler(std::move(path), std::move(handler))} {}

    using RouteHandler = decltype(http_handler(std::declval<std::string>(), std::declval<Handler>()));
    RouteHandler handler;
};

struct ServerTest {
    std::stop_source stop;

    template <typename Wire, typename Client>
        requires std::invocable<Wire>
    void run(Wire wire, Client client_function) {
        run_with_services(std::move(wire), std::move(client_function), [](ServiceCatalogue &) {});
    }

    template <typename Wire, typename Client, typename Configure>
        requires std::invocable<Wire> && std::invocable<Configure, ServiceCatalogue &>
    void run_with_services(Wire wire, Client client_function, Configure configure, ServerOptions options = {}) {
        auto catalogue = ServiceCatalogue{};
        register_http_server(catalogue, std::move(options));
        std::invoke(configure, catalogue);
        run_graph(
            [&] {
                std::invoke(wire);
                const auto port = http_server();
                (void)node([&](In<TS<i64>> bound_port) {
                    client = std::jthread{[&, client_function = std::move(client_function),
                                           port = static_cast<std::uint16_t>(*bound_port)]() mutable {
                        try {
                            client_function(port);
                        } catch (...) {
                            client_failure = std::current_exception();
                            stop.request_stop();
                        }
                    }};
                })(port);
            },
            GraphRunOptions{.services = &catalogue,
                            .engine = EvaluationEngine::realtime,
                            .run_time = std::chrono::seconds{5},
                            .stop_token = stop.get_token()});

        if (client.joinable()) client.join();
        if (client_failure) std::rethrow_exception(client_failure);
    }

    template <typename Handler, typename Client>
    void run(std::initializer_list<Route<Handler>> routes, Client client_function) {
        run([routes] {
            for (const auto &route : routes) (void)route.handler();
        }, std::move(client_function));
    }

  private:
    std::jthread client;
    std::exception_ptr client_failure;
};

struct GraphStaticFiles {
    GraphStaticFiles() {
        static auto sequence = std::atomic<unsigned>{};
        directory = std::filesystem::temp_directory_path() /
                    ("hg-web-graph-static-" +
                     std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" +
                     std::to_string(sequence.fetch_add(1)));
        std::filesystem::create_directories(directory);
    }

    ~GraphStaticFiles() {
        auto error = std::error_code{};
        std::filesystem::remove_all(directory, error);
    }

    void write(std::string_view name, std::string_view content) const {
        auto file = std::ofstream{directory / name, std::ios::binary};
        file.exceptions(std::ios::badbit | std::ios::failbit);
        file.write(content.data(), static_cast<std::streamsize>(content.size()));
    }

    std::filesystem::path directory;
};

template <template <typename, auto...> typename Field> struct RichHandlerOutput {
    Field<TS<Bundle<HttpResponse>>> response;
    Field<TS<i64>> extra;
};

struct RawHttpResponse {
    unsigned status{};
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;
};

void register_test_endpoint(ServiceCatalogue &catalogue, std::string host, i64 port, bool tls) {
    catalogue.register_impl(http_server_endpoint_service, graph([host = std::move(host), port, tls] {
                                return bundle<HttpServerEndpoint>(
                                    "host"_n = operators::const_(host), "port"_n = operators::const_(port),
                                    "tls"_n = operators::const_(tls));
                            }));
}

ScalarValue<Bundle<HttpResponse>> make_http_response(
    i64 status, std::string_view body = {},
    std::vector<std::pair<std::string, std::string>> header_values = {}) {
    using Header = Tuple<string, string>;
    const auto headers = ScalarValue<List<Header>>{std::move(header_values)};
    const auto body_bytes = std::span<const std::byte>{reinterpret_cast<const std::byte *>(body.data()), body.size()};
    const auto body_value = ScalarValue<bytes>{body_bytes};
    auto memory = allocator{};
    return bundle<HttpResponse>(memory, "status"_n = status, "headers"_n = headers.view(),
                                "body"_n = body_value.view());
}

RawHttpResponse read_response(boost::asio::ip::tcp::socket &socket, boost::asio::streambuf &buffer,
                              bool head_request = false) {
    namespace asio = boost::asio;
    namespace http = boost::beast::http;
    asio::read_until(socket, buffer, "\r\n\r\n");

    const auto buffered = std::string{asio::buffers_begin(buffer.data()), asio::buffers_end(buffer.data())};
    const auto header_end = buffered.find("\r\n\r\n");
    auto response = RawHttpResponse{};
    const auto first_line_end = buffered.find("\r\n");
    auto line_start = first_line_end + 2;
    while (line_start < header_end) {
        const auto line_end = buffered.find("\r\n", line_start);
        const auto colon = buffered.find(':', line_start);
        if (colon == std::string::npos || colon >= line_end) {
            throw std::runtime_error{"invalid HTTP response header"};
        }
        auto value_start = colon + 1;
        while (value_start < line_end && buffered[value_start] == ' ') ++value_start;
        const auto name = buffered.substr(line_start, colon - line_start);
        const auto value = buffered.substr(value_start, line_end - value_start);
        response.headers.emplace_back(name, value);
        line_start = line_end + 2;
    }

    auto parser = http::response_parser<http::string_body>{};
    parser.skip(head_request);
    boost::beast::error_code error;
    const auto consumed = parser.put(buffer.data(), error);
    buffer.consume(consumed);
    if (error && error != http::error::need_more) {
        throw boost::system::system_error{error};
    }
    if (!parser.is_done()) http::read(socket, buffer, parser);
    auto message = parser.release();
    response.status = message.result_int();
    response.body = std::move(message.body());
    return response;
}

const auto echo_handler = node([](In<TS<Bundle<HttpServerRequest>>> request,
                                  Out<TS<Bundle<HttpResponse>>> response) {
    using Header = Tuple<string, string>;
    const auto empty_headers = std::vector<Scalar<Header>>{};
    const auto headers = ScalarValue<List<Header>>{empty_headers};
    auto reply = bundle<HttpResponse>("status"_n = i64{200}, "headers"_n = headers.view(),
                                      "body"_n = request.value()[5]);
    response.set_value(reply.view());
});

const auto websocket_echo_handler = graph([](wp<TSB<WebSocketServerRequest<bytes>::schema>> request) {
    const auto message = operators::emit(request->messages);
    const std::array finished_message_bytes{std::byte{0x7f}};
    const auto finished_message = operators::const_(ScalarValue<bytes>{
        std::span<const std::byte>{finished_message_bytes}});
    const auto finished = message == finished_message;
    auto memory = allocator{};
    const auto close = operators::const_(
        bundle<WebSocketClose>(memory, "code"_n = i64{1000}, "reason"_n = "finished"));
    const auto no_close = operators::nothing[type<TS<Bundle<WebSocketClose>>>]();
    return bundle<WebSocketResponse<bytes>::schema>(
        "connect_response"_n = operators::const_(make_http_response(101)), "message"_n = message,
        "close"_n = operators::if_then_else(finished, close, no_close));
});

const auto websocket_echo_dictionary_handler = graph(
    [](wp<TSD<i64, TSB<WebSocketServerRequest<bytes>::schema>>, "requests"_n> requests,
       wp<TS<i64>, "ambient"_n> ambient) {
        const auto responses = map(websocket_echo_handler, requests);
        return bundle("response"_n = responses, "extra"_n = ambient);
    });

buffer make_websocket_test_buffer(std::string_view value) {
    auto storage = buffer::contiguous(value.size());
    auto result = storage;
    auto writer = util::buffer_writer{std::move(storage)};
    writer.write_bytes(std::span<const std::byte>{reinterpret_cast<const std::byte *>(value.data()), value.size()});
    writer.commit();
    return result;
}

buffer make_websocket_test_chain(std::string_view value, std::size_t block_capacity = 4) {
    auto storage = buffer::chain(block_capacity);
    auto result = storage;
    auto writer = util::buffer_writer{std::move(storage)};
    writer.write_bytes(std::span<const std::byte>{reinterpret_cast<const std::byte *>(value.data()), value.size()});
    writer.commit();
    return result;
}

const auto websocket_text_echo_handler = graph([](wp<TSB<WebSocketServerRequest<string>::schema>> request) {
    const auto message = operators::emit(request->messages);
    const auto no_close = operators::nothing[type<TS<Bundle<WebSocketClose>>>]();
    return bundle<WebSocketResponse<string>::schema>(
        "connect_response"_n = operators::const_(make_http_response(101)), "message"_n = message,
        "close"_n = no_close);
});

const auto websocket_buffer_payload_handler =
    graph([](wp<TSB<WebSocketServerRequest<List<buffer>>::schema>> request) {
        const auto message = operators::emit(request->messages);
        const auto payload = ScalarValue<List<buffer>>{
            std::array{make_websocket_test_chain("scatter/gather")}};
        const auto outgoing = operators::sample(message, operators::const_(payload.view()));
        const auto no_close = operators::nothing[type<TS<Bundle<WebSocketClose>>>]();
        return bundle<WebSocketResponse<List<buffer>>::schema>(
            "connect_response"_n = operators::const_(make_http_response(101)), "message"_n = outgoing,
            "close"_n = no_close);
    });

const auto websocket_empty_buffer_payload_handler =
    graph([](wp<TSB<WebSocketServerRequest<List<buffer>>::schema>> request) {
        const auto message = operators::emit(request->messages);
        const auto empty_payload = ScalarValue<List<buffer>>{std::vector<buffer>{}};
        const auto outgoing = operators::sample(message, operators::const_(empty_payload.view()));
        const auto no_close = operators::nothing[type<TS<Bundle<WebSocketClose>>>]();
        return bundle<WebSocketResponse<List<buffer>>::schema>(
            "connect_response"_n = operators::const_(make_http_response(101)), "message"_n = outgoing,
            "close"_n = no_close);
    });

TEST_CASE("WebSocket handler echoes ordered binary messages, including empty messages, then closes",
          "[feature:websocket][feature:server][feature:lifecycle]") {
    namespace asio = boost::asio;
    namespace beast = boost::beast;
    namespace websocket = beast::websocket;
    using tcp = asio::ip::tcp;

    auto server = ServerTest{};
    auto handshake_status = 0U;
    auto echoed = std::vector<std::string>{};
    auto close_code = 0U;
    auto close_received = false;
    const auto route = websocket_handler("/socket", websocket_echo_handler);

    server.run([&] { (void)route(); }, [&](std::uint16_t port) {
        auto context = asio::io_context{};
        auto socket = websocket::stream<tcp::socket>{context};
        socket.next_layer().connect({asio::ip::make_address("127.0.0.1"), port});
        auto response = websocket::response_type{};
        socket.handshake(response, "localhost", "/socket");
        handshake_status = response.result_int();

        socket.binary(true);
        auto buffer = beast::flat_buffer{};
        const auto first = std::array<std::byte, 4>{std::byte{0}, std::byte{0x62}, std::byte{0xff}, std::byte{0}};
        const auto final = std::array<std::byte, 1>{std::byte{0x7f}};
        socket.write(asio::buffer(first));
        socket.write(asio::const_buffer{});
        socket.write(asio::buffer(final));
        const auto receive = [&] {
            buffer.consume(buffer.size());
            socket.read(buffer);
            echoed.push_back(beast::buffers_to_string(buffer.data()));
        };
        receive();
        receive();
        receive();

        auto error = beast::error_code{};
        socket.read(buffer, error);
        close_received = error == websocket::error::closed;
        close_code = static_cast<unsigned>(socket.reason().code);
        server.stop.request_stop();
    });

    CHECK(handshake_status == 101);
    CHECK(echoed == std::vector<std::string>{std::string{"\0b\xff\0", 4}, "", std::string(1, '\x7f')});
    CHECK(close_received);
    CHECK(close_code == 1000);
}

const auto websocket_protocol_handler = graph([](wp<TSB<WebSocketServerRequest<bytes>::schema>>) {
    using Header = Tuple<string, string>;
    const auto header_values = std::vector<std::pair<std::string, std::string>>{
        {"Sec-WebSocket-Protocol", "chat"}, {"X-Handshake", "ready"}};
    const auto headers = ScalarValue<List<Header>>{header_values};
    const auto body = ScalarValue<bytes>{std::span<const std::byte>{}};
    auto memory = allocator{};
    const auto handshake = bundle<HttpResponse>(memory, "status"_n = i64{101}, "headers"_n = headers.view(),
                                                "body"_n = body.view());
    const auto no_message = operators::nothing[type<TS<bytes>>]();
    const auto no_close = operators::nothing[type<TS<Bundle<WebSocketClose>>>]();
    return bundle<WebSocketResponse<bytes>::schema>("connect_response"_n = operators::const_(handshake.view()),
                                                   "message"_n = no_message, "close"_n = no_close);
});

TEST_CASE("WebSocket handshake returns selected headers and text messages close with 1003",
          "[feature:websocket][feature:server]") {
    namespace asio = boost::asio;
    namespace beast = boost::beast;
    namespace websocket = beast::websocket;
    namespace http = beast::http;
    using tcp = asio::ip::tcp;

    auto server = ServerTest{};
    auto handshake_status = 0U;
    auto selected_protocol = std::string{};
    auto custom_header = std::string{};
    auto close_received = false;
    auto close_code = 0U;
    const auto route = websocket_handler("/protocol", websocket_protocol_handler);

    server.run([&] { (void)route(); }, [&](std::uint16_t port) {
        auto context = asio::io_context{};
        auto socket = websocket::stream<tcp::socket>{context};
        socket.next_layer().connect({asio::ip::make_address("127.0.0.1"), port});
        socket.set_option(websocket::stream_base::decorator([](websocket::request_type &request) {
            request.set(http::field::sec_websocket_protocol, "chat");
        }));
        auto response = websocket::response_type{};
        socket.handshake(response, "localhost", "/protocol");
        handshake_status = response.result_int();
        selected_protocol = std::string{response[http::field::sec_websocket_protocol]};
        custom_header = std::string{response["X-Handshake"]};

        socket.text(true);
        socket.write(asio::buffer("text"));
        auto buffer = beast::flat_buffer{};
        auto error = beast::error_code{};
        socket.read(buffer, error);
        close_received = error == websocket::error::closed;
        close_code = static_cast<unsigned>(socket.reason().code);
        server.stop.request_stop();
    });

    CHECK(handshake_status == 101);
    CHECK(selected_protocol == "chat");
    CHECK(custom_header == "ready");
    CHECK(close_received);
    CHECK(close_code == 1003);
}

TEST_CASE("WebSocket listener serves text and buffer-list routes with matching frame types",
          "[feature:websocket][feature:server]") {
    namespace asio = boost::asio;
    namespace beast = boost::beast;
    namespace websocket = beast::websocket;
    using tcp = asio::ip::tcp;

    auto server = ServerTest{};
    auto text_handshake_status = 0U;
    auto buffer_handshake_status = 0U;
    auto echoed_text = std::string{};
    auto echoed_text_frame = false;
    auto gathered_payload = std::string{};
    auto gathered_payload_frame = false;
    auto text_route_close_code = 0U;
    auto buffer_route_close_code = 0U;
    auto empty_buffer_handshake_status = 0U;
    auto empty_buffer_payload_frame = false;
    const auto text_route = websocket_handler("/text", websocket_text_echo_handler);
    const auto buffer_route = websocket_handler("/buffers", websocket_buffer_payload_handler);
    const auto empty_buffer_route = websocket_handler("/empty-buffers", websocket_empty_buffer_payload_handler);

    server.run([&] {
        (void)text_route();
        (void)buffer_route();
        (void)empty_buffer_route();
    }, [&](std::uint16_t port) {
        auto context = asio::io_context{};
        auto text_socket = websocket::stream<tcp::socket>{context};
        text_socket.next_layer().connect({asio::ip::make_address("127.0.0.1"), port});
        auto text_response = websocket::response_type{};
        text_socket.handshake(text_response, "localhost", "/text");
        text_handshake_status = text_response.result_int();

        const auto request_text = std::string{"héllo"};
        text_socket.text(true);
        text_socket.write(asio::buffer(request_text));
        auto text_buffer = beast::flat_buffer{};
        text_socket.read(text_buffer);
        echoed_text = beast::buffers_to_string(text_buffer.data());
        echoed_text_frame = text_socket.got_text();

        text_socket.binary(true);
        text_socket.write(asio::buffer("wrong frame"));
        text_buffer.consume(text_buffer.size());
        auto text_error = beast::error_code{};
        text_socket.read(text_buffer, text_error);
        text_route_close_code = static_cast<unsigned>(text_socket.reason().code);

        auto buffer_socket = websocket::stream<tcp::socket>{context};
        buffer_socket.next_layer().connect({asio::ip::make_address("127.0.0.1"), port});
        auto buffer_response = websocket::response_type{};
        buffer_socket.handshake(buffer_response, "localhost", "/buffers");
        buffer_handshake_status = buffer_response.result_int();

        buffer_socket.binary(true);
        buffer_socket.write(asio::const_buffer{});
        auto binary_buffer = beast::flat_buffer{};
        buffer_socket.read(binary_buffer);
        gathered_payload = beast::buffers_to_string(binary_buffer.data());
        gathered_payload_frame = buffer_socket.got_binary();

        buffer_socket.text(true);
        buffer_socket.write(asio::buffer("wrong frame"));
        binary_buffer.consume(binary_buffer.size());
        auto buffer_error = beast::error_code{};
        buffer_socket.read(binary_buffer, buffer_error);
        buffer_route_close_code = static_cast<unsigned>(buffer_socket.reason().code);

        auto empty_buffer_socket = websocket::stream<tcp::socket>{context};
        empty_buffer_socket.next_layer().connect({asio::ip::make_address("127.0.0.1"), port});
        auto empty_buffer_response = websocket::response_type{};
        empty_buffer_socket.handshake(empty_buffer_response, "localhost", "/empty-buffers");
        empty_buffer_handshake_status = empty_buffer_response.result_int();
        empty_buffer_socket.binary(true);
        empty_buffer_socket.write(asio::const_buffer{});
        auto empty_binary_buffer = beast::flat_buffer{};
        empty_buffer_socket.read(empty_binary_buffer);
        empty_buffer_payload_frame = empty_binary_buffer.size() == 0 && empty_buffer_socket.got_binary();
        server.stop.request_stop();
    });

    CHECK(text_handshake_status == 101);
    CHECK(buffer_handshake_status == 101);
    CHECK(echoed_text == "héllo");
    CHECK(echoed_text_frame);
    CHECK(gathered_payload == "scatter/gather");
    CHECK(gathered_payload_frame);
    CHECK(text_route_close_code == 1003);
    CHECK(buffer_route_close_code == 1003);
    CHECK(empty_buffer_handshake_status == 101);
    CHECK(empty_buffer_payload_frame);
}

TEST_CASE("WebSocket text output rejects invalid UTF-8", "[feature:websocket][feature:server]") {
    const auto invalid_text = std::string{"\xc3("};
    const auto invalid_value = ScalarValue<string>{std::string_view{invalid_text}};
    CHECK_THROWS_AS(hg::web::details::WebSocketPayload{ScalarValue<>{invalid_value}}, std::invalid_argument);
}

TEST_CASE("WebSocket payload owns chained buffers through asynchronous writes and handles empty lists",
          "[feature:websocket][feature:server]") {
    namespace asio = boost::asio;
    using tcp = asio::ip::tcp;

    const auto empty_value = ScalarValue<List<buffer>>{std::vector<buffer>{}};
    const auto empty_payload = hg::web::details::WebSocketPayload{ScalarValue<>{empty_value}};
    CHECK_FALSE(empty_payload.text());
    CHECK_FALSE(empty_payload.gathered());
    CHECK(empty_payload.single_buffer().size() == 0);

    auto expected = std::string{};
    expected.reserve(2 * 1024 * 1024);
    for (auto index = std::size_t{}; index < 2 * 1024 * 1024; ++index) {
        expected.push_back(static_cast<char>('a' + index % 26));
    }
    const auto payload = [&expected] {
        const auto buffers = std::array{make_websocket_test_chain(expected, 256)};
        const auto value = ScalarValue<List<buffer>>{buffers};
        return hg::web::details::WebSocketPayload{ScalarValue<>{value}};
    }();
    CHECK_FALSE(payload.text());
    CHECK(payload.gathered());
    CHECK(payload.gather_buffers().size() > 1'000);
    const auto descriptors = payload.gather_buffers();
    const auto copied_descriptors = descriptors;
    CHECK(copied_descriptors.data() == descriptors.data());

    auto context = asio::io_context{};
    auto acceptor = tcp::acceptor{context, {asio::ip::address_v4::loopback(), 0}};
    auto receiver = tcp::socket{context};
    receiver.connect(acceptor.local_endpoint());
    auto sender = acceptor.accept();

    auto received = std::string(expected.size(), '\0');
    auto write_size = std::size_t{};
    auto read_size = std::size_t{};
    auto write_error = boost::system::error_code{};
    auto read_error = boost::system::error_code{};
    asio::async_write(sender, payload.gather_buffers(), [&](auto error, auto size) {
        write_error = error;
        write_size = size;
    });
    asio::async_read(receiver, asio::buffer(received), [&](auto error, auto size) {
        read_error = error;
        read_size = size;
    });
    context.run();

    CHECK_FALSE(write_error);
    CHECK_FALSE(read_error);
    CHECK(write_size == expected.size());
    CHECK(read_size == expected.size());
    CHECK(received == expected);
}

const auto invalid_websocket_close_handler = graph([](wp<TSB<WebSocketServerRequest<bytes>::schema>>) {
    auto memory = allocator{};
    const auto close = bundle<WebSocketClose>(memory, "code"_n = i64{1005}, "reason"_n = "invalid");
    const auto no_message = operators::nothing[type<TS<bytes>>]();
    return bundle<WebSocketResponse<bytes>::schema>("connect_response"_n = operators::const_(make_http_response(101)),
                                                   "message"_n = no_message,
                                                   "close"_n = operators::const_(close));
});

struct AuthenticatedWebSocketHandler {
    In<TSB<WebSocketServerRequest<bytes>::schema>> request;
    In<TS<i64>> identity;
    Out<TSB<WebSocketResponse<bytes>::schema>> response;

    void start() const { ++starts; }

    void evaluate() const {
        if (!request->connect_request.valid() || !request->connect_request.modified() ||
            response->connect_response.valid() || !identity.valid()) {
            return;
        }
        const auto handshake = make_http_response(101);
        response->connect_response.set_value(handshake.view());
    }

    inline static std::atomic<int> starts{};
};

TEST_CASE("WebSocket handler validates close codes before sending them",
          "[feature:websocket][feature:server]") {
    namespace asio = boost::asio;
    namespace beast = boost::beast;
    namespace websocket = beast::websocket;
    using tcp = asio::ip::tcp;

    auto server = ServerTest{};
    auto close_received = false;
    auto close_code = 0U;
    const auto route = websocket_handler("/invalid-close", invalid_websocket_close_handler);

    server.run([&] { (void)route(); }, [&](std::uint16_t port) {
        auto context = asio::io_context{};
        auto socket = websocket::stream<tcp::socket>{context};
        socket.next_layer().connect({asio::ip::make_address("127.0.0.1"), port});
        socket.handshake("localhost", "/invalid-close");
        auto buffer = beast::flat_buffer{};
        auto error = beast::error_code{};
        socket.read(buffer, error);
        close_received = error == websocket::error::closed;
        close_code = static_cast<unsigned>(socket.reason().code);
        server.stop.request_stop();
    });

    CHECK(close_received);
    CHECK(close_code == 1011);
}

TEST_CASE("WebSocket authentication rejects connections and closes accepted connections on revocation",
          "[feature:websocket][feature:service][feature:authentication][feature:validity]") {
    auto reject_on_revocation = false;
    SECTION("identity invalidation closes with policy code") {}
    SECTION("later policy rejection closes with policy code") { reject_on_revocation = true; }

    const auto policy = service<auto(TS<Bundle<HttpServerRequest>>) -> TS<AuthDecision<i64>>>{
        "websocket_test_policy", {"request"}};
    auto revocation_writer = Queue{};
    const auto revocations = queue<TS<i64>>(start = [&](Queue writer) { revocation_writer = writer; });
    const auto policy_node = node([&](In<TS<Bundle<HttpServerRequest>>> request, In<TS<i64>, optional> revocation,
                                      Out<TS<AuthDecision<i64>>> decision) {
        if (revocation.valid()) {
            if (reject_on_revocation) {
                const auto response = make_http_response(403);
                const auto result = auth::reject<i64>(response.view());
                decision.set_value(result.view());
            } else {
                decision.invalidate();
            }
            return;
        }
        if (!request.valid()) return;

        const auto path = scalar_cast<string>(request.value()[2]).value();
        if (path == "/auth/rejected") {
            const auto response = make_http_response(401, {}, {{"WWW-Authenticate", "Basic realm=\"test\""}});
            const auto result = auth::reject<i64>(response.view());
            decision.set_value(result.view());
            return;
        }

        const auto identity = ScalarValue<i64>{73};
        const auto result = auth::accept<i64>(identity.view());
        decision.set_value(result.view());
    });
    const auto policy_implementation = graph(
        [&](wp<TSD<i64, TS<Bundle<HttpServerRequest>>>, "request"_n> requests)
            -> wp<TSD<i64, TS<AuthDecision<i64>>>> {
            const auto updates = revocations();
            return map(policy_node, requests, pass_through(updates)).as<TSD<i64, TS<AuthDecision<i64>>>>();
        });
    AuthenticatedWebSocketHandler::starts.store(0);
    const auto authenticated_handler = node<AuthenticatedWebSocketHandler>();
    const auto rejected_route = websocket_handler("/auth/rejected", authenticated_handler, policy);
    const auto accepted_route = websocket_handler("/auth/accepted", authenticated_handler, policy);

    auto server = ServerTest{};
    auto rejected_status = 0U;
    auto accepted_status = 0U;
    auto rejected_challenge = std::string{};
    auto rejected_handler_starts = -1;
    auto accepted_handler_starts = -1;
    auto close_received = false;
    auto close_code = 0U;
    server.run_with_services(
        [&] {
            (void)rejected_route();
            (void)accepted_route();
        },
        [&](std::uint16_t port) {
            namespace asio = boost::asio;
            namespace beast = boost::beast;
            namespace http = beast::http;
            namespace ssl = asio::ssl;
            namespace websocket = beast::websocket;
            using tcp = asio::ip::tcp;

            auto context = asio::io_context{};
            auto tls = ssl::context{ssl::context::tls_client};
            tls.set_verify_mode(ssl::verify_none);
            auto rejected_tls = ssl::stream<tcp::socket>{context, tls};
            rejected_tls.lowest_layer().connect({asio::ip::make_address("127.0.0.1"), port});
            rejected_tls.handshake(ssl::stream_base::client);
            auto rejected = websocket::stream<ssl::stream<tcp::socket>>{std::move(rejected_tls)};
            auto rejected_response = websocket::response_type{};
            auto error = beast::error_code{};
            rejected.handshake(rejected_response, "localhost", "/auth/rejected", error);
            rejected_status = rejected_response.result_int();
            if (const auto challenge = rejected_response.find(http::field::www_authenticate);
                challenge != rejected_response.end()) {
                rejected_challenge = std::string{challenge->value()};
            }
            rejected_handler_starts = AuthenticatedWebSocketHandler::starts.load();
            beast::error_code ignored;
            rejected.next_layer().lowest_layer().close(ignored);

            auto accepted_tls = ssl::stream<tcp::socket>{context, tls};
            accepted_tls.lowest_layer().connect({asio::ip::make_address("127.0.0.1"), port});
            accepted_tls.handshake(ssl::stream_base::client);
            auto accepted = websocket::stream<ssl::stream<tcp::socket>>{std::move(accepted_tls)};
            auto accepted_response = websocket::response_type{};
            accepted.handshake(accepted_response, "localhost", "/auth/accepted");
            accepted_status = accepted_response.result_int();
            accepted_handler_starts = AuthenticatedWebSocketHandler::starts.load();
            if (!revocation_writer.write(literal::ScalarLiteral(1))) {
                throw std::runtime_error{"could not revoke the WebSocket identity"};
            }

            auto buffer = beast::flat_buffer{};
            accepted.read(buffer, error);
            close_received = error == websocket::error::closed;
            close_code = static_cast<unsigned>(accepted.reason().code);
            server.stop.request_stop();
        },
        [&](ServiceCatalogue &catalogue) { catalogue.register_impl(policy, policy_implementation); },
        ServerOptions{.tls = ServerTlsOptions{test_data_file("test_server_cert.pem"),
                                             test_data_file("test_server_key.pem")}});

    CHECK(rejected_status == 401);
    CHECK(rejected_challenge == "Basic realm=\"test\"");
    CHECK(rejected_handler_starts == 0);
    CHECK(accepted_status == 101);
    CHECK(accepted_handler_starts == 1);
    CHECK(AuthenticatedWebSocketHandler::starts.load() == 1);
    CHECK(close_received);
    CHECK(close_code == 1008);
}

TEST_CASE("graph-managed HTTP server serves configured static files beside graph and WebSocket routes",
          "[feature:http][feature:websocket]") {
    namespace asio = boost::asio;
    namespace beast = boost::beast;
    namespace http = beast::http;
    namespace websocket = beast::websocket;
    using tcp = asio::ip::tcp;

    auto files = GraphStaticFiles{};
    files.write("index.html", "static index");
    files.write("client.mjs", "export const ready = true;");
    files.write("client.wasm", std::string_view{"\0asm", 4});
    files.write("api", "static route");

    const auto api = http_handler("/api", graph([](wp<TS<Bundle<HttpServerRequest>>>) {
        return operators::const_(make_http_response(200, "graph route"));
    }));
    const auto socket = websocket_handler("/socket", websocket_echo_handler);
    auto server = ServerTest{};
    auto graph_route_body = std::string{};
    auto index_body = std::string{};
    auto module_body = std::string{};
    auto index_content_type = std::string{};
    auto module_content_type = std::string{};
    auto wasm_content_type = std::string{};
    auto wasm_body = std::string{};
    auto websocket_handshake_status = 0U;
    auto websocket_echo = std::string{};
    auto websocket_closed = false;
    server.run_with_services(
        [&] {
            (void)api();
            (void)socket();
            (void)http_server();
        },
        [&](std::uint16_t port) {
            auto context = asio::io_context{};
            const auto get = [&](std::string_view target) {
                auto connection = tcp::socket{context};
                connection.connect({asio::ip::make_address("127.0.0.1"), port});
                auto request = http::request<http::empty_body>{http::verb::get, target, 11};
                request.set(http::field::host, "localhost");
                http::write(connection, request);
                auto buffer = beast::flat_buffer{};
                auto response = http::response<http::string_body>{};
                http::read(connection, buffer, response);
                return response;
            };

            const auto index = get("/");
            index_body = index.body();
            index_content_type = index[http::field::content_type];

            const auto module = get("/client.mjs");
            module_content_type = module[http::field::content_type];
            module_body = module.body();

            const auto wasm = get("/client.wasm");
            wasm_content_type = wasm[http::field::content_type];
            wasm_body = wasm.body();

            graph_route_body = get("/api").body();

            auto connection = websocket::stream<tcp::socket>{context};
            connection.next_layer().connect({asio::ip::make_address("127.0.0.1"), port});
            auto response = websocket::response_type{};
            connection.handshake(response, "localhost", "/socket");
            websocket_handshake_status = response.result_int();
            connection.binary(true);
            const auto final_message = std::array{std::byte{0x7f}};
            connection.write(asio::buffer(final_message));
            auto message = beast::flat_buffer{};
            connection.read(message);
            websocket_echo = beast::buffers_to_string(message.data());
            auto error = beast::error_code{};
            connection.read(message, error);
            websocket_closed = error == websocket::error::closed;
            server.stop.request_stop();
        },
        [](ServiceCatalogue &) {},
        ServerOptions{.host = "127.0.0.1", .port = 0,
                      .static_directories = {{.route_prefix = "/", .directory = files.directory}}});

    CHECK(index_body == "static index");
    CHECK(module_body == "export const ready = true;");
    CHECK(index_content_type == "text/html; charset=utf-8");
    CHECK(module_content_type == "text/javascript; charset=utf-8");
    CHECK(wasm_content_type == "application/wasm");
    CHECK((wasm_body == std::string_view{"\0asm", 4}));
    CHECK(graph_route_body == "graph route");
    CHECK(websocket_handshake_status == 101);
    CHECK(websocket_echo == std::string(1, '\x7f'));
    CHECK(websocket_closed);
}

TEST_CASE("graph-managed HTTP server rejects a missing configured static directory",
          "[feature:http][feature:lifecycle]") {
    auto files = GraphStaticFiles{};
    auto catalogue = ServiceCatalogue{};
    register_http_server(catalogue, ServerOptions{
        .static_directories = {{.route_prefix = "/missing", .directory = files.directory / "missing"}},
    });

    CHECK_THROWS(run_graph(
        [] { (void)http_server(); },
        GraphRunOptions{.services = &catalogue,
                        .engine = EvaluationEngine::realtime,
                        .run_time = std::chrono::seconds{1}}));
}

TEST_CASE("HTTP and WebSocket routes can share a path and WebSocket route removal closes active sessions",
          "[feature:websocket][feature:http][feature:lifecycle][transition:removal]") {
    namespace asio = boost::asio;
    namespace beast = boost::beast;
    namespace http = beast::http;
    namespace websocket = beast::websocket;
    using tcp = asio::ip::tcp;

    auto writer = Queue{};
    const auto activations = queue<TSS<i64>>(start = [&](Queue queue) {
        writer = queue;
        if (!queue.write(::literal::TimeSeriesLiteral{1})) {
            throw std::runtime_error{"could not queue the initial WebSocket route activation"};
        }
    });
    const auto http_handler_graph = graph([](wp<TS<Bundle<HttpServerRequest>>>) {
        return operators::const_(make_http_response(200, "http"));
    });
    const auto http_route = http_handler("/shared", http_handler_graph);
    const auto websocket_route = websocket_handler("/shared", websocket_echo_dictionary_handler);

    auto server = ServerTest{};
    auto statuses = std::vector<unsigned>{};
    auto http_bodies = std::vector<std::string>{};
    auto active_close_received = false;
    auto active_close_code = 0U;
    auto final_message = std::string{};
    auto extra_values = std::vector<i64>{};
    auto removed_handshake_status = 0U;
    server.run(
        [&] {
            (void)http_route();
            (void)map([&](auto key) {
                const auto output = websocket_route("ambient"_n = operators::const_(i64{42}));
                const auto extra = operators::getattr(output, util::symbol{"extra"});
                (void)node([&](i64 value) { extra_values.push_back(value); })(extra);
                return key;
            }, activations());
            (void)http_server();
        },
        [&](std::uint16_t port) {
            auto context = asio::io_context{};
            const auto request_http = [&] {
                auto socket = tcp::socket{context};
                socket.connect({asio::ip::make_address("127.0.0.1"), port});
                auto request = http::request<http::empty_body>{http::verb::get, "/shared", 11};
                request.set(http::field::host, "localhost");
                http::write(socket, request);
                auto buffer = beast::flat_buffer{};
                auto reply = http::response<http::string_body>{};
                http::read(socket, buffer, reply);
                statuses.push_back(reply.result_int());
                http_bodies.push_back(std::move(reply.body()));
            };
            request_http();
            if (statuses.back() != 200) throw std::runtime_error{"the HTTP route was not available"};

            auto active = websocket::stream<tcp::socket>{context};
            active.next_layer().connect({asio::ip::make_address("127.0.0.1"), port});
            active.handshake("localhost", "/shared");

            const auto last_payload = std::array{std::byte{'l'}, std::byte{'a'}, std::byte{'s'}, std::byte{'t'}};
            active.binary(true);
            active.write(asio::buffer(last_payload));
            auto message_buffer = beast::flat_buffer{};
            active.read(message_buffer);
            final_message = beast::buffers_to_string(message_buffer.data());

            if (!writer.write(::literal::TimeSeriesLiteral{literal::REMOVED(1)})) {
                throw std::runtime_error{"could not remove the WebSocket route"};
            }
            auto buffer = beast::flat_buffer{};
            auto error = beast::error_code{};
            active.read(buffer, error);
            active_close_received = error == websocket::error::closed;
            active_close_code = static_cast<unsigned>(active.reason().code);

            request_http();
            auto removed = websocket::stream<tcp::socket>{context};
            removed.next_layer().connect({asio::ip::make_address("127.0.0.1"), port});
            auto response = websocket::response_type{};
            removed.handshake(response, "localhost", "/shared", error);
            removed_handshake_status = response.result_int();
            server.stop.request_stop();
        });

    REQUIRE(statuses.size() >= 2);
    CHECK(statuses.front() == 200);
    CHECK(statuses.back() == 200);
    CHECK(http_bodies.front() == "http");
    CHECK(http_bodies.back() == "http");
    CHECK(active_close_received);
    CHECK(active_close_code == 1001);
    CHECK(final_message == "last");
    CHECK(extra_values == std::vector<i64>{42});
    CHECK(removed_handshake_status == 404);
}

TEST_CASE("native binary WebSocket routes bound posted writes and preserve connection events",
          "[feature:websocket][feature:lifecycle][transition:removal]") {
    namespace asio = boost::asio;
    namespace beast = boost::beast;
    namespace websocket = beast::websocket;
    using tcp = asio::ip::tcp;

    auto mutex = std::mutex{};
    auto event = std::condition_variable{};
    auto connection_id = binary_websocket_connection_id{};
    auto opened = false;
    auto closed = false;
    auto incoming = std::string{};
    auto send_results = std::vector<BinaryWebSocketSendResult>{};
    auto server_pointer = static_cast<BinaryWebSocketServer *>(nullptr);
    auto callbacks = BinaryWebSocketCallbacks{
        .on_open = [&](binary_websocket_connection_id id) {
            auto first = server_pointer->send(id, "first");
            auto second = server_pointer->send(id, "second");
            auto overflow = server_pointer->send(id, "overflow");
            {
                const auto lock = std::lock_guard{mutex};
                connection_id = id;
                opened = true;
                send_results = {first, second, overflow};
            }
            event.notify_all();
        },
        .on_message = [&](binary_websocket_connection_id id, std::string message) {
            const auto lock = std::lock_guard{mutex};
            if (id == connection_id) incoming = std::move(message);
            event.notify_all();
        },
        .on_close = [&](binary_websocket_connection_id id) {
            const auto lock = std::lock_guard{mutex};
            if (id == connection_id) closed = true;
            event.notify_all();
        },
    };
    auto limits = BinaryWebSocketLimits{};
    limits.max_pending_messages_per_connection = 2;
    limits.max_pending_messages = 2;
    limits.max_pending_bytes_per_connection = 32;
    limits.max_pending_bytes = 32;
    auto server = BinaryWebSocketServer{{.host = "127.0.0.1", .port = 0}, "/native", std::move(callbacks), limits};
    server_pointer = &server;
    server.start();

    auto context = asio::io_context{};
    auto client = websocket::stream<tcp::socket>{context};
    client.next_layer().connect({asio::ip::make_address("127.0.0.1"), server.port()});
    client.handshake("localhost", "/native");

    auto received = std::vector<std::string>{};
    for (auto index = 0; index != 2; ++index) {
        auto buffer = beast::flat_buffer{};
        client.read(buffer);
        REQUIRE(client.got_binary());
        received.push_back(beast::buffers_to_string(buffer.data()));
    }
    client.binary(true);
    client.write(asio::buffer("request", 7));
    {
        auto lock = std::unique_lock{mutex};
        REQUIRE(event.wait_for(lock, std::chrono::seconds{5}, [&] { return opened && incoming == "request"; }));
        CHECK(connection_id != 0);
        const auto expected_results = std::vector<BinaryWebSocketSendResult>{
            BinaryWebSocketSendResult::accepted, BinaryWebSocketSendResult::accepted,
            BinaryWebSocketSendResult::queue_full};
        CHECK(send_results == expected_results);
    }
    CHECK(received == std::vector<std::string>{"first", "second"});

    server.close(connection_id);
    server.close(connection_id);
    CHECK(server.send(connection_id, "after close") == BinaryWebSocketSendResult::closed);
    {
        auto lock = std::unique_lock{mutex};
        REQUIRE(event.wait_for(lock, std::chrono::seconds{5}, [&] { return closed; }));
    }
}

TEST_CASE("native binary WebSocket routes route two clients and reserve global bytes before posting",
          "[feature:websocket][feature:lifecycle][transition:removal]") {
    namespace asio = boost::asio;
    namespace beast = boost::beast;
    namespace websocket = beast::websocket;
    using tcp = asio::ip::tcp;

    auto mutex = std::mutex{};
    auto event = std::condition_variable{};
    auto connections = std::vector<binary_websocket_connection_id>{};
    auto closed_connections = std::vector<binary_websocket_connection_id>{};
    auto input_messages = std::vector<std::pair<binary_websocket_connection_id, std::string>>{};
    auto input_send_results = std::vector<BinaryWebSocketSendResult>{};
    auto trigger_processed = false;
    auto first_send = BinaryWebSocketSendResult::closed;
    auto second_send = BinaryWebSocketSendResult::closed;
    auto server_pointer = static_cast<BinaryWebSocketServer *>(nullptr);
    auto callbacks = BinaryWebSocketCallbacks{
        .on_open = [&](binary_websocket_connection_id id) {
            const auto lock = std::lock_guard{mutex};
            connections.push_back(id);
            event.notify_all();
        },
        .on_message = [&](binary_websocket_connection_id id, std::string message) {
            if (message == "trigger") {
                auto first_id = binary_websocket_connection_id{};
                auto second_id = binary_websocket_connection_id{};
                {
                    const auto lock = std::lock_guard{mutex};
                    first_id = connections[0];
                    second_id = connections[1];
                }
                auto first_result = server_pointer->send(first_id, "12345678");
                auto second_result = server_pointer->send(second_id, "x");
                {
                    const auto lock = std::lock_guard{mutex};
                    first_send = first_result;
                    second_send = second_result;
                    trigger_processed = true;
                }
                event.notify_all();
                return;
            }

            auto response = std::string{"r:"} + message;
            auto result = server_pointer->send(id, std::move(response));
            {
                const auto lock = std::lock_guard{mutex};
                input_messages.emplace_back(id, std::move(message));
                input_send_results.push_back(result);
            }
            event.notify_all();
        },
        .on_close = [&](binary_websocket_connection_id id) {
            const auto lock = std::lock_guard{mutex};
            closed_connections.push_back(id);
            event.notify_all();
        },
    };
    auto limits = BinaryWebSocketLimits{};
    limits.max_pending_bytes_per_connection = 8;
    limits.max_pending_bytes = 8;
    auto server = BinaryWebSocketServer{{.host = "127.0.0.1", .port = 0}, "/native", std::move(callbacks), limits};
    server_pointer = &server;
    server.start();

    auto context = asio::io_context{};
    auto first_client = websocket::stream<tcp::socket>{context};
    first_client.next_layer().connect({asio::ip::make_address("127.0.0.1"), server.port()});
    first_client.handshake("localhost", "/native");
    auto second_client = websocket::stream<tcp::socket>{context};
    second_client.next_layer().connect({asio::ip::make_address("127.0.0.1"), server.port()});
    second_client.handshake("localhost", "/native");
    {
        auto lock = std::unique_lock{mutex};
        REQUIRE(event.wait_for(lock, std::chrono::seconds{5}, [&] { return connections.size() == 2; }));
        CHECK(connections[0] != connections[1]);
    }

    first_client.binary(true);
    first_client.write(asio::buffer("trigger", 7));
    {
        auto lock = std::unique_lock{mutex};
        REQUIRE(event.wait_for(lock, std::chrono::seconds{5}, [&] { return trigger_processed; }));
        CHECK(first_send == BinaryWebSocketSendResult::accepted);
        CHECK(second_send == BinaryWebSocketSendResult::queue_full);
    }
    auto first_buffer = beast::flat_buffer{};
    first_client.read(first_buffer);
    REQUIRE(first_client.got_binary());
    CHECK(beast::buffers_to_string(first_buffer.data()) == "12345678");

    first_client.write(asio::buffer("one", 3));
    auto first_reply = beast::flat_buffer{};
    first_client.read(first_reply);
    CHECK(beast::buffers_to_string(first_reply.data()) == "r:one");

    second_client.binary(true);
    second_client.write(asio::buffer("two", 3));
    auto second_reply = beast::flat_buffer{};
    second_client.read(second_reply);
    CHECK(beast::buffers_to_string(second_reply.data()) == "r:two");
    {
        auto lock = std::unique_lock{mutex};
        REQUIRE(event.wait_for(lock, std::chrono::seconds{5}, [&] { return input_messages.size() == 2; }));
        const auto expected_messages = std::vector<std::pair<binary_websocket_connection_id, std::string>>{
            {connections[0], "one"}, {connections[1], "two"}};
        CHECK(input_messages == expected_messages);
        CHECK(input_send_results == std::vector<BinaryWebSocketSendResult>{
                                     BinaryWebSocketSendResult::accepted,
                                     BinaryWebSocketSendResult::accepted});
    }

    first_client.close(websocket::close_code::normal);
    second_client.close(websocket::close_code::normal);
    {
        auto lock = std::unique_lock{mutex};
        REQUIRE(event.wait_for(lock, std::chrono::seconds{5}, [&] { return closed_connections.size() == 2; }));
        CHECK(closed_connections == connections);
    }
}

const auto auth_policy = service<auto(TS<Bundle<HttpServerRequest>>) -> TS<AuthDecision<i64>>>{
    "http_auth_policy", {"request"}};

struct AuthPolicy {
    inline static int evaluations{};
};

const auto auth_policy_node = node([](In<TS<Bundle<HttpServerRequest>>> request,
                                      Out<TS<AuthDecision<i64>>> decision) {
    ++AuthPolicy::evaluations;
    const auto path = scalar_cast<string>(request.value()[2]).value();
    if (path == "/auth/rejected") {
        const auto response = make_http_response(401);
        const auto result = auth::reject<i64>(response.view());
        decision.set_value(result.view());
        return;
    }

    const auto identity = ScalarValue<i64>{73};
    const auto result = auth::accept<i64>(identity.view());
    decision.set_value(result.view());
});

const auto auth_policy_implementation = graph(
    [](wp<TSD<i64, TS<Bundle<HttpServerRequest>>>, "request"_n> request)
        -> wp<TSD<i64, TS<AuthDecision<i64>>>> {
        const auto arguments = std::array{MapArgument{WiringArgument{request}}};
        const auto result = map(auth_policy_node, std::span<const MapArgument>{arguments});
        return result.as<TSD<i64, TS<AuthDecision<i64>>>>();
    });

struct AuthenticatedHandler {
    In<TS<Bundle<HttpServerRequest>>> request;
    In<TS<i64>> identity;
    Out<TS<Bundle<HttpResponse>>> response;

    void start() const { ++starts; }

    void evaluate() const {
        ++evaluations;
        const auto result = make_http_response(200, "identity=" + std::to_string(identity.value()));
        response.set_value(result.view());
    }

    inline static int starts{};
    inline static int evaluations{};
};

TEST_CASE("HTTP handlers accept ambient inputs and preserve mapped extra outputs",
          "[feature:http][feature:nested-graph][shape:nested]") {
    using Header = Tuple<string, string>;

    auto extra_values = std::vector<i64>{};
    const auto respond = node([](In<TS<Bundle<HttpServerRequest>>> request, In<TS<i64>> extra,
                                 Out<TS<Bundle<HttpResponse>>> response) {
        const auto headers = ScalarValue<List<Header>>{std::vector<Scalar<Header>>{}};
        const auto path = scalar_cast<string>(request.value()[2]).value();
        const auto body = std::to_string(extra.value()) + std::string{path};
        const auto body_bytes = std::span<const std::byte>{reinterpret_cast<const std::byte *>(body.data()),
                                                            body.size()};
        const auto body_value = ScalarValue<bytes>{body_bytes};
        const auto result = bundle<HttpResponse>("status"_n = i64{200}, "headers"_n = headers.view(),
                                                 "body"_n = body_value.view());
        response.set_value(result.view());
    });
    const auto handler_graph = graph(
        "name"_n = "ambient_http_handler",
        [&](wp<TS<Bundle<HttpServerRequest>>> request, wp<TS<i64>> extra) {
            const auto response = respond(request, extra);
            return bundle<RichHandlerOutput>("response"_n = response, "extra"_n = extra);
        });
    const auto handler = http_handler("/rich", handler_graph);
    auto server = ServerTest{};
    auto response_body = std::string{};
    auto status = 0U;

    server.run(
        [&] {
            const auto result = handler(operators::const_(i64{42}));
            const auto project_extra = GraphTemplate{
                Signature{util::symbol{"project_extra"},
                          {{util::symbol{"bundle"}, &TSB<RichHandlerOutput>::type()}}, TS<i64>::type()},
                [](wp<> bundle) { return operators::getattr(bundle, util::symbol{"extra"}); }};
            const auto arguments = std::array{MapArgument{WiringArgument{result}}};
            const auto extra = map(project_extra, std::span<const MapArgument>{arguments});
            (void)node([&](In<TSD<i64, TS<i64>>> values) {
                const auto collect = [&](const Scalar<i64> &key) { extra_values.push_back(values[key].value()); };
                values.for_each_modified(collect);
            })(extra);
        },
        [&](std::uint16_t port) {
            namespace asio = boost::asio;
            namespace beast = boost::beast;
            namespace http = beast::http;
            using tcp = asio::ip::tcp;

            auto context = asio::io_context{};
            auto socket = tcp::socket{context};
            socket.connect({asio::ip::make_address("127.0.0.1"), port});
            auto request = http::request<http::empty_body>{http::verb::get, "/rich", 11};
            request.set(http::field::host, "localhost");
            http::write(socket, request);
            auto buffer = beast::flat_buffer{};
            auto reply = http::response<http::string_body>{};
            http::read(socket, buffer, reply);
            status = reply.result_int();
            response_body = std::move(reply.body());
            server.stop.request_stop();
        });

    CHECK(status == 200);
    CHECK(response_body == "42/rich");
    CHECK(extra_values == std::vector<i64>{42});
}

TEST_CASE("HTTP authentication passes accepted identities and returns rejections directly",
          "[feature:http][feature:service][feature:authentication]") {
    AuthenticatedHandler::starts = 0;
    AuthenticatedHandler::evaluations = 0;
    AuthPolicy::evaluations = 0;
    const auto handler = node<AuthenticatedHandler>();
    auto server = ServerTest{};
    auto accepted_status = 0U;
    auto accepted_body = std::string{};
    auto rejected_status = 0U;
    auto rejected_body = std::string{};
    const auto accepted_route = http_handler("/auth/accepted", handler, auth_policy);
    const auto rejected_route = http_handler("/auth/rejected", handler, auth_policy);

    server.run_with_services(
        [&] {
            (void)accepted_route();
            (void)rejected_route();
        },
        [&](std::uint16_t port) {
            namespace asio = boost::asio;
            namespace beast = boost::beast;
            namespace http = beast::http;
            using tcp = asio::ip::tcp;

            auto context = asio::io_context{};
            auto socket = tcp::socket{context};
            socket.connect({asio::ip::make_address("127.0.0.1"), port});
            auto buffer = beast::flat_buffer{};

            const auto request = [&](std::string_view path) {
                auto message = http::request<http::empty_body>{http::verb::get, path, 11};
                message.set(http::field::host, "localhost");
                http::write(socket, message);
                auto reply = http::response<http::string_body>{};
                http::read(socket, buffer, reply);
                return reply;
            };

            auto accepted = request("/auth/accepted");
            accepted_status = accepted.result_int();
            accepted_body = std::move(accepted.body());
            auto rejected = request("/auth/rejected");
            rejected_status = rejected.result_int();
            rejected_body = std::move(rejected.body());
            server.stop.request_stop();
        },
        [](ServiceCatalogue &catalogue) { catalogue.register_impl(auth_policy, auth_policy_implementation); });

    CHECK(accepted_status == 200);
    CHECK(accepted_body == "identity=73");
    CHECK(rejected_status == 401);
    CHECK(rejected_body.empty());
    CHECK(AuthenticatedHandler::starts == 1);
    CHECK(AuthenticatedHandler::evaluations == 1);
    CHECK(AuthPolicy::evaluations == 2);
}

TEST_CASE("HTTP authentication keeps pending keys out of handlers and removes stale keys",
          "[feature:http][feature:service][feature:validity][series:tsd][transition:removal]") {
    using Header = Tuple<string, string>;
    auto memory = allocator{};
    const auto headers = ScalarValue<List<Header>>{std::vector<Scalar<Header>>{}};
    const auto body = ScalarValue<bytes>{std::span<const std::byte>{}};
    const auto peer = bundle<HttpPeer>(memory, "address"_n = std::string{"127.0.0.1"}, "port"_n = i64{1});
    const auto request = bundle<HttpServerRequest>(memory, "method"_n = std::string{"GET"},
                                                   "target"_n = std::string{"/auth"},
                                                   "path"_n = std::string{"/auth"}, "query"_n = headers.view(),
                                                   "headers"_n = headers.view(), "body"_n = body.view(),
                                                   "peer"_n = peer.view());
    const auto identity_1 = ScalarValue<i64>{10};
    const auto identity_2 = ScalarValue<i64>{20};
    const auto identity_3 = ScalarValue<i64>{30};
    const auto decision_1 = auth::accept<i64>(memory, identity_1.view());
    const auto decision_2 = auth::accept<i64>(memory, identity_2.view());
    const auto decision_3 = auth::accept<i64>(memory, identity_3.view());

    const auto request_source = node([&](In<TS<i64>> cycle,
                                         Out<TSD<i64, TS<Bundle<HttpServerRequest>>>> output) {
        if (cycle.value() == 1) {
            output[1].set_value(request.view());
            output[2].set_value(request.view());
            output[3].set_value(request.view());
            return;
        }
        output.erase(2);
    });
    const auto decision_source = node([&](In<TS<i64>> cycle,
                                          Out<TSD<i64, TS<AuthDecision<i64>>>> output) {
        if (cycle.value() == 1) {
            output[2].set_value(decision_2.view());
            output[3].set_value(decision_3.view());
            return;
        }
        output[1].set_value(decision_1.view());
        output.erase(3);
    });

    struct IdentityChanges {
        std::vector<std::pair<i64, i64>> added;
        std::vector<i64> removed;
        std::vector<i64> request_keys;
        std::vector<i64> identity_keys;
    };
    auto changes = std::vector<IdentityChanges>{};
    const auto observe = node([&](In<TSD<i64, TS<Bundle<HttpServerRequest>>>, optional> accepted_requests,
                                  In<TSD<i64, TS<i64>>, optional> identities) {
        auto change = IdentityChanges{};
        accepted_requests.for_each_key([&](const Scalar<i64> &key) { change.request_keys.push_back(key.value()); });
        identities.for_each_key([&](const Scalar<i64> &key) { change.identity_keys.push_back(key.value()); });
        std::ranges::sort(change.request_keys);
        std::ranges::sort(change.identity_keys);
        identities.for_each_added([&](const Scalar<i64> &key) {
            change.added.emplace_back(key.value(), identities[key].value());
        });
        identities.for_each_removed([&](const Scalar<i64> &key) { change.removed.push_back(key.value()); });
        if (!change.added.empty() || !change.removed.empty()) changes.push_back(std::move(change));
    });
    const auto test_graph = [&](wp<TS<i64>> cycle) {
        const auto requests = request_source(cycle);
        const auto decisions = decision_source(cycle);
        const auto projection = hg::web::details::http_authenticate_requests(requests, decisions);
        observe(operators::getattr(projection, util::symbol{"requests"}),
                operators::getattr(projection, util::symbol{"identities"}));
        return cycle;
    };

    run_graph(test_graph, {1, 2});

    REQUIRE(changes.size() == 2);
    CHECK(changes[0].added == std::vector<std::pair<i64, i64>>{{2, 20}, {3, 30}});
    CHECK(changes[0].removed.empty());
    CHECK(changes[0].request_keys == changes[0].identity_keys);
    CHECK(changes[0].request_keys == std::vector<i64>{2, 3});
    CHECK(changes[1].added == std::vector<std::pair<i64, i64>>{{1, 10}});
    CHECK(changes[1].removed == std::vector<i64>{2, 3});
    CHECK(changes[1].request_keys == changes[1].identity_keys);
    CHECK(changes[1].request_keys == std::vector<i64>{1});
}

TEST_CASE("HTTP authentication tracks request and decision validity transitions",
          "[feature:http][feature:service][feature:validity][transition:revalidation]") {
    using Header = Tuple<string, string>;
    auto memory = allocator{};
    const auto headers = ScalarValue<List<Header>>{std::vector<Scalar<Header>>{}};
    const auto body = ScalarValue<bytes>{std::span<const std::byte>{}};
    const auto peer = bundle<HttpPeer>(memory, "address"_n = std::string{"127.0.0.1"}, "port"_n = i64{1});
    const auto request = bundle<HttpServerRequest>(memory, "method"_n = std::string{"GET"},
                                                   "target"_n = std::string{"/auth"},
                                                   "path"_n = std::string{"/auth"}, "query"_n = headers.view(),
                                                   "headers"_n = headers.view(), "body"_n = body.view(),
                                                   "peer"_n = peer.view());
    const auto identity = ScalarValue<i64>{10};
    const auto response = make_http_response(401);
    const auto accepted = auth::accept<i64>(memory, identity.view());
    const auto rejected = auth::reject<i64>(memory, response.view());

    const auto request_source = node([&](In<TS<i64>> cycle,
                                         Out<TSD<i64, TS<Bundle<HttpServerRequest>>>> output) {
        if (cycle.value() == 1 || cycle.value() == 3) {
            output[1].set_value(request.view());
        } else if (cycle.value() == 2) {
            output[1].invalidate();
        }
    });
    const auto decision_source = node([&](In<TS<i64>> cycle,
                                          Out<TSD<i64, TS<AuthDecision<i64>>>> output) {
        if (cycle.value() == 1 || cycle.value() == 5 || cycle.value() == 7) {
            output[1].set_value(accepted.view());
        } else if (cycle.value() == 4) {
            output[1].invalidate();
        } else if (cycle.value() == 6) {
            output[1].set_value(rejected.view());
        }
    });

    struct State {
        std::vector<i64> request_keys;
        std::vector<std::pair<i64, i64>> identities;
        std::vector<i64> rejection_keys;
        bool request_reference_matches{};
    };
    auto states = std::vector<State>{};
    const auto observe = node([&](In<TSD<i64, TS<Bundle<HttpServerRequest>>>, optional> original_requests,
                                  In<TSD<i64, TS<Bundle<HttpServerRequest>>>, optional> accepted_requests,
                                  In<TSD<i64, TS<i64>>, optional> identities,
                                  In<TSD<i64, TS<Bundle<HttpResponse>>>, optional> rejections) {
        auto state = State{};
        accepted_requests.for_each_key([&](const Scalar<i64> &key) {
            state.request_keys.push_back(key.value());
            state.request_reference_matches |= original_requests[key].data() == accepted_requests[key].data();
        });
        identities.for_each_key([&](const Scalar<i64> &key) {
            state.identities.emplace_back(key.value(), identities[key].value());
        });
        rejections.for_each_key([&](const Scalar<i64> &key) { state.rejection_keys.push_back(key.value()); });
        std::ranges::sort(state.request_keys);
        std::ranges::sort(state.identities);
        std::ranges::sort(state.rejection_keys);
        states.push_back(std::move(state));
    });

    const auto test_graph = [&](wp<TS<i64>> cycle) {
        const auto requests = request_source(cycle);
        const auto decisions = decision_source(cycle);
        const auto projection = hg::web::details::http_authenticate_requests(requests, decisions);
        observe(requests, operators::getattr(projection, util::symbol{"requests"}),
                operators::getattr(projection, util::symbol{"identities"}),
                operators::getattr(projection, util::symbol{"rejections"}));
        return cycle;
    };

    run_graph(test_graph, {1, 2, 3, 4, 5, 6, 7});

    REQUIRE(states.size() == 7);
    CHECK(states[0].request_keys == std::vector<i64>{1});
    CHECK(states[0].identities == std::vector<std::pair<i64, i64>>{{1, 10}});
    CHECK(states[0].rejection_keys.empty());
    CHECK(states[0].request_reference_matches);
    CHECK(states[1].request_keys.empty());
    CHECK(states[1].identities.empty());
    CHECK(states[1].rejection_keys.empty());
    CHECK(states[2].request_keys == std::vector<i64>{1});
    CHECK(states[2].identities == std::vector<std::pair<i64, i64>>{{1, 10}});
    CHECK(states[2].request_reference_matches);
    CHECK(states[3].request_keys.empty());
    CHECK(states[3].identities.empty());
    CHECK(states[4].request_keys == std::vector<i64>{1});
    CHECK(states[4].identities == std::vector<std::pair<i64, i64>>{{1, 10}});
    CHECK(states[4].request_reference_matches);
    CHECK(states[5].request_keys.empty());
    CHECK(states[5].identities.empty());
    CHECK(states[5].rejection_keys == std::vector<i64>{1});
    CHECK(states[6].request_keys == std::vector<i64>{1});
    CHECK(states[6].identities == std::vector<std::pair<i64, i64>>{{1, 10}});
    CHECK(states[6].rejection_keys.empty());
    CHECK(states[6].request_reference_matches);
}

TEST_CASE("HTTP authentication requires a policy implementation",
          "[feature:http][feature:service][feature:authentication]") {
    const auto route = http_handler("/auth/missing", node<AuthenticatedHandler>(), auth_policy);
    auto catalogue = ServiceCatalogue{};
    register_http_server(catalogue);

    CHECK_THROWS(run_graph(
        [&] {
            (void)route();
            (void)http_server();
        },
        GraphRunOptions{.services = &catalogue,
                        .engine = EvaluationEngine::realtime,
                        .run_time = std::chrono::seconds{1}}));
}

TEST_CASE("HTTP authentication requires a matching identity input",
          "[feature:http][feature:authentication]") {
    const auto wrong_identity_handler = node([](In<TS<Bundle<HttpServerRequest>>>, In<TS<string>>,
                                                 Out<TS<Bundle<HttpResponse>>>) {});
    auto wiring = GraphWiring{};
    auto context = WiringContext{wiring};
    const auto route = http_handler("/auth/wrong-identity", wrong_identity_handler, auth_policy);

    CHECK_THROWS_AS(route(), WiringError);
}

TEST_CASE("HTTP server can start without routes", "[feature:http][feature:lifecycle]") {
    namespace asio = boost::asio;
    namespace beast = boost::beast;
    namespace http = beast::http;
    using tcp = asio::ip::tcp;

    auto server = ServerTest{};
    auto status = 0U;
    server.run([] { (void)http_server(); }, [&](std::uint16_t port) {
        auto context = asio::io_context{};
        auto socket = tcp::socket{context};
        socket.connect({asio::ip::make_address("127.0.0.1"), port});
        auto request = http::request<http::empty_body>{http::verb::get, "/unregistered", 11};
        request.set(http::field::host, "localhost");
        http::write(socket, request);
        auto buffer = beast::flat_buffer{};
        auto reply = http::response<http::string_body>{};
        http::read(socket, buffer, reply);
        status = reply.result_int();
        server.stop.request_stop();
    });

    CHECK(status == 404);
}

TEST_CASE("HTTP server endpoint builds URLs for the bound address and overrides",
          "[feature:http][feature:service]") {
    auto catalogue = ServiceCatalogue{};
    register_http_server(catalogue);

    const auto check_endpoint = node([](In<TS<string>> host, In<TS<i64>> port, In<TS<bool>> tls,
                                        In<TS<string>> http_url, In<TS<string>> websocket_url,
                                        In<TS<string>> named_http_url, In<TS<string>> ipv6_websocket_url) {
        const auto port_text = std::to_string(port.value());
        return host.value() == "127.0.0.1" && port.value() > 0 && !tls.value() &&
               http_url.value() == "http://127.0.0.1:" + port_text + "/api" &&
               websocket_url.value() == "ws://127.0.0.1:" + port_text + "/socket" &&
               named_http_url.value() == "http://service.example.test:" + port_text + "/api" &&
               ipv6_websocket_url.value() == "ws://[::1]:" + port_text + "/socket";
    });

    const auto actual = run_graph(
        [&] {
            const auto endpoint = http_server_endpoint();
            return check_endpoint(endpoint->host, endpoint->port, endpoint->tls, http_server_url("/api"),
                                  websocket_server_url("/socket"),
                                  http_server_url("/api", "service.example.test"),
                                  websocket_server_url("/socket", "::1"));
        },
        GraphRunOptions{.services = &catalogue, .engine = EvaluationEngine::simulation});

    CHECK(actual.equals<bool>({true}));
}

TEST_CASE("HTTPS server endpoint selects secure URL schemes",
          "[feature:http][feature:websocket][feature:service]") {
    auto catalogue = ServiceCatalogue{};
    register_http_server(catalogue, ServerOptions{.tls = ServerTlsOptions{
                                                      test_data_file("test_server_cert.pem"),
                                                      test_data_file("test_server_key.pem")}});

    const auto check_endpoint = node([](In<TS<string>> host, In<TS<i64>> port, In<TS<bool>> tls,
                                        In<TS<string>> http_url, In<TS<string>> websocket_url) {
        const auto port_text = std::to_string(port.value());
        return tls.value() && http_url.value() == "https://" + std::string{host.value()} + ":" + port_text +
                                  "/secure" &&
               websocket_url.value() == "wss://" + std::string{host.value()} + ":" + port_text + "/secure";
    });

    const auto actual = run_graph(
        [&] {
            const auto endpoint = http_server_endpoint();
            return check_endpoint(endpoint->host, endpoint->port, endpoint->tls, http_server_url("/secure"),
                                  websocket_server_url("/secure"));
        },
        GraphRunOptions{.services = &catalogue, .engine = EvaluationEngine::simulation});

    CHECK(actual.equals<bool>({true}));
}

TEST_CASE("HTTP server URL rejects wildcard advertised hosts and accepts overrides",
          "[feature:http][feature:service]") {
    auto catalogue = ServiceCatalogue{};
    register_test_endpoint(catalogue, "0.0.0.0", 8080, false);

    auto failure = std::string{};
    try {
        (void)run_graph([] { return http_server_url(); },
                        GraphRunOptions{.services = &catalogue, .engine = EvaluationEngine::simulation});
    } catch (const std::invalid_argument &error) {
        failure = error.what();
    }
    CHECK(failure == "cannot advertise a wildcard listener address; supply an advertised host");
    CHECK_THROWS_AS(run_graph([] { return http_server_url("/api", "0.0.0.0"); },
                              GraphRunOptions{.services = &catalogue, .engine = EvaluationEngine::simulation}),
                    std::invalid_argument);

    const auto check_override = node([](In<TS<i64>> port, In<TS<string>> http_url, In<TS<string>> websocket_url) {
        const auto port_text = std::to_string(port.value());
        return port.value() > 0 && http_url.value() == "http://public.example.test:" + port_text + "/api" &&
               websocket_url.value() == "ws://public.example.test:" + port_text + "/socket";
    });
    const auto actual = run_graph(
        [&] {
            const auto endpoint = http_server_endpoint();
            return check_override(endpoint->port, http_server_url("/api", "public.example.test"),
                                  websocket_server_url("/socket", "public.example.test"));
        },
        GraphRunOptions{.services = &catalogue, .engine = EvaluationEngine::simulation});

    CHECK(actual.equals<bool>({true}));
}

TEST_CASE("HTTP server URL follows a time-series advertised host through validity changes",
          "[feature:http][feature:service][transition:update][transition:invalidation][transition:revalidation]") {
    auto catalogue = ServiceCatalogue{};
    register_test_endpoint(catalogue, "127.0.0.1", 8080, false);

    const auto check_url = node([](In<TS<string>, optional> host, In<TS<string>, optional> url, In<TS<i64>> port) {
        if (!host.valid()) return !url.valid();
        return url.valid() && url.value() == "http://" + std::string{host.value()} + ":" +
                                      std::to_string(port.value()) + "/api";
    });
    const auto endpoint_url = graph([&](wp<TS<string>> host) {
        return check_url(host, http_server_url("/api", host), http_server_endpoint()->port);
    });
    const auto actual = run_graph(
        endpoint_url, GraphRunOptions{.services = &catalogue, .engine = EvaluationEngine::simulation},
        input<TS<string>>({"first.example.test", "updated.example.test", literal::INVALID,
                           "second.example.test"}));

    CHECK(actual.equals<bool>({true, true, true, true}));
}

TEST_CASE("HTTP server rejects duplicate routes", "[feature:http][feature:lifecycle]") {
    namespace asio = boost::asio;
    namespace beast = boost::beast;
    namespace http = beast::http;
    using tcp = asio::ip::tcp;

    const auto first = Route{"/duplicate", echo_handler};
    const auto second = Route{"/duplicate", echo_handler};
    auto server = ServerTest{};
    auto status = 0U;
    server.run({first, second}, [&](std::uint16_t port) {
        auto context = asio::io_context{};
        auto socket = tcp::socket{context};
        socket.connect({asio::ip::make_address("127.0.0.1"), port});
        auto request = http::request<http::empty_body>{http::verb::get, "/duplicate", 11};
        request.set(http::field::host, "localhost");
        http::write(socket, request);
        auto buffer = beast::flat_buffer{};
        auto reply = http::response<http::string_body>{};
        http::read(socket, buffer, reply);
        status = reply.result_int();
        server.stop.request_stop();
    });

    CHECK(status == 200);
}

TEST_CASE("HTTP route removal withdraws the route and permits a later registration",
          "[feature:http][feature:lifecycle][transition:removal][shape:nested]") {
    namespace asio = boost::asio;
    namespace beast = boost::beast;
    namespace http = beast::http;
    using tcp = asio::ip::tcp;

    auto writer = Queue{};
    const auto activations = queue<TSS<i64>>(start = [&](Queue queue) { writer = queue; });
    const auto handler = http_handler("/dynamic", echo_handler);
    auto server = ServerTest{};
    auto statuses = std::vector<unsigned>{};

    server.run(
        [&] {
            (void)map([&](auto key) {
                (void)handler();
                return key;
            },
                      activations());
            (void)http_server();
        },
        [&](std::uint16_t port) {
            auto context = asio::io_context{};
            const auto request_status = [&] {
                auto socket = tcp::socket{context};
                socket.connect({asio::ip::make_address("127.0.0.1"), port});
                auto request = http::request<http::empty_body>{http::verb::get, "/dynamic", 11};
                request.set(http::field::host, "localhost");
                http::write(socket, request);
                auto buffer = beast::flat_buffer{};
                auto reply = http::response<http::string_body>{};
                http::read(socket, buffer, reply);
                return reply.result_int();
            };
            const auto wait_for_status = [&](unsigned expected) {
                auto status = 0U;
                for (auto attempt = 0; attempt < 100; ++attempt) {
                    try {
                        status = request_status();
                    } catch (const boost::system::system_error &error) {
                        if (error.code() != http::error::end_of_stream) throw;
                    }
                    if (status == expected) return status;
                    std::this_thread::sleep_for(std::chrono::milliseconds{10});
                }
                return status;
            };

            if (!writer.write(::literal::TimeSeriesLiteral{1})) {
                throw std::runtime_error{"could not activate HTTP route"};
            }
            statuses.push_back(wait_for_status(200));
            if (!writer.write(::literal::TimeSeriesLiteral{literal::REMOVED(1)})) {
                throw std::runtime_error{"could not remove HTTP route"};
            }
            statuses.push_back(wait_for_status(404));
            if (!writer.write(::literal::TimeSeriesLiteral{1})) {
                throw std::runtime_error{"could not reactivate HTTP route"};
            }
            statuses.push_back(wait_for_status(200));
            server.stop.request_stop();
        });

    CHECK(statuses == std::vector<unsigned>{200, 404, 200});
}

} // namespace

TEST_CASE("HTTP server handles expectations and keep-alive requests",
          "[feature:http][feature:lifecycle][transition:stop]") {
    namespace asio = boost::asio;
    namespace beast = boost::beast;
    namespace http = beast::http;
    using tcp = asio::ip::tcp;

    auto server = ServerTest{};
    auto statuses = std::vector<unsigned>{};
    auto bodies = std::vector<std::string>{};
    auto interim_status = 0U;
    auto missing_head_length = std::uint64_t{};

    server.run({Route{"/echo", echo_handler}}, [&](std::uint16_t port) {
        auto context = asio::io_context{};
        auto socket = tcp::socket{context};
        socket.connect({asio::ip::make_address("127.0.0.1"), port});

        auto request = http::request<http::string_body>{http::verb::post, "/echo", 11};
        request.set(http::field::host, "localhost");
        request.set(http::field::expect, "100-continue");
        request.body() = std::string{"\0binary\xff", 8};
        request.prepare_payload();
        auto serializer = http::request_serializer<http::string_body>{request};
        http::write_header(socket, serializer);

        auto buffer = beast::flat_buffer{};
        auto interim = http::response<http::empty_body>{};
        http::read(socket, buffer, interim);
        interim_status = interim.result_int();
        http::write(socket, serializer);

        auto response = http::response<http::string_body>{};
        http::read(socket, buffer, response);
        statuses.push_back(response.result_int());
        bodies.push_back(std::move(response.body()));

        auto missing_head = http::request<http::empty_body>{http::verb::head, "/missing", 11};
        missing_head.set(http::field::host, "localhost");
        http::write(socket, missing_head);
        auto missing_head_parser = http::response_parser<http::string_body>{};
        missing_head_parser.skip(true);
        http::read(socket, buffer, missing_head_parser);
        missing_head_length = missing_head_parser.content_length().value_or(0);
        auto missing_head_response = missing_head_parser.release();
        statuses.push_back(missing_head_response.result_int());

        auto missing = http::request<http::empty_body>{http::verb::get, "/missing", 11};
        missing.set(http::field::host, "localhost");
        http::write(socket, missing);
        auto missing_response = http::response<http::string_body>{};
        http::read(socket, buffer, missing_response);
        statuses.push_back(missing_response.result_int());

        auto second = http::request<http::string_body>{http::verb::post, "/echo", 11};
        second.set(http::field::host, "localhost");
        second.body() = "keep alive";
        second.prepare_payload();
        http::write(socket, second);
        auto second_response = http::response<http::string_body>{};
        http::read(socket, buffer, second_response);
        statuses.push_back(second_response.result_int());
        bodies.push_back(std::move(second_response.body()));

        auto unsupported = http::request<http::empty_body>{http::verb::get, "/echo", 11};
        unsupported.set(http::field::host, "localhost");
        unsupported.set(http::field::expect, "custom-expectation");
        http::write(socket, unsupported);
        auto unsupported_response = http::response<http::string_body>{};
        http::read(socket, buffer, unsupported_response);
        statuses.push_back(unsupported_response.result_int());
        server.stop.request_stop();
    });
    CHECK(interim_status == 100);
    CHECK(statuses == std::vector<unsigned>{200, 404, 404, 200, 417});
    CHECK(missing_head_length == 9);
    REQUIRE(bodies.size() == 2);
    CHECK(bodies[0] == std::string{"\0binary\xff", 8});
    CHECK(bodies[1] == "keep alive");
}

TEST_CASE("HTTP server route dictionaries isolate request additions and removals",
          "[feature:http][feature:lifecycle][transition:removal]") {
    using Header = Tuple<string, string>;
    auto route_a_events = std::vector<std::string>{};
    auto route_b_events = std::vector<std::string>{};
    const auto make_response = [](std::string_view text) {
        const auto headers = ScalarValue<List<Header>>{std::vector<Scalar<Header>>{}};
        const auto body_bytes = std::span<const std::byte>{reinterpret_cast<const std::byte *>(text.data()),
                                                            text.size()};
        const auto body = ScalarValue<bytes>{body_bytes};
        return bundle<HttpResponse>("status"_n = i64{200}, "headers"_n = headers.view(), "body"_n = body.view());
    };
    const auto make_handler = [&](std::string route, std::vector<std::string> &events) {
        auto *route_events = &events;
        return node([&, route = std::move(route), route_events](In<TSD<i64, TS<Bundle<HttpServerRequest>>>> requests,
                                                                Out<TSD<i64, TS<Bundle<HttpResponse>>>> responses) {
            auto invocation = route + ":";
            auto changed = false;
            const auto record = [&](std::string_view kind, const auto &key) {
                if (changed) invocation.push_back(',');
                invocation.append(kind);
                invocation.append(std::to_string(key.value()));
                changed = true;
            };
            const auto respond = [&](const auto &key) {
                record("+", key);
                const auto response = make_response(route);
                responses[key].set_value(response.view());
            };
            requests.for_each_modified(respond);
            requests.for_each_removed([&](const auto &key) { record("-", key); });
            route_events->push_back(changed ? std::move(invocation) : route + ":empty");
        });
    };
    const auto route_a = make_handler("A", route_a_events);
    const auto route_b = make_handler("B", route_b_events);
    auto server = ServerTest{};
    auto statuses = std::vector<unsigned>{};
    auto replies = std::vector<std::string>{};

    server.run({Route{"/a", route_a}, Route{"/b", route_b}}, [&](std::uint16_t port) {
        namespace asio = boost::asio;
        namespace http = boost::beast::http;
        using tcp = asio::ip::tcp;

        auto context = asio::io_context{};
        auto socket = tcp::socket{context};
        socket.connect({asio::ip::make_address("127.0.0.1"), port});
        auto buffer = asio::streambuf{};
        for (const auto path : std::array<std::string_view, 4>{"/a", "/b", "/a", "/b"}) {
            auto request = http::request<http::empty_body>{http::verb::get, path, 11};
            request.set(http::field::host, "localhost");
            http::write(socket, request);
            const auto response = read_response(socket, buffer);
            statuses.push_back(response.status);
            replies.push_back(response.body);
        }
        server.stop.request_stop();
    });

    CHECK(statuses == std::vector<unsigned>{200, 200, 200, 200});
    CHECK(route_a_events == std::vector<std::string>{"A:+1", "A:-1", "A:+3", "A:-3"});
    REQUIRE((route_b_events.size() == 3 || route_b_events.size() == 4));
    CHECK(route_b_events[0] == "B:+2");
    CHECK(route_b_events[1] == "B:-2");
    CHECK(route_b_events[2] == "B:+4");
    if (route_b_events.size() == 4) CHECK(route_b_events[3] == "B:-4");
    CHECK(replies == std::vector<std::string>{"A", "B", "A", "B"});
}

TEST_CASE("HTTP server runtime state can be recreated from one compiled graph",
          "[feature:http][feature:lifecycle][transition:start][transition:stop]") {
    auto ports = std::vector<i64>{};
    auto *active_stop_source = static_cast<std::stop_source *>(nullptr);
    const auto capture_port = node([&](In<TS<i64>> port) {
        ports.push_back(port.value());
        active_stop_source->request_stop();
    });

    auto wiring = GraphWiring{};
    auto catalogue = ServiceCatalogue{};
    register_http_server(catalogue);
    auto handler = http_handler("/echo", echo_handler);
    {
        auto context = WiringContext{wiring};
        (void)handler();
        capture_port(http_server());
    }
    wiring.finalize(catalogue);
    auto compiled = CompiledGraph{wiring};

    for (auto run = 0; run < 2; ++run) {
        auto stop = std::stop_source{};
        active_stop_source = &stop;
        auto global_state = GlobalState{};
        auto runtime = RuntimeGraph{compiled, global_state};
        RealtimeEvaluationEngine{}.run(runtime, SystemWallClock::instance().now(), stop.get_token());
    }

    REQUIRE(ports.size() == 2);
    CHECK(ports[0] > 0);
    CHECK(ports[1] > 0);
}

TEST_CASE("HTTP server preserves duplicate fields and applies response framing rules",
          "[feature:http][feature:lifecycle]") {
    namespace asio = boost::asio;
    namespace beast = boost::beast;
    namespace http = beast::http;
    using tcp = asio::ip::tcp;
    using Header = Tuple<string, string>;
    using Literal = literal::ScalarLiteral;

    struct RequestObservation {
        std::string method;
        std::vector<std::pair<std::string, std::string>> query;
        std::vector<std::pair<std::string, std::string>> headers;
    };

    auto observations = std::vector<RequestObservation>{};
    const auto inspect = node([&](In<TS<Bundle<HttpServerRequest>>> request,
                                  Out<TS<Bundle<HttpResponse>>> response) {
        const auto value = request.value();
        auto observation = RequestObservation{.method = std::string{scalar_cast<string>(value[0]).value()}};
        for (const auto [field, destination] :
             std::array{std::pair{value[3], &observation.query}, std::pair{value[4], &observation.headers}}) {
            const auto fields = scalar_cast<List<Header>>(field);
            for (auto index = std::size_t{}; index < fields.size(); ++index) {
                const auto item = fields[index];
                destination->emplace_back(std::string{scalar_cast<string>(item.template get<0>()).value()},
                                          std::string{scalar_cast<string>(item.template get<1>()).value()});
            }
        }
        observations.push_back(std::move(observation));

        auto status = i64{200};
        auto headers = std::vector<ScalarValue<Header>>{};
        auto header_views = std::vector<Scalar<Header>>{};
        headers.push_back(ScalarValue<Header>::from_literal(Literal{"X-Dup", "first"}));
        headers.push_back(ScalarValue<Header>::from_literal(Literal{"X-Middle", "middle"}));
        headers.push_back(ScalarValue<Header>::from_literal(Literal{"x-dup", "second"}));
        const auto &query = observations.back().query;
        for (const auto &[key, item] : query) {
            if (key == "case") {
                if (item == "204") status = 204;
                if (item == "205") status = 205;
                if (item == "304") status = 304;
                if (item == "bad-length") {
                    headers.push_back(ScalarValue<Header>::from_literal(Literal{"Content-Length", "99"}));
                }
            }
        }
        header_views.reserve(headers.size());
        for (const auto &header : headers) header_views.push_back(header.view());
        const auto response_headers = ScalarValue<List<Header>>{header_views};
        const auto body = std::array{std::byte{'r'}, std::byte{'e'}, std::byte{'p'}, std::byte{'l'}, std::byte{'y'}};
        const auto body_value = ScalarValue<bytes>{std::span<const std::byte>{body}};
        const auto reply = bundle<HttpResponse>("status"_n = status, "headers"_n = response_headers.view(),
                                                "body"_n = body_value.view());
        response.set_value(reply.view());
    });

    auto server = ServerTest{};
    auto statuses = std::vector<unsigned>{};
    auto bodies = std::vector<std::string>{};
    auto response_header_names = std::vector<std::string>{};
    auto content_lengths = std::vector<std::string>{};
    auto invalid_framing_closed = false;

    server.run({Route{"/test", inspect}}, [&](std::uint16_t port) {
        auto context = asio::io_context{};
        auto socket = tcp::socket{context};
        auto buffer = asio::streambuf{};
        socket.connect({asio::ip::make_address("127.0.0.1"), port});

        const auto record = [&](std::string request, bool head = false) {
            asio::write(socket, asio::buffer(request));
            const auto response = read_response(socket, buffer, head);
            statuses.push_back(response.status);
            bodies.push_back(response.body);
            const auto length = std::ranges::find_if(response.headers, [](const auto &header) {
                return boost::beast::iequals(header.first, "content-length");
            });
            content_lengths.emplace_back(length == response.headers.end() ? "" : length->second);
            if (statuses.size() == 1) {
                for (const auto &[name, value] : response.headers) {
                    (void)value;
                    if (boost::beast::iequals(name, "x-dup") || boost::beast::iequals(name, "x-middle")) {
                        response_header_names.push_back(name);
                    }
                }
            }
        };

        record("GET /test?dup=one&dup=two HTTP/1.1\r\nHost: localhost\r\nX-Dup: first\r\n"
               "X-Middle: middle\r\nx-dup: second\r\n\r\n");
        record("HEAD /test?case=head HTTP/1.1\r\nHost: localhost\r\n\r\n", true);
        record("GET /test?case=204 HTTP/1.1\r\nHost: localhost\r\n\r\n");
        record("GET /test?case=205 HTTP/1.1\r\nHost: localhost\r\n\r\n");
        record("GET /test?case=304 HTTP/1.1\r\nHost: localhost\r\n\r\n");
        record("GET /test?case=bad-length HTTP/1.1\r\nHost: localhost\r\n\r\n");
        socket.close();

        auto invalid_socket = tcp::socket{context};
        invalid_socket.connect({asio::ip::make_address("127.0.0.1"), port});
        const auto malformed = std::string{
            "POST /test HTTP/1.1\r\nHost: localhost\r\nContent-Length: 1\r\n"
            "Transfer-Encoding: chunked\r\n\r\n0\r\n\r\n"};
        asio::write(invalid_socket, asio::buffer(malformed));
        auto byte = std::array<char, 1>{};
        beast::error_code error;
        (void)invalid_socket.read_some(asio::buffer(byte), error);
        invalid_framing_closed = static_cast<bool>(error);
        server.stop.request_stop();
    });

    REQUIRE(statuses == std::vector<unsigned>{200, 200, 204, 205, 304, 500});
    CHECK(bodies[0] == "reply");
    CHECK(bodies[1].empty());
    CHECK(bodies[2].empty());
    CHECK(bodies[3].empty());
    CHECK(bodies[4].empty());
    CHECK(bodies[5] == "Invalid Response Header");
    CHECK(response_header_names == std::vector<std::string>{"X-Dup", "X-Middle", "x-dup"});
    CHECK(content_lengths == std::vector<std::string>{"5", "5", "", "0", "5", "23"});
    REQUIRE(observations.size() == 6);
    CHECK(observations[0].query == std::vector<std::pair<std::string, std::string>>{
                                         {"dup", "one"}, {"dup", "two"}});
    auto duplicate_headers = std::vector<std::pair<std::string, std::string>>{};
    for (const auto &header : observations[0].headers) {
        if (boost::beast::iequals(header.first, "x-dup") || boost::beast::iequals(header.first, "x-middle")) {
            duplicate_headers.push_back(header);
        }
    }
    CHECK(duplicate_headers == std::vector<std::pair<std::string, std::string>>{
                                   {"X-Dup", "first"}, {"X-Middle", "middle"}, {"x-dup", "second"}});
    CHECK(observations[1].method == "HEAD");
    CHECK(invalid_framing_closed);
}

TEST_CASE("HTTP server parses origin-form paths and query parameters", "[feature:http]") {
    namespace asio = boost::asio;
    using tcp = asio::ip::tcp;
    using Header = Tuple<string, string>;

    struct Observation {
        std::string path;
        std::vector<std::pair<std::string, std::string>> query;
    };
    auto observations = std::vector<Observation>{};
    const auto inspect = node([&](In<TS<Bundle<HttpServerRequest>>> request,
                                  Out<TS<Bundle<HttpResponse>>> response) {
        const auto value = request.value();
        auto observation = Observation{.path = std::string{scalar_cast<string>(value[2]).value()}};
        const auto query = scalar_cast<List<Header>>(value[3]);
        for (auto index = std::size_t{}; index < query.size(); ++index) {
            const auto item = query[index];
            observation.query.emplace_back(std::string{scalar_cast<string>(item.template get<0>()).value()},
                                           std::string{scalar_cast<string>(item.template get<1>()).value()});
        }
        observations.push_back(std::move(observation));
        const auto headers = ScalarValue<List<Header>>{std::span<const Scalar<Header>>{}};
        const auto body = ScalarValue<bytes>{std::span<const std::byte>{}};
        const auto reply = bundle<HttpResponse>("status"_n = i64{200}, "headers"_n = headers.view(),
                                                "body"_n = body.view());
        response.set_value(reply.view());
    });

    auto server = ServerTest{};
    auto valid_statuses = std::vector<unsigned>{};
    auto invalid_statuses = std::vector<unsigned>{};
    server.run({Route{"/path", inspect}, Route{"/a+b", inspect}}, [&](std::uint16_t port) {
        auto context = asio::io_context{};
        auto socket = tcp::socket{context};
        auto buffer = asio::streambuf{};
        socket.connect({asio::ip::make_address("127.0.0.1"), port});
        for (const auto target : {"/p%61th?space=a+b&empty=&flag&duplicate=x&duplicate=y%2Bz", "/a+b"}) {
            const auto request = std::string{"GET "} + target + " HTTP/1.1\r\nHost: localhost\r\n\r\n";
            asio::write(socket, asio::buffer(request));
            valid_statuses.push_back(read_response(socket, buffer).status);
        }
        socket.close();

        const auto read_invalid = [&](std::string request) {
            auto invalid_socket = tcp::socket{context};
            auto invalid_buffer = asio::streambuf{};
            invalid_socket.connect({asio::ip::make_address("127.0.0.1"), port});
            asio::write(invalid_socket, asio::buffer(request));
            invalid_statuses.push_back(read_response(invalid_socket, invalid_buffer).status);
            invalid_socket.close();
        };
        for (const auto target : {"/path?bad=%GG", "/path#fragment", "http://localhost/path"}) {
            read_invalid(std::string{"GET "} + target + " HTTP/1.1\r\nHost: localhost\r\n\r\n");
        }
        read_invalid("GET /path HTTP/1.1\r\n\r\n");
        read_invalid("GET /path HTTP/1.1\r\nHost: localhost\r\nHost: example.com\r\n\r\n");
        read_invalid("GET /path HTTP/1.1\r\nHost:\r\n\r\n");
        read_invalid("GET /path HTTP/1.1\r\nHost: /invalid\r\n\r\n");
        read_invalid("GET /path HTTP/1.1\r\nHost: user@localhost\r\n\r\n");
        server.stop.request_stop();
    });

    CHECK(valid_statuses == std::vector<unsigned>{200, 200});
    CHECK(invalid_statuses == std::vector<unsigned>{400, 400, 400, 400, 400, 400, 400, 400});
    REQUIRE(observations.size() == 2);
    CHECK(observations[0].path == "/path");
    CHECK(observations[0].query == std::vector<std::pair<std::string, std::string>>{
                                      {"space", "a b"}, {"empty", ""}, {"flag", ""}, {"duplicate", "x"},
                                      {"duplicate", "y+z"}});
    CHECK(observations[1].path == "/a+b");
}

TEST_CASE("HTTP server rejects incompatible route signatures", "[feature:http]") {
    const auto no_arguments = node([] {});
    const auto no_output = node([](In<TS<Bundle<HttpServerRequest>>>) {});
    const auto wrong_output = node([](In<TS<Bundle<HttpServerRequest>>>, Out<TS<i64>>) {});

    CHECK_THROWS_AS(http_handler("/zero", no_arguments), std::invalid_argument);
    CHECK_THROWS_AS(http_handler("/no-output", no_output), std::invalid_argument);

    auto wiring = GraphWiring{};
    auto context = WiringContext{wiring};
    auto handler = http_handler("/wrong-output", wrong_output);
    CHECK_THROWS_AS(handler(), WiringError);
}

TEST_CASE("HTTP routes forward named, defaulted scalar arguments through handler resolvers",
          "[feature:http][feature:wiring][feature:wiring-defaults]") {
    using RESOLVED = ScalarVariable<"HTTP_HANDLER_RESOLVED">;

    auto resolved_amounts = std::vector<i64>{};
    const auto response = node([](Out<TS<Bundle<HttpResponse>>>) {});
    const auto handler = graph<RESOLVED>(
        {"request"_n, "amount"_n = i64{5}},
        resolve<RESOLVED> = [&](const WiringArguments &arguments) -> const ScalarType & {
            const auto amount = scalar_cast<i64>(*arguments.scalar("amount")).value();
            resolved_amounts.push_back(amount);
            return int64_type();
        },
        require = [](const WiringArguments &arguments) {
            const auto *mapping = arguments.type_map().find(RESOLVED::type());
            const auto *resolved = mapping == nullptr ? nullptr : std::get_if<const Type *>(mapping);
            return resolved != nullptr && *resolved != nullptr;
        },
        [response](const WiringArguments &arguments, wp<TS<Bundle<HttpServerRequest>>>, i64) {
            static const auto resolved_output = node([](Out<TS<RESOLVED>>) {});
            (void)resolved_output(arguments.type_map());
            return response();
        });
    const auto route = http_handler("/arguments", handler);

    auto wiring = GraphWiring{};
    {
        const auto context = WiringContext{wiring};
        const auto request = node([](Out<TS<Bundle<HttpServerRequest>>>) {});
        CHECK_NOTHROW((void)handler(request(), "amount"_n = i64{7}));
        CHECK_NOTHROW((void)route());
        CHECK_NOTHROW((void)route("amount"_n = i64{9}));
    }

    CHECK(resolved_amounts == std::vector<i64>{7, 5, 9});
}

TEST_CASE("HTTP server removes disconnected requests before replying to later requests",
          "[feature:http][feature:lifecycle][transition:removal]") {
    namespace asio = boost::asio;
    namespace beast = boost::beast;
    namespace http = beast::http;
    using tcp = asio::ip::tcp;
    using Header = Tuple<string, string>;

    auto mutex = std::mutex{};
    auto changed = std::condition_variable{};
    auto first_id = i64{};
    auto first_seen = false;
    auto first_removed = false;
    auto second_response = std::string{};
    const auto delayed = node([&](In<TSD<i64, TS<Bundle<HttpServerRequest>>>> requests,
                                  Out<TSD<i64, TS<Bundle<HttpResponse>>>> responses) {
        requests.for_each_added([&](const auto &key) {
            {
                auto lock = std::lock_guard{mutex};
                if (!first_seen) {
                    first_id = key.value();
                    first_seen = true;
                    changed.notify_all();
                    return;
                }
            }

            const auto reply = [&](std::string_view text) {
                const auto status = ScalarValue<i64>{200};
                const auto headers = ScalarValue<List<Header>>{std::vector<Scalar<Header>>{}};
                const auto body_bytes = std::span<const std::byte>{
                    reinterpret_cast<const std::byte *>(text.data()), text.size()};
                const auto body = ScalarValue<bytes>{body_bytes};
                const auto value = bundle<HttpResponse>("status"_n = status.view(), "headers"_n = headers.view(),
                                                        "body"_n = body.view());
                return ScalarValue<Bundle<HttpResponse>>{value.view()};
            };

            const auto stale = reply("stale");
            responses[first_id].set_value(stale.view());
            const auto current = reply("second");
            responses[key].set_value(current.view());
            {
                auto lock = std::lock_guard{mutex};
                second_response = "second";
            }
            changed.notify_all();
        });
        requests.for_each_removed([&](const auto &key) {
            auto lock = std::lock_guard{mutex};
            if (key.value() == first_id) {
                first_removed = true;
                changed.notify_all();
            }
        });
    });

    auto server = ServerTest{};
    auto client_reply = std::string{};
    auto removal_observed = false;

    server.run({Route{"/pending", delayed}}, [&](std::uint16_t port) {
        auto context = asio::io_context{};
        auto first_socket = tcp::socket{context};
        first_socket.connect({asio::ip::make_address("127.0.0.1"), port});
        auto first = http::request<http::empty_body>{http::verb::get, "/pending", 11};
        first.set(http::field::host, "localhost");
        http::write(first_socket, first);

        {
            auto lock = std::unique_lock{mutex};
            if (!changed.wait_for(lock, std::chrono::seconds{3}, [&] { return first_seen; })) {
                throw std::runtime_error{"first HTTP request was not delivered"};
            }
        }
        beast::error_code ignored;
        first_socket.shutdown(tcp::socket::shutdown_both, ignored);
        first_socket.close(ignored);

        {
            auto lock = std::unique_lock{mutex};
            if (!changed.wait_for(lock, std::chrono::seconds{3}, [&] { return first_removed; })) {
                throw std::runtime_error{"disconnected HTTP request was not removed"};
            }
            removal_observed = first_removed;
        }

        auto second_socket = tcp::socket{context};
        second_socket.connect({asio::ip::make_address("127.0.0.1"), port});
        auto second = http::request<http::empty_body>{http::verb::get, "/pending", 11};
        second.set(http::field::host, "localhost");
        http::write(second_socket, second);
        auto buffer = beast::flat_buffer{};
        auto response = http::response<http::string_body>{};
        http::read(second_socket, buffer, response);
        client_reply = std::move(response.body());
        server.stop.request_stop();
    });
    CHECK(removal_observed);
    CHECK(second_response == "second");
    CHECK(client_reply == "second");
}

TEST_CASE("HTTP server closes a connection with a pending request when the graph stops",
          "[feature:http][feature:lifecycle][transition:stop]") {
    namespace asio = boost::asio;
    namespace beast = boost::beast;
    using tcp = asio::ip::tcp;

    auto server = ServerTest{};
    auto request_seen = false;
    const auto hold_open = node([&](In<TS<Bundle<HttpServerRequest>>> request,
                                    Out<TS<Bundle<HttpResponse>>>) {
        if (request.valid() && !request_seen) {
            request_seen = true;
            server.stop.request_stop();
        }
    });
    auto pending_connection_closed = false;

    server.run({Route{"/pending", hold_open}}, [&](std::uint16_t port) {
        auto context = asio::io_context{};
        auto socket = tcp::socket{context};
        socket.connect({asio::ip::make_address("127.0.0.1"), port});
        const auto request = std::string{
            "GET /pending HTTP/1.1\r\nHost: localhost\r\nConnection: keep-alive\r\n\r\n"};
        asio::write(socket, asio::buffer(request));
        auto byte = std::array<char, 1>{};
        beast::error_code error;
        (void)socket.read_some(asio::buffer(byte), error);
        pending_connection_closed = static_cast<bool>(error);
    });
    CHECK(request_seen);
    CHECK(pending_connection_closed);
}

TEST_CASE("HTTPS server serves a request and completes TLS shutdown", "[feature:https][feature:http]") {
    namespace asio = boost::asio;
    namespace beast = boost::beast;
    namespace http = boost::beast::http;
    namespace ssl = asio::ssl;
    using tcp = asio::ip::tcp;

    const auto handler = Route{"/secure", echo_handler};
    auto server = ServerTest{};
    auto response_status = 0U;
    auto response_body = std::string{};
    server.run_with_services(
        [&] { (void)handler.handler(); },
        [&](std::uint16_t port) {
            auto context = asio::io_context{};
            auto tls = ssl::context{ssl::context::tls_client};
            tls.load_verify_file(test_data_file("test_server_cert.pem"));
            auto stream = ssl::stream<tcp::socket>{context, tls};
            stream.set_verify_mode(ssl::verify_peer);
            stream.set_verify_callback(ssl::host_name_verification{"localhost"});
            stream.lowest_layer().connect({asio::ip::make_address("127.0.0.1"), port});
            stream.handshake(ssl::stream_base::client);

            auto request = http::request<http::string_body>{http::verb::get, "/secure", 11};
            request.set(http::field::host, "localhost");
            request.keep_alive(false);
            http::write(stream, request);

            auto buffer = boost::beast::flat_buffer{};
            auto response = http::response<http::string_body>{};
            http::read(stream, buffer, response);
            response_status = response.result_int();
            response_body = std::move(response.body());

            beast::error_code error;
            stream.shutdown(error);
            if (error) {
                throw boost::system::system_error{error};
            }
            server.stop.request_stop();
        },
        [](ServiceCatalogue &) {},
        ServerOptions{.tls = ServerTlsOptions{test_data_file("test_server_cert.pem"),
                                             test_data_file("test_server_key.pem")}});

    CHECK(response_status == 200);
    CHECK(response_body.empty());
}

TEST_CASE("HTTPS server closes pending TLS sessions when the graph stops",
          "[feature:https][feature:lifecycle][transition:stop]") {
    namespace asio = boost::asio;
    namespace beast = boost::beast;
    namespace ssl = asio::ssl;
    using tcp = asio::ip::tcp;

    auto server = ServerTest{};
    auto request_seen = false;
    auto pending_handshake_closed = false;
    auto pending_request_closed = false;
    auto pending_response_closed = false;
    const auto hold_open = node([&](In<TS<Bundle<HttpServerRequest>>> request,
                                    Out<TS<Bundle<HttpResponse>>>) {
        if (request.valid()) {
            request_seen = true;
            server.stop.request_stop();
        }
    });
    const auto route = Route{"/hold", hold_open};
    server.run_with_services(
        [&] { (void)route.handler(); },
        [&](std::uint16_t port) {
            auto context = asio::io_context{};
            auto pending_handshake = tcp::socket{context};
            pending_handshake.connect({asio::ip::make_address("127.0.0.1"), port});

            auto tls = ssl::context{ssl::context::tls_client};
            tls.set_verify_mode(ssl::verify_none);
            auto pending_request = ssl::stream<tcp::socket>{context, tls};
            pending_request.lowest_layer().connect({asio::ip::make_address("127.0.0.1"), port});
            pending_request.handshake(ssl::stream_base::client);
            const auto partial_request = std::string{"GET / HTTP/1.1\r\nHost: localhost\r\nX-Test: "};
            asio::write(pending_request, asio::buffer(partial_request));
            auto held_response = ssl::stream<tcp::socket>{context, tls};
            held_response.lowest_layer().connect({asio::ip::make_address("127.0.0.1"), port});
            held_response.handshake(ssl::stream_base::client);
            const auto held_request = std::string{
                "GET /hold HTTP/1.1\r\nHost: localhost\r\nConnection: keep-alive\r\n\r\n"};
            asio::write(held_response, asio::buffer(held_request));

            auto byte = std::array<char, 1>{};
            beast::error_code error;
            (void)held_response.read_some(asio::buffer(byte), error);
            pending_response_closed = static_cast<bool>(error);
            error.clear();
            (void)pending_request.read_some(asio::buffer(byte), error);
            pending_request_closed = static_cast<bool>(error);
            error.clear();
            (void)pending_handshake.read_some(asio::buffer(byte), error);
            pending_handshake_closed = static_cast<bool>(error);
        },
        [](ServiceCatalogue &) {},
        ServerOptions{.tls = ServerTlsOptions{test_data_file("test_server_cert.pem"),
                                             test_data_file("test_server_key.pem")}});

    CHECK(request_seen);
    CHECK(pending_response_closed);
    CHECK(pending_request_closed);
    CHECK(pending_handshake_closed);
}

TEST_CASE("HTTPS server stops a WebSocket connection awaiting graph admission",
          "[feature:websocket][feature:https][feature:lifecycle][transition:stop]") {
    namespace asio = boost::asio;
    namespace beast = boost::beast;
    namespace ssl = asio::ssl;
    namespace websocket = beast::websocket;
    using tcp = asio::ip::tcp;

    auto server = ServerTest{};
    auto request_seen = false;
    auto handshake_closed = false;
    const auto handler = graph([&](wp<TSB<WebSocketServerRequest<bytes>::schema>> request) {
        (void)node([&](In<TS<Bundle<HttpServerRequest>>> connect_request) {
            if (connect_request.valid()) {
                request_seen = true;
                server.stop.request_stop();
            }
        })(request->connect_request);
        return bundle<WebSocketResponse<bytes>::schema>(
            "connect_response"_n = operators::nothing[type<TS<Bundle<HttpResponse>>>](),
            "message"_n = operators::nothing[type<TS<bytes>>](),
            "close"_n = operators::nothing[type<TS<Bundle<WebSocketClose>>>]());
    });
    const auto route = websocket_handler("/pending", handler);

    server.run_with_services(
        [&] { (void)route(); },
        [&](std::uint16_t port) {
            auto context = asio::io_context{};
            auto tls = ssl::context{ssl::context::tls_client};
            tls.set_verify_mode(ssl::verify_none);
            auto stream = ssl::stream<tcp::socket>{context, tls};
            stream.lowest_layer().connect({asio::ip::make_address("127.0.0.1"), port});
            stream.handshake(ssl::stream_base::client);
            auto socket = websocket::stream<ssl::stream<tcp::socket>>{std::move(stream)};

            auto response = websocket::response_type{};
            beast::error_code error;
            socket.handshake(response, "localhost:" + std::to_string(port), "/pending", error);
            handshake_closed = static_cast<bool>(error);
        },
        [](ServiceCatalogue &) {},
        ServerOptions{.tls = ServerTlsOptions{test_data_file("test_server_cert.pem"),
                                             test_data_file("test_server_key.pem")}});

    CHECK(request_seen);
    CHECK(handshake_closed);
}
