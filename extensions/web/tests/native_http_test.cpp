#include <hg/web/binary_websocket_server.hpp>

#include <boost/asio.hpp>
#include <boost/beast.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
using tcp = asio::ip::tcp;
using namespace hg::web;
using namespace std::chrono_literals;

http::response<http::string_body> read_response(tcp::socket &stream) {
    auto buffer = beast::flat_buffer{};
    auto response = http::response<http::string_body>{};
    http::read(stream, buffer, response);
    return response;
}

void send_request(tcp::socket &stream, std::string_view target, std::string body = {}) {
    auto message = http::request<http::string_body>{http::verb::post, target, 11};
    message.set(http::field::host, "localhost");
    message.body() = std::move(body);
    message.prepare_payload();
    http::write(stream, message);
}

http::response<http::string_body> request(tcp::socket &stream, std::string_view target, std::string body = {}) {
    send_request(stream, target, std::move(body));
    return read_response(stream);
}

struct ReleaseHandler {
    std::promise<void> &promise;
    bool released{};
    void release() {
        if (!std::exchange(released, true))
            promise.set_value();
    }
    ~ReleaseHandler() { release(); }
};

} // namespace

TEST_CASE("native HTTP routes validate registration and select the longest bounded prefix", "[feature:http]") {
    auto server = BinaryWebSocketServer{{.host = "127.0.0.1", .port = 0}, "/native", {}};
    const auto echo = [](NativeHttpRequest request) { return NativeHttpResponse{.body = request.path}; };
    for (const auto *prefix : {"", "relative", "/a/../b", "/a/./b", "/a?b", "/a#b", "/a%2fb", "/a\\b", "//a"}) {
        CAPTURE(prefix);
        CHECK_THROWS_AS(server.serve_http(prefix, echo), std::invalid_argument);
    }
    CHECK_THROWS_AS(server.serve_http("/api", {}), std::invalid_argument);
    server.serve_http("/api/", echo);
    CHECK_THROWS_AS(server.serve_http("/api", echo), std::invalid_argument);
    server.serve_http("/api/deep",
                      [](NativeHttpRequest request) { return NativeHttpResponse{.body = "deep " + request.path}; });
    server.start();
    CHECK_THROWS_AS(server.serve_http("/late", echo), std::logic_error);
    auto context = asio::io_context{};
    auto stream = tcp::socket{context};
    stream.connect({asio::ip::make_address("127.0.0.1"), server.port()});
    CHECK(request(stream, "/api").body() == "/api");
    CHECK(request(stream, "/api/child").body() == "/api/child");
    CHECK(request(stream, "/api/deep/child").body() == "deep /api/deep/child");
    CHECK(request(stream, "/api/deeper").body() == "/api/deeper");
    CHECK(request(stream, "/api-other").result() == http::status::not_found);
}

TEST_CASE("native HTTP preserves owning input and validates handler responses", "[feature:http]") {
    auto server = BinaryWebSocketServer{{.host = "127.0.0.1", .port = 0}, "/native", {}};
    auto observed = NativeHttpRequest{};
    auto observed_mutex = std::mutex{};
    server.serve_http("/api", [&](NativeHttpRequest request) {
        auto lock = std::lock_guard{observed_mutex};
        observed = std::move(request);
        return NativeHttpResponse{.status = 201, .headers = {{"X-Test", "native"}}, .body = observed.body};
    });
    server.serve_http("/throw", [](NativeHttpRequest) -> NativeHttpResponse { throw std::runtime_error{"handler"}; });
    server.serve_http("/bad-header", [](NativeHttpRequest) {
        return NativeHttpResponse{.headers = {{"Invalid\r\nHeader", "unsafe"}}, .body = "rejected"};
    });
    server.start();
    auto context = asio::io_context{};
    auto stream = tcp::socket{context};
    stream.connect({asio::ip::make_address("127.0.0.1"), server.port()});
    const auto body = std::string{"owned\0bytes", 11};
    auto response = request(stream, "/api/caf%C3%A9?x=one&x=two", body);
    CHECK(response.result_int() == 201);
    CHECK(response.body() == body);
    CHECK(response["X-Test"] == "native");
    const auto snapshot = [&] {
        auto lock = std::lock_guard{observed_mutex};
        return observed;
    }();
    CHECK(snapshot.method == "POST");
    CHECK(snapshot.target == "/api/caf%C3%A9?x=one&x=two");
    CHECK(snapshot.path == "/api/caf\xc3\xa9");
    REQUIRE(snapshot.query.size() == 2);
    CHECK((snapshot.query[0] == std::pair<std::string, std::string>{"x", "one"}));
    CHECK((snapshot.query[1] == std::pair<std::string, std::string>{"x", "two"}));
    CHECK(snapshot.peer_address == "127.0.0.1");
    CHECK(snapshot.peer_port != 0);
    response = request(stream, "/throw");
    CHECK(response.result() == http::status::internal_server_error);
    CHECK(response[http::field::cache_control] == "no-store");
    CHECK(request(stream, "/api").result_int() == 201);
    CHECK(request(stream, "/bad-header").result() == http::status::internal_server_error);
}

TEST_CASE("native HTTP invokes the registered stateful handler for each request", "[feature:http]") {
    auto server = BinaryWebSocketServer{{.host = "127.0.0.1", .port = 0}, "/native", {}};
    server.serve_http("/counter", [count = 0](NativeHttpRequest) mutable {
        return NativeHttpResponse{.body = std::to_string(++count)};
    });
    server.start();
    auto context = asio::io_context{};
    auto stream = tcp::socket{context};
    stream.connect({asio::ip::make_address("127.0.0.1"), server.port()});
    CHECK(request(stream, "/counter").body() == "1");
    CHECK(request(stream, "/counter").body() == "2");
}

TEST_CASE("native HTTP workers leave the listener responsive and discard disconnected completions", "[feature:http]") {
    auto entered = std::promise<void>{};
    auto ready = entered.get_future();
    auto release = std::promise<void>{};
    auto released = release.get_future().share();
    auto server = BinaryWebSocketServer{{.host = "127.0.0.1", .port = 0}, "/native", {}};
    server.serve_http("/blocked", [&](NativeHttpRequest) {
        entered.set_value();
        released.wait();
        return NativeHttpResponse{.body = "late completion"};
    });
    server.serve_http("/healthy", [](NativeHttpRequest) { return NativeHttpResponse{.body = "healthy"}; });
    server.start();
    auto cleanup = ReleaseHandler{release};
    auto context = asio::io_context{};
    const auto endpoint = tcp::endpoint{asio::ip::make_address("127.0.0.1"), server.port()};
    auto disconnected = tcp::socket{context};
    disconnected.connect(endpoint);
    send_request(disconnected, "/blocked");
    REQUIRE(ready.wait_for(5s) == std::future_status::ready);
    disconnected.close();
    auto stream = tcp::socket{context};
    stream.connect(endpoint);
    CHECK(request(stream, "/unregistered").result() == http::status::not_found);
    // The WebSocket handshake must run on the listener while the worker remains blocked.
    auto websocket = beast::websocket::stream<tcp::socket>{context};
    websocket.next_layer().connect(endpoint);
    CHECK_NOTHROW(websocket.handshake("localhost", "/native"));
    websocket.close(beast::websocket::close_code::normal);
    cleanup.release();
    CHECK(request(stream, "/healthy").body() == "healthy");
}

TEST_CASE("native HTTP shutdown waits for executing handlers", "[feature:http]") {
    auto entered = std::promise<void>{};
    auto ready = entered.get_future();
    auto release = std::promise<void>{};
    auto released = release.get_future().share();
    auto server = std::make_unique<BinaryWebSocketServer>(ServerOptions{.host = "127.0.0.1", .port = 0}, "/native",
                                                          BinaryWebSocketCallbacks{});
    server->serve_http("/blocked", [&](NativeHttpRequest) {
        entered.set_value();
        released.wait();
        return NativeHttpResponse{.body = "late completion"};
    });
    server->start();
    auto context = asio::io_context{};
    auto stream = tcp::socket{context};
    stream.connect({asio::ip::make_address("127.0.0.1"), server->port()});
    send_request(stream, "/blocked");
    auto cleanup = ReleaseHandler{release};
    REQUIRE(ready.wait_for(5s) == std::future_status::ready);
    auto stopped = std::async(std::launch::async, [&] { server.reset(); });
    CHECK(stopped.wait_for(30ms) == std::future_status::timeout);
    // Release before joining; the destructor must consume the callback completion safely.
    cleanup.release();
    CHECK(stopped.wait_for(5s) == std::future_status::ready);
    stopped.get();
}

TEST_CASE("native HTTP capacity bounds queued request count and bytes", "[feature:http]") {
    const auto byte_limit = GENERATE(false, true);
    auto entered = std::promise<void>{};
    auto ready = entered.get_future();
    auto release = std::promise<void>{};
    auto released = release.get_future().share();
    auto first = std::atomic<bool>{true};
    auto server = BinaryWebSocketServer{{.host = "127.0.0.1", .port = 0}, "/native", {}};
    server.serve_http("/queued", [&](NativeHttpRequest) {
        if (first.exchange(false)) {
            entered.set_value();
            released.wait();
        }
        return NativeHttpResponse{.status = 204};
    });
    server.start();
    auto cleanup = ReleaseHandler{release};
    auto context = asio::io_context{};
    const auto endpoint = tcp::endpoint{asio::ip::make_address("127.0.0.1"), server.port()};
    auto executing = tcp::socket{context};
    executing.connect(endpoint);
    const auto body = std::string(byte_limit ? 6 * 1024 * 1024 : 0, 'x');
    send_request(executing, "/queued", body);
    REQUIRE(ready.wait_for(5s) == std::future_status::ready);
    auto queued = std::vector<tcp::socket>{};
    const auto request_count = byte_limit ? 2 : 64;
    for (auto index = 0; index != request_count; ++index) {
        auto &stream = queued.emplace_back(context);
        stream.connect(endpoint);
        send_request(stream, "/queued", body);
    }
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    auto rejected = static_cast<tcp::socket *>(nullptr);
    while (std::chrono::steady_clock::now() < deadline && !rejected) {
        for (auto &stream : queued) {
            if (!stream.available())
                continue;
            rejected = &stream;
            break;
        }
        if (!rejected)
            std::this_thread::sleep_for(1ms);
    }
    REQUIRE(rejected);
    CHECK(read_response(*rejected).result() == http::status::service_unavailable);
    cleanup.release();
    CHECK(read_response(executing).result() == http::status::no_content);
    for (auto &stream : queued) {
        if (&stream != rejected)
            CHECK(read_response(stream).result() == http::status::no_content);
    }
}
