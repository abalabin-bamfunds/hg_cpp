#pragma once

#include <hg/graph/wiring_argument.hpp>
#include <hg/graph/wiring_template.hpp>
#include <hg/service.hpp>
#include <hg/service_catalogue.hpp>
#include <hg/time_series/tsb/tsb_type.hpp>
#include <hg/time_series/tsd/tsd_type.hpp>
#include <hg/web/export.hpp>
#include <hg/web/auth.hpp>
#include <hg/web/types.hpp>

#include <concepts>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace hg::web {

struct ServerTlsOptions {
    std::string certificate_chain_file;
    std::string private_key_file;
};

struct StaticDirectory {
    std::string route_prefix;
    std::filesystem::path directory;
};

struct ServerOptions {
    std::string host{"127.0.0.1"};
    std::uint16_t port{};
    std::optional<ServerTlsOptions> tls;
    std::vector<StaticDirectory> static_directories;
};

extern HG_WEB_EXPORT const service<auto(TS<string, TimeSeriesGuarantee::final>,
                                       TSD<i64, TS<Bundle<HttpResponse>>>) ->
                                       TSD<i64, TS<Bundle<HttpServerRequest>>>> http_handler_service;
extern HG_WEB_EXPORT const service<
    WEBSOCKET_PAYLOAD,
    auto(TS<string, TimeSeriesGuarantee::final>,
         TSD<i64, TSB<WebSocketResponse<WEBSOCKET_PAYLOAD>::template schema>>) ->
        TSD<i64, TSB<WebSocketServerRequest<WEBSOCKET_PAYLOAD>::template schema>>>
    websocket_handler_service;
extern HG_WEB_EXPORT const reference_service<auto() -> TS<i64>> http_server_port_service;
extern HG_WEB_EXPORT const reference_service<auto() -> TSB<HttpServerEndpoint>> http_server_endpoint_service;

// Register one shared HTTP/1.1 and WebSocket listener in a graph's service catalogue.
HG_WEB_EXPORT void register_http_server(ServiceCatalogue &catalogue, ServerOptions options = {});

// Return the bound port after the listener has installed its initial handler routes.
HG_WEB_EXPORT wp<TS<i64>> http_server();

// Return the bound listener address after its routes are installed.
HG_WEB_EXPORT wp<TSB<HttpServerEndpoint>> http_server_endpoint();

// Build a URL from the bound listener endpoint. A wildcard bind requires an explicit host.
HG_WEB_EXPORT wp<TS<string>> http_server_url(std::string_view path = "/");
HG_WEB_EXPORT wp<TS<string>> http_server_url(std::string_view path, wp<TS<string>> host);
HG_WEB_EXPORT wp<TS<string>> http_server_url(std::string_view path, std::string_view host);
HG_WEB_EXPORT wp<TS<string>> websocket_server_url(std::string_view path = "/");
HG_WEB_EXPORT wp<TS<string>> websocket_server_url(std::string_view path, wp<TS<string>> host);
HG_WEB_EXPORT wp<TS<string>> websocket_server_url(std::string_view path, std::string_view host);

namespace details {

HG_WEB_EXPORT void validate_http_handler(std::string_view path, const WiringTemplate &handler,
                                       const Service *policy);
HG_WEB_EXPORT wp<> wire_http_handler(std::string_view path, const WiringTemplate &handler,
                                   const Service *policy, std::span<const WiringArgument> arguments);
HG_WEB_EXPORT void validate_websocket_handler(std::string_view path, const WiringTemplate &handler,
                                              const Service *policy);
HG_WEB_EXPORT wp<> wire_websocket_handler(std::string_view path, const WiringTemplate &handler, const Service *policy,
                                          std::span<const WiringArgument> arguments);

template <typename Handler>
    requires std::derived_from<std::remove_cvref_t<Handler>, WiringTemplate>
auto make_http_handler(std::string path, Handler &&handler, const Service *policy) {
    validate_http_handler(path, handler, policy);

    return [path = std::move(path), handler = std::forward<Handler>(handler), policy](auto &&...arguments) -> wp<> {
        const auto wiring_arguments = hg::details::make_wiring_arguments(
            std::forward<decltype(arguments)>(arguments)...);
        return wire_http_handler(path, handler, policy, wiring_arguments);
    };
}

template <typename Handler>
    requires std::derived_from<std::remove_cvref_t<Handler>, WiringTemplate>
auto make_websocket_handler(std::string path, Handler &&handler, const Service *policy) {
    validate_websocket_handler(path, handler, policy);

    return [path = std::move(path), handler = std::forward<Handler>(handler), policy](auto &&...arguments) -> wp<> {
        const auto wiring_arguments = hg::details::make_wiring_arguments(
            std::forward<decltype(arguments)>(arguments)...);
        return wire_websocket_handler(path, handler, policy, wiring_arguments);
    };
}

} // namespace details

template <typename Handler>
    requires std::derived_from<std::remove_cvref_t<Handler>, WiringTemplate>
auto http_handler(std::string path, Handler &&handler) {
    return details::make_http_handler(std::move(path), std::forward<Handler>(handler), nullptr);
}

template <typename Handler>
    requires std::derived_from<std::remove_cvref_t<Handler>, WiringTemplate>
auto http_handler(std::string path, Handler &&handler, const Service &policy) {
    return details::make_http_handler(std::move(path), std::forward<Handler>(handler), &policy);
}

template <typename Handler>
    requires std::derived_from<std::remove_cvref_t<Handler>, WiringTemplate>
auto websocket_handler(std::string path, Handler &&handler) {
    return details::make_websocket_handler(std::move(path), std::forward<Handler>(handler), nullptr);
}

template <typename Handler>
    requires std::derived_from<std::remove_cvref_t<Handler>, WiringTemplate>
auto websocket_handler(std::string path, Handler &&handler, const Service &policy) {
    return details::make_websocket_handler(std::move(path), std::forward<Handler>(handler), &policy);
}

} // namespace hg::web
