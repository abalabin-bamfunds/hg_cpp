#pragma once

#include <hg/queue.hpp>
#include <hg/scalar/bundle/type.hpp>
#include <hg/web/http_server.hpp>

#include <memory>
#include <optional>
#include <string>

namespace hg::web {

class ServerImplementation;

struct WebSocketResponseUpdate {
    std::optional<ScalarValue<Bundle<HttpResponse>>> connect_response;
    std::optional<ScalarValue<>> message;
    std::optional<ScalarValue<Bundle<WebSocketClose>>> close;
};

class ServerRuntime {
  public:
    ServerRuntime(ServerOptions options, Queue output);
    ServerRuntime(const ServerRuntime &) = delete;
    ServerRuntime &operator=(const ServerRuntime &) = delete;
    ~ServerRuntime();

    std::string host() const;
    std::uint16_t port() const noexcept;
    bool tls() const noexcept;
    void attach_websocket_queue(Queue messages, const ScalarRuntimeType &payload_runtime_type);
    void register_http_route(service_client_id_t client_id, std::string route);
    void unregister_http_route(service_client_id_t client_id);
    void register_websocket_route(service_client_id_t client_id, std::string route, const ScalarType &payload_type);
    void unregister_websocket_route(service_client_id_t client_id);
    void start();
    void respond(service_client_id_t client_id, i64 request_id, ScalarValue<Bundle<HttpResponse>> response);
    void respond_websocket(service_client_id_t client_id, i64 connection_id, WebSocketResponseUpdate update);

  private:
    std::unique_ptr<ServerImplementation> implementation_;
};

} // namespace hg::web
