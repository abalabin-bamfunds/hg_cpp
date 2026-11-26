# HTTP extension

`hg_web` connects HTTP clients and servers to graphs. Transport threads submit
incoming requests and completed client responses through engine queues.

Enable the extension with `HG_BUILD_WEB=ON`. Enable `HG_BUILD_PYTHON=ON` to build
the Python package. Boost.Asio and Boost.Beast provide the server transport;
Boost.URL parses request targets, and Boost.Interprocess maps static files.
OpenSSL provides TLS, and libcurl provides the
HTTP client transport.
These dependencies are private to the extension.

## Server

```python
import hgraph
from hg_web import HttpServerRequest, HttpResponse, http_handler, http_server, register_http_server

@hgraph.compute_node
def echo_response(request: hgraph.TS[HttpServerRequest]) -> hgraph.TS[HttpResponse]:
    return HttpResponse(status=200, body=request.value.body)

@hgraph.graph
def echo(request: hgraph.TS[HttpServerRequest]) -> hgraph.TS[HttpResponse]:
    return echo_response(request)

@hgraph.graph
def application() -> None:
    http_handler("/echo", echo)()
    http_server()

catalogue = hgraph.ServiceCatalogue()
register_http_server(catalogue, host="127.0.0.1", port=8080)
hgraph.run_graph(application, catalogue=catalogue, engine=hgraph.EvaluationEngine.realtime)
```

`register_http_server` installs the server implementation in a service
catalogue. `http_server()` returns `TS[int]` containing the bound port after the
listener is ready. Use `port=0` to let the operating system assign a port. Each
implementation owns one server with separate runtime state for each graph run.
Runtime failures are logged and terminate the affected request or connection;
the listener continues serving other entries. A duplicate route registration
is logged and rejected, leaving the existing route active. Bind and listen
failures prevent startup and propagate to the graph.

Set `certificate_chain_file` and `private_key_file` together to enable HTTPS.
Both files use PEM encoding, and the certificate file may contain the full chain.
The listener requires TLS 1.2 or later.

`http_handler(path, graph)` creates a callable handler. Invoke it wherever the
route should be wired. The graph's first input receives the request. Remaining
inputs are ambient graph arguments supplied to the handler call. A single-request
handler returns a result keyed by request ID; use `map()` to project additional
outputs from those per-request results. The handler output is the response, or a
bundle containing a `response` field and any additional outputs. A dictionary
handler can accept all active requests and return response values keyed by the
same request IDs.
Routes match the request path exactly. Each route receives only its own
requests. An unmatched path returns HTTP 404.

The request graph can use either signature:

```python
TS[HttpServerRequest] -> TS[HttpResponse]
TSD[int, TS[HttpServerRequest]] -> TSD[int, TS[HttpResponse]]
```

The first form uses `map()` to create one graph instance per request. The second
form receives all active requests for its route. Its response keys must match
the request keys. The first response completes a request. Completion,
disconnection, route removal, or timeout removes the request. Responses for
removed requests are ignored.

`HttpServerRequest` contains `method`, `target`, `path`, `query`, `headers`,
`body`, and `peer`. `peer` contains the remote `address` and `port`.
`target` retains the raw request target. `path` is percent-decoded; query names
and values are percent-decoded and convert `+` to a space. Headers and query
parameters preserve duplicate names and their order. `HttpResponse` contains
`status`, `headers`, and `body`. Python's `HttpResponse()` defaults to status 200
with empty headers and body. Bodies use native bytes; Python receives
read-only memoryviews that retain their storage. Use `bytes(view)` when an API
requires Python's built-in `bytes` type.

The transport controls response framing. Application responses use status codes
200–599 and cannot set `Connection` or `Transfer-Encoding`. A supplied
`Content-Length` must match the body length. HEAD, 204, 205, and 304 responses
omit the body. For HEAD and 304, the body supplies the representation length.

Network operations run on the transport thread. Graph stop closes the listener
and connections and joins that thread. The initial transport supports
HTTP/1.1 and keep-alive, with one active request per connection.
HTTP/1.1 requests require one valid `Host` header.
Request bodies are limited to 8 MiB. Request reads, handler responses, and
response writes each time out after 30 seconds.

## Native HTTP handlers

Native applications can register small HTTP services without a graph handler:

```cpp
server.serve_http("/api/status", [](hg::web::NativeHttpRequest request) {
    return hg::web::NativeHttpResponse{.headers = {{"Content-Type", "text/plain"}}, .body = "ready"};
});
```

`BinaryWebSocketServer::serve_http(prefix, handler)` registers a decoded absolute
prefix before `start()`. Matching respects path components; the longest native
prefix wins. Exact graph HTTP routes take precedence over native handlers, which
take precedence over static files. WebSocket upgrades use their existing routes.

`NativeHttpRequest` owns method, original target, decoded path and query pairs,
ordered headers, body and peer metadata. Header values use UTF-8.
`NativeHttpResponse` owns status, headers and body and uses the graph HTTP
response framing and validation rules.

Handlers execute serially on one owned worker. The server admits at most 64
queued or executing requests and 16 MiB of owning request data. Overload returns
503; handler exceptions return 500. Disconnects and response deadlines discard
late completions. Destruction joins executing handlers. A handler must not
destroy its server or wait for another handler on the same worker.

## Static files

Native applications can serve browser pages and a binary WebSocket route on
one port. Register page and asset directories before `server.start()`:

```cpp
server.serve_files("/", "/path/to/pages");
server.serve_files("/assets", "/path/to/node_modules");
server.start();
```

`BinaryWebSocketServer::serve_files(prefix, directory)` mounts a directory on
the native WebSocket server's HTTP/TLS listener. Registration requires an existing
directory and a decoded absolute URL prefix without dot or empty components. A trailing slash is accepted. Duplicate
prefixes and registration after `start()` throw. More specific prefixes take
precedence; matching respects complete path components. Exact graph HTTP
routes and native HTTP handlers retain precedence, and WebSocket upgrades use
their existing routes.

Static routes accept GET and HEAD. Directory requests serve `index.html` and
never list entries. Missing files and non-regular files return 404. Parent
traversal, symlinks outside the canonical root and permission failures return 403;
decoded NUL,
backslash and colon characters return 400. Unsupported methods return 405
with `Allow: GET, HEAD`. Mount external asset directories explicitly; an
outside-root `node_modules` symlink is rejected.

GET maps each nonempty file read-only with Boost.Interprocess and writes directly
from the mapping in asynchronous blocks of at most 256 KiB. One block per
response is outstanding. The write callback retains the mapping through
completion, cancellation and disconnect. HEAD and empty files need no mapped
region. Content-Length frames each response; blocks do not use HTTP chunked
transfer encoding. The operating system can share cached file pages across
requests; the server keeps no mapping cache and allocates no file-sized body
buffer. TLS uses the same bounded write path.

Assets must remain immutable during transfers. Do not modify or truncate a
mapped file in place. Replace its directory entry atomically when updating
assets; existing mappings retain the previous file. Filesystem lookup and
mapping setup run on the listener thread and suit immutable local assets.
HTML responses use `Cache-Control: no-cache`. Content types cover HTML,
JavaScript modules, CSS, Wasm, JSON, SVG, PNG, icons and common font formats;
other extensions use `application/octet-stream`.

## WebSocket server

WebSocket server and client APIs are available in C++ and Python. The public API is
documented in the [WebSocket guide](../../docs/user/extensions/websocket.md).

Native C++ services can own a binary route with `BinaryWebSocketServer` from
`<hg/web/binary_websocket_server.hpp>`. It uses the same HG web listener,
WebSocket session, and TLS implementation as the graph routes, with a dedicated
listener instance:

```cpp
#include <hg/web/binary_websocket_server.hpp>

#include <cstdint>
#include <string>
#include <utility>

hg::web::BinaryWebSocketCallbacks callbacks{
    .on_open = [&](std::uint64_t id) { /* register the connection */ },
    .on_message = [&](std::uint64_t id, std::string message) { /* forward owning bytes */ },
    .on_close = [&](std::uint64_t id) { /* release the connection */ },
};
auto server = hg::web::BinaryWebSocketServer{{.host = "127.0.0.1", .port = 0}, "/socket",
                                              std::move(callbacks)};
server.start();
const auto port = server.port();
```

The server accepts one native route. Its callbacks run on the listener thread
and must return promptly. A callback exception closes that connection. Incoming
messages are binary and limited by `max_incoming_message_bytes`; text messages
are closed with code 1003. `send(id, std::move(bytes))` may run on another
thread. It returns `accepted` only after reserving per-connection and server
message and byte capacity before posting the write. That capacity remains
reserved until the write completes or the connection closes. Handle
`queue_full` by closing or otherwise recovering the affected connection; the
server does not silently discard an admitted message while the connection stays
open. `close(id)` closes the transport immediately, is idempotent, and is not
constrained by message queue capacity.

The default limits allow 256 connections, 8 MiB per incoming message, 256
pending messages and 16 MiB per connection, and 4096 pending messages and 64
MiB across the server. The destructor stops the listener, closes its
connections, joins its thread, and returns after all callbacks have finished.
The default bind address is loopback. Set TLS files in `ServerOptions` when the
route needs HTTPS/WSS.

`websocket_handler(path, graph)` registers a WebSocket route on the HTTP server's
listener. HTTP and WebSocket routes can use the same path. A WebSocket handler
receives `TSB<BinaryWebSocketServerRequest>` for one connection or a
dictionary keyed by connection ID. The request contains the HTTP
`connect_request` and a time series of binary `messages`.

The handler returns `TSB<BinaryWebSocketResponse>` or a bundle with a
`response` field. `connect_response` accepts a connection with status 101 and an
empty body, or rejects it with an HTTP status from 400 through 599. Its headers
are sent with the handshake. A `Sec-WebSocket-Protocol` response header must
select one protocol offered by the client. `message` sends a binary payload;
`close` sends a close code and UTF-8 reason. Close codes must be 1000–1014
excluding 1004, 1005, and 1006, or 3000–4999. Reasons are limited to 123 UTF-8
bytes. Invalid close values are sent as close code 1011. Incoming text messages
close the connection with code 1003. Incoming message payloads are limited to
8 MiB.

An authenticated route uses the same policy service as `http_handler`:

```cpp
auto route = hg::web::websocket_handler("/socket", handler, policy);
```

The handler receives the identity as its second input. A rejected connection
receives the policy's HTTP response before the WebSocket handshake. If the
policy later rejects or invalidates the identity, the server closes the
connection with code 1008. Removing a route closes its active connections with
code 1001.

The C++ entry points are declared in `<hg/web/http_server.hpp>`:

```cpp
auto catalogue = hg::ServiceCatalogue{};
hg::web::register_http_server(catalogue, {.host = "127.0.0.1", .port = 8080});
auto echo_route = hg::web::http_handler("/echo", echo);

hg::run_graph([&] {
    (void)echo_route();
    (void)hg::web::http_server();
}, hg::GraphRunOptions{.services = &catalogue,
                       .engine = hg::EvaluationEngine::realtime});
```

C++ handlers use `TS<Bundle<HttpServerRequest>>` for one request or
`TSD<i64, TS<Bundle<HttpServerRequest>>>` for all route requests. A single-request
handler returns `TS<Bundle<HttpResponse>>` or a bundle with a `response` field
and additional outputs. Its mapped result is `TSD<i64, REF<HANDLER_OUTPUT>>`.
A dictionary handler returns `TSD<i64, TS<Bundle<HttpResponse>>>` or a bundle
with a `response` field containing that dictionary and additional outputs. Link
the optional `hg::web` target. Keep each returned C++ route callable alive through
graph compilation and execution. The callable owns its handler definition.

## Server authentication

`http_handler(path, graph, policy=policy_service)` selects an ordinary service
that authorizes each request. Register policy implementations in the service
catalogue alongside the server implementation:

```python
from hg_web import AuthDecision

@hgraph.schema
class User:
    name: str

@hgraph.service
def orders_access(request: hgraph.TS[HttpServerRequest]) -> hgraph.TS[AuthDecision[User]]:
    ...

@hgraph.graph
def orders(request: hgraph.TS[HttpServerRequest], identity: hgraph.TS[User],
           prices: hgraph.TSD[str, hgraph.TS[float]]) -> hgraph.TS[HttpResponse]:
    return order_response(request, identity, prices)

orders_route = http_handler("/orders", orders, policy=orders_access)

@hgraph.graph
def application(prices: hgraph.TSD[str, hgraph.TS[float]]) -> None:
    orders_route(prices)

catalogue.register_impl(orders_access, orders_access_impl)
```

The application supplies `order_response` and `orders_access_impl`. Different
routes can select different policy services. Their implementations can share
authentication services and can be replaced through the catalogue for tests.
A missing implementation fails during graph wiring.

A policy returns `AuthDecision[User].accept(user)` or
`AuthDecision[User].reject(HttpResponse(...))`. A decision contains exactly one
of `identity` and `rejection`. A rejection can be any valid HTTP response,
including a redirect or a 401 response with `WWW-Authenticate` headers.

While the decision is pending, no per-request handler graph starts. Acceptance
starts the handler with the request and typed identity as its first two inputs.
The handler call exposes only its remaining ambient arguments and preserves its
additional outputs. Rejection sends the policy response without starting that
request's handler graph.

A protected dictionary handler takes request and identity dictionaries as its
first two inputs. Both contain only accepted request IDs. The dictionary handler
retains its lifecycle for the complete route. Rejection responses go directly to
the HTTP service; they do not produce handler-specific additional outputs.

The C++ decision type is `hg::web::AuthDecision<IDENTITY>` from
`<hg/web/auth.hpp>`. Use `hg::web::auth::accept<IDENTITY>(identity)` and
`hg::web::auth::reject<IDENTITY>(response)` to construct decisions; both
factories also accept an allocator as their first argument.
Pass the policy service as the third argument to C++ `http_handler` and keep the
service declaration alive through handler wiring. The handler uses that original
declaration's catalogue identity.

## HTTP client

`http_client` is a request/reply service. Register its transport implementation
in the graph's service catalogue:

```python
import hgraph
from hg_web import HttpClientRequest, HttpResponse, http_client, http_client_impl

@hgraph.compute_node
def show_response(response: hgraph.TS[HttpResponse]) -> None:
    print(response.value.status, bytes(response.value.body))

@hgraph.graph
def application() -> None:
    request = hgraph.operators.const_(HttpClientRequest("http://127.0.0.1:8080/echo"))
    show_response(http_client(request))

catalogue = hgraph.ServiceCatalogue()
catalogue.register_impl(http_client, http_client_impl())
hgraph.run_graph(application, catalogue=catalogue,
             engine=hgraph.EvaluationEngine.realtime)
```

`HttpClientRequest` contains `method`, `url`, `headers`, and `body`. Its Python
constructor requires `url` and defaults to method `GET`, empty headers, and an
empty body. Headers preserve duplicate names and order. Bodies use the same
native bytes representation as server requests and responses.

The transport controls request routing and framing. Requests cannot supply
`Host`, `Connection`, `Content-Length`, `Transfer-Encoding`, `Upgrade`,
`Trailer`, `TE`, `Keep-Alive`, `Proxy-Connection`, or `Expect` headers. Header
values must be Latin-1 text without line breaks. URLs must use `http` or `https`
and cannot contain credentials or fragments.

Every valid request tick starts a request. Responses tick in completion order
under the originating service client ID. A client can have several outstanding
requests. Graph code creates separate service clients when it needs a separate
response time series for each request. Removing a client cancels its outstanding
requests. Completions queued before cancellation cleanup remain ordered before
the reply removal. Graph stop cancels transport work and joins the transport
thread.

HTTP error statuses, including 401 and 500, are ordinary responses. A local
transport failure produces `HttpResponse(status=599)` with an error message in
the body. This includes DNS, connection, timeout, and protocol failures.
599 is a nonstandard status; an actual server response with that status has the
same representation.
Runtime failures are logged. A libcurl multi-engine failure returns 599 for
each active request, replaces the engine, and does not replay requests.

`http_client_impl(timeout=timedelta(seconds=30),
max_response_body_size=8 * 1024 * 1024, ca_file=None)` configures each implementation. The
timeout has millisecond resolution and must be at least one millisecond. It
bounds the transfer. Bounding DNS resolution also requires a libcurl
build with asynchronous DNS support. The response body limit defaults to
8 MiB. The client uses libcurl multi for concurrent
HTTP/1.1 requests, connection reuse, and DNS caching. HTTPS verifies the server
certificate and hostname. By default it uses system CA trust. `ca_file` selects
the only trusted CA file. Redirect following is disabled. The adaptor adds no
retry policy.

The C++ entry points are declared in `<hg/web/http_client.hpp>`:

```cpp
auto catalogue = hg::ServiceCatalogue{};
catalogue.register_impl(hg::web::http_client, hg::web::http_client_impl(), {});
```

The client signature is `TS<Bundle<HttpClientRequest>> ->
TS<Bundle<HttpResponse>>`. Pass `HttpClientOptions` to `http_client_impl()` to
configure the timeout, response body limit, and optional `ca_file`. One implementation owns one
transport thread shared by its service clients, with separate runtime state
for each graph run.

## Client authentication

Client authentication values use the `Auth` schema hierarchy. `AnonymousAuth`
is empty. `BasicAuth`, `DigestAuth`, and `NtlmAuth` contain `username` and
`password`; `NegotiateAuth` is empty and uses the platform's default
credentials. `BearerAuth` contains `token`; `HeaderAuth` contains ordered
`headers`. Python exports constructors with these field names, and a `TS[Auth]`
input preserves the concrete derived class.

HTTP handles all seven derived schemas. WebSocket handles `AnonymousAuth`,
`BasicAuth`, `BearerAuth`, and `HeaderAuth`; other schemas return status 599
before the handshake. HTTP Negotiate requires a libcurl build with GSSAPI or
Windows SSPI support. It uses the current user's credentials; obtaining and
renewing Kerberos tickets remains the application's responsibility.

`register_client_transports(catalogue, scope)` installs clients with a shared
authentication scope: HTTP and WebSocket in C++ and Python. Existing service
calls keep their signatures. Use this installation instead of installing their
standalone implementations in that catalogue.
The C++ registration functions are declared in `<hg/web/client_auth.hpp>`.

Call `register_client_auth(scope, origin, credential_graph, ambient...)` anywhere
in graph code. The credential graph receives the normalized origin as its first
input and the supplied ambient arguments after it. It returns `TS[Auth]` or a
supported derived schema. One graph instance serves each demanded origin,
shared by clients using that origin. Registrations can use different credential
graphs and ambient inputs without collecting them at transport installation.

A credential graph can call `http_client` to retrieve tokens. That request must
be independently authenticatable; it cannot require the token being obtained.

Exact origins accept `http`, `https`, `ws`, and `wss`. Normalization lowercases
the scheme and host and removes the default port. An absent path and `/` both
identify the origin; other paths, query strings, fragments, and user information
are rejected. Scheme distinctions remain: `http://example.com` and
`ws://example.com` are different origins. `ClientAuthRegex{pattern}` in C++
selects a full-origin ECMAScript regular expression. Invalid registrations fail
while wiring.

An exact registration takes precedence over regex registrations. Multiple
matching registrations at the winning precedence produce a local 599 response.
An unmatched origin uses anonymous access. A matched origin with invalid
credentials waits for a valid value within the request's timeout. The timeout
includes credential waiting and transport command queue delay. While a client
waits, a new HTTP request replaces its pending request and starts a new timeout.
Only the latest pending request is submitted when credentials become available.
Client removal cancels its pending request and releases its origin demand.

A WebSocket connect tick replaces the previous connection immediately and
discards messages buffered for that connection. Messages for the new connection
wait with its credentials. A close request cancels that wait and discards its
buffered messages. The handshake timeout includes credential waiting and
transport command queue delay. Credential changes after connection submission
do not reconnect it or pause messages on the established connection.

## WebSocket client

`websocket_client` connects to a binary `ws://` or `wss://` endpoint. Its request is
`TSB<BinaryWebSocketClientRequest>` with a `connect_request` containing a URL
and ordered handshake headers, a `message` containing bytes, and a `close`
request. Each connect tick starts a new connection for that service client.
The graph submits request updates to the transport thread during the evaluation
that receives them.
Message ticks send complete binary messages. For an open connection, a message
and close request in one update sends the message before the close frame. A
close request during the handshake cancels the attempt and discards any message
from that update. A connect tick replaces the previous connection immediately;
messages buffered while its credentials were pending are discarded. Credential
changes after the graph submits the handshake do not pause messages or reconnect
the established connection.

The reply is `TSB<BinaryWebSocketClientReply>`. `connect_response` contains the
handshake status, headers, and body. A successful handshake reports status 101
and includes the selected subprotocol header when the server returns one.
`messages` contains received binary messages in arrival order. `close` reports
the observed close code and reason. A transport failure before the handshake
returns status 599; an abnormal closure after admission reports code 1006.

The C++ entry points are declared in `<hg/web/websocket_client.hpp>`:

```cpp
auto catalogue = hg::ServiceCatalogue{};
catalogue.register_impl(hg::web::websocket_client, hg::web::websocket_client_impl(), {});
```

`WebSocketClientOptions` configures the timeout for resolve, connect, and
handshake, the maximum received message size, and an optional `ca_file`. By
default, Python WSS clients use certifi's CA bundle and C++ WSS clients use OpenSSL's
configured CA paths. When set, `ca_file` is the only trusted CA file. WSS verifies
the server certificate and hostname. The client supports binary messages and one
active connection per service client.
