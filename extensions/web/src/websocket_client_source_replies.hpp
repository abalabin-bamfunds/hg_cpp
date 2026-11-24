#pragma once

#include <hg/graph.hpp>
#include <hg/map.hpp>
#include <hg/node.hpp>
#include <hg/operators.hpp>
#include <hg/scalar/list/runtime_type.hpp>
#include <hg/scalar/list/scalar_type.hpp>
#include <hg/scalar/opaque.hpp>
#include <hg/scalar/value.hpp>
#include <hg/time_series/time_series_runtime_type.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/tsb/tsb_type.hpp>
#include <hg/time_series/tsd/tsd_runtime_type.hpp>
#include <hg/time_series/tsd/tsd_type.hpp>
#include <hg/type/time_series_dict_type.hpp>
#include <hg/type/time_series_value_type.hpp>
#include <hg/web/types.hpp>
#include <hg/web/websocket_client.hpp>

#include <string>
#include <utility>

#include "websocket_client_output.hpp"
#include "websocket_client_runtime.hpp"

namespace hg::web::details {

template <template <typename, auto...> typename Field, typename PAYLOAD>
struct WebSocketClientSourceRepliesSchema {
    Field<TS<Opaque<WebSocketClientRuntime *>>> runtime;
    Field<TSD<service_client_id_t, TSB<WebSocketClientReply<PAYLOAD>::template schema>>> replies;
};

template <typename PAYLOAD> struct WebSocketClientSourceReplies {
    template <template <typename, auto...> typename Field>
    using schema = WebSocketClientSourceRepliesSchema<Field, PAYLOAD>;
};

struct WebSocketClientMessagesSource {
    In<TS<Opaque<WebSocketClientRuntime *>>, passive> runtime;
    Out<TSD<i64, TSD<i64, TS<List<WEBSOCKET_PAYLOAD>>>>> messages;

    static constexpr bool deduplicate_wiring = false;
    static constexpr auto queue_mode = QueueMode::batch;

    void start(Queue messages_queue) const {
        const auto &clients = static_cast<const hg::details::TimeSeriesDictionaryRuntimeType &>(
            messages.runtime_type());
        const auto &connections = static_cast<const hg::details::TimeSeriesDictionaryRuntimeType &>(
            clients.item_runtime_type());
        const auto &message_series =
            static_cast<const TimeSeriesValueRuntimeType &>(connections.item_runtime_type());
        const auto &payloads =
            static_cast<const ScalarListRuntimeType &>(message_series.scalar_runtime_type());
        runtime.value()->attach_message_queue(std::move(messages_queue), payloads.item_runtime_type());
    }
};

inline const auto websocket_client_messages_source = node<WebSocketClientMessagesSource>();

template <typename PAYLOAD>
wp<TSD<i64, TSD<i64, TS<List<PAYLOAD>>>>> websocket_client_messages(
    const TypeMap &type_map, wp<TS<Opaque<WebSocketClientRuntime *>>> runtime) {
    return websocket_client_messages_source(type_map, runtime).as<TSD<i64, TSD<i64, TS<List<PAYLOAD>>>>>();
}

wp<TSB<WebSocketClientOutput>> wire_websocket_client_source(WebSocketClientOptions options);

template <typename PAYLOAD>
wp<TSB<WebSocketClientSourceReplies<PAYLOAD>::template schema>>
wire_websocket_client_replies(wp<TSB<WebSocketClientOutput>> source,
                              wp<TSD<i64, TSD<i64, TS<List<PAYLOAD>>>>> messages) {
    using namespace hg::literals;

    const auto replies = graph(
        "name"_n = "websocket_client_replies",
        [](wp<TS<service_client_id_t>, "key"_n> client_id,
           wp<TS<i64>, "sequence"_n> sequence,
           wp<TSD<i64, TSD<i64, TS<Bundle<HttpResponse>>>>, "connect_responses"_n> connect_responses,
           wp<TSD<i64, TSD<i64, TS<List<PAYLOAD>>>>, "messages"_n> messages,
           wp<TSD<i64, TSD<i64, TS<Bundle<WebSocketClose>>>>, "closes"_n> closes)
            -> wp<TSB<WebSocketClientReply<PAYLOAD>::template schema>> {
            const auto current = [&](auto dictionary) {
                const auto values = dictionary[client_id];
                return values[sequence];
            };
            return bundle<WebSocketClientReply<PAYLOAD>::template schema>(
                "connect_response"_n = current(connect_responses), "messages"_n = current(messages),
                "close"_n = current(closes));
        });

    const auto &client_messages = static_cast<const TimeSeriesDictionaryType &>(messages.type().target_type());
    const auto &connection_messages =
        static_cast<const TimeSeriesDictionaryType &>(client_messages.value_type().target_type());
    const auto &message_values =
        static_cast<const TimeSeriesValueType &>(connection_messages.value_type().target_type());
    const auto &payload_list = static_cast<const ListScalarType &>(message_values.value_type());
    const auto payload_name = payload_list.item_type().format_name();
    const auto payload_key = util::symbol{payload_name};
    const auto current_sequences = source->current_sequences[operators::const_(payload_key)];
    const auto reply_values = map(replies, current_sequences,
                                  pass_through(source->connect_responses), pass_through(messages),
                                  pass_through(source->closes));
    return bundle<WebSocketClientSourceReplies<PAYLOAD>::template schema>("runtime"_n = source->runtime,
                                                                          "replies"_n = reply_values);
}

wp<TSB<WebSocketClientSourceReplies<WEBSOCKET_PAYLOAD>::template schema>>
wire_websocket_client_source_replies(
    const TypeMap &type_map,
    WebSocketClientOptions options);

} // namespace hg::web::details
