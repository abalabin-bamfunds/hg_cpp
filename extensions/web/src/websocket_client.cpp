#include <hg/graph.hpp>
#include <hg/library.hpp>
#include <hg/library/operators.hpp>
#include <hg/map.hpp>
#include <hg/node.hpp>
#include <hg/operators.hpp>
#include <hg/queue_node.hpp>
#include <hg/scalar/opaque.hpp>
#include <hg/scalar/value.hpp>
#include <hg/time_series/time_series_runtime_type.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/web/websocket_client.hpp>

#include "websocket_client_output.hpp"
#include "websocket_client_source_replies.hpp"
#include "websocket_client_runtime.hpp"
#include "websocket_client_update_sink.hpp"
#include "runtime_logging.hpp"

#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

namespace hg::web {
namespace {

using namespace hg::literals;

} // namespace

const service<WEBSOCKET_PAYLOAD,
              auto(TSB<WebSocketClientRequest<WEBSOCKET_PAYLOAD>::template schema>) ->
                  TSB<WebSocketClientReply<WEBSOCKET_PAYLOAD>::template schema>>
    websocket_client{"websocket_client", {"request"}};

namespace {

struct WebSocketClientSource {
    Scalar<Opaque<WebSocketClientOptions>> options;
    State<WebSocketClientRuntime *> runtime_state;
    Out<TSB<details::WebSocketClientOutput>> output;

    static constexpr bool deduplicate_wiring = false;

    void start(Queue output_queue) const {
        auto runtime = std::make_unique<WebSocketClientRuntime>(options.value(), std::move(output_queue));
        output->runtime.set(runtime.get());
        *runtime_state = runtime.release();
    }

    void stop() const noexcept { delete std::exchange(*runtime_state, nullptr); }
    void finalize() const noexcept { delete std::exchange(*runtime_state, nullptr); }
};

const auto websocket_client_source = node<WebSocketClientSource>();
} // namespace

std::shared_ptr<const WiringTemplate> websocket_client_impl(WebSocketClientOptions options) {
    auto implementation = graph(
        "name"_n = "websocket_client_impl",
        [options = std::move(options)](const WiringArguments &arguments,
            wp<TSD<service_client_id_t,
                   TSB<WebSocketClientRequest<WEBSOCKET_PAYLOAD>::template schema>>, "request"_n> requests)
            -> wp<TSD<service_client_id_t, TSB<WebSocketClientReply<WEBSOCKET_PAYLOAD>::template schema>>> {
            const auto source = details::wire_websocket_client_source_replies(arguments.type_map(), options);

            const auto request_sink = graph(
                "name"_n = "websocket_client_request_sink",
                [options](wp<TS<service_client_id_t>, "key"_n> client_id,
                   wp<TSB<WebSocketClientRequest<WEBSOCKET_PAYLOAD>::template schema>, "request"_n> request,
                   wp<TS<Opaque<WebSocketClientRuntime *>>, "runtime"_n> runtime) {
                    const auto connect = request->connect_request;
                    details::websocket_client_update_sink(
                        client_id, connect, request->message, request->close, connect,
                        operators::nothing[type<TS<string>>](), runtime,
                        operators::nothing[type<TS<Bundle<Auth>>>](), options);
                });

            map(request_sink, requests, source->runtime);
            return wp<TSD<service_client_id_t, TSB<WebSocketClientReply<WEBSOCKET_PAYLOAD>::template schema>>>{
                source->replies};
        });
    return std::make_shared<decltype(implementation)>(std::move(implementation));
}

wp<TSB<details::WebSocketClientSourceReplies<WEBSOCKET_PAYLOAD>::template schema>>
details::wire_websocket_client_source_replies(
    const TypeMap &type_map,
    WebSocketClientOptions options) {
    const auto source = details::wire_websocket_client_source(std::move(options));
    const auto messages = details::websocket_client_messages<WEBSOCKET_PAYLOAD>(type_map, source->runtime);
    return details::wire_websocket_client_replies<WEBSOCKET_PAYLOAD>(source, messages);
}

wp<TSB<details::WebSocketClientOutput>>
details::wire_websocket_client_source(WebSocketClientOptions options) {
    return websocket_client_source(std::move(options));
}

} // namespace hg::web
