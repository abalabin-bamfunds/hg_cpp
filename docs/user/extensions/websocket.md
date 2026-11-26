# WebSocket connections

If your application exchanges a continuing stream of messages, use WebSocket
to keep a connection open between the graph and its peer. The
[web extension](index.md#web) is included in `hg-cpp`; run the graph with the realtime
engine to wait for network events.

## Serving a connection

To accept WebSocket connections at an HTTP path, register the handling graph with
`websocket_handler(path, graph)`. Include `<hg/web/http_server.hpp>` in C++, or import
the schemas from `hg_web` in Python.

::::{tab-set}
:sync-group: language

:::{tab-item} Python
:sync: python

```python
from hgraph import TSB, TS, compute_node, graph, operators
from hg_web import (
    HttpResponse,
    WebSocketClose,
    WebSocketResponse,
    WebSocketServerRequest,
    websocket_handler,
)

@compute_node
def prefix(message: TS[bytes], topic: TS[str]) -> TS[bytes]:
    return topic.value.encode() + b":" + bytes(message.value)

@graph
def echo(request: TSB[WebSocketServerRequest[bytes]], topic: TS[str]) -> TSB[WebSocketResponse[bytes]]:
    messages = operators.emit(operators.getattr(request, "messages"))
    return operators.combine[TSB[WebSocketResponse[bytes]]](
        connect_response=operators.const_(HttpResponse(status=101)),
        message=prefix(messages, topic),
        close=operators.nothing[TS[WebSocketClose]](),
    )

route = websocket_handler("/socket", echo)
```
:::

:::{tab-item} C++
:sync: cpp

```cpp
#include <hg/library.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/web/http_server.hpp>

using namespace hg;
using namespace hg::literals;
using namespace hg::web;

auto memory = allocator{};
auto accepted = ScalarValue<Bundle<HttpResponse>>::from_literal(
    {{"status", i64{101}}, {"headers", {}}, {"body", std::span<const std::byte>{}}}, memory);

auto echo = graph([&](wp<TSB<BinaryWebSocketServerRequest>> request) {
    return bundle<BinaryWebSocketResponse>(
        "connect_response"_n = operators::const_(accepted),
        "message"_n = operators::emit(request->messages),
        "close"_n = operators::nothing[type<TS<Bundle<WebSocketClose>>>]());
});
auto route = websocket_handler("/socket", echo);
```
:::
::::

Invoke the route in the application graph. The Python example passes its ambient
input with `route("topic")`; the C++ example has no ambient inputs. Register the
listener with `register_http_server(catalogue)`, as in the
[HTTP server](web.md#serving-a-request). The response accepts the handshake and echoes
each received binary message.


| Request field | Value |
| --- | --- |
| `connect_request` | `TS<Bundle<HttpServerRequest>>` for the upgrade request |
| `messages` | `TS<List<bytes>>` containing received binary messages in arrival order |

| Response field | Value |
| --- | --- |
| `connect_response` | `TS<Bundle<HttpResponse>>`; status 101 accepts, 400–599 rejects |
| `message` | `TS<bytes>`; each tick sends a complete binary message |
| `close` | `TS<Bundle<WebSocketClose>>`; fields `code` and `reason` |

The examples use the `bytes` payload. Python selects the payload with schema arguments,
for example `TSB[WebSocketClientRequest[str]]` or `TSB[WebSocketResponse[bytes]]`.
Python uses `tuple[hgraph.Buffer, ...]` for the `List<buffer>` payload.
C++ supports `string`, `bytes`, and `List<buffer>`
through `WebSocketServerRequest<PAYLOAD>::schema`,
`WebSocketResponse<PAYLOAD>::schema`, `WebSocketClientRequest<PAYLOAD>::schema`, and
`WebSocketClientReply<PAYLOAD>::schema`. The `BinaryWebSocket*` aliases select `bytes`.
The service signatures infer the payload from the request or response schema.
One listener can serve routes with different payload types.

| Payload | Frame type | Received message |
| --- | --- | --- |
| `string` | Text | UTF-8 string |
| `bytes` | Binary | Owning byte value |
| `List<buffer>` | Binary | List containing one owning contiguous buffer |

Sending `List<buffer>` retains the buffers and passes their segments to the transport
without combining them into a new payload buffer. The transport keeps them alive
until the asynchronous write completes. An empty payload sends an empty message.

Python annotates binary message collections as `tuple[bytes, ...]`. Readers receive each
payload as a read-only memoryview into native message storage; call `bytes(value)` to
copy it.

A successful handshake has an empty body. A selected `Sec-WebSocket-Protocol` must
have been offered by the client. HTTP and WebSocket routes can share a path. Dictionary
handlers and response bundles with extra outputs follow the HTTP handler pattern.

### Native C++ binary server

If native C++ code owns each connection, use `BinaryWebSocketServer` from
`<hg/web/binary_websocket_server.hpp>` instead of a graph route. It accepts one binary
route and invokes its callbacks on the listener thread:

```cpp
BinaryWebSocketCallbacks callbacks{
    .on_open = [&](std::uint64_t id) { /* register the connection */ },
    .on_message = [&](std::uint64_t id, std::string message) { /* process owning bytes */ },
    .on_close = [&](std::uint64_t id) { /* release the connection */ },
};
BinaryWebSocketServer server{{.host = "127.0.0.1", .port = 0}, "/socket", std::move(callbacks)};
server.start();
```

Callbacks must return promptly. Incoming text frames close with code 1003; incoming binary
messages default to an 8 MiB limit. Call `send(id, std::move(message))` from any thread.
The `on_message` argument is an owning string; move or copy it to retain it after the
callback returns.
`send()` returns `accepted`, `closed`, `queue_full`, or `stopped`. Accepted messages reserve
bounded per-connection and server queue capacity until the write completes or the
connection closes. Handle `queue_full` by closing or recovering that connection.
`close(id)` requests an idempotent transport close. Destruction stops the listener, closes
its connections, joins its thread, and waits for callbacks to finish. A callback must not
destroy the server. The listener can also host native HTTP handlers and static files;
see [native HTTP handlers and static files](web.md#native-http-handlers-and-static-files).

## Connecting as a client

To exchange messages with a remote WebSocket server, register a client implementation
in the service catalogue and connect a request bundle to `websocket_client`.
Include `<hg/web/websocket_client.hpp>` in C++, or import `websocket_client` from
`hg_web` in Python:

Python uses `TSB[WebSocketClientRequest[bytes]]` and `TSB[WebSocketClientReply[bytes]]`; these
correspond to C++ `TSB<BinaryWebSocketClientRequest>` and
`TSB<BinaryWebSocketClientReply>`.

```cpp
catalogue.register_impl(websocket_client, websocket_client_impl(), {});
auto replies = websocket_client(requests);
```

```python
from hg_web import websocket_client, websocket_client_impl

catalogue.register_impl(websocket_client, websocket_client_impl())
replies = websocket_client(requests)
```

The input is `TSB<BinaryWebSocketClientRequest>`. `connect_request` carries a
`Bundle<WebSocketConnectRequest>` with `url` and ordered `headers`; `message` and
`close` have the same types as the server response fields. Each connection tick
replaces the preceding connection for that client.

The output is `TSB<BinaryWebSocketClientReply>` with `connect_response`, `messages`,
and `close`. A successful handshake reports 101. A transport failure before the
handshake reports 599; abnormal closure after admission reports close code 1006.

To bound connection attempts and message memory, configure `WebSocketClientOptions`
in C++ or `websocket_client_impl(...)` in Python. The options include a handshake
timeout (30 seconds by default), maximum message size (8 MiB), and optional `ca_file`.
Python accepts `handshake_timeout=timedelta(...)`,
`max_message_size=...`, and `ca_file=...`. `register_client_transports(...)` accepts
the same three keyword options when it installs both HTTP and WebSocket clients.
The client supports `ws://` and `wss://`. See [Client TLS trust](web.md#client-tls-trust)
for the default trust stores and `ca_file` behavior shared with HTTPS.

## Messages, closing, and authentication

To end a session from graph code, publish a close value with an application close
code and optional reason. The server accepts messages up to 8 MiB. A received frame
whose type does not match the route's payload type closes the connection with code
1003. Text payloads must contain valid UTF-8. A message and close tick in the same open-connection update send the
message before the close frame. Closing during a handshake cancels the attempt.

Application close codes are 1000–1014 excluding 1004, 1005, and 1006, or 3000–4999.
Reasons contain at most 123 UTF-8 bytes. Invalid close values are sent as 1011.
Removing a server route closes its connections with 1001.

Server routes accept the same [policy service](web-auth.md#authorizing-a-route) as
HTTP. The handler receives identity as its second input. Rejection prevents admission;
later rejection or invalidation closes an accepted connection with 1008. Client
credentials use the shared [authentication scope](web-auth.md#supplying-client-credentials).
