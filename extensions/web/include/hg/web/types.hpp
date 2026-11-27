#pragma once

#include <hg/scalar/bytes.hpp>
#include <hg/scalar/bundle/type.hpp>
#include <hg/scalar/list/type.hpp>
#include <hg/scalar/string.hpp>
#include <hg/scalar/tuple/type.hpp>
#include <hg/schema/reflection.hpp>
#include <hg/time_series/time_series_type.hpp>
#include <hg/type/scalar_variable.hpp>

namespace hg::web {

using WEBSOCKET_PAYLOAD = ScalarVariable<"WEBSOCKET_PAYLOAD", string, bytes, List<buffer>>;

template <template <typename, auto...> typename Field> struct HttpPeer {
    Field<string> address;
    Field<i64> port;
};

template <template <typename, auto...> typename Field> struct HttpServerEndpoint {
    Field<string> host;
    Field<i64> port;
    Field<bool> tls;
};

template <template <typename, auto...> typename Field> struct HttpServerRequest {
    Field<string> method;
    Field<string> target;
    Field<string> path;
    Field<List<Tuple<string, string>>> query;
    Field<List<Tuple<string, string>>> headers;
    Field<bytes> body;
    Field<Bundle<HttpPeer>> peer;
};

template <template <typename, auto...> typename Field> struct HttpClientRequest {
    Field<string> method;
    Field<string> url;
    Field<List<Tuple<string, string>>> headers;
    Field<bytes> body;
};

template <template <typename, auto...> typename Field> struct WebSocketConnectRequest {
    Field<string> url;
    Field<List<Tuple<string, string>>> headers;
};

template <template <typename, auto...> typename Field> struct HttpResponse {
    Field<i64> status;
    Field<List<Tuple<string, string>>> headers;
    Field<bytes> body;
};

template <template <typename, auto...> typename Field> struct Auth {};

template <template <typename, auto...> typename Field> struct AnonymousAuth : schema_extends<Auth, Field> {};

template <template <typename, auto...> typename Field> struct BasicAuth : schema_extends<Auth, Field> {
    Field<string> username;
    Field<string> password;
};

template <template <typename, auto...> typename Field> struct DigestAuth : schema_extends<Auth, Field> {
    Field<string> username;
    Field<string> password;
};

template <template <typename, auto...> typename Field> struct NegotiateAuth : schema_extends<Auth, Field> {};

template <template <typename, auto...> typename Field> struct NtlmAuth : schema_extends<Auth, Field> {
    Field<string> username;
    Field<string> password;
};

template <template <typename, auto...> typename Field> struct BearerAuth : schema_extends<Auth, Field> {
    Field<string> token;
};

template <template <typename, auto...> typename Field> struct HeaderAuth : schema_extends<Auth, Field> {
    Field<List<Tuple<string, string>>> headers;
};

template <template <typename, auto...> typename Field> struct WebSocketClose {
    Field<i64> code;
    Field<string> reason;
};

template <template <typename, auto...> typename Field, typename PAYLOAD> struct WebSocketServerRequestSchema {
    Field<TS<Bundle<HttpServerRequest>>> connect_request;
    Field<TS<List<PAYLOAD>>> messages;
};

template <typename PAYLOAD> struct WebSocketServerRequest {
    template <template <typename, auto...> typename Field>
    using schema = WebSocketServerRequestSchema<Field, PAYLOAD>;
};

template <template <typename, auto...> typename Field, typename PAYLOAD> struct WebSocketClientRequestSchema {
    Field<TS<Bundle<WebSocketConnectRequest>>> connect_request;
    Field<TS<PAYLOAD>> message;
    Field<TS<Bundle<WebSocketClose>>> close;
};

template <typename PAYLOAD> struct WebSocketClientRequest {
    template <template <typename, auto...> typename Field>
    using schema = WebSocketClientRequestSchema<Field, PAYLOAD>;
};

template <template <typename, auto...> typename Field, typename PAYLOAD> struct WebSocketClientReplySchema {
    Field<TS<Bundle<HttpResponse>>> connect_response;
    Field<TS<List<PAYLOAD>>> messages;
    Field<TS<Bundle<WebSocketClose>>> close;
};

template <typename PAYLOAD> struct WebSocketClientReply {
    template <template <typename, auto...> typename Field>
    using schema = WebSocketClientReplySchema<Field, PAYLOAD>;
};

template <template <typename, auto...> typename Field, typename PAYLOAD> struct WebSocketResponseSchema {
    Field<TS<Bundle<HttpResponse>>> connect_response;
    Field<TS<PAYLOAD>> message;
    Field<TS<Bundle<WebSocketClose>>> close;
};

template <typename PAYLOAD> struct WebSocketResponse {
    template <template <typename, auto...> typename Field>
    using schema = WebSocketResponseSchema<Field, PAYLOAD>;
};

template <template <typename, auto...> typename Field>
using BinaryWebSocketClientRequest = WebSocketClientRequest<bytes>::template schema<Field>;

template <template <typename, auto...> typename Field>
using BinaryWebSocketClientReply = WebSocketClientReply<bytes>::template schema<Field>;

template <template <typename, auto...> typename Field>
using BinaryWebSocketServerRequest = WebSocketServerRequest<bytes>::template schema<Field>;

template <template <typename, auto...> typename Field>
using BinaryWebSocketResponse = WebSocketResponse<bytes>::template schema<Field>;

} // namespace hg::web
