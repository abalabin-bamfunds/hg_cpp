#include "websocket_client_runtime.hpp"

#include "client_credentials.hpp"
#include "http_header.hpp"
#include "websocket_client_output.hpp"
#include "websocket_payload.hpp"
#include "runtime_logging.hpp"
#include "system_ca_paths.hpp"
#include "transport_stream.hpp"

#include <boost/asio.hpp>
#include <boost/beast.hpp>
#include <boost/url.hpp>

#include <unicode/utf8.h>
#include <openssl/x509v3.h>

#include <hg/literal/time_series_literal.hpp>
#include <hg/scalar/bundle/value.hpp>
#include <hg/scalar/list/scalar.hpp>
#include <hg/scalar/tuple/scalar.hpp>
#include <hg/scalar/value.hpp>
#include <hg/util/symbol.hpp>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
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
using namespace hg::literals;

using Header = Tuple<string, string>;
using HeaderValues = std::vector<std::pair<std::string, std::string>>;

struct WebSocketClientMessageQueue {
    Queue queue;
    util::symbol payload_key;
};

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

struct ParsedUrl {
    std::string host;
    std::string service;
    std::string host_header;
    std::string target;
    bool secure{};
};

std::optional<std::string> parse_url(std::string_view value, ParsedUrl &parsed) {
    if (value.find('\0') != std::string_view::npos) return std::string{"WebSocket URL contains a NUL byte"};
    const auto result = boost::urls::parse_uri(value);
    if (!result) return std::string{"invalid WebSocket URL"};
    const auto url = *result;
    if (!beast::iequals(url.scheme(), "ws") && !beast::iequals(url.scheme(), "wss")) {
        return std::string{"WebSocket URL scheme must be ws or wss"};
    }
    parsed.secure = beast::iequals(url.scheme(), "wss");
    if (url.has_userinfo()) return std::string{"WebSocket URL cannot contain user information"};
    if (url.has_fragment()) return std::string{"WebSocket URL fragments are not supported"};
    if (url.host().empty()) return std::string{"WebSocket URL has no host"};

    const auto host = std::string{url.host()};
    if (std::ranges::any_of(host, [](unsigned char character) {
            return character == 0 || character < 0x20 || character == 0x7f;
        })) {
        return std::string{"WebSocket URL host contains a control character"};
    }
    if (url.host_type() == boost::urls::host_type::ipvfuture) {
        return std::string{"IPvFuture WebSocket hosts are not supported"};
    }
    parsed.host = url.host_type() == boost::urls::host_type::ipv6 ? std::string{url.host_address()} : host;
    parsed.host_header = std::string{url.encoded_authority()};
    parsed.service = parsed.secure ? "443" : "80";
    if (url.has_port()) {
        const auto port = url.port();
        auto port_value = std::uint32_t{};
        const auto [end, error] = std::from_chars(port.data(), port.data() + port.size(), port_value);
        if (port.empty() || error != std::errc{} || end != port.data() + port.size() || port_value == 0 ||
            port_value > 65535) {
            return std::string{"WebSocket URL port must be between 1 and 65535"};
        }
        parsed.service = std::string{port};
    }
    parsed.target = url.encoded_path().empty() ? "/" : std::string{url.encoded_path()};
    if (url.has_query()) parsed.target += '?' + std::string{url.encoded_query()};
    return std::nullopt;
}

bool websocket_managed_header(std::string_view name) {
    return beast::iequals(name, "host") || beast::iequals(name, "connection") || beast::iequals(name, "upgrade") ||
           beast::iequals(name, "content-length") || beast::iequals(name, "transfer-encoding") ||
           beast::iequals(name, "trailer") || beast::iequals(name, "sec-websocket-key") ||
           beast::iequals(name, "sec-websocket-version") || beast::iequals(name, "sec-websocket-accept") ||
           beast::iequals(name, "sec-websocket-extensions");
}

std::string base64(std::string_view value) {
    static constexpr auto alphabet =
        std::string_view{"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"};
    auto result = std::string{};
    result.reserve(((value.size() + 2) / 3) * 4);
    for (auto index = std::size_t{}; index < value.size(); index += 3) {
        const auto remaining = value.size() - index;
        const auto first = static_cast<unsigned char>(value[index]);
        const auto second = remaining > 1 ? static_cast<unsigned char>(value[index + 1]) : 0;
        const auto third = remaining > 2 ? static_cast<unsigned char>(value[index + 2]) : 0;
        const auto bits = (static_cast<std::uint32_t>(first) << 16) |
                          (static_cast<std::uint32_t>(second) << 8) | static_cast<std::uint32_t>(third);
        result.push_back(alphabet[(bits >> 18) & 0x3f]);
        result.push_back(alphabet[(bits >> 12) & 0x3f]);
        result.push_back(remaining > 1 ? alphabet[(bits >> 6) & 0x3f] : '=');
        result.push_back(remaining > 2 ? alphabet[bits & 0x3f] : '=');
    }
    return result;
}

ScalarValue<Bundle<HttpResponse>> response_value(i64 status, HeaderValues headers,
                                                 std::span<const std::byte> body) {
    for (auto &[name, value] : headers) details::convert_latin1_header_value_as_utf8(value);
    auto memory = allocator{};
    return bundle<HttpResponse>(memory, "status"_n = status,
                                "headers"_n = std::span<const std::pair<std::string, std::string>>{headers},
                                "body"_n = body);
}

ScalarValue<Bundle<HttpResponse>> error_response(std::string_view message) {
    return response_value(599,
                          {},
                          std::span<const std::byte>{reinterpret_cast<const std::byte *>(message.data()),
                                                     message.size()});
}

ScalarValue<Bundle<WebSocketClose>> close_value(i64 code, std::string_view reason) {
    auto memory = allocator{};
    return bundle<WebSocketClose>(memory, "code"_n = code, "reason"_n = reason);
}

} // namespace

class WebSocketClientImplementation final {
  public:
    WebSocketClientImplementation(WebSocketClientOptions options, Queue output)
        : options_{std::move(options)},
          output_{std::move(output)}, work_{asio::make_work_guard(io_)} {
        if (options_.handshake_timeout.count() <= 0) {
            throw std::invalid_argument{"WebSocket handshake timeout must be positive"};
        }
        if (options_.max_message_size == 0) {
            throw std::invalid_argument{"WebSocket maximum message size must be positive"};
        }
        ssl_context_.set_options(ssl::context::default_workarounds | ssl::context::no_sslv2 |
                                 ssl::context::no_sslv3);
        if (SSL_CTX_set_min_proto_version(ssl_context_.native_handle(), TLS1_2_VERSION) != 1) {
            throw std::runtime_error{"could not set the minimum client TLS version"};
        }
        ssl_context_.set_verify_mode(ssl::verify_peer);
        if (options_.ca_file) {
            ssl_context_.load_verify_file(*options_.ca_file);
        } else {
#if defined(__linux__)
            const auto ca_paths = details::system_ca_paths();
            auto error = boost::system::error_code{};
            if (ca_paths.file) ssl_context_.load_verify_file(*ca_paths.file, error);
            if (ca_paths.directory) ssl_context_.add_verify_path(*ca_paths.directory, error);
#else
            auto error = boost::system::error_code{};
            ssl_context_.set_default_verify_paths(error);
#endif
        }
        thread_ = std::jthread{[this] {
            while (!stopped_.load(std::memory_order_acquire)) {
                try {
                    io_.run();
                    return;
                } catch (...) {
                    record_failure(std::current_exception());
                }
            }
        }};
    }

    ~WebSocketClientImplementation() { stop(); }

    void attach_message_queue(Queue messages, const ScalarRuntimeType &payload_runtime_type) {
        if (started_) {
            throw std::logic_error{"WebSocket message queues must be attached before the client starts"};
        }
        const auto payload_name = payload_runtime_type.type().format_name();
        const auto inserted = message_queues_
                                  .try_emplace(&payload_runtime_type.type(),
                                               WebSocketClientMessageQueue{std::move(messages),
                                                                           util::symbol{payload_name}})
                                  .second;
        if (!inserted) {
            throw std::logic_error{"a WebSocket message queue is already attached for this payload type"};
        }
    }

    void update(i64 client_id, i64 sequence,
                std::optional<ScalarValue<Bundle<WebSocketConnectRequest>>> connect,
                std::optional<ScalarValue<>> message,
                std::optional<ScalarValue<Bundle<WebSocketClose>>> close,
                std::optional<ScalarValue<Bundle<Auth>>> credentials,
                std::chrono::steady_clock::time_point deadline) {
        if (stopped_.load(std::memory_order_acquire)) return;
        started_ = true;
        if (deadline == std::chrono::steady_clock::time_point{}) {
            deadline = std::chrono::steady_clock::now() + options_.handshake_timeout;
        }
        try {
            asio::post(io_, [this, client_id, sequence, connect = std::move(connect), message = std::move(message),
                             close = std::move(close), credentials = std::move(credentials), deadline]() mutable {
                try {
                    apply_update(client_id, sequence, std::move(connect), std::move(message), std::move(close),
                                 std::move(credentials), deadline);
                } catch (...) {
                    fail_update(client_id, sequence, std::current_exception());
                }
            });
        } catch (...) {
            record_failure(std::current_exception());
            throw;
        }
    }

    void begin_connect(i64 client_id, i64 sequence, const ScalarRuntimeType &payload_runtime_type) {
        if (stopped_.load(std::memory_order_acquire)) return;
        started_ = true;
        const auto *payload_runtime_type_pointer = &payload_runtime_type;
        try {
            asio::post(io_, [this, client_id, sequence, payload_runtime_type_pointer] {
                try {
                    const auto active = active_.find(client_id);
                    if (active != active_.end() && active->second.sequence == sequence) return;

                    auto connection = std::shared_ptr<Connection>{};
                    if (active != active_.end()) {
                        const auto previous_sequence = active->second.sequence;
                        const auto *previous_payload_type = active->second.payload_runtime_type;
                        connection = std::move(active->second.connection);
                        const auto same_payload_type =
                            &previous_payload_type->type() == &payload_runtime_type_pointer->type();
                        clear_bucket(client_id, previous_sequence,
                                     same_payload_type ? std::optional<i64>{sequence} : std::nullopt,
                                     previous_payload_type);
                        if (!same_payload_type) {
                            publish_current_sequence(client_id, sequence, payload_runtime_type_pointer);
                        }
                    } else {
                        publish_current_sequence(client_id, sequence, payload_runtime_type_pointer);
                    }
                    active_.insert_or_assign(client_id, ActiveConnection{
                        .sequence = sequence, .payload_runtime_type = payload_runtime_type_pointer});
                    if (connection) connection->cancel();
                } catch (...) {
                    record_failure(std::current_exception());
                }
            });
        } catch (...) {
            record_failure(std::current_exception());
        }
    }

    void fail(i64 client_id, i64 sequence, std::string_view message) noexcept {
        if (stopped_.load(std::memory_order_acquire)) return;
        try {
            const auto text = std::string{message};
            asio::post(io_, [this, client_id, sequence, text] {
                try {
                    const auto active = active_.find(client_id);
                    if (active == active_.end() || active->second.sequence != sequence) return;
                    auto connection = std::move(active->second.connection);
                    active->second.connection.reset();
                    clear_bucket(client_id, sequence, sequence, active->second.payload_runtime_type);
                    write_connect_response(client_id, sequence, error_response(text));
                    if (connection) connection->cancel();
                } catch (...) {
                    record_failure(std::current_exception());
                }
            });
        } catch (...) {
            record_failure(std::current_exception());
        }
    }

    void cancel(i64 client_id, i64 sequence) noexcept {
        if (stopped_.load(std::memory_order_acquire)) return;
        try {
            asio::post(io_, [this, client_id, sequence] {
                try {
                    const auto found = active_.find(client_id);
                    if (found == active_.end() || found->second.sequence != sequence) return;
                    auto connection = std::move(found->second.connection);
                    const auto *payload_type = found->second.payload_runtime_type;
                    active_.erase(found);
                    clear_bucket(client_id, sequence, std::nullopt, payload_type);
                    if (connection) connection->cancel();
                } catch (...) {
                    record_failure(std::current_exception());
                }
            });
        } catch (...) {
            record_failure(std::current_exception());
        }
    }

    void stop() noexcept {
        if (stopped_.exchange(true, std::memory_order_acq_rel)) {
            if (thread_.joinable()) thread_.join();
            return;
        }
        io_.stop();
        if (thread_.joinable()) thread_.join();
        for (auto &[client_id, active] : active_) {
            (void)client_id;
            if (active.connection) active.connection->cancel();
        }
        active_.clear();
    }

  private:
    class Connection final : public std::enable_shared_from_this<Connection> {
      public:
        Connection(WebSocketClientImplementation &client, i64 client_id, i64 sequence,
                   const ScalarRuntimeType &payload_runtime_type)
            : client_{client}, client_id_{client_id}, sequence_{sequence}, payload_codec_{payload_runtime_type},
              resolver_{client.io_},
              timeout_{client.io_}, stream_{TransportStream{tcp::socket{client.io_}}} {}

        i64 sequence() const noexcept { return sequence_; }

        void start(ScalarValue<Bundle<WebSocketConnectRequest>> connect,
                   std::optional<ScalarValue<Bundle<Auth>>> auth_value,
                   std::chrono::steady_clock::time_point deadline) {
            try {
                const auto value = connect.view();
                const auto url = std::string{scalar_cast<string>(value[0]).value()};
                if (const auto error = parse_url(url, parsed_url_)) {
                    fail_before_handshake(*error);
                    return;
                }
                if (parsed_url_.secure) {
                    auto &transport = stream_.next_layer();
                    transport.enable_tls(client_.ssl_context_);
                    auto *tls = transport.tls_stream();
                    auto address_error = boost::system::error_code{};
                    (void)asio::ip::make_address(parsed_url_.host, address_error);
                    auto *parameters = SSL_get0_param(tls->native_handle());
                    X509_VERIFY_PARAM_set_hostflags(parameters, X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS);
                    const auto host_set = address_error
                                              ? X509_VERIFY_PARAM_set1_host(parameters, parsed_url_.host.c_str(),
                                                                            parsed_url_.host.size())
                                              : X509_VERIFY_PARAM_set1_ip_asc(parameters,
                                                                               parsed_url_.host.c_str());
                    if (host_set != 1) {
                        fail_before_handshake("could not set the WebSocket TLS server name");
                        return;
                    }
                    if (address_error && SSL_set_tlsext_host_name(tls->native_handle(),
                                                                  parsed_url_.host.c_str()) != 1) {
                        fail_before_handshake("could not set the WebSocket TLS server name");
                        return;
                    }
                }

                const auto headers = scalar_cast<List<Header>>(value[1]);
                request_headers_.reserve(headers.size());
                for (auto index = std::size_t{}; index < headers.size(); ++index) {
                    const auto header = headers[index];
                    auto name = std::string{scalar_cast<string>(header.template get<0>()).value()};
                    const auto raw_value = std::string{scalar_cast<string>(header.template get<1>()).value()};
                    if (!details::valid_http_header_name(name)) {
                        fail_before_handshake("WebSocket header name is not a valid token");
                        return;
                    }
                    if (websocket_managed_header(name)) {
                        fail_before_handshake("WebSocket header controls handshake framing");
                        return;
                    }
                    const auto value = details::utf8_header_value_to_latin1(raw_value);
                    if (!value) {
                        fail_before_handshake("WebSocket header value must be Latin-1 text without line breaks");
                        return;
                    }
                    if (beast::iequals(name, "sec-websocket-protocol") && !append_protocols(*value)) {
                        fail_before_handshake("WebSocket subprotocol offer is invalid");
                        return;
                    }
                    request_headers_.emplace_back(std::move(name), *value);
                }

                if (auth_value) {
                    if (const auto error = configure_auth(auth_value->view())) {
                        fail_before_handshake(*error);
                        return;
                    }
                }

                auto timeout = websocket::stream_base::timeout::suggested(beast::role_type::client);
                const auto remaining = deadline - std::chrono::steady_clock::now();
                if (remaining <= std::chrono::steady_clock::duration::zero()) {
                    fail_before_handshake("WebSocket connection timed out");
                    return;
                }
                timeout.handshake_timeout = remaining;
                stream_.set_option(timeout);
                stream_.read_message_max(client_.options_.max_message_size);
                stream_.set_option(websocket::stream_base::decorator(
                    [headers = request_headers_](websocket::request_type &request) {
                        for (const auto &[name, value] : headers) request.insert(name, value);
                    }));
                request_headers_.clear();
                state_ = State::resolving;
                auto self = shared_from_this();
                timeout_.expires_at(deadline);
                timeout_.async_wait(guarded_callback(self, [](Connection &connection, beast::error_code error) {
                    if (error || !connection.current() || connection.state_ == State::finished ||
                        connection.state_ == State::open || connection.state_ == State::closing) {
                        return;
                    }
                    connection.fail_before_handshake("WebSocket connection timed out");
                }));
                resolver_.async_resolve(parsed_url_.host, parsed_url_.service,
                                        guarded_callback(self, [](Connection &connection, beast::error_code error,
                                                                  tcp::resolver::results_type results) {
                                            connection.on_resolve(error, std::move(results));
                                        }));
            } catch (...) {
                runtime_failure(std::current_exception());
            }
        }

        void runtime_failure(std::exception_ptr failure) noexcept {
            client_.record_failure(failure);
            if (state_ == State::finished) {
                cancel();
                client_.finish_connection(client_id_, sequence_, this);
                return;
            }
            try {
                if (state_ == State::open || state_ == State::closing) {
                    finish_abnormally();
                } else {
                    fail_before_handshake("WebSocket connection failed");
                }
            } catch (...) {
                cancel();
                client_.finish_connection(client_id_, sequence_, this);
            }
        }

        void enqueue_message(ScalarValue<> message) {
            if (state_ == State::finished || state_ == State::closing) return;
            writes_.emplace_back(std::move(message));
            write_next();
        }

        void close(ScalarValue<Bundle<WebSocketClose>> close_value) {
            if (state_ == State::finished || state_ == State::closing) return;
            if (state_ != State::open) {
                fail_before_handshake("WebSocket handshake canceled by close request");
                return;
            }
            const auto value = close_value.view();
            const auto code = scalar_cast<i64>(value[0]).value();
            const auto reason = std::string{scalar_cast<string>(value[1]).value()};
            const auto valid_code = (code >= 1000 && code <= 1014 && code != 1004 && code != 1005 && code != 1006) ||
                                    (code >= 3000 && code <= 4999);
            if (reason.size() > 123 || !valid_utf8(reason)) {
                close_with_code(websocket::close_code::internal_error);
                return;
            }
            if (!valid_code) {
                close_with_code(websocket::close_code::internal_error);
                return;
            }
            auto close_reason = websocket::close_reason{};
            close_reason.code = static_cast<websocket::close_code>(code);
            close_reason.reason = reason;
            begin_close(std::move(close_reason));
        }

        void cancel() noexcept {
            state_ = State::finished;
            resolver_.cancel();
            try {
                (void)timeout_.cancel();
            } catch (...) {
            }
            beast::error_code ignored;
            stream_.next_layer().lowest_layer().cancel(ignored);
            stream_.next_layer().lowest_layer().close(ignored);
        }

      private:
        enum class State { pending, resolving, connecting, handshaking, open, closing, finished };

        static bool valid_utf8(std::string_view value) noexcept {
            auto index = std::int32_t{};
            const auto length = static_cast<std::int32_t>(value.size());
            const auto *data = reinterpret_cast<const std::uint8_t *>(value.data());
            while (index < length) {
                auto code_point = UChar32{};
                U8_NEXT(data, index, length, code_point);
                if (code_point < 0) return false;
            }
            return true;
        }

        std::optional<std::string> configure_auth(Scalar<Bundle<Auth>> auth) {
            const auto auth_method = details::client_auth_method(auth);
            if (auth_method == details::ClientAuthMethod::unsupported) {
                return std::string{"WebSocket authentication schema is not supported"};
            }
            if (auth_method == details::ClientAuthMethod::anonymous) return std::nullopt;

            const auto request_authorization = std::ranges::any_of(request_headers_, [](const auto &header) {
                return beast::iequals(header.first, "authorization");
            });

            if (auth_method == details::ClientAuthMethod::basic) {
                const auto basic = scalar_cast<Bundle<BasicAuth>>(auth);
                const auto username = scalar_cast<string>(basic[0]).value();
                const auto password = scalar_cast<string>(basic[1]).value();
                if (details::contains_nul(username) || details::contains_nul(password) ||
                    username.find(':') != std::string_view::npos) {
                    return std::string{"WebSocket Basic credentials are invalid"};
                }
                if (request_authorization) {
                    return std::string{"WebSocket request Authorization header conflicts with credentials"};
                }
                const auto value = std::string{username} + ':' + std::string{password};
                request_headers_.emplace_back("Authorization", "Basic " + base64(value));
                return std::nullopt;
            }
            if (auth_method == details::ClientAuthMethod::bearer) {
                const auto token = scalar_cast<string>(scalar_cast<Bundle<BearerAuth>>(auth)[0]).value();
                if (details::contains_nul(token) || !details::valid_bearer_token(token)) {
                    return std::string{"WebSocket bearer credentials are invalid"};
                }
                if (request_authorization) {
                    return std::string{"WebSocket request Authorization header conflicts with credentials"};
                }
                request_headers_.emplace_back("Authorization", "Bearer " + std::string{token});
                return std::nullopt;
            }
            if (auth_method != details::ClientAuthMethod::headers) {
                return std::string{"WebSocket authentication schema is not supported"};
            }

            auto authorization_count = std::size_t{};
            const auto headers = scalar_cast<List<Header>>(
                scalar_cast<Bundle<HeaderAuth>>(auth)[0]);
            for (auto index = std::size_t{}; index < headers.size(); ++index) {
                const auto header = headers[index];
                const auto name = std::string{scalar_cast<string>(header.template get<0>()).value()};
                const auto raw_value = std::string{scalar_cast<string>(header.template get<1>()).value()};
                if (!details::valid_http_header_name(name) || websocket_managed_header(name) ||
                    beast::iequals(name, "sec-websocket-protocol")) {
                    return std::string{"WebSocket credential header is invalid or controls handshake framing"};
                }
                const auto value = details::utf8_header_value_to_latin1(raw_value);
                if (!value) {
                    return std::string{"WebSocket credential header value must be Latin-1 text without line breaks"};
                }
                if (beast::iequals(name, "authorization") && ++authorization_count > 1) {
                    return std::string{"WebSocket credentials contain conflicting Authorization headers"};
                }
                request_headers_.emplace_back(name, *value);
            }
            if (request_authorization && authorization_count != 0) {
                return std::string{"WebSocket request Authorization header conflicts with credentials"};
            }
            return std::nullopt;
        }

        bool append_protocols(std::string_view value) {
            while (true) {
                const auto comma = value.find(',');
                auto token = value.substr(0, comma);
                while (!token.empty() && (token.front() == ' ' || token.front() == '\t')) token.remove_prefix(1);
                while (!token.empty() && (token.back() == ' ' || token.back() == '\t')) token.remove_suffix(1);
                if (!details::valid_http_header_name(token) ||
                    std::ranges::find(offered_protocols_, token) != offered_protocols_.end()) {
                    return false;
                }
                offered_protocols_.emplace_back(token);
                if (comma == std::string_view::npos) return true;
                value.remove_prefix(comma + 1);
            }
        }

        bool valid_subprotocol_response(const websocket::response_type &response) const {
            auto selected = false;
            for (const auto &field : response.base()) {
                if (!beast::iequals(field.name_string(), "sec-websocket-protocol")) continue;
                const auto value = std::string_view{field.value()};
                if (selected || value.find(',') != std::string_view::npos ||
                    !details::valid_http_header_name(value) ||
                    std::ranges::find(offered_protocols_, value) == offered_protocols_.end()) {
                    return false;
                }
                selected = true;
            }
            return !offered_protocols_.empty() || !selected;
        }

        void on_resolve(beast::error_code error, tcp::resolver::results_type results) {
            if (!current() || state_ == State::finished) return;
            if (error) {
                fail_before_handshake("WebSocket connection failed: " + error.message());
                return;
            }
            state_ = State::connecting;
            auto self = shared_from_this();
            asio::async_connect(stream_.next_layer().lowest_layer(), results,
                                [self](beast::error_code connect_error, const tcp::endpoint &) {
                                    try {
                                        self->on_connect(connect_error);
                                    } catch (...) {
                                        self->runtime_failure(std::current_exception());
                                    }
                                });
        }

        void on_connect(beast::error_code error) {
            if (!current() || state_ == State::finished) return;
            if (error) {
                fail_before_handshake("WebSocket connection failed: " + error.message());
                return;
            }
            stream_.next_layer().lowest_layer().set_option(tcp::no_delay{true});
            state_ = State::handshaking;
            auto self = shared_from_this();
            if (parsed_url_.secure) {
                stream_.next_layer().async_client_handshake(guarded_callback(
                    self, [](Connection &connection, beast::error_code handshake_error) {
                        if (!connection.current() || connection.state_ != State::handshaking) return;
                        if (handshake_error) {
                            connection.fail_before_handshake("WebSocket TLS handshake failed: " +
                                                             handshake_error.message());
                            return;
                        }
                        connection.begin_websocket_handshake();
                    }));
                return;
            }
            begin_websocket_handshake();
        }

        void begin_websocket_handshake() {
            auto self = shared_from_this();
            stream_.async_handshake(response_, parsed_url_.host_header, parsed_url_.target,
                                    guarded_callback(self, [](Connection &connection, beast::error_code handshake_error) {
                                        connection.on_handshake(handshake_error);
                                    }));
        }

        void on_handshake(beast::error_code error) {
            if (!current() || state_ == State::finished) return;
            if (std::chrono::steady_clock::now() >= timeout_.expiry()) {
                fail_before_handshake("WebSocket connection timed out");
                return;
            }
            if (error) {
                if (error == websocket::error::upgrade_declined && response_.result_int() != 0 &&
                    response_.result() != http::status::switching_protocols) {
                    (void)timeout_.cancel();
                    stream_.set_option(websocket::stream_base::decorator([](websocket::request_type &) {}));
                    write_connect_response(response_);
                    state_ = State::finished;
                    close_socket();
                    client_.finish_connection(client_id_, sequence_, this);
                    return;
                }
                fail_before_handshake("WebSocket handshake failed: " + error.message());
                return;
            }
            state_ = State::open;
            (void)timeout_.cancel();
            stream_.set_option(websocket::stream_base::decorator([](websocket::request_type &) {}));
            if (!valid_subprotocol_response(response_)) {
                client_.write_connect_response(client_id_, sequence_, error_response("Invalid WebSocket subprotocol"));
                close_with_code(websocket::close_code::protocol_error);
                return;
            }
            write_connect_response(response_);
            read_next();
            write_next();
        }

        void write_connect_response(const websocket::response_type &response) {
            auto headers = HeaderValues{};
            for (const auto &field : response.base()) {
                headers.emplace_back(std::string{field.name_string()}, std::string{field.value()});
            }
            const auto body = std::span<const std::byte>{
                reinterpret_cast<const std::byte *>(response.body().data()), response.body().size()};
            client_.write_connect_response(client_id_, sequence_,
                                           response_value(static_cast<i64>(response.result_int()), std::move(headers),
                                                          body));
        }

        void read_next() {
            if (state_ != State::open) return;
            auto self = shared_from_this();
            stream_.async_read(read_buffer_, guarded_callback(self, [](Connection &connection, beast::error_code error,
                                                                       std::size_t) {
                connection.on_read(error);
            }));
        }

        void on_read(beast::error_code error) {
            if (!current() || state_ == State::finished) return;
            if (error == websocket::error::closed) {
                finish_from_remote();
                return;
            }
            if (error) {
                finish_abnormally();
                return;
            }
            const auto binary = stream_.got_binary();
            if (!payload_codec_.accepts_frame(binary)) {
                close_with_code(websocket::close_code::unknown_data);
                return;
            }
            const auto data = read_buffer_.data();
            const auto payload = std::span<const std::byte>{static_cast<const std::byte *>(data.data()), data.size()};
            client_.write_message(client_id_, sequence_, payload_codec_.decode(binary, payload));
            read_buffer_.consume(read_buffer_.size());
            read_next();
        }

        void write_next() {
            if ((state_ != State::open && state_ != State::closing) || write_started_) return;
            if (writes_.empty()) {
                if (state_ == State::closing) start_close();
                return;
            }
            write_started_ = true;
            const auto &payload = writes_.front();
            auto self = shared_from_this();
            if (payload.text()) {
                stream_.text(true);
            } else {
                stream_.binary(true);
            }
            auto on_write = guarded_callback(self, [](Connection &connection, beast::error_code error,
                                                      std::size_t) {
                connection.write_started_ = false;
                if (error) {
                    connection.finish_abnormally();
                    return;
                }
                connection.writes_.pop_front();
                connection.write_next();
            });
            if (payload.gathered()) {
                stream_.async_write(payload.gather_buffers(), std::move(on_write));
            } else {
                stream_.async_write(payload.single_buffer(), std::move(on_write));
            }
        }

        void close_with_code(websocket::close_code code) {
            auto reason = websocket::close_reason{};
            reason.code = code;
            begin_close(std::move(reason));
        }

        void begin_close(websocket::close_reason reason) {
            if (state_ != State::open) return;
            state_ = State::closing;
            close_reason_ = std::move(reason);
            write_next();
        }

        void start_close() {
            if (state_ != State::closing || close_started_) return;
            close_started_ = true;
            auto self = shared_from_this();
            stream_.async_close(close_reason_, guarded_callback(self, [](Connection &connection, beast::error_code error) {
                if (error == websocket::error::closed) {
                    connection.finish_from_remote();
                } else if (error) {
                    connection.finish_abnormally();
                } else {
                    connection.finish_from_remote();
                }
            }));
        }

        void finish_from_remote() {
            const auto reason = stream_.reason();
            const auto code = static_cast<unsigned>(reason.code);
            const auto observed_code = code == 0 ? i64{1005} : static_cast<i64>(code);
            finish(observed_code, reason.reason);
        }

        void finish_abnormally() { finish(1006, {}); }

        void finish(i64 code, std::string_view reason) {
            if (state_ == State::finished) return;
            state_ = State::finished;
            client_.write_close(client_id_, sequence_, close_value(code, reason));
            close_socket();
            client_.finish_connection(client_id_, sequence_, this);
        }

        void fail_before_handshake(std::string_view message) {
            if (state_ == State::finished) return;
            state_ = State::finished;
            (void)timeout_.cancel();
            client_.write_connect_response(client_id_, sequence_, error_response(message));
            resolver_.cancel();
            close_socket();
            writes_.clear();
            client_.finish_connection(client_id_, sequence_, this);
        }

        void close_socket() noexcept {
            beast::error_code ignored;
            stream_.next_layer().lowest_layer().cancel(ignored);
            stream_.next_layer().lowest_layer().shutdown(tcp::socket::shutdown_both, ignored);
            stream_.next_layer().lowest_layer().close(ignored);
        }

        bool current() const noexcept { return client_.is_current(client_id_, sequence_, this); }

        WebSocketClientImplementation &client_;
        i64 client_id_;
        i64 sequence_;
        details::WebSocketPayloadCodec payload_codec_;
        tcp::resolver resolver_;
        asio::steady_timer timeout_;
        websocket::stream<TransportStream> stream_;
        beast::flat_buffer read_buffer_;
        websocket::response_type response_;
        ParsedUrl parsed_url_;
        HeaderValues request_headers_;
        std::deque<details::WebSocketPayload> writes_;
        std::vector<std::string> offered_protocols_;
        websocket::close_reason close_reason_;
        State state_{State::pending};
        bool write_started_{};
        bool close_started_{};
    };

    void apply_update(i64 client_id, i64 sequence,
                      std::optional<ScalarValue<Bundle<WebSocketConnectRequest>>> connect,
                      std::optional<ScalarValue<>> message,
                      std::optional<ScalarValue<Bundle<WebSocketClose>>> close,
                      std::optional<ScalarValue<Bundle<Auth>>> credentials,
                      std::chrono::steady_clock::time_point deadline) {
        if (connect) {
            const auto active = active_.find(client_id);
            if (active != active_.end() && active->second.sequence == sequence && active->second.connection) return;
            if (active != active_.end() && active->second.sequence != sequence) {
                const auto previous_sequence = active->second.sequence;
                const auto *previous_payload_type = active->second.payload_runtime_type;
                auto old_connection = std::move(active->second.connection);
                clear_bucket(client_id, previous_sequence, sequence, previous_payload_type);
                if (old_connection) old_connection->cancel();
            }

            const auto active_payload = active_.find(client_id);
            if (active_payload == active_.end() || active_payload->second.sequence != sequence ||
                active_payload->second.payload_runtime_type == nullptr) {
                throw std::logic_error{"WebSocket payload type was not selected before connection"};
            }
            auto connection = std::make_shared<Connection>(*this, client_id, sequence,
                                                          *active_payload->second.payload_runtime_type);
            active_payload->second.connection = connection;
            connection->start(std::move(*connect), std::move(credentials), deadline);
            if (message) connection->enqueue_message(std::move(*message));
            if (close) connection->close(std::move(*close));
            return;
        }

        const auto found = active_.find(client_id);
        if (found == active_.end() || found->second.sequence != sequence || !found->second.connection) return;
        if (message) found->second.connection->enqueue_message(std::move(*message));
        if (close) found->second.connection->close(std::move(*close));
    }

    void fail_update(i64 client_id, i64 sequence, std::exception_ptr failure) noexcept {
        record_failure(failure);
        const auto found = active_.find(client_id);
        if (found == active_.end() || found->second.sequence != sequence) return;
        auto connection = std::move(found->second.connection);
        found->second.connection.reset();
        clear_bucket(client_id, sequence, sequence, found->second.payload_runtime_type);
        write_connect_response(client_id, sequence, error_response("WebSocket connection failed"));
        if (connection) connection->cancel();
    }

    bool is_current(i64 client_id, i64 sequence, const Connection *connection) const noexcept {
        const auto found = active_.find(client_id);
        return found != active_.end() && found->second.sequence == sequence &&
               found->second.connection.get() == connection;
    }

    void finish_connection(i64 client_id, i64 sequence, const Connection *connection) noexcept {
        const auto found = active_.find(client_id);
        if (found == active_.end() || found->second.sequence != sequence ||
            found->second.connection.get() != connection) {
            return;
        }
        found->second.connection.reset();
    }

    void write_connect_response(i64 client_id, i64 sequence, ScalarValue<Bundle<HttpResponse>> response) {
        try {
            const auto accepted = output_.write(literal::TimeSeriesLiteral{
                {util::symbol{"connect_responses"},
                 {{client_id, {{sequence, response.view()}}}}}});
            if (!accepted && !stopped_.load(std::memory_order_acquire)) {
                record_failure(std::make_exception_ptr(std::runtime_error{"WebSocket client output queue is closed"}));
            }
        } catch (...) {
            record_failure(std::current_exception());
        }
    }

    void write_close(i64 client_id, i64 sequence, ScalarValue<Bundle<WebSocketClose>> close) {
        try {
            const auto accepted = output_.write(literal::TimeSeriesLiteral{
                {util::symbol{"closes"}, {{client_id, {{sequence, close.view()}}}}}});
            if (!accepted && !stopped_.load(std::memory_order_acquire)) {
                record_failure(std::make_exception_ptr(std::runtime_error{"WebSocket client output queue is closed"}));
            }
        } catch (...) {
            record_failure(std::current_exception());
        }
    }

    void write_message(i64 client_id, i64 sequence, ScalarValue<> message) {
        const auto queue = message_queues_.find(&message.type());
        if (queue == message_queues_.end()) {
            record_failure(std::make_exception_ptr(std::logic_error{"WebSocket message queue is not attached"}));
            return;
        }
        try {
            const auto accepted = queue->second.queue.write(literal::TimeSeriesLiteral{
                {client_id, {{sequence, literal::ScalarLiteral(message)}}}});
            if (!accepted && !stopped_.load(std::memory_order_acquire)) {
                record_failure(std::make_exception_ptr(std::runtime_error{"WebSocket message queue is closed"}));
            }
        } catch (...) {
            record_failure(std::current_exception());
        }
    }

    void publish_current_sequence(i64 client_id, i64 sequence,
                                  const ScalarRuntimeType *payload_runtime_type) noexcept {
        try {
            const auto messages = message_queues_.find(&payload_runtime_type->type());
            if (messages == message_queues_.end()) {
                record_failure(std::make_exception_ptr(std::logic_error{"WebSocket message queue is not attached"}));
                return;
            }
            const auto accepted = output_.write(literal::TimeSeriesLiteral{
                {util::symbol{"current_sequences"},
                 {{messages->second.payload_key, {{client_id, sequence}}}}}});
            if (!accepted && !stopped_.load(std::memory_order_acquire)) {
                record_failure(std::make_exception_ptr(std::runtime_error{"WebSocket client output queue is closed"}));
            }
        } catch (...) {
            record_failure(std::current_exception());
        }
    }

    void clear_bucket(i64 client_id, i64 sequence, std::optional<i64> next_sequence,
                      const ScalarRuntimeType *payload_runtime_type) noexcept {
        try {
            auto messages = message_queues_.end();
            if (payload_runtime_type != nullptr) {
                messages = message_queues_.find(&payload_runtime_type->type());
            }

            if (messages != message_queues_.end()) {
                if (!next_sequence) {
                    (void)messages->second.queue.write(literal::TimeSeriesLiteral{{client_id, literal::REMOVE}});
                    (void)output_.write(literal::TimeSeriesLiteral{
                        {util::symbol{"current_sequences"},
                         {{messages->second.payload_key, {{client_id, literal::REMOVE}}}}},
                        {util::symbol{"connect_responses"}, {{client_id, literal::REMOVE}}},
                        {util::symbol{"closes"}, {{client_id, literal::REMOVE}}}});
                } else {
                    (void)messages->second.queue.write(
                        literal::TimeSeriesLiteral{{client_id, {{sequence, literal::REMOVE}}}});
                    (void)output_.write(literal::TimeSeriesLiteral{
                        {util::symbol{"current_sequences"},
                         {{messages->second.payload_key, {{client_id, *next_sequence}}}}},
                        {util::symbol{"connect_responses"}, {{client_id, {{sequence, literal::REMOVE}}}}},
                        {util::symbol{"closes"}, {{client_id, {{sequence, literal::REMOVE}}}}}});
                }
            } else if (!next_sequence) {
                (void)output_.write(literal::TimeSeriesLiteral{
                    {util::symbol{"connect_responses"}, {{client_id, literal::REMOVE}}},
                    {util::symbol{"closes"}, {{client_id, literal::REMOVE}}}});
            } else {
                (void)output_.write(literal::TimeSeriesLiteral{
                    {util::symbol{"connect_responses"}, {{client_id, {{sequence, literal::REMOVE}}}}},
                    {util::symbol{"closes"}, {{client_id, {{sequence, literal::REMOVE}}}}}});
            }
        } catch (...) {
            record_failure(std::current_exception());
        }
    }

    void record_failure(std::exception_ptr failure) noexcept {
        details::log_runtime_failure("WebSocket client runtime failure", failure);
    }

    WebSocketClientOptions options_;
    Queue output_;
    std::unordered_map<const ScalarType *, WebSocketClientMessageQueue> message_queues_;
    asio::io_context io_{1};
    ssl::context ssl_context_{ssl::context::tls_client};
    asio::executor_work_guard<asio::io_context::executor_type> work_;
    std::jthread thread_;
    struct ActiveConnection {
        i64 sequence;
        std::shared_ptr<Connection> connection;
        const ScalarRuntimeType *payload_runtime_type{};
    };
    std::unordered_map<i64, ActiveConnection> active_;
    std::atomic<bool> stopped_{};
    bool started_{};
};

WebSocketClientRuntime::WebSocketClientRuntime(WebSocketClientOptions options, Queue output)
    : implementation_{std::make_unique<WebSocketClientImplementation>(std::move(options), std::move(output))} {}

WebSocketClientRuntime::~WebSocketClientRuntime() = default;

i64 WebSocketClientRuntime::next_connection_sequence() {
    if (next_sequence_ == std::numeric_limits<i64>::max()) {
        throw std::overflow_error{"WebSocket connection sequence exhausted"};
    }
    return ++next_sequence_;
}

void WebSocketClientRuntime::attach_message_queue(Queue messages,
                                                  const ScalarRuntimeType &payload_runtime_type) {
    implementation_->attach_message_queue(std::move(messages), payload_runtime_type);
}

void WebSocketClientRuntime::update(i64 client_id, i64 sequence,
                                    std::optional<ScalarValue<Bundle<WebSocketConnectRequest>>> connect,
                                    std::optional<ScalarValue<>> message,
                                    std::optional<ScalarValue<Bundle<WebSocketClose>>> close,
                                    std::optional<ScalarValue<Bundle<Auth>>> credentials,
                                    std::chrono::steady_clock::time_point deadline) {
    implementation_->update(client_id, sequence, std::move(connect), std::move(message), std::move(close),
                            std::move(credentials), deadline);
}

void WebSocketClientRuntime::begin_connect(i64 client_id, i64 sequence,
                                          const ScalarRuntimeType &payload_runtime_type) {
    implementation_->begin_connect(client_id, sequence, payload_runtime_type);
}

void WebSocketClientRuntime::fail(i64 client_id, i64 sequence, std::string_view message) noexcept {
    implementation_->fail(client_id, sequence, message);
}

void WebSocketClientRuntime::cancel(i64 client_id, i64 sequence) noexcept {
    implementation_->cancel(client_id, sequence);
}

} // namespace hg::web
