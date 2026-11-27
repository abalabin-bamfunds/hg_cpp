#include "server_runtime.hpp"
#include "http_header.hpp"
#include "runtime_logging.hpp"
#include "transport_stream.hpp"
#include "websocket_payload.hpp"

#include <hg/web/binary_websocket_server.hpp>
#include <hg/literal/time_series_literal.hpp>
#include <hg/scalar/bundle/scalar.hpp>
#include <hg/scalar/bundle/value.hpp>
#include <hg/scalar/list/scalar.hpp>
#include <hg/scalar/tuple/scalar.hpp>
#include <hg/scalar/value.hpp>
#include <hg/scalar/list/runtime_type.hpp>
#include <hg/time_series/time_series_runtime_type.hpp>
#include <hg/time_series/tsd/tsd_runtime_type.hpp>
#include <hg/util/symbol.hpp>

#include <boost/asio.hpp>
#include <boost/beast.hpp>
#include <boost/interprocess/file_mapping.hpp>
#include <boost/interprocess/mapped_region.hpp>
#include <boost/system/system_error.hpp>
#include <boost/url.hpp>

#include <unicode/utf8.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <charconv>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <filesystem>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

namespace hg::web {
namespace {

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
namespace websocket = beast::websocket;
namespace ssl = asio::ssl;
using tcp = asio::ip::tcp;
using TransportStream = details::TransportStream;
using RequestHeaders = std::vector<std::pair<std::string, std::string>>;

struct WebSocketMessageQueue {
    Queue queue;
    const ScalarRuntimeType *payload_runtime_type;
    util::symbol payload_key;
};
using namespace hg::literals;

template <typename Target, typename Function>
auto guarded_callback(std::shared_ptr<Target> target, Function function) {
    return [target = std::move(target), function = std::move(function)](auto &&...arguments) mutable {
        try {
            function(*target, std::forward<decltype(arguments)>(arguments)...);
        } catch (...) {
            target->runtime_failure(std::current_exception());
        }
    };
}

constexpr auto request_body_limit = std::uint64_t{8 * 1024 * 1024};
constexpr auto request_timeout = std::chrono::seconds{30};

struct ParsedTarget {
    std::string path;
    std::vector<std::pair<std::string, std::string>> query;
};

std::optional<ParsedTarget> parse_target(std::string_view target) {
    const auto parsed = boost::urls::parse_origin_form(boost::core::string_view{target.data(), target.size()});
    if (!parsed) {
        return std::nullopt;
    }

    auto result = ParsedTarget{.path = parsed->path()};
    for (const auto parameter : parsed->params()) {
        result.query.emplace_back(parameter.key, parameter.value);
    }
    return result;
}

class OrderedRequestParser final : public http::request_parser<http::string_body> {
  public:
    const RequestHeaders &ordered_headers() const noexcept { return ordered_headers_; }

    void on_field_impl(http::field name, beast::string_view name_string, beast::string_view value,
                       beast::error_code &error) override {
        get().insert(name, name_string, value, error);
        if (!error) {
            ordered_headers_.emplace_back(std::string{name_string}, std::string{value});
        }
    }

  private:
    RequestHeaders ordered_headers_;
};

ScalarValue<Bundle<HttpServerRequest>> request_value(const http::request<http::string_body> &request,
                                                      const ParsedTarget &target, const tcp::endpoint &peer,
                                                      const RequestHeaders &request_headers) {
    auto headers = std::vector<std::pair<std::string, std::string>>{};
    headers.reserve(request_headers.size());
    for (const auto &[name, raw_value] : request_headers) {
        headers.emplace_back(name, details::latin1_header_value_as_utf8(raw_value));
    }

    const auto body = std::span<const std::byte>{reinterpret_cast<const std::byte *>(request.body().data()),
                                                 request.body().size()};
    const auto address = peer.address().to_string();
    const auto port = static_cast<i64>(peer.port());
    auto memory = allocator{};
    const auto peer_value = bundle<HttpPeer>(memory, "address"_n = std::string_view{address}, "port"_n = port);
    return bundle<HttpServerRequest>(
        memory,
        "method"_n = std::string_view{request.method_string().data(), request.method_string().size()},
        "target"_n = std::string_view{request.target().data(), request.target().size()},
        "path"_n = std::string_view{target.path},
        "query"_n = std::span<const std::pair<std::string, std::string>>{target.query},
        "headers"_n = std::span<const std::pair<std::string, std::string>>{headers}, "body"_n = body,
        "peer"_n = peer_value.view());
}

struct ActiveResponse {
    explicit ActiveResponse(ScalarValue<Bundle<HttpResponse>> value) : value{std::move(value)} {}

    ScalarValue<Bundle<HttpResponse>> value;
    std::string header;
};

std::string normalize_route_prefix(std::string prefix) {
    if (prefix.empty() || prefix.front() != '/' || prefix.find_first_of("?#%\\:") != std::string::npos ||
        std::ranges::any_of(prefix, [](unsigned char value) { return value < 32 || value == 127; })) {
        throw std::invalid_argument{"an HTTP route prefix must be an absolute decoded path"};
    }
    if (prefix.find("//") != std::string::npos) {
        throw std::invalid_argument{"an HTTP route prefix cannot contain empty components"};
    }
    if (prefix.size() > 1 && prefix.back() == '/') prefix.pop_back();
    for (const auto &component : std::filesystem::path{std::u8string{prefix.begin(), prefix.end()}}) {
        if (component == "." || component == "..") {
            throw std::invalid_argument{"an HTTP route prefix cannot contain dot components"};
        }
    }
    return prefix;
}

bool path_prefix_matches(std::string_view path, std::string_view prefix) {
    return path.starts_with(prefix) &&
           (prefix == "/" || path.size() == prefix.size() || path[prefix.size()] == '/');
}

struct NativeHttpRoute {
    std::string prefix;
    NativeHttpHandler handler;
};

struct StaticFileRoute {
    std::string prefix;
    std::filesystem::path directory;
};

struct ActiveFileResponse {
    http::response<http::empty_body> header{http::status::ok, 11};
    http::response_serializer<http::empty_body> serializer{header};
    boost::interprocess::mapped_region region;
    std::size_t offset{};
};

struct NativeWebSocketRouteState : std::enable_shared_from_this<NativeWebSocketRouteState> {
    struct Connection {
        bool open{};
        bool close_requested{};
        std::size_t pending_messages{};
        std::size_t pending_bytes{};
    };

    struct Reservation;

    NativeWebSocketRouteState(std::string route, BinaryWebSocketCallbacks callbacks, BinaryWebSocketLimits limits)
        : route{std::move(route)}, callbacks{std::move(callbacks)}, limits{limits} {}

    bool add_connection(binary_websocket_connection_id id) {
        std::lock_guard lock{mutex};
        if (stopped || connections.size() >= limits.max_connections) return false;
        return connections.emplace(id, Connection{}).second;
    }

    bool open_connection(binary_websocket_connection_id id) {
        std::lock_guard lock{mutex};
        const auto found = connections.find(id);
        if (stopped || found == connections.end()) return false;
        found->second.open = true;
        return true;
    }

    struct ReserveResult {
        BinaryWebSocketSendResult result;
        std::shared_ptr<Reservation> reservation;
    };

    ReserveResult reserve(binary_websocket_connection_id id, std::size_t bytes);
    void release(binary_websocket_connection_id id, std::size_t bytes) noexcept;
    void remove_connection(binary_websocket_connection_id id) noexcept {
        std::lock_guard lock{mutex};
        connections.erase(id);
    }
    bool request_close(binary_websocket_connection_id id) noexcept {
        std::lock_guard lock{mutex};
        const auto found = connections.find(id);
        if (stopped || found == connections.end() || !found->second.open || found->second.close_requested) {
            return false;
        }
        found->second.close_requested = true;
        return true;
    }
    void cancel_close_request(binary_websocket_connection_id id) noexcept {
        std::lock_guard lock{mutex};
        const auto found = connections.find(id);
        if (found != connections.end()) found->second.close_requested = false;
    }
    void stop() noexcept {
        std::lock_guard lock{mutex};
        stopped = true;
    }

    std::string route;
    BinaryWebSocketCallbacks callbacks;
    BinaryWebSocketLimits limits;
    std::mutex mutex;
    std::unordered_map<binary_websocket_connection_id, Connection> connections;
    std::size_t pending_messages{};
    std::size_t pending_bytes{};
    bool stopped{};
};

struct NativeWebSocketRouteState::Reservation {
    Reservation(std::shared_ptr<NativeWebSocketRouteState> state, binary_websocket_connection_id id,
                std::size_t bytes)
        : state{std::move(state)}, id{id}, bytes{bytes} {}
    ~Reservation() { state->release(id, bytes); }

    std::shared_ptr<NativeWebSocketRouteState> state;
    binary_websocket_connection_id id;
    std::size_t bytes;
};

NativeWebSocketRouteState::ReserveResult NativeWebSocketRouteState::reserve(
    binary_websocket_connection_id id, std::size_t bytes) {
    {
        std::lock_guard lock{mutex};
        if (stopped) return {BinaryWebSocketSendResult::stopped, {}};
        const auto found = connections.find(id);
        if (found == connections.end() || !found->second.open || found->second.close_requested) {
            return {BinaryWebSocketSendResult::closed, {}};
        }
        if (found->second.pending_messages >= limits.max_pending_messages_per_connection ||
            pending_messages >= limits.max_pending_messages ||
            bytes > limits.max_pending_bytes_per_connection - found->second.pending_bytes ||
            bytes > limits.max_pending_bytes - pending_bytes) {
            return {BinaryWebSocketSendResult::queue_full, {}};
        }
        ++found->second.pending_messages;
        found->second.pending_bytes += bytes;
        ++pending_messages;
        pending_bytes += bytes;
    }

    try {
        return {BinaryWebSocketSendResult::accepted,
                std::make_shared<Reservation>(shared_from_this(), id, bytes)};
    } catch (...) {
        release(id, bytes);
        throw;
    }
}

void NativeWebSocketRouteState::release(binary_websocket_connection_id id, std::size_t bytes) noexcept {
    std::lock_guard lock{mutex};
    assert(pending_messages != 0);
    --pending_messages;
    pending_bytes -= bytes;
    const auto found = connections.find(id);
    if (found == connections.end()) return;
    assert(found->second.pending_messages != 0);
    --found->second.pending_messages;
    found->second.pending_bytes -= bytes;
}

class HttpSession final : public std::enable_shared_from_this<HttpSession> {
  public:
    HttpSession(TransportStream socket, ServerImplementation &server)
        : socket_{std::move(socket)}, server_{&server}, timeout_{socket_.get_executor()} {}

    void run();
    void close_for_shutdown() noexcept;
    void cancel() noexcept;
    void runtime_failure(std::exception_ptr failure) noexcept;
    void write_response(ScalarValue<Bundle<HttpResponse>> response);
    std::uint64_t await_response(i64 request_id);
    void write_native_response(std::uint64_t generation, NativeHttpResponse response);
    void send_error(http::status status, std::string body, bool close);
    void serve_file(const StaticFileRoute &route, std::string_view path, http::verb method);
    TransportStream take_stream() noexcept { return std::move(socket_); }

  private:
    void read_request();
    void on_header(beast::error_code error);
    void read_body();
    void on_read(beast::error_code error);
    void watch_disconnect();
    void cancel_disconnect_watch() noexcept;
    void cancel_timeout() noexcept;
    void start_response_write_timeout();
    void write_file_chunk(std::shared_ptr<ActiveFileResponse> response);
    void finish_file_write(beast::error_code error);
    void finish_request();
    void close_connection(bool graceful_tls = false) noexcept;
    void finish_transport_close() noexcept;
    TransportStream socket_;
    ServerImplementation *server_;
    beast::flat_buffer buffer_;
    std::optional<OrderedRequestParser> parser_;
    asio::steady_timer timeout_;
    std::array<std::byte, 1> peek_buffer_{};
    i64 request_id_{};
    std::uint64_t request_generation_{};
    bool close_after_response_{};
    bool response_started_{};
    bool disconnect_watch_started_{};
    bool head_request_{};
    bool interim_response_pending_{};
    bool transport_closing_{};
    bool transport_closed_{};
};

class WebSocketSession final : public std::enable_shared_from_this<WebSocketSession> {
  public:
    WebSocketSession(TransportStream socket, ServerImplementation &server, service_client_id_t client_id, i64 id,
                     http::request<http::string_body> request, details::WebSocketPayloadCodec payload_codec);
    WebSocketSession(TransportStream socket, ServerImplementation &server, i64 id,
                     http::request<http::string_body> request,
                     std::shared_ptr<NativeWebSocketRouteState> native_route);

    service_client_id_t client_id() const noexcept { return client_id_; }
    const ScalarType &payload_type() const noexcept { return payload_codec_->payload_type(); }
    ScalarValue<> decode_message(bool binary, std::span<const std::byte> data) const {
        return payload_codec_->decode(binary, data);
    }
    void await_response();
    void accept_native();
    void enqueue_native_message(std::string message,
                                std::shared_ptr<NativeWebSocketRouteState::Reservation> reservation);
    void close_native() noexcept;
    void apply_update(WebSocketResponseUpdate update);
    void close_for_route_removal();
    void close_for_shutdown() noexcept;
    void runtime_failure(std::exception_ptr failure) noexcept;

  private:
    struct MessageOperation {
        details::WebSocketPayload value;
    };
    struct NativeMessageOperation {
        std::string value;
        std::shared_ptr<NativeWebSocketRouteState::Reservation> reservation;
    };
    struct CloseOperation {
        websocket::close_reason reason;
    };
    using Operation = std::variant<MessageOperation, NativeMessageOperation, CloseOperation>;
    enum class State { awaiting_response, accepting, open, closing, rejecting, closed };
    enum class DisconnectWatch { inactive, watching, canceling };

    void accept(ScalarValue<Bundle<HttpResponse>> response);
    void reject(ScalarValue<Bundle<HttpResponse>> response);
    void reject_with_error(http::status status, std::string body);
    void read_message();
    void enqueue_message(ScalarValue<> message);
    void enqueue_close(ScalarValue<Bundle<WebSocketClose>> close);
    void run_next_operation();
    void watch_disconnect();
    void cancel_disconnect_watch() noexcept;
    void on_disconnect_watch(beast::error_code error, std::size_t size);
    void start_response_write_timeout();
    ScalarValue<Bundle<HttpResponse>> error_response(http::status status, std::string_view body) const;
    void finish() noexcept;
    void close_socket() noexcept;

    websocket::stream<TransportStream> stream_;
    ServerImplementation *server_;
    service_client_id_t client_id_;
    i64 id_;
    http::request<http::string_body> request_;
    std::optional<details::WebSocketPayloadCodec> payload_codec_;
    std::shared_ptr<NativeWebSocketRouteState> native_route_;
    beast::flat_buffer read_buffer_;
    asio::steady_timer timeout_;
    std::array<std::byte, 1> peek_buffer_{};
    std::deque<Operation> operations_;
    std::optional<ScalarValue<Bundle<HttpResponse>>> pending_response_;
    State state_{State::awaiting_response};
    bool operation_started_{};
    bool native_opened_{};
    DisconnectWatch disconnect_watch_{DisconnectWatch::inactive};
    bool closing_requested_{};
};

} // namespace

class ServerImplementation final {
  public:
    ServerImplementation(ServerOptions options, Queue output)
        : output_{std::move(output)}, acceptor_{io_}, accept_retry_{io_} {
        for (const auto &directory : options.static_directories) {
            serve_files(directory.route_prefix, directory.directory);
        }
        if (options.tls) {
            tls_context_ = std::make_unique<ssl::context>(ssl::context::tls_server);
            tls_context_->set_options(ssl::context::default_workarounds | ssl::context::no_sslv2 |
                                      ssl::context::no_sslv3 | ssl::context::single_dh_use);
            if (SSL_CTX_set_min_proto_version(tls_context_->native_handle(), TLS1_2_VERSION) != 1) {
                throw std::runtime_error{"could not set the minimum server TLS version"};
            }
            tls_context_->use_certificate_chain_file(options.tls->certificate_chain_file);
            tls_context_->use_private_key_file(options.tls->private_key_file, ssl::context::pem);
            if (SSL_CTX_check_private_key(tls_context_->native_handle()) != 1) {
                throw std::invalid_argument{"server certificate does not match the private key"};
            }
        }
        const auto address = asio::ip::make_address(options.host);
        const auto endpoint = tcp::endpoint{address, options.port};
        acceptor_.open(endpoint.protocol());
        acceptor_.set_option(asio::socket_base::reuse_address{true});
        acceptor_.bind(endpoint);
        endpoint_ = acceptor_.local_endpoint();
    }

    void start() {
        if (started_) return;
        acceptor_.listen(asio::socket_base::max_listen_connections);
        accept();
        started_ = true;
        thread_ = std::jthread{[this] {
            while (!stopped_.load(std::memory_order_acquire)) {
                try {
                    io_.run();
                } catch (...) {
                    record_failure(std::current_exception());
                    continue;
                }
                if (stopped_.load(std::memory_order_acquire)) return;
                std::this_thread::sleep_for(std::chrono::milliseconds{100});
                if (stopped_.load(std::memory_order_acquire)) return;
                io_.restart();
                accept();
            }
        }};
    }

    ~ServerImplementation() {
        try {
            stop();
        } catch (...) {
        }
    }

    std::string host() const { return endpoint_.address().to_string(); }

    std::uint16_t port() const noexcept { return endpoint_.port(); }

    bool tls() const noexcept { return tls_context_ != nullptr; }

    void serve_files(std::string prefix, std::filesystem::path directory) {
        if (started_) throw std::logic_error{"static directories must be registered before the server starts"};
        prefix = normalize_route_prefix(std::move(prefix));
        for (const auto &route : static_file_routes_) {
            if (route.prefix == prefix) throw std::invalid_argument{"a static route prefix is already registered"};
        }
        auto error = std::error_code{};
        directory = std::filesystem::canonical(directory, error);
        if (error || !std::filesystem::is_directory(directory, error)) {
            throw std::invalid_argument{"a static root must be an existing directory"};
        }
        static_file_routes_.push_back({std::move(prefix), std::move(directory)});
        std::ranges::sort(static_file_routes_, [](const auto &left, const auto &right) {
            return left.prefix.size() > right.prefix.size();
        });
    }

    void serve_http(std::string prefix, NativeHttpHandler handler) {
        if (started_) throw std::logic_error{"native HTTP routes must be registered before the server starts"};
        prefix = normalize_route_prefix(std::move(prefix));
        if (!handler) throw std::invalid_argument{"a native HTTP handler is required"};
        for (const auto &route : native_http_routes_) {
            if (route.prefix == prefix) throw std::invalid_argument{"a native HTTP prefix is already registered"};
        }
        if (!http_workers_) http_workers_ = std::make_unique<asio::thread_pool>(1);
        native_http_routes_.push_back({std::move(prefix), std::move(handler)});
        std::ranges::sort(native_http_routes_, [](const auto &left, const auto &right) {
            return left.prefix.size() > right.prefix.size();
        });
    }

    void register_native_websocket_route(std::string route, BinaryWebSocketCallbacks callbacks,
                                         BinaryWebSocketLimits limits) {
        if (started_) throw std::logic_error{"native WebSocket routes must be registered before the server starts"};
        if (route.empty() || route.front() != '/' || route.find_first_of("?#") != std::string::npos) {
            throw std::invalid_argument{"a native WebSocket route must be an absolute path without a query"};
        }
        if (native_websocket_route_ || websocket_routes_.contains(route)) {
            throw std::invalid_argument{"a WebSocket route is already registered"};
        }
        if (limits.max_incoming_message_bytes == 0 || limits.max_connections == 0 ||
            limits.max_pending_messages_per_connection == 0 || limits.max_pending_bytes_per_connection == 0 ||
            limits.max_pending_messages == 0 || limits.max_pending_bytes == 0) {
            throw std::invalid_argument{"native WebSocket limits must be positive"};
        }
        if (limits.max_pending_messages_per_connection > limits.max_pending_messages ||
            limits.max_pending_bytes_per_connection > limits.max_pending_bytes) {
            throw std::invalid_argument{"per-connection WebSocket limits cannot exceed the server limits"};
        }
        native_websocket_route_ = std::make_shared<NativeWebSocketRouteState>(std::move(route),
                                                                             std::move(callbacks), limits);
    }

    BinaryWebSocketSendResult send_native_websocket(binary_websocket_connection_id id, std::string message) {
        if (id > static_cast<binary_websocket_connection_id>(std::numeric_limits<i64>::max())) {
            return BinaryWebSocketSendResult::closed;
        }
        if (stopped_.load(std::memory_order_acquire) || !native_websocket_route_) {
            return BinaryWebSocketSendResult::stopped;
        }

        auto reserved = native_websocket_route_->reserve(id, message.size());
        if (reserved.result != BinaryWebSocketSendResult::accepted) return reserved.result;

        try {
            asio::post(io_, [this, id = static_cast<i64>(id), message = std::move(message),
                             reservation = std::move(reserved.reservation)]() mutable {
                const auto found = native_websocket_sessions_.find(id);
                if (found == native_websocket_sessions_.end()) return;
                const auto session = found->second;
                try {
                    session->enqueue_native_message(std::move(message), std::move(reservation));
                } catch (...) {
                    session->runtime_failure(std::current_exception());
                }
            });
        } catch (...) {
            record_failure(std::current_exception());
            return BinaryWebSocketSendResult::stopped;
        }
        return BinaryWebSocketSendResult::accepted;
    }

    void close_native_websocket(binary_websocket_connection_id id) noexcept {
        if (id > static_cast<binary_websocket_connection_id>(std::numeric_limits<i64>::max()) ||
            stopped_.load(std::memory_order_acquire) || !native_websocket_route_ ||
            !native_websocket_route_->request_close(id)) {
            return;
        }

        try {
            asio::post(io_, [this, id = static_cast<i64>(id)] {
                const auto found = native_websocket_sessions_.find(id);
                if (found != native_websocket_sessions_.end()) found->second->close_native();
            });
        } catch (...) {
            native_websocket_route_->cancel_close_request(id);
            record_failure(std::current_exception());
        }
    }

    void record_failure(std::exception_ptr failure) noexcept {
        details::log_runtime_failure("HTTP server runtime failure", failure);
    }

    void record_failure(std::string_view message) noexcept {
        details::log_runtime_failure("HTTP server runtime failure", message);
    }

    void register_route(service_client_id_t client_id, std::string route) {
        try {
            if (!started_) {
                add_route(client_id, std::move(route));
                return;
            }
            asio::post(io_, [this, client_id, route = std::move(route)]() mutable {
                try {
                    add_route(client_id, std::move(route));
                } catch (...) {
                    record_failure(std::current_exception());
                }
            });
        } catch (...) {
            record_failure(std::current_exception());
        }
    }

    void attach_websocket_queue(Queue messages, const ScalarRuntimeType &payload_runtime_type) {
        if (started_) {
            throw std::logic_error{"WebSocket message queues must be attached before the server starts"};
        }
        const auto *payload_type = &payload_runtime_type.type();
        const auto payload_name = payload_type->format_name();
        if (!websocket_messages_
                 .emplace(payload_type,
                          WebSocketMessageQueue{std::move(messages), &payload_runtime_type, util::symbol{payload_name}})
                 .second) {
            throw std::logic_error{"a WebSocket payload message queue is already attached"};
        }
    }

    void unregister_route(service_client_id_t client_id) {
        try {
            if (!started_) {
                remove_route(client_id);
                return;
            }
            if (!stopped_.load(std::memory_order_acquire)) {
                asio::post(io_, [this, client_id] {
                    try {
                        remove_route(client_id);
                    } catch (...) {
                        record_failure(std::current_exception());
                    }
                });
            }
        } catch (...) {
            record_failure(std::current_exception());
        }
    }

    void register_websocket_route(service_client_id_t client_id, std::string route, const ScalarType &payload_type) {
        try {
            if (!started_) {
                add_websocket_route(client_id, std::move(route), payload_type);
                return;
            }
            asio::post(io_, [this, client_id, route = std::move(route), &payload_type]() mutable {
                try {
                    add_websocket_route(client_id, std::move(route), payload_type);
                } catch (...) {
                    record_failure(std::current_exception());
                }
            });
        } catch (...) {
            record_failure(std::current_exception());
        }
    }

    void unregister_websocket_route(service_client_id_t client_id) {
        try {
            if (!started_) {
                remove_websocket_route(client_id);
                return;
            }
            if (!stopped_.load(std::memory_order_acquire)) {
                asio::post(io_, [this, client_id] {
                    try {
                        remove_websocket_route(client_id);
                    } catch (...) {
                        record_failure(std::current_exception());
                    }
                });
            }
        } catch (...) {
            record_failure(std::current_exception());
        }
    }

    void respond(service_client_id_t client_id, i64 id, ScalarValue<Bundle<HttpResponse>> response) {
        if (stopped_.load(std::memory_order_acquire)) {
            return;
        }
        try {
            asio::post(io_, [this, client_id, id, response = std::move(response)]() mutable {
                auto session = std::shared_ptr<HttpSession>{};
                try {
                    const auto found = pending_.find(id);
                    if (found == pending_.end() || found->second.client_id != client_id) return;
                    session = found->second.session.lock();
                    if (session) session->write_response(std::move(response));
                } catch (...) {
                    const auto failure = std::current_exception();
                    if (session) {
                        session->runtime_failure(failure);
                    } else {
                        record_failure(failure);
                    }
                }
            });
        } catch (...) {
            record_failure(std::current_exception());
        }
    }

    void respond_websocket(service_client_id_t client_id, i64 id, WebSocketResponseUpdate update) {
        if (stopped_.load(std::memory_order_acquire)) {
            return;
        }
        try {
            asio::post(io_, [this, client_id, id, update = std::move(update)]() mutable {
                auto session = std::shared_ptr<WebSocketSession>{};
                try {
                    const auto found = websocket_sessions_.find(id);
                    if (found == websocket_sessions_.end() || found->second->client_id() != client_id) return;
                    session = found->second;
                    session->apply_update(std::move(update));
                } catch (...) {
                    const auto failure = std::current_exception();
                    if (session) {
                        session->runtime_failure(failure);
                    } else {
                        record_failure(failure);
                    }
                }
            });
        } catch (...) {
            record_failure(std::current_exception());
        }
    }

    void stop() {
        stop_listener();
        // The listener cannot submit more work after it joins. Workers finish before their captures or io_ die.
        if (http_workers_) http_workers_->join();
    }

    void stop_listener() {
        if (stopped_.exchange(true, std::memory_order_acq_rel)) {
            if (thread_.joinable()) {
                thread_.join();
            }
            return;
        }
        if (!native_websocket_route_) {
            io_.stop();
            if (thread_.joinable()) thread_.join();
            beast::error_code ignored;
            acceptor_.close(ignored);
            std::vector<std::shared_ptr<HttpSession>> sessions;
            sessions.swap(sessions_);
            for (const auto &session : sessions) session->close_for_shutdown();
            while (!websocket_sessions_.empty()) {
                const auto session = websocket_sessions_.begin()->second;
                session->close_for_shutdown();
            }
            sessions_.clear();
            pending_.clear();
            websocket_sessions_.clear();
            return;
        }

        native_websocket_route_->stop();

        const auto shutdown = [this] {
            beast::error_code ignored;
            acceptor_.close(ignored);
            std::vector<std::shared_ptr<HttpSession>> sessions;
            sessions.swap(sessions_);
            for (const auto &session : sessions) session->close_for_shutdown();
            while (!websocket_sessions_.empty()) {
                const auto session = websocket_sessions_.begin()->second;
                session->close_for_shutdown();
            }
            while (!native_websocket_sessions_.empty()) {
                const auto session = native_websocket_sessions_.begin()->second;
                session->close_for_shutdown();
            }
            sessions_.clear();
            pending_.clear();
            websocket_sessions_.clear();
            native_websocket_sessions_.clear();
            io_.stop();
        };

        if (!thread_.joinable()) {
            shutdown();
            return;
        }

        try {
            asio::post(io_, shutdown);
        } catch (...) {
            io_.stop();
            thread_.join();
            shutdown();
            return;
        }
        thread_.join();
    }

    void finish_request(i64 id) {
        const auto found = pending_.find(id);
        if (found == pending_.end()) {
            return;
        }
        const auto client_id = found->second.client_id;
        pending_.erase(found);
        try {
            (void)output_.write(
                ::literal::TimeSeriesLiteral{{util::symbol{"requests"}, {{client_id, {{id, ::literal::REMOVE}}}}}});
        } catch (...) {
            record_failure(std::current_exception());
        }
    }

    void session_finished(const HttpSession *session) {
        std::erase_if(sessions_, [session](const auto &entry) { return entry.get() == session; });
    }

    void finish_websocket(i64 id) noexcept {
        const auto found = websocket_sessions_.find(id);
        if (found == websocket_sessions_.end()) {
            return;
        }
        const auto client_id = found->second->client_id();
        const auto payload_type = &found->second->payload_type();
        websocket_sessions_.erase(found);
        try {
            const auto messages = websocket_messages_.find(payload_type);
            if (messages != websocket_messages_.end()) {
                (void)messages->second.queue.write(
                    ::literal::TimeSeriesLiteral{{client_id, {{id, ::literal::REMOVE}}}});
                (void)output_.write(::literal::TimeSeriesLiteral{
                    {util::symbol{"websocket_requests"},
                     {{messages->second.payload_key, {{client_id, {{id, ::literal::REMOVE}}}}}}}});
            }
        } catch (...) {
            record_failure(std::current_exception());
        }
    }

    void finish_native_websocket(i64 id) noexcept { native_websocket_sessions_.erase(id); }

    void enqueue(const std::shared_ptr<HttpSession> &session,
                 http::request<http::string_body> request, const ParsedTarget &target,
                 const tcp::endpoint &peer, const RequestHeaders &request_headers) {
        if (stopped_.load(std::memory_order_acquire)) {
            session->close_for_shutdown();
            return;
        }
        const auto route = routes_.find(target.path);
        if (route == routes_.end()) {
            for (const auto &native : native_http_routes_) {
                if (!path_prefix_matches(target.path, native.prefix)) continue;
                enqueue_native_http(session, native.handler, std::move(request), target, peer, request_headers);
                return;
            }
            for (const auto &files : static_file_routes_) {
                if (!path_prefix_matches(target.path, files.prefix)) continue;
                session->serve_file(files, target.path, request.method());
                return;
            }
            session->send_error(http::status::not_found, "Not Found", !request.keep_alive());
            return;
        }
        const auto client_id = route->second;
        if (next_id_ == 0 || next_id_ > static_cast<std::uint64_t>(std::numeric_limits<i64>::max())) {
            next_id_ = 1;
        }
        const auto id = static_cast<i64>(next_id_++);
        pending_.emplace(id, PendingRequest{.session = session, .client_id = client_id});
        try {
            auto value = request_value(request, target, peer, request_headers);
            if (!output_.write(::literal::TimeSeriesLiteral{
                    {util::symbol{"requests"}, {{client_id, {{id, value.view()}}}}}})) {
                pending_.erase(id);
                session->send_error(http::status::service_unavailable, "Service Unavailable", true);
                return;
            }
        } catch (...) {
            pending_.erase(id);
            record_failure(std::current_exception());
            session->send_error(http::status::internal_server_error, "Internal Server Error", true);
            return;
        }
        session->await_response(id);
    }

    void enqueue_native_http(const std::shared_ptr<HttpSession> &session, const NativeHttpHandler &handler,
                             http::request<http::string_body> request, const ParsedTarget &target,
                             const tcp::endpoint &peer, const RequestHeaders &request_headers) {
        auto value = NativeHttpRequest{
            .method = std::string{request.method_string()},
            .target = std::string{request.target()},
            .path = target.path,
            .query = target.query,
            .body = std::move(request.body()),
            .peer_address = peer.address().to_string(),
            .peer_port = peer.port(),
        };
        auto bytes = value.method.size() + value.target.size() + value.path.size() + value.body.size() +
                     value.peer_address.size();
        for (const auto &[name, raw_value] : request_headers) {
            value.headers.emplace_back(name, details::latin1_header_value_as_utf8(raw_value));
            bytes += value.headers.back().first.size() + value.headers.back().second.size();
        }
        for (const auto &[key, parameter] : value.query) bytes += key.size() + parameter.size();
        constexpr auto max_pending_bytes = std::size_t{16 * 1024 * 1024};
        if (native_http_pending_ >= 64 || bytes > max_pending_bytes - native_http_pending_bytes_) {
            session->send_error(http::status::service_unavailable, "Service Unavailable", true);
            return;
        }
        const auto generation = session->await_response(0);
        ++native_http_pending_;
        native_http_pending_bytes_ += bytes;
        try {
            asio::post(*http_workers_, [this, weak = std::weak_ptr{session}, generation, bytes,
                                        handler = &handler, value = std::move(value)]() mutable {
                if (stopped_.load(std::memory_order_acquire)) return;
                auto response = NativeHttpResponse{};
                try {
                    response = (*handler)(std::move(value));
                } catch (...) {
                    record_failure(std::current_exception());
                    response = {.status = 500,
                                .headers = {{"Cache-Control", "no-store"}},
                                .body = "Internal Server Error"};
                }
                if (stopped_.load(std::memory_order_acquire)) return;
                try {
                    asio::post(io_, [this, weak, generation, bytes, response = std::move(response)]() mutable {
                        --native_http_pending_;
                        native_http_pending_bytes_ -= bytes;
                        if (stopped_.load(std::memory_order_acquire)) return;
                        const auto session = weak.lock();
                        if (!session) return;
                        try {
                            session->write_native_response(generation, std::move(response));
                        } catch (...) {
                            session->runtime_failure(std::current_exception());
                        }
                    });
                } catch (...) {
                    record_failure(std::current_exception());
                }
            });
        } catch (...) {
            --native_http_pending_;
            native_http_pending_bytes_ -= bytes;
            throw;
        }
    }

    void enqueue_websocket(const std::shared_ptr<HttpSession> &http_session,
                           http::request<http::string_body> request, const ParsedTarget &target,
                           const tcp::endpoint &peer, const RequestHeaders &request_headers) {
        if (stopped_.load(std::memory_order_acquire)) {
            http_session->close_for_shutdown();
            return;
        }
        if (native_websocket_route_ && target.path == native_websocket_route_->route) {
            if (native_websocket_sessions_.size() >= native_websocket_route_->limits.max_connections) {
                http_session->send_error(http::status::service_unavailable, "Service Unavailable", true);
                return;
            }
            if (next_id_ == 0 || next_id_ > static_cast<std::uint64_t>(std::numeric_limits<i64>::max())) {
                next_id_ = 1;
            }
            const auto id = static_cast<i64>(next_id_++);
            if (!native_websocket_route_->add_connection(static_cast<binary_websocket_connection_id>(id))) {
                http_session->send_error(http::status::service_unavailable, "Service Unavailable", true);
                return;
            }
            auto session = std::shared_ptr<WebSocketSession>{};
            try {
                session = std::make_shared<WebSocketSession>(http_session->take_stream(), *this, id,
                                                             std::move(request), native_websocket_route_);
                if (!native_websocket_sessions_.emplace(id, session).second) {
                    throw std::logic_error{"native WebSocket connection ID is already active"};
                }
            } catch (...) {
                native_websocket_route_->remove_connection(static_cast<binary_websocket_connection_id>(id));
                throw;
            }
            session_finished(http_session.get());
            try {
                session->accept_native();
            } catch (...) {
                session->runtime_failure(std::current_exception());
            }
            return;
        }
        const auto route = websocket_routes_.find(target.path);
        if (route == websocket_routes_.end()) {
            http_session->send_error(http::status::not_found, "Not Found", true);
            return;
        }
        const auto messages = websocket_messages_.find(route->second.payload_type);
        if (messages == websocket_messages_.end()) {
            http_session->send_error(http::status::service_unavailable, "Service Unavailable", true);
            return;
        }
        if (next_id_ == 0 || next_id_ > static_cast<std::uint64_t>(std::numeric_limits<i64>::max())) {
            next_id_ = 1;
        }
        const auto id = static_cast<i64>(next_id_++);
        const auto client_id = route->second.client_id;
        auto value = request_value(request, target, peer, request_headers);
        auto session = std::make_shared<WebSocketSession>(http_session->take_stream(), *this, client_id, id,
                                                         std::move(request),
                                                         details::WebSocketPayloadCodec{
                                                             *messages->second.payload_runtime_type});
        session_finished(http_session.get());
        websocket_sessions_.emplace(id, session);
        try {
            if (!output_.write(::literal::TimeSeriesLiteral{
                    {util::symbol{"websocket_requests"},
                     {{messages->second.payload_key, {{client_id, {{id, value.view()}}}}}}}})) {
                session->close_for_shutdown();
                return;
            }
        } catch (...) {
            record_failure(std::current_exception());
            session->close_for_shutdown();
            return;
        }
        try {
            session->await_response();
        } catch (...) {
            session->runtime_failure(std::current_exception());
        }
    }

    void enqueue_websocket_message(i64 id, bool binary, std::span<const std::byte> message) noexcept {
        const auto found = websocket_sessions_.find(id);
        if (found == websocket_sessions_.end()) {
            return;
        }
        try {
            const auto queue = websocket_messages_.find(&found->second->payload_type());
            if (queue == websocket_messages_.end()) return;
            auto value = found->second->decode_message(binary, message);
            if (!queue->second.queue.write(::literal::TimeSeriesLiteral{
                    {found->second->client_id(), {{id, literal::ScalarLiteral(value.view())}}}})) {
                found->second->close_for_shutdown();
            }
        } catch (...) {
            record_failure(std::current_exception());
            found->second->close_for_shutdown();
        }
    }

  private:
    struct PendingRequest {
        std::weak_ptr<HttpSession> session;
        service_client_id_t client_id;
    };

    void add_route(service_client_id_t client_id, std::string route) {
        const auto existing_client = route_by_client_.find(client_id);
        if (existing_client != route_by_client_.end()) {
            if (existing_client->second != route) {
                throw std::logic_error{"an HTTP handler route changed while its client was active"};
            }
            return;
        }
        if (routes_.contains(route)) {
            throw std::invalid_argument{"an HTTP route is already registered"};
        }
        const auto [position, inserted] = route_by_client_.emplace(client_id, route);
        if (!inserted) return;
        try {
            if (!routes_.emplace(std::move(route), client_id).second) {
                throw std::invalid_argument{"an HTTP route is already registered"};
            }
        } catch (...) {
            route_by_client_.erase(position);
            throw;
        }
    }

    void remove_route(service_client_id_t client_id) {
        const auto found = route_by_client_.find(client_id);
        if (found == route_by_client_.end()) return;
        routes_.erase(found->second);
        route_by_client_.erase(found);

        for (auto pending = pending_.begin(); pending != pending_.end();) {
            if (pending->second.client_id != client_id) {
                ++pending;
                continue;
            }
            const auto id = pending->first;
            const auto session = pending->second.session.lock();
            ++pending;
            finish_request(id);
            if (session) session->cancel();
        }

        try {
            (void)output_.write(
                ::literal::TimeSeriesLiteral{{util::symbol{"requests"}, {{client_id, ::literal::REMOVE}}}});
        } catch (...) {
            record_failure(std::current_exception());
        }
    }

    struct WebSocketRoute {
        service_client_id_t client_id;
        const ScalarType *payload_type;
    };

    void add_websocket_route(service_client_id_t client_id, std::string route, const ScalarType &payload_type) {
        const auto existing_client = websocket_route_by_client_.find(client_id);
        if (existing_client != websocket_route_by_client_.end()) {
            if (existing_client->second.first != route || existing_client->second.second != &payload_type) {
                throw std::logic_error{"a WebSocket handler route changed while its client was active"};
            }
            return;
        }
        if ((native_websocket_route_ && native_websocket_route_->route == route) || websocket_routes_.contains(route)) {
            throw std::invalid_argument{"a WebSocket route is already registered"};
        }
        const auto [position, inserted] = websocket_route_by_client_.emplace(client_id, std::pair{route, &payload_type});
        if (!inserted) return;
        try {
            if (!websocket_routes_.emplace(std::move(route), WebSocketRoute{client_id, &payload_type}).second) {
                throw std::invalid_argument{"a WebSocket route is already registered"};
            }
        } catch (...) {
            websocket_route_by_client_.erase(position);
            throw;
        }
    }

    void remove_websocket_route(service_client_id_t client_id) {
        const auto found = websocket_route_by_client_.find(client_id);
        if (found == websocket_route_by_client_.end()) {
            return;
        }
        const auto route = found->second.first;
        const auto payload_type = found->second.second;
        websocket_routes_.erase(route);
        websocket_route_by_client_.erase(found);

        for (auto current = websocket_sessions_.begin(); current != websocket_sessions_.end();) {
            const auto session = current->second;
            ++current;
            if (session->client_id() == client_id) {
                try {
                    session->close_for_route_removal();
                } catch (...) {
                    session->runtime_failure(std::current_exception());
                }
            }
        }

        try {
            const auto messages = websocket_messages_.find(payload_type);
            if (messages != websocket_messages_.end()) {
                (void)messages->second.queue.write(::literal::TimeSeriesLiteral{{client_id, ::literal::REMOVE}});
                (void)output_.write(::literal::TimeSeriesLiteral{
                    {util::symbol{"websocket_requests"},
                     {{messages->second.payload_key, {{client_id, ::literal::REMOVE}}}}}});
            }
        } catch (...) {
            record_failure(std::current_exception());
        }
    }

    void retry_accept() noexcept {
        if (stopped_.load(std::memory_order_acquire)) return;
        try {
            accept_retry_.expires_after(std::chrono::milliseconds{100});
            accept_retry_.async_wait([this](beast::error_code error) {
                if (error || stopped_.load(std::memory_order_acquire)) return;
                accept();
            });
        } catch (...) {
            record_failure(std::current_exception());
        }
    }

    void accept() noexcept {
        try {
            acceptor_.async_accept(asio::make_strand(io_), [this](beast::error_code error, tcp::socket socket) {
                if (stopped_.load(std::memory_order_acquire)) return;
                if (error) {
                    if (error != asio::error::connection_aborted && error != asio::error::operation_aborted) {
                        try {
                            throw boost::system::system_error{error};
                        } catch (...) {
                            record_failure(std::current_exception());
                        }
                        retry_accept();
                    } else {
                        accept();
                    }
                    return;
                }

                auto session = std::shared_ptr<HttpSession>{};
                try {
                    socket.set_option(tcp::no_delay{true});
                    auto transport = tls_context_ ? TransportStream{std::move(socket), *tls_context_}
                                                  : TransportStream{std::move(socket)};
                    session = std::make_shared<HttpSession>(std::move(transport), *this);
                    sessions_.push_back(session);
                    session->run();
                } catch (...) {
                    const auto failure = std::current_exception();
                    if (session) {
                        session->runtime_failure(failure);
                    } else {
                        record_failure(failure);
                        beast::error_code ignored;
                        socket.close(ignored);
                    }
                }
                accept();
            });
        } catch (...) {
            record_failure(std::current_exception());
            retry_accept();
        }
    }

    std::vector<StaticFileRoute> static_file_routes_;
    std::vector<NativeHttpRoute> native_http_routes_;
    std::unique_ptr<asio::thread_pool> http_workers_;
    std::size_t native_http_pending_{};
    std::size_t native_http_pending_bytes_{};
    std::unordered_map<std::string, service_client_id_t> routes_;
    std::unordered_map<service_client_id_t, std::string> route_by_client_;
    std::unordered_map<std::string, WebSocketRoute> websocket_routes_;
    std::unordered_map<service_client_id_t, std::pair<std::string, const ScalarType *>> websocket_route_by_client_;
    Queue output_;
    std::unordered_map<const ScalarType *, WebSocketMessageQueue> websocket_messages_;
    std::shared_ptr<NativeWebSocketRouteState> native_websocket_route_;
    asio::io_context io_{1};
    std::unique_ptr<ssl::context> tls_context_;
    tcp::acceptor acceptor_;
    asio::steady_timer accept_retry_;
    std::jthread thread_;
    tcp::endpoint endpoint_;
    std::uint64_t next_id_{1};
    std::unordered_map<i64, PendingRequest> pending_;
    std::unordered_map<i64, std::shared_ptr<WebSocketSession>> websocket_sessions_;
    std::unordered_map<i64, std::shared_ptr<WebSocketSession>> native_websocket_sessions_;
    std::vector<std::shared_ptr<HttpSession>> sessions_;
    std::atomic<bool> stopped_{};
    bool started_{};
};

namespace {

void HttpSession::run() {
    if (!socket_.is_tls()) {
        read_request();
        return;
    }

    timeout_.expires_after(request_timeout);
    auto self = shared_from_this();
    timeout_.async_wait(guarded_callback(self, [](HttpSession &session, beast::error_code error) {
        if (!error) session.close_connection();
    }));
    socket_.async_server_handshake(guarded_callback(self, [](HttpSession &session, beast::error_code error) {
        session.cancel_timeout();
        if (error) {
            session.close_connection();
            return;
        }
        session.read_request();
    }));
}

void HttpSession::runtime_failure(std::exception_ptr failure) noexcept {
    server_->record_failure(failure);
    close_connection();
}

void HttpSession::read_request() {
    cancel_disconnect_watch();
    ++request_generation_;
    close_after_response_ = false;
    response_started_ = false;
    disconnect_watch_started_ = false;
    head_request_ = false;
    interim_response_pending_ = false;
    parser_.emplace();
    parser_->body_limit(request_body_limit);
    cancel_timeout();
    timeout_.expires_after(request_timeout);
    auto self = shared_from_this();
    const auto generation = request_generation_;
    timeout_.async_wait(guarded_callback(self, [generation](HttpSession &session, beast::error_code error) {
        if (error || generation != session.request_generation_) return;
        if (session.response_started_ || session.interim_response_pending_) {
            session.close_connection();
        } else {
            session.send_error(http::status::request_timeout, "Request Timeout", true);
        }
    }));
    http::async_read_header(socket_, buffer_, *parser_, guarded_callback(self, [generation](HttpSession &session,
                                                                                           beast::error_code error,
                                                                                           std::size_t) {
        if (generation != session.request_generation_) {
            return;
        }
        session.on_header(error);
    }));
}

void HttpSession::on_header(beast::error_code error) {
    if (response_started_) {
        return;
    }
    const auto &request = parser_->get();
    head_request_ = request.method() == http::verb::head;
    if (error) {
        on_read(error);
        return;
    }

    auto host_count = std::size_t{};
    auto host = std::string_view{};
    for (const auto &field : request) {
        if (field.name() != http::field::host) continue;
        ++host_count;
        host = {field.value().data(), field.value().size()};
    }
    while (!host.empty() && (host.front() == ' ' || host.front() == '\t')) host.remove_prefix(1);
    while (!host.empty() && (host.back() == ' ' || host.back() == '\t')) host.remove_suffix(1);
    if ((request.version() == 11 && host_count != 1) || host_count > 1) {
        send_error(http::status::bad_request, "Bad Request", true);
        return;
    }
    if (host_count == 1) {
        const auto authority = boost::urls::parse_authority(boost::core::string_view{host.data(), host.size()});
        if (!authority || authority->has_userinfo() || authority->encoded_host().empty()) {
            send_error(http::status::bad_request, "Bad Request", true);
            return;
        }
    }

    const auto expect = request.find(http::field::expect);
    if (expect != request.end()) {
        auto value = std::string_view{expect->value().data(), expect->value().size()};
        while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) {
            value.remove_prefix(1);
        }
        while (!value.empty() && (value.back() == ' ' || value.back() == '\t')) {
            value.remove_suffix(1);
        }
        if (!beast::iequals(value, "100-continue")) {
            send_error(http::status::expectation_failed, "Expectation Failed", true);
            return;
        }
    }

    if (parser_->is_done()) {
        on_read({});
        return;
    }
    if (expect == request.end()) {
        read_body();
        return;
    }

    interim_response_pending_ = true;
    auto response = std::make_shared<http::response<http::empty_body>>(http::status::continue_, 11);
    auto self = shared_from_this();
    const auto generation = request_generation_;
    http::async_write(socket_, *response, guarded_callback(self, [response, generation](HttpSession &session,
                                                                                       beast::error_code write_error,
                                                                                       std::size_t) {
        if (generation != session.request_generation_) {
            return;
        }
        session.interim_response_pending_ = false;
        if (write_error) {
            session.close_connection();
            return;
        }
        session.read_body();
    }));
}

void HttpSession::read_body() {
    auto self = shared_from_this();
    const auto generation = request_generation_;
    http::async_read(socket_, buffer_, *parser_, guarded_callback(self, [generation](HttpSession &session,
                                                                                    beast::error_code error,
                                                                                    std::size_t) {
        if (generation != session.request_generation_) {
            return;
        }
        session.on_read(error);
    }));
}

void HttpSession::on_read(beast::error_code error) {
    if (response_started_) {
        return;
    }
    cancel_timeout();
    if (error == http::error::end_of_stream || error == asio::error::eof) {
        close_connection();
        return;
    }
    if (error) {
        if (error == http::error::body_limit) {
            send_error(http::status::payload_too_large, "Payload Too Large", true);
        } else {
            close_connection();
        }
        return;
    }

    auto ordered_headers = parser_->ordered_headers();
    auto request = parser_->release();
    head_request_ = request.method() == http::verb::head;
    parser_.reset();
    auto target = parse_target({request.target().data(), request.target().size()});
    if (!target) {
        send_error(http::status::bad_request, "Bad Request", true);
        return;
    }
    beast::error_code peer_error;
    const auto peer = socket_.lowest_layer().remote_endpoint(peer_error);
    if (peer_error) {
        close_connection();
        return;
    }
    close_after_response_ = !request.keep_alive();
    if (websocket::is_upgrade(request)) {
        if (buffer_.size() != 0) {
            send_error(http::status::bad_request, "Unexpected WebSocket Data", true);
            return;
        }
        server_->enqueue_websocket(shared_from_this(), std::move(request), *target, peer, ordered_headers);
        return;
    }
    server_->enqueue(shared_from_this(), std::move(request), *target, peer, ordered_headers);
}

std::uint64_t HttpSession::await_response(i64 request_id) {
    request_id_ = request_id;
    response_started_ = false;
    ++request_generation_;
    cancel_timeout();
    timeout_.expires_after(request_timeout);
    auto self = shared_from_this();
    const auto generation = request_generation_;
    timeout_.async_wait(guarded_callback(self, [generation](HttpSession &session, beast::error_code error) {
        if (!error && generation == session.request_generation_ && !session.response_started_) {
            session.send_error(http::status::gateway_timeout, "Gateway Timeout", true);
        }
    }));
    watch_disconnect();
    return generation;
}

void HttpSession::watch_disconnect() {
    if (disconnect_watch_started_ || response_started_) {
        return;
    }
    disconnect_watch_started_ = true;
    auto self = shared_from_this();
    const auto generation = request_generation_;
    socket_.lowest_layer().async_receive(asio::buffer(peek_buffer_), tcp::socket::message_peek,
                          guarded_callback(self, [generation](HttpSession &session, beast::error_code error,
                                                             std::size_t size) {
                              if (generation != session.request_generation_) {
                                  return;
                              }
                              session.disconnect_watch_started_ = false;
                              if (session.response_started_) {
                                  return;
                              }
                              if (error == asio::error::eof || (!error && size == 0)) {
                                  session.close_connection();
                              }
                          }));
}

void HttpSession::cancel_disconnect_watch() noexcept {
    if (!disconnect_watch_started_) {
        return;
    }
    disconnect_watch_started_ = false;
    beast::error_code ignored;
    socket_.lowest_layer().cancel(ignored);
}

void HttpSession::cancel_timeout() noexcept {
    try {
        timeout_.cancel();
    } catch (...) {
    }
}

void HttpSession::start_response_write_timeout() {
    cancel_timeout();
    timeout_.expires_after(request_timeout);
    auto self = shared_from_this();
    const auto generation = request_generation_;
    timeout_.async_wait(guarded_callback(self, [generation](HttpSession &session, beast::error_code error) {
        if (!error && generation == session.request_generation_ && session.response_started_) {
            session.close_connection();
        }
    }));
}

void HttpSession::send_error(http::status status, std::string body, bool close) {
    if (response_started_) {
        return;
    }
    response_started_ = true;
    cancel_disconnect_watch();
    cancel_timeout();
    if (request_id_ != 0) {
        finish_request();
    }
    start_response_write_timeout();
    close_after_response_ = close;
    auto response = std::make_shared<http::response<http::string_body>>(status, 11);
    response->set(http::field::content_type, "text/plain; charset=utf-8");
    if (status == http::status::method_not_allowed) response->set(http::field::allow, "GET, HEAD");
    const auto body_size = body.size();
    if (!head_request_) {
        response->body() = std::move(body);
    }
    response->prepare_payload();
    if (head_request_) {
        response->content_length(body_size);
    }
    response->keep_alive(!close);
    auto self = shared_from_this();
    http::async_write(socket_, *response, guarded_callback(self, [response](HttpSession &session,
                                                                            beast::error_code error,
                                                                            std::size_t) {
        if (error || session.close_after_response_) {
            session.close_connection(!error && session.close_after_response_);
            return;
        }
        session.read_request();
    }));
}

void HttpSession::serve_file(const StaticFileRoute &route, std::string_view path, http::verb method) {
    if (method != http::verb::get && method != http::verb::head) {
        send_error(http::status::method_not_allowed, "Method Not Allowed", close_after_response_);
        return;
    }
    if (path.find('\0') != std::string_view::npos || path.find_first_of("\\:") != std::string_view::npos) {
        send_error(http::status::bad_request, "Invalid File Path", close_after_response_);
        return;
    }
    auto relative = path.substr(route.prefix == "/" ? 1 : route.prefix.size());
    if (route.prefix != "/" && relative.starts_with('/')) relative.remove_prefix(1);
    const auto relative_path = std::filesystem::path{std::u8string{relative.begin(), relative.end()}};
    if (relative_path.has_root_path()) {
        send_error(http::status::forbidden, "Forbidden", close_after_response_);
        return;
    }
    for (const auto &component : relative_path) {
        if (component != "..") continue;
        send_error(http::status::forbidden, "Forbidden", close_after_response_);
        return;
    }

    auto error = std::error_code{};
    auto file = std::filesystem::weakly_canonical(route.directory / relative_path, error);
    const auto report_filesystem_error = [&] {
        if (error == std::errc::permission_denied) {
            send_error(http::status::forbidden, "Forbidden", close_after_response_);
        } else {
            send_error(http::status::not_found, "Not Found", close_after_response_);
        }
    };
    if (error) {
        report_filesystem_error();
        return;
    }
    // Compare complete components so a sibling whose name starts with the root cannot escape containment.
    const auto contained = [&] {
        const auto match = std::mismatch(route.directory.begin(), route.directory.end(), file.begin(), file.end());
        return match.first == route.directory.end();
    };
    if (!contained()) {
        send_error(http::status::forbidden, "Forbidden", close_after_response_);
        return;
    }
    if (std::filesystem::is_directory(file, error)) {
        file = std::filesystem::weakly_canonical(file / "index.html", error);
        if (!error && !contained()) {
            send_error(http::status::forbidden, "Forbidden", close_after_response_);
            return;
        }
    }
    if (error || !std::filesystem::is_regular_file(file, error)) {
        report_filesystem_error();
        return;
    }
    const auto file_size = std::filesystem::file_size(file, error);
    if (error) {
        report_filesystem_error();
        return;
    }
    if (file_size > std::numeric_limits<std::size_t>::max()) {
        send_error(http::status::internal_server_error, "File Too Large", close_after_response_);
        return;
    }
    auto response = std::make_shared<ActiveFileResponse>();
    if (file_size != 0 && !head_request_) {
        try {
            const auto mapping = boost::interprocess::file_mapping{file.c_str(), boost::interprocess::read_only};
            response->region = boost::interprocess::mapped_region{mapping, boost::interprocess::read_only};
        } catch (const boost::interprocess::interprocess_exception &failure) {
            if (failure.get_error_code() == boost::interprocess::security_error) {
                send_error(http::status::forbidden, "Forbidden", close_after_response_);
            } else if (failure.get_error_code() == boost::interprocess::not_found_error) {
                send_error(http::status::not_found, "Not Found", close_after_response_);
            } else {
                send_error(http::status::internal_server_error, "Could Not Map File", close_after_response_);
            }
            return;
        }
    }
    const auto utf8_extension = file.extension().u8string();
    auto extension = std::string{utf8_extension.begin(), utf8_extension.end()};
    std::ranges::transform(extension, extension.begin(), [](unsigned char character) {
        return static_cast<char>(std::tolower(character));
    });
    auto mime = std::string_view{"application/octet-stream"};
    if (extension == ".html" || extension == ".htm") mime = "text/html; charset=utf-8";
    else if (extension == ".js" || extension == ".mjs") mime = "text/javascript; charset=utf-8";
    else if (extension == ".css") mime = "text/css; charset=utf-8";
    else if (extension == ".wasm") mime = "application/wasm";
    else if (extension == ".json" || extension == ".map") mime = "application/json";
    else if (extension == ".svg") mime = "image/svg+xml";
    else if (extension == ".png") mime = "image/png";
    else if (extension == ".ico") mime = "image/x-icon";
    else if (extension == ".woff") mime = "font/woff";
    else if (extension == ".woff2") mime = "font/woff2";
    else if (extension == ".ttf") mime = "font/ttf";
    else if (extension == ".otf") mime = "font/otf";
    response->header.set(http::field::content_type, mime);
    if (extension == ".html" || extension == ".htm") response->header.set(http::field::cache_control, "no-cache");
    // Atomic replacement between metadata lookup and open can select a different immutable file.
    // GET framing must describe the mapping that supplies its bytes.
    response->header.content_length(head_request_ ? file_size : response->region.get_size());
    response->header.keep_alive(!close_after_response_);
    response_started_ = true;
    start_response_write_timeout();
    http::async_write_header(socket_, response->serializer,
                             guarded_callback(shared_from_this(), [response](HttpSession &session,
                                                                              beast::error_code error, std::size_t) {
        if (error || session.head_request_ || response->region.get_size() == 0) {
            session.finish_file_write(error);
            return;
        }
        session.write_file_chunk(response);
    }));
}

void HttpSession::write_file_chunk(std::shared_ptr<ActiveFileResponse> response) {
    constexpr auto chunk_size = std::size_t{256 * 1024};
    const auto size = std::min(chunk_size, response->region.get_size() - response->offset);
    const auto *data = static_cast<const std::byte *>(response->region.get_address()) + response->offset;
    // Each handler owns the mapping until its write completes, including canceled writes during stop/disconnect.
    asio::async_write(socket_, asio::buffer(data, size),
                      guarded_callback(shared_from_this(), [response](HttpSession &session,
                                                                      beast::error_code error, std::size_t written) {
        response->offset += written;
        if (error || response->offset == response->region.get_size()) {
            session.finish_file_write(error);
            return;
        }
        session.write_file_chunk(response);
    }));
}

void HttpSession::finish_file_write(beast::error_code error) {
    cancel_timeout();
    if (error || close_after_response_) {
        close_connection(!error && close_after_response_);
        return;
    }
    read_request();
}

void HttpSession::write_native_response(std::uint64_t generation, NativeHttpResponse response) {
    if (generation != request_generation_ || response_started_ || transport_closing_ || transport_closed_) return;
    const auto body = std::span<const std::byte>{reinterpret_cast<const std::byte *>(response.body.data()),
                                                response.body.size()};
    auto memory = allocator{};
    write_response(bundle<HttpResponse>(
        memory, "status"_n = static_cast<i64>(response.status),
        "headers"_n = std::span<const std::pair<std::string, std::string>>{response.headers}, "body"_n = body));
}

void HttpSession::write_response(ScalarValue<Bundle<HttpResponse>> retained_response) {
    if (response_started_ || transport_closing_ || transport_closed_) {
        return;
    }
    auto active = std::make_shared<ActiveResponse>(std::move(retained_response));
    const auto value = active->value.view();
    const auto status_scalar = scalar_cast<i64>(value[0]);
    auto status = status_scalar.value();
    const auto body_field = value[2];
    const auto body_scalar = Scalar<bytes>::from(body_field);
    const auto body = body_scalar.value();
    if (status < 100 || status > 599) {
        status = 500;
    }

    const auto headers_field = value[1];
    auto headers = Scalar<List<Tuple<string, string>>>::from(headers_field);
    auto ordered_headers = std::vector<std::pair<std::string, std::string>>{};
    ordered_headers.reserve(headers.size());
    auto content_length_seen = false;
    for (auto index = std::size_t{}; index < headers.size(); ++index) {
        const auto header = headers[index];
        const auto name_view = header.template get<0>().value();
        const auto value_view = header.template get<1>().value();
        const auto name = std::string_view{name_view};
        const auto header_value = std::string_view{value_view};
        if (!details::valid_http_header_name(name)) {
            send_error(http::status::internal_server_error, "Invalid Response Header", true);
            return;
        }
        const auto latin1 = details::utf8_header_value_to_latin1(header_value);
        if (!latin1) {
            send_error(http::status::internal_server_error, "Invalid Response Header", true);
            return;
        }
        if (beast::iequals(name, "content-length")) {
            if (content_length_seen) {
                send_error(http::status::internal_server_error, "Invalid Response Header", true);
                return;
            }
            content_length_seen = true;
            auto declared_length = std::uint64_t{};
            const auto [end, error] = std::from_chars(header_value.data(), header_value.data() + header_value.size(),
                                                       declared_length);
            if (error != std::errc{} || end != header_value.data() + header_value.size()) {
                send_error(http::status::internal_server_error, "Invalid Response Header", true);
                return;
            }
            if (declared_length != body.size()) {
                send_error(http::status::internal_server_error, "Invalid Response Header", true);
                return;
            }
        } else if (beast::iequals(name, "transfer-encoding") || beast::iequals(name, "connection")) {
            send_error(http::status::internal_server_error, "Invalid Response Header", true);
            return;
        }
        ordered_headers.emplace_back(name, *latin1);
    }

    if (status >= 100 && status < 200) {
        send_error(http::status::internal_server_error, "Internal Server Error", true);
        return;
    }

    response_started_ = true;
    cancel_disconnect_watch();
    start_response_write_timeout();
    const auto status_without_body = status == 204 || status == 205;
    const auto no_transmitted_body = status_without_body || status == 304 || head_request_;

    const auto code = http::status{static_cast<unsigned>(status)};
    const auto reason = http::obsolete_reason(code);
    active->header.reserve(128);
    active->header.append("HTTP/1.1 ");
    active->header.append(std::to_string(status));
    active->header.push_back(' ');
    active->header.append(reason.data(), reason.size());
    active->header.append("\r\n");
    for (const auto &[name, header_value] : ordered_headers) {
        if (status == 204 && beast::iequals(name, "content-length")) {
            continue;
        }
        active->header.append(name);
        active->header.append(": ");
        if (status == 205 && beast::iequals(name, "content-length")) {
            active->header.push_back('0');
        } else {
            active->header.append(header_value);
        }
        active->header.append("\r\n");
    }
    if (!content_length_seen && status != 204) {
        active->header.append("Content-Length: ");
        active->header.append(std::to_string(status == 205 ? 0 : body.size()));
        active->header.append("\r\n");
    }
    if (close_after_response_) {
        active->header.append("Connection: close\r\n");
    }
    active->header.append("\r\n");

    const auto transmitted_size = no_transmitted_body ? std::size_t{} : body.size();
    auto self = shared_from_this();
    const auto response_buffers = std::array<asio::const_buffer, 2>{
        asio::const_buffer{active->header.data(), active->header.size()},
        asio::const_buffer{body.data(), transmitted_size}};
    asio::async_write(socket_, response_buffers, guarded_callback(self, [active](HttpSession &session,
                                                                                 beast::error_code error,
                                                                                 std::size_t) {
        session.finish_request();
        if (error || session.close_after_response_) {
            session.close_connection(!error && session.close_after_response_);
            return;
        }
        session.read_request();
    }));
}

void HttpSession::finish_request() {
    ++request_generation_;
    cancel_timeout();
    if (request_id_ != 0) {
        server_->finish_request(std::exchange(request_id_, 0));
    }
}

void HttpSession::close_connection(bool graceful_tls) noexcept {
    if (transport_closing_ || transport_closed_) return;
    transport_closing_ = true;
    finish_request();
    if (graceful_tls && socket_.is_tls()) {
        try {
            timeout_.expires_after(request_timeout);
            auto self = shared_from_this();
            timeout_.async_wait(guarded_callback(self, [](HttpSession &session, beast::error_code error) {
                if (!error) session.finish_transport_close();
            }));
            socket_.async_tls_shutdown(guarded_callback(self, [](HttpSession &session, beast::error_code) {
                session.finish_transport_close();
            }));
        } catch (...) {
            server_->record_failure(std::current_exception());
            finish_transport_close();
        }
        return;
    }
    finish_transport_close();
}

void HttpSession::finish_transport_close() noexcept {
    if (transport_closed_) return;
    transport_closed_ = true;
    cancel_timeout();
    beast::error_code ignored;
    socket_.lowest_layer().shutdown(tcp::socket::shutdown_both, ignored);
    socket_.lowest_layer().close(ignored);
    server_->session_finished(this);
}

void HttpSession::close_for_shutdown() noexcept {
    cancel_timeout();
    transport_closing_ = true;
    finish_transport_close();
}

void HttpSession::cancel() noexcept { close_connection(); }

WebSocketSession::WebSocketSession(TransportStream socket, ServerImplementation &server, service_client_id_t client_id,
                                   i64 id, http::request<http::string_body> request,
                                   details::WebSocketPayloadCodec payload_codec)
    : stream_{std::move(socket)}, server_{&server}, client_id_{client_id}, id_{id}, request_{std::move(request)},
      payload_codec_{std::move(payload_codec)}, timeout_{stream_.get_executor()} {
    stream_.read_message_max(request_body_limit);
    stream_.set_option(websocket::stream_base::timeout::suggested(beast::role_type::server));
}

WebSocketSession::WebSocketSession(TransportStream socket, ServerImplementation &server, i64 id,
                                   http::request<http::string_body> request,
                                   std::shared_ptr<NativeWebSocketRouteState> native_route)
    : stream_{std::move(socket)}, server_{&server}, client_id_{}, id_{id}, request_{std::move(request)},
      native_route_{std::move(native_route)}, timeout_{stream_.get_executor()} {
    stream_.read_message_max(native_route_->limits.max_incoming_message_bytes);
    stream_.set_option(websocket::stream_base::timeout::suggested(beast::role_type::server));
}

void WebSocketSession::runtime_failure(std::exception_ptr failure) noexcept {
    server_->record_failure(failure);
    close_socket();
}

void WebSocketSession::await_response() {
    timeout_.expires_after(request_timeout);
    auto self = shared_from_this();
    timeout_.async_wait(guarded_callback(self, [](WebSocketSession &session, beast::error_code error) {
        if (error || session.state_ == State::closed || session.state_ == State::rejecting) {
            return;
        }
        if (session.state_ == State::awaiting_response) {
            session.reject_with_error(http::status::gateway_timeout, "Gateway Timeout");
        } else {
            session.close_socket();
        }
    }));
    watch_disconnect();
}

void WebSocketSession::accept_native() {
    state_ = State::accepting;
    auto self = shared_from_this();
    stream_.async_accept(request_, guarded_callback(self, [](WebSocketSession &session, beast::error_code error) {
        if (error) {
            session.close_socket();
            return;
        }
        session.state_ = State::open;
        if (!session.native_route_->open_connection(static_cast<binary_websocket_connection_id>(session.id_))) {
            session.close_socket();
            return;
        }
        session.native_opened_ = true;
        if (session.native_route_->callbacks.on_open) {
            session.native_route_->callbacks.on_open(static_cast<binary_websocket_connection_id>(session.id_));
        }
        session.read_message();
    }));
}

void WebSocketSession::enqueue_native_message(
    std::string message, std::shared_ptr<NativeWebSocketRouteState::Reservation> reservation) {
    if (state_ != State::open || closing_requested_) return;
    operations_.emplace_back(NativeMessageOperation{std::move(message), std::move(reservation)});
    run_next_operation();
}

void WebSocketSession::close_native() noexcept { close_socket(); }

void WebSocketSession::watch_disconnect() {
    if (disconnect_watch_ != DisconnectWatch::inactive || state_ != State::awaiting_response) {
        return;
    }
    disconnect_watch_ = DisconnectWatch::watching;
    auto self = shared_from_this();
    stream_.next_layer().async_read_some(
        asio::buffer(peek_buffer_),
        guarded_callback(self, [](WebSocketSession &session, beast::error_code error, std::size_t size) {
            session.on_disconnect_watch(error, size);
        }));
}

void WebSocketSession::cancel_disconnect_watch() noexcept {
    if (disconnect_watch_ != DisconnectWatch::watching) return;
    disconnect_watch_ = DisconnectWatch::canceling;
    beast::error_code ignored;
    stream_.next_layer().lowest_layer().cancel(ignored);
}

void WebSocketSession::on_disconnect_watch(beast::error_code error, std::size_t size) {
    const auto was_canceling = disconnect_watch_ == DisconnectWatch::canceling;
    disconnect_watch_ = DisconnectWatch::inactive;
    if (state_ != State::awaiting_response) {
        pending_response_.reset();
        return;
    }

    if (size != 0) {
        pending_response_.reset();
        reject_with_error(http::status::bad_request, "Unexpected WebSocket Data");
        return;
    }
    if (error == asio::error::eof || (!error && size == 0)) {
        pending_response_.reset();
        close_socket();
        return;
    }
    if (error == asio::error::operation_aborted && was_canceling && pending_response_) {
        auto response = std::move(*pending_response_);
        pending_response_.reset();
        const auto status = scalar_cast<i64>(response.view()[0]).value();
        if (status == 101) {
            accept(std::move(response));
        } else {
            reject(std::move(response));
        }
        return;
    }
    if (error) {
        pending_response_.reset();
        close_socket();
    }
}

void WebSocketSession::start_response_write_timeout() {
    timeout_.expires_after(request_timeout);
    auto self = shared_from_this();
    timeout_.async_wait(guarded_callback(self, [](WebSocketSession &session, beast::error_code error) {
        if (!error && session.state_ == State::rejecting) {
            session.close_socket();
        }
    }));
}

ScalarValue<Bundle<HttpResponse>> WebSocketSession::error_response(http::status status, std::string_view body) const {
    using Header = Tuple<string, string>;
    const auto headers = ScalarValue<List<Header>>{
        std::vector<std::pair<std::string, std::string>>{{"Content-Type", "text/plain; charset=utf-8"}}};
    const auto body_bytes = std::span<const std::byte>{reinterpret_cast<const std::byte *>(body.data()), body.size()};
    const auto body_value = ScalarValue<bytes>{body_bytes};
    auto memory = allocator{};
    return bundle<HttpResponse>(memory, "status"_n = static_cast<i64>(status), "headers"_n = headers.view(),
                                "body"_n = body_value.view());
}

void WebSocketSession::apply_update(WebSocketResponseUpdate update) {
    if (state_ == State::closed || state_ == State::rejecting || closing_requested_) {
        return;
    }

    if (update.connect_response && state_ == State::awaiting_response) {
        if (disconnect_watch_ != DisconnectWatch::inactive) {
            const auto incoming_status = scalar_cast<i64>(update.connect_response->view()[0]).value();
            const auto replace_pending =
                !pending_response_ ||
                (scalar_cast<i64>(pending_response_->view()[0]).value() == 101 && incoming_status != 101);
            if (replace_pending) {
                pending_response_.emplace(std::move(*update.connect_response));
                cancel_disconnect_watch();
            }
        } else {
            const auto response = update.connect_response->view();
            const auto status = scalar_cast<i64>(response[0]).value();
            if (status == 101) {
                accept(std::move(*update.connect_response));
            } else {
                reject(std::move(*update.connect_response));
            }
        }
    }

    if (state_ == State::rejecting || state_ == State::closed) {
        return;
    }
    if (update.message) {
        enqueue_message(std::move(*update.message));
    }
    if (update.close) {
        const auto close = update.close->view();
        const auto code = scalar_cast<i64>(close[0]).value();
        if (state_ == State::awaiting_response && code == 1008) {
            reject_with_error(http::status::forbidden, "WebSocket Authentication Rejected");
            return;
        }
        if ((state_ != State::awaiting_response || code != 1008) && !closing_requested_) {
            enqueue_close(std::move(*update.close));
        }
    }
    run_next_operation();
}

void WebSocketSession::accept(ScalarValue<Bundle<HttpResponse>> response) {
    const auto value = response.view();
    const auto status = scalar_cast<i64>(value[0]).value();
    const auto body_field = value[2];
    const auto body = Scalar<bytes>::from(body_field).value();
    if (status != 101 || !body.empty()) {
        reject_with_error(http::status::internal_server_error, "Invalid WebSocket Response");
        return;
    }

    const auto headers_field = value[1];
    auto headers = Scalar<List<Tuple<string, string>>>::from(headers_field);
    auto ordered_headers = std::vector<std::pair<std::string, std::string>>{};
    ordered_headers.reserve(headers.size());
    auto offered_protocols = std::vector<std::string>{};
    const auto offered = request_.equal_range(http::field::sec_websocket_protocol);
    for (auto header = offered.first; header != offered.second; ++header) {
        auto remaining = std::string_view{header->value().data(), header->value().size()};
        while (true) {
            const auto comma = remaining.find(',');
            auto token = remaining.substr(0, comma);
            while (!token.empty() && (token.front() == ' ' || token.front() == '\t')) token.remove_prefix(1);
            while (!token.empty() && (token.back() == ' ' || token.back() == '\t')) token.remove_suffix(1);
            if (!details::valid_http_header_name(token)) {
                reject_with_error(http::status::bad_request, "Invalid WebSocket Protocol Offer");
                return;
            }
            offered_protocols.emplace_back(token);
            if (comma == std::string_view::npos) break;
            remaining.remove_prefix(comma + 1);
        }
    }
    auto selected_protocol = false;
    for (auto index = std::size_t{}; index < headers.size(); ++index) {
        const auto header = headers[index];
        const auto name = std::string_view{header.template get<0>().value()};
        const auto header_value = std::string_view{header.template get<1>().value()};
        if (!details::valid_http_header_name(name) || beast::iequals(name, "content-length") ||
            beast::iequals(name, "transfer-encoding") || beast::iequals(name, "connection") ||
            beast::iequals(name, "upgrade") || beast::iequals(name, "sec-websocket-accept") ||
            beast::iequals(name, "sec-websocket-extensions")) {
            reject_with_error(http::status::internal_server_error, "Invalid WebSocket Response Header");
            return;
        }
        if (beast::iequals(name, "sec-websocket-protocol")) {
            if (selected_protocol || header_value.find(',') != std::string_view::npos ||
                !details::valid_http_header_name(header_value) ||
                std::ranges::find(offered_protocols, header_value) == offered_protocols.end()) {
                reject_with_error(http::status::internal_server_error, "Invalid WebSocket Subprotocol");
                return;
            }
            selected_protocol = true;
        }
        const auto latin1 = details::utf8_header_value_to_latin1(header_value);
        if (!latin1) {
            reject_with_error(http::status::internal_server_error, "Invalid WebSocket Response Header");
            return;
        }
        ordered_headers.emplace_back(name, *latin1);
    }

    cancel_disconnect_watch();
    state_ = State::accepting;
    auto self = shared_from_this();
    stream_.set_option(websocket::stream_base::decorator(
        [headers = std::move(ordered_headers)](websocket::response_type &handshake) {
            for (const auto &[name, value] : headers) {
                handshake.insert(name, value);
            }
        }));
    stream_.async_accept(request_, guarded_callback(self, [](WebSocketSession &session, beast::error_code error) {
        if (error) {
            session.close_socket();
            return;
        }
        session.timeout_.cancel();
        session.state_ = State::open;
        session.read_message();
        session.run_next_operation();
    }));
}

void WebSocketSession::reject(ScalarValue<Bundle<HttpResponse>> response) {
    const auto value = response.view();
    const auto status = scalar_cast<i64>(value[0]).value();
    const auto body_field = value[2];
    const auto body_value = Scalar<bytes>::from(body_field).value();
    if (status < 400 || status > 599) {
        reject_with_error(http::status::internal_server_error, "Invalid WebSocket Response");
        return;
    }

    auto body = std::string{reinterpret_cast<const char *>(body_value.data()), body_value.size()};
    auto response_message = std::make_shared<http::response<http::string_body>>(
        http::status{static_cast<unsigned>(status)}, request_.version());
    response_message->body() = std::move(body);
    response_message->keep_alive(false);

    const auto headers_field = value[1];
    const auto headers = Scalar<List<Tuple<string, string>>>::from(headers_field);
    auto content_length_seen = false;
    for (auto index = std::size_t{}; index < headers.size(); ++index) {
        const auto header = headers[index];
        const auto name_view = header.template get<0>().value();
        const auto value_view = header.template get<1>().value();
        const auto name = std::string_view{name_view};
        const auto header_value = std::string_view{value_view};
        if (!details::valid_http_header_name(name)) {
            reject_with_error(http::status::internal_server_error, "Invalid WebSocket Response Header");
            return;
        }
        const auto latin1 = details::utf8_header_value_to_latin1(header_value);
        if (!latin1 || beast::iequals(name, "transfer-encoding") || beast::iequals(name, "connection")) {
            reject_with_error(http::status::internal_server_error, "Invalid WebSocket Response Header");
            return;
        }
        if (beast::iequals(name, "content-length")) {
            if (content_length_seen) {
                reject_with_error(http::status::internal_server_error, "Invalid WebSocket Response Header");
                return;
            }
            content_length_seen = true;
            auto declared_length = std::uint64_t{};
            const auto [end, error] = std::from_chars(header_value.data(), header_value.data() + header_value.size(),
                                                       declared_length);
            if (error != std::errc{} || end != header_value.data() + header_value.size() ||
                declared_length != body_value.size()) {
                reject_with_error(http::status::internal_server_error, "Invalid WebSocket Response Header");
                return;
            }
        }
        response_message->insert(name, *latin1);
    }
    response_message->prepare_payload();

    state_ = State::rejecting;
    cancel_disconnect_watch();
    start_response_write_timeout();
    auto self = shared_from_this();
    http::async_write(stream_.next_layer(), *response_message,
                      guarded_callback(self, [response_message](WebSocketSession &session, beast::error_code,
                                                                std::size_t) { session.close_socket(); }));
}

void WebSocketSession::reject_with_error(http::status status, std::string body) {
    if (state_ == State::closed || state_ == State::rejecting) {
        return;
    }
    if (disconnect_watch_ != DisconnectWatch::inactive && pending_response_ &&
        scalar_cast<i64>(pending_response_->view()[0]).value() != 101) {
        return;
    }
    auto response = error_response(status, body);
    if (disconnect_watch_ != DisconnectWatch::inactive) {
        pending_response_.emplace(std::move(response));
        cancel_disconnect_watch();
        return;
    }
    reject(std::move(response));
}

void WebSocketSession::read_message() {
    if (state_ != State::open || closing_requested_) {
        return;
    }
    auto self = shared_from_this();
    stream_.async_read(read_buffer_, guarded_callback(self, [](WebSocketSession &session, beast::error_code error,
                                                               std::size_t) {
        if (error == websocket::error::closed) {
            session.finish();
            return;
        }
        if (error == websocket::error::message_too_big) {
            session.close_socket();
            return;
        }
        if (error) {
            if (error == asio::error::operation_aborted && session.state_ == State::closing) {
                session.run_next_operation();
                return;
            }
            session.close_socket();
            return;
        }
        if (session.state_ != State::open || session.closing_requested_) {
            session.run_next_operation();
            return;
        }
        const auto binary = session.stream_.got_binary();
        if (session.native_route_ && !binary) {
            session.closing_requested_ = true;
            session.operations_.emplace_back(CloseOperation{websocket::close_code::unknown_data});
            session.run_next_operation();
            return;
        }
        if (session.payload_codec_ && !session.payload_codec_->accepts_frame(binary)) {
            session.closing_requested_ = true;
            session.operations_.emplace_back(CloseOperation{websocket::close_code::unknown_data});
            session.run_next_operation();
            return;
        }

        if (session.native_route_) {
            auto message = beast::buffers_to_string(session.read_buffer_.data());
            if (session.native_route_->callbacks.on_message) {
                session.native_route_->callbacks.on_message(
                    static_cast<binary_websocket_connection_id>(session.id_), std::move(message));
            }
        } else {
            const auto data = session.read_buffer_.data();
            const auto message = std::span<const std::byte>{static_cast<const std::byte *>(data.data()), data.size()};
            session.server_->enqueue_websocket_message(session.id_, binary, message);
        }
        session.read_buffer_.consume(session.read_buffer_.size());
        session.read_message();
    }));
}

void WebSocketSession::enqueue_message(ScalarValue<> message) {
    if (state_ == State::rejecting || state_ == State::closed || closing_requested_) {
        return;
    }
    operations_.emplace_back(MessageOperation{details::WebSocketPayload{std::move(message)}});
}

void WebSocketSession::enqueue_close(ScalarValue<Bundle<WebSocketClose>> close) {
    if (state_ == State::rejecting || state_ == State::closed) {
        return;
    }
    const auto value = close.view();
    const auto code = scalar_cast<i64>(value[0]).value();
    const auto reason_field = value[1];
    const auto reason_value = Scalar<string>::from(reason_field).value();
    auto reason = std::string{reason_value};
    const auto standard_code = code >= 1000 && code <= 1014 && code != 1004 && code != 1005 && code != 1006;
    const auto application_code = code >= 3000 && code <= 4999;
    auto reason_valid = reason.size() <= 123;
    if (reason_valid) {
        auto index = std::int32_t{};
        const auto size = static_cast<std::int32_t>(reason.size());
        const auto *data = reinterpret_cast<const std::uint8_t *>(reason.data());
        while (index < size) {
            UChar32 code_point{};
            U8_NEXT(data, index, size, code_point);
            if (code_point < 0) {
                reason_valid = false;
                break;
            }
        }
    }
    closing_requested_ = true;
    if ((!standard_code && !application_code) || !reason_valid) {
        operations_.emplace_back(CloseOperation{websocket::close_code::internal_error});
        return;
    }
    auto close_reason = websocket::close_reason{};
    close_reason.code = static_cast<websocket::close_code>(code);
    close_reason.reason = std::move(reason);
    operations_.emplace_back(CloseOperation{std::move(close_reason)});
}

void WebSocketSession::run_next_operation() {
    if ((state_ != State::open && state_ != State::closing) || operation_started_ || operations_.empty()) {
        return;
    }
    operation_started_ = true;
    auto self = shared_from_this();
    if (auto *message = std::get_if<MessageOperation>(&operations_.front())) {
        const auto &payload = message->value;
        stream_.text(payload.text());
        auto complete = guarded_callback(self, [](WebSocketSession &session, beast::error_code error, std::size_t) {
            if (error) {
                session.close_socket();
                return;
            }
            session.operations_.pop_front();
            session.operation_started_ = false;
            session.run_next_operation();
        });
        if (payload.gathered()) {
            stream_.async_write(payload.gather_buffers(), std::move(complete));
        } else {
            stream_.async_write(payload.single_buffer(), std::move(complete));
        }
        return;
    }

    if (auto *message = std::get_if<NativeMessageOperation>(&operations_.front())) {
        stream_.binary(true);
        auto complete = guarded_callback(self, [](WebSocketSession &session, beast::error_code error, std::size_t) {
            if (error) {
                session.close_socket();
                return;
            }
            session.operations_.pop_front();
            session.operation_started_ = false;
            session.run_next_operation();
        });
        stream_.async_write(asio::buffer(message->value), std::move(complete));
        return;
    }

    auto reason = std::get<CloseOperation>(operations_.front()).reason;
    state_ = State::closing;
    stream_.async_close(reason, guarded_callback(self, [](WebSocketSession &session, beast::error_code) {
        session.close_socket();
    }));
}

void WebSocketSession::close_for_route_removal() {
    if (state_ == State::awaiting_response) {
        reject_with_error(http::status::service_unavailable, "WebSocket Route Removed");
        return;
    }
    if (state_ == State::accepting) {
        closing_requested_ = true;
        operations_.emplace_back(CloseOperation{websocket::close_code::going_away});
        return;
    }
    if (state_ == State::open) {
        closing_requested_ = true;
        operations_.emplace_back(CloseOperation{websocket::close_code::going_away});
        run_next_operation();
    }
}

void WebSocketSession::close_for_shutdown() noexcept { close_socket(); }

void WebSocketSession::finish() noexcept {
    if (state_ == State::closed) return;
    state_ = State::closed;
    pending_response_.reset();
    try {
        timeout_.cancel();
    } catch (...) {
    }
    cancel_disconnect_watch();
    if (native_route_) {
        native_route_->remove_connection(static_cast<binary_websocket_connection_id>(id_));
        if (native_opened_ && native_route_->callbacks.on_close) {
            try {
                native_route_->callbacks.on_close(static_cast<binary_websocket_connection_id>(id_));
            } catch (...) {
                server_->record_failure(std::current_exception());
            }
        }
        server_->finish_native_websocket(id_);
    } else {
        server_->finish_websocket(id_);
    }
}

void WebSocketSession::close_socket() noexcept {
    finish();
    beast::error_code ignored;
    stream_.next_layer().lowest_layer().shutdown(tcp::socket::shutdown_both, ignored);
    stream_.next_layer().lowest_layer().close(ignored);
}

} // namespace

BinaryWebSocketServer::BinaryWebSocketServer(ServerOptions options, std::string route,
                                             BinaryWebSocketCallbacks callbacks, BinaryWebSocketLimits limits)
    : implementation_{std::make_unique<ServerImplementation>(std::move(options), Queue{})} {
    implementation_->register_native_websocket_route(std::move(route), std::move(callbacks), limits);
}

BinaryWebSocketServer::~BinaryWebSocketServer() = default;

std::uint16_t BinaryWebSocketServer::port() const noexcept { return implementation_->port(); }

void BinaryWebSocketServer::start() { implementation_->start(); }

void BinaryWebSocketServer::serve_files(std::string route_prefix, std::filesystem::path directory) {
    implementation_->serve_files(std::move(route_prefix), std::move(directory));
}

void BinaryWebSocketServer::serve_http(std::string route_prefix, NativeHttpHandler handler) {
    implementation_->serve_http(std::move(route_prefix), std::move(handler));
}

BinaryWebSocketSendResult BinaryWebSocketServer::send(binary_websocket_connection_id connection_id,
                                                      std::string message) {
    return implementation_->send_native_websocket(connection_id, std::move(message));
}

void BinaryWebSocketServer::close(binary_websocket_connection_id connection_id) noexcept {
    implementation_->close_native_websocket(connection_id);
}

ServerRuntime::ServerRuntime(ServerOptions options, Queue output)
    : implementation_{std::make_unique<ServerImplementation>(std::move(options), std::move(output))} {}

ServerRuntime::~ServerRuntime() = default;

std::string ServerRuntime::host() const { return implementation_->host(); }

std::uint16_t ServerRuntime::port() const noexcept { return implementation_->port(); }

bool ServerRuntime::tls() const noexcept { return implementation_->tls(); }

void ServerRuntime::attach_websocket_queue(Queue messages, const ScalarRuntimeType &payload_runtime_type) {
    implementation_->attach_websocket_queue(std::move(messages), payload_runtime_type);
}

void ServerRuntime::register_http_route(service_client_id_t client_id, std::string route) {
    implementation_->register_route(client_id, std::move(route));
}

void ServerRuntime::unregister_http_route(service_client_id_t client_id) {
    implementation_->unregister_route(client_id);
}

void ServerRuntime::register_websocket_route(service_client_id_t client_id, std::string route,
                                             const ScalarType &payload_type) {
    implementation_->register_websocket_route(client_id, std::move(route), payload_type);
}

void ServerRuntime::unregister_websocket_route(service_client_id_t client_id) {
    implementation_->unregister_websocket_route(client_id);
}

void ServerRuntime::start() { implementation_->start(); }

void ServerRuntime::respond(service_client_id_t client_id, i64 request_id,
                            ScalarValue<Bundle<HttpResponse>> response) {
    implementation_->respond(client_id, request_id, std::move(response));
}

void ServerRuntime::respond_websocket(service_client_id_t client_id, i64 connection_id,
                                      WebSocketResponseUpdate update) {
    implementation_->respond_websocket(client_id, connection_id, std::move(update));
}

} // namespace hg::web
