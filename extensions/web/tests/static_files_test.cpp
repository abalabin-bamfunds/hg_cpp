#include <hg/web/binary_websocket_server.hpp>

#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/beast.hpp>
#include <boost/beast/ssl.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

namespace {

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
namespace websocket = beast::websocket;
namespace ssl = asio::ssl;
using tcp = asio::ip::tcp;
using namespace hg::web;

struct StaticFiles {
    StaticFiles() {
        static auto sequence = std::atomic<unsigned>{};
        directory = std::filesystem::temp_directory_path() /
                    ("hg-web-static-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
                     "-" + std::to_string(sequence.fetch_add(1)));
        std::filesystem::create_directories(directory / "public");
        std::filesystem::create_directories(directory / "public-sibling");
    }

    ~StaticFiles() {
        auto error = std::error_code{};
        std::filesystem::remove_all(directory, error);
    }

    void write(std::string_view name, std::string_view bytes) const {
        const auto path = directory / std::filesystem::path{std::u8string{name.begin(), name.end()}};
        std::filesystem::create_directories(path.parent_path());
        auto file = std::ofstream{path, std::ios::binary};
        file.exceptions(std::ios::badbit | std::ios::failbit);
        file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }

    void sparse_file(std::string_view name, std::size_t size) const {
        auto file = std::ofstream{directory / name, std::ios::binary};
        file.exceptions(std::ios::badbit | std::ios::failbit);
        file.seekp(static_cast<std::streamoff>(size - 1));
        file.put('\0');
    }

    std::filesystem::path directory;
};

template <typename Stream>
http::response<http::string_body> request(Stream &stream, beast::flat_buffer &buffer, std::string_view target,
                                          http::verb method = http::verb::get) {
    auto message = http::request<http::empty_body>{method, target, 11};
    message.set(http::field::host, "localhost");
    http::write(stream, message);
    auto response = http::response_parser<http::string_body>{};
    response.body_limit(128 * 1024 * 1024);
    response.skip(method == http::verb::head);
    http::read(stream, buffer, response);
    return response.release();
}

} // namespace

TEST_CASE("static files and binary WebSockets share plain and TLS listeners", "[feature:http][feature:websocket]") {
    const auto tls_enabled = GENERATE(false, true);
    auto files = StaticFiles{};
    files.write("public/index.html", "<h1>native</h1>");
    files.write("public/empty.bin", "");
    files.write("public/caf\xc3\xa9 module.js", "utf8 path");
    files.write("public/theme.CSS", "body {}");
    files.write("public/config.json", "{}");
    files.write("public/icon.svg", "<svg/>");
    files.write("public/font.woff2", "font");
    files.write("public/module.mjs", "export const ready = true;");
    files.write("public/client.wasm", std::string_view{"\0asm", 4});
    auto content = std::string(1024 * 1024 + 31, '\0');
    for (auto index = std::size_t{}; index < content.size(); ++index) content[index] = static_cast<char>(index % 251);
    files.write("public/large.bin", content);

    auto options = ServerOptions{.host = "127.0.0.1", .port = 0};
    if (tls_enabled) {
        const auto data = std::filesystem::path{__FILE__}.parent_path() / "data";
        options.tls = ServerTlsOptions{.certificate_chain_file = (data / "test_server_cert.pem").string(),
                                       .private_key_file = (data / "test_server_key.pem").string()};
    }
    auto server = std::unique_ptr<BinaryWebSocketServer>{};
    auto callbacks = BinaryWebSocketCallbacks{
        .on_message = [&](binary_websocket_connection_id id, std::string bytes) {
            static_cast<void>(server->send(id, std::move(bytes)));
        },
    };
    server = std::make_unique<BinaryWebSocketServer>(options, "/native", std::move(callbacks));
    server->serve_files("/", files.directory / "public");
    server->serve_http("/api", [](NativeHttpRequest) { return NativeHttpResponse{.body = "native route"}; });
    server->start();
    auto context = asio::io_context{};
    const auto endpoint = tcp::endpoint{asio::ip::make_address("127.0.0.1"), server->port()};
    const auto check_http = [&](auto &stream) {
        auto buffer = beast::flat_buffer{};
        CHECK(request(stream, buffer, "/api/child").body() == "native route");
        auto response = request(stream, buffer, "/");
        CHECK(response.result() == http::status::ok);
        CHECK(response.body() == "<h1>native</h1>");
        CHECK(response[http::field::content_type] == "text/html; charset=utf-8");
        CHECK(response[http::field::cache_control] == "no-cache");
        CHECK(response.keep_alive());
        response = request(stream, buffer, "/large.bin", http::verb::head);
        CHECK(response[http::field::content_length] == std::to_string(content.size()));
        CHECK(response.body().empty());
        response = request(stream, buffer, "/large.bin");
        CHECK(response.body() == content);
        CHECK(response[http::field::content_length] == std::to_string(content.size()));
        CHECK(response[http::field::content_type] == "application/octet-stream");
        CHECK(response[http::field::transfer_encoding].empty());
        response = request(stream, buffer, "/empty.bin");
        CHECK(response.result() == http::status::ok);
        CHECK(response[http::field::content_length] == "0");
        CHECK(response.body().empty());
        response = request(stream, buffer, "/empty.bin", http::verb::head);
        CHECK(response[http::field::content_length] == "0");
        CHECK(response.body().empty());
        response = request(stream, buffer, "/module.mjs?version=1");
        CHECK(response[http::field::content_type] == "text/javascript; charset=utf-8");
        CHECK(response.body() == "export const ready = true;");
        response = request(stream, buffer, "/client.wasm");
        CHECK(response[http::field::content_type] == "application/wasm");
        CHECK(response.body() == (std::string_view{"\0asm", 4}));
        CHECK(request(stream, buffer, "/caf%C3%A9%20module.js").body() == "utf8 path");
        CHECK(request(stream, buffer, "/theme.CSS")[http::field::content_type] == "text/css; charset=utf-8");
        CHECK(request(stream, buffer, "/config.json")[http::field::content_type] == "application/json");
        CHECK(request(stream, buffer, "/icon.svg")[http::field::content_type] == "image/svg+xml");
        CHECK(request(stream, buffer, "/font.woff2")[http::field::content_type] == "font/woff2");
    };
    const auto check_websocket = [](auto &stream) {
        stream.handshake("localhost", "/native");
        stream.binary(true);
        const auto payload = std::string{"native\0echo", 11};
        stream.write(asio::buffer(payload));
        auto buffer = beast::flat_buffer{};
        stream.read(buffer);
        CHECK(stream.got_binary());
        CHECK(beast::buffers_to_string(buffer.data()) == payload);
        stream.close(websocket::close_code::normal);
    };
    if (tls_enabled) {
        auto tls = ssl::context{ssl::context::tls_client};
        tls.set_verify_mode(ssl::verify_none);
        auto stream = ssl::stream<tcp::socket>{context, tls};
        stream.next_layer().connect(endpoint);
        stream.handshake(ssl::stream_base::client);
        check_http(stream);
        auto message = http::request<http::empty_body>{http::verb::get, "/empty.bin", 11};
        message.set(http::field::host, "localhost");
        message.keep_alive(false);
        http::write(stream, message);
        auto buffer = beast::flat_buffer{};
        auto response = http::response<http::string_body>{};
        http::read(stream, buffer, response);
        CHECK_FALSE(response.keep_alive());
        CHECK_NOTHROW(stream.shutdown());
        auto socket = websocket::stream<ssl::stream<tcp::socket>>{context, tls};
        socket.next_layer().next_layer().connect(endpoint);
        socket.next_layer().handshake(ssl::stream_base::client);
        check_websocket(socket);
    } else {
        auto stream = tcp::socket{context};
        stream.connect(endpoint);
        check_http(stream);
        auto socket = websocket::stream<tcp::socket>{context};
        socket.next_layer().connect(endpoint);
        check_websocket(socket);
    }
}

TEST_CASE("static mounts validate registration and contain decoded paths", "[feature:http]") {
    auto files = StaticFiles{};
    files.write("public/index.html", "root");
    files.write("public/assets-other", "root prefix boundary");
    files.write("public-sibling/secret.txt", "private");
    files.write("assets/index.html", "assets");
    files.write("assets/deep/index.html", "shadowed");
    files.write("specific/index.html", "specific");
    files.write("public/empty-directory/.keep", "");
    auto server = BinaryWebSocketServer{{.host = "127.0.0.1", .port = 0}, "/native", {}};
    for (const auto *prefix : {"", "relative", "/a/../b", "/a/./b", "/a?b", "/a#b", "/a%2fb", "/a\\b", "//a"}) {
        CAPTURE(prefix);
        CHECK_THROWS_AS(server.serve_files(prefix, files.directory / "public"), std::invalid_argument);
    }
    CHECK_THROWS_AS(server.serve_files(std::string{"/a\0b", 4}, files.directory), std::invalid_argument);
    CHECK_THROWS_AS(server.serve_files("/missing", files.directory / "missing"), std::invalid_argument);
    CHECK_THROWS_AS(server.serve_files("/file", files.directory / "public/index.html"), std::invalid_argument);
    server.serve_files("/", files.directory / "public");
    server.serve_files("/assets/", files.directory / "assets");
    server.serve_files("/assets/deep", files.directory / "specific");
    CHECK_THROWS_AS(server.serve_files("/assets", files.directory), std::invalid_argument);
    server.start();
    CHECK_THROWS_AS(server.serve_files("/late", files.directory), std::logic_error);
    auto context = asio::io_context{};
    auto stream = tcp::socket{context};
    stream.connect({asio::ip::make_address("127.0.0.1"), server.port()});
    auto buffer = beast::flat_buffer{};
    CHECK(request(stream, buffer, "/").body() == "root");
    CHECK(request(stream, buffer, "/assets").body() == "assets");
    CHECK(request(stream, buffer, "/assets/").body() == "assets");
    CHECK(request(stream, buffer, "/assets/deep/").body() == "specific");
    CHECK(request(stream, buffer, "/assets-other").body() == "root prefix boundary");
    CHECK(request(stream, buffer, "/missing").result() == http::status::not_found);
    CHECK(request(stream, buffer, "/empty-directory/").result() == http::status::not_found);
    const auto unsupported = request(stream, buffer, "/", http::verb::post);
    CHECK(unsupported.result() == http::status::method_not_allowed);
    CHECK(unsupported[http::field::allow] == "GET, HEAD");
    for (const auto *path : {"/../public-sibling/secret.txt", "/%2e%2e/public-sibling/secret.txt",
                             "/assets/%2e%2e/public-sibling/secret.txt", "/assets/%2fetc/passwd"}) {
        CAPTURE(path);
        CHECK(request(stream, buffer, path).result() == http::status::forbidden);
    }
    for (const auto *path : {"/a%00b", "/%5c..%5cpublic-sibling/secret.txt", "/C:/file"}) {
        CAPTURE(path);
        CHECK(request(stream, buffer, path).result() == http::status::bad_request);
    }
    auto error = std::error_code{};
    std::filesystem::create_directory_symlink(files.directory / "public-sibling", files.directory / "public/escape",
                                              error);
    if (!error) {
        CHECK(request(stream, buffer, "/escape/secret.txt").result() == http::status::forbidden);
        std::filesystem::create_symlink(files.directory / "public-sibling/secret.txt",
                                        files.directory / "public/empty-directory/index.html", error);
        REQUIRE_FALSE(error);
        CHECK(request(stream, buffer, "/empty-directory/").result() == http::status::forbidden);
    } else {
        WARN("symlink containment checks unavailable: " << error.message());
    }
}

TEST_CASE("mapped transfers retain old bytes across atomic replacement", "[feature:http]") {
    auto files = StaticFiles{};
    const auto original = std::string(8 * 1024 * 1024 + 17, 'a');
    files.write("public/data.bin", original);
    files.write("public/replacement.bin", "replacement");
    auto server = BinaryWebSocketServer{{.host = "127.0.0.1", .port = 0}, "/native", {}};
    server.serve_files("/", files.directory / "public");
    server.start();
    auto context = asio::io_context{};
    auto stream = tcp::socket{context};
    stream.open(tcp::v4());
    stream.set_option(asio::socket_base::receive_buffer_size{128 * 1024});
    stream.connect({asio::ip::make_address("127.0.0.1"), server.port()});
    auto message = http::request<http::empty_body>{http::verb::get, "/data.bin", 11};
    message.set(http::field::host, "localhost");
    http::write(stream, message);
    auto buffer = beast::flat_buffer{};
    auto response = http::response_parser<http::string_body>{};
    response.body_limit(16 * 1024 * 1024);
    http::read_header(stream, buffer, response);
    CHECK(response.content_length().value_or(0) == original.size());
    auto error = std::error_code{};
    std::filesystem::rename(files.directory / "public/replacement.bin", files.directory / "public/data.bin", error);
    if (error) {
        // Some platforms require removing the old directory entry before replacing it.
        std::filesystem::remove(files.directory / "public/data.bin");
        std::filesystem::rename(files.directory / "public/replacement.bin", files.directory / "public/data.bin");
    }
    http::read(stream, buffer, response);
    CHECK(response.get().body() == original);
    CHECK(request(stream, buffer, "/data.bin").body() == "replacement");
}

TEST_CASE("disconnect and stop release outstanding mapped transfers", "[feature:http][feature:websocket]") {
    auto files = StaticFiles{};
    files.sparse_file("public/large.bin", 64 * 1024 * 1024);
    files.write("public/index.html", "still serving");
    auto server = std::unique_ptr<BinaryWebSocketServer>{};
    server = std::make_unique<BinaryWebSocketServer>(
        ServerOptions{.host = "127.0.0.1", .port = 0}, "/native",
        BinaryWebSocketCallbacks{.on_message = [&](binary_websocket_connection_id id, std::string bytes) {
            static_cast<void>(server->send(id, std::move(bytes)));
        }});
    server->serve_files("/", files.directory / "public");
    server->start();
    auto context = asio::io_context{};
    const auto endpoint = tcp::endpoint{asio::ip::make_address("127.0.0.1"), server->port()};
    const auto start_transfer = [&](tcp::socket &stream) {
        stream.open(tcp::v4());
        stream.set_option(asio::socket_base::receive_buffer_size{128 * 1024});
        stream.connect(endpoint);
        auto message = http::request<http::empty_body>{http::verb::get, "/large.bin", 11};
        message.set(http::field::host, "localhost");
        http::write(stream, message);
        auto buffer = beast::flat_buffer{};
        auto response = http::response_parser<http::empty_body>{};
        response.body_limit(128 * 1024 * 1024);
        http::read_header(stream, buffer, response);
        CHECK(response.content_length().value_or(0) == 64 * 1024 * 1024);
    };
    auto disconnected = tcp::socket{context};
    start_transfer(disconnected);
    disconnected.close();
    auto stalled = tcp::socket{context};
    start_transfer(stalled);
    auto healthy = tcp::socket{context};
    healthy.connect(endpoint);
    auto buffer = beast::flat_buffer{};
    CHECK(request(healthy, buffer, "/").body() == "still serving");
    auto socket = websocket::stream<tcp::socket>{context};
    socket.next_layer().connect(endpoint);
    socket.handshake("localhost", "/native");
    socket.binary(true);
    socket.write(asio::buffer("responsive", 10));
    socket.read(buffer);
    CHECK(beast::buffers_to_string(buffer.data()) == "responsive");
    socket.close(websocket::close_code::normal);
    CHECK_NOTHROW(server.reset());
    auto received = std::array<char, 64 * 1024>{};
    auto error = beast::error_code{};
    while (!error) stalled.read_some(asio::buffer(received), error);
    CHECK((error == asio::error::eof || error == asio::error::connection_reset));
}
