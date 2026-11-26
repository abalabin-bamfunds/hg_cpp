#pragma once

#include <hg/web/export.hpp>
#include <hg/web/http_server.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace hg::web {

class ServerImplementation;

using binary_websocket_connection_id = std::uint64_t;

struct BinaryWebSocketCallbacks {
    std::function<void(binary_websocket_connection_id)> on_open;
    std::function<void(binary_websocket_connection_id, std::string)> on_message;
    std::function<void(binary_websocket_connection_id)> on_close;
};

struct BinaryWebSocketLimits {
    std::size_t max_incoming_message_bytes{8 * 1024 * 1024};
    std::size_t max_connections{256};
    std::size_t max_pending_messages_per_connection{256};
    std::size_t max_pending_bytes_per_connection{16 * 1024 * 1024};
    std::size_t max_pending_messages{4096};
    std::size_t max_pending_bytes{64 * 1024 * 1024};
};

// Owning values used by native HTTP handlers. Paths and query parameters are URL-decoded; headers use UTF-8.
struct NativeHttpRequest {
    std::string method;
    std::string target;
    std::string path;
    std::vector<std::pair<std::string, std::string>> query;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;
    std::string peer_address;
    std::uint16_t peer_port{};
};

struct NativeHttpResponse {
    unsigned status{200};
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;
};

using NativeHttpHandler = std::function<NativeHttpResponse(NativeHttpRequest)>;

enum class BinaryWebSocketSendResult { accepted, closed, queue_full, stopped };

// Hosts one binary WebSocket route on HG web's native HTTP/TLS listener.
// WebSocket callbacks run on the listener thread and must return promptly. They may call send() or close().
// They must not destroy the server from the listener thread.
class HG_WEB_EXPORT BinaryWebSocketServer final {
  public:
    BinaryWebSocketServer(ServerOptions options, std::string route, BinaryWebSocketCallbacks callbacks,
                          BinaryWebSocketLimits limits = {});
    BinaryWebSocketServer(const BinaryWebSocketServer &) = delete;
    BinaryWebSocketServer &operator=(const BinaryWebSocketServer &) = delete;
    ~BinaryWebSocketServer();

    std::uint16_t port() const noexcept;
    void start();

    // Registers a directory on the same HTTP/TLS listener before start(). The longest matching path prefix wins.
    // Assets must remain immutable during requests. Files are mapped per GET and written in bounded async chunks.
    // GET and HEAD serve regular files, with index.html for directories. Exact graph HTTP routes take precedence.
    void serve_files(std::string route_prefix, std::filesystem::path directory);

    // Registers a component-bounded HTTP prefix before start(). The longest native prefix wins after exact graph
    // routes and before static files. Handlers run serially on one owned worker thread, with at most 64 requests
    // and 16 MiB of request data queued or executing. Overload returns 503; exceptions return 500.
    // Destruction waits for executing handlers. Handlers must not destroy the server or wait for another handler.
    void serve_http(std::string route_prefix, NativeHttpHandler handler);

    // Reserves bounded queue capacity before posting the message to the listener thread. Capacity stays reserved
    // until the write completes or the connection closes.
    [[nodiscard]] BinaryWebSocketSendResult send(binary_websocket_connection_id connection_id, std::string message);

    // Requests connection closure on the listener thread. Repeated calls for the same connection are ignored.
    void close(binary_websocket_connection_id connection_id) noexcept;

  private:
    std::unique_ptr<ServerImplementation> implementation_;
};

} // namespace hg::web
