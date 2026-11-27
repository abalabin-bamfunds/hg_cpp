# Browser remote transport

`hg::browser_remote` connects Wasm graphs to native remote services over browser
WebSocket. It registers `ws` and `wss` with `RemoteTransports` and uses the existing
[wire protocol](../../../docs/development/design/protocol-framing.md).
It links `hg::browser` and `hg::library`.

## Setup

Add the extension after finding an installed Emscripten HG package:

```cmake
find_package(hg CONFIG REQUIRED)
add_subdirectory("${HG_SOURCE_DIR}/extensions/browser" browser)
add_subdirectory("${HG_SOURCE_DIR}/extensions/browser/remote" browser_remote)
target_link_libraries(app PRIVATE hg::browser_remote hg::browser_wasm)
```

Register the transport before registering remote services in the graph's
`ServiceCatalogue`:

```cpp
#include <hg/browser/remote_transport.hpp>
#include <hg/remote_service.hpp>

auto transports = hg::RemoteTransports{};
hg::browser::register_remote_transport(transports);
transports.register_services(catalogue);
```

Bind service declarations with the same `RemoteTransports` instance:

```cpp
hg::remote_service(catalogue, echo_service, "wss://example.com/services",
                   "public_echo", transports);
```

`echo_service` is the local service declaration; `public_echo` is the name
published by the server.
Use the browser extension's normal
[`LocalGraph` or worker `Graph` startup](../../../docs/development/design/browser.md#graph-binding).
The linked target supplies the WebSocket binding.

`BrowserRemoteTransportOptions` configures:

| Field | Default |
| --- | --- |
| `reconnect.initial_delay` | 100 ms |
| `reconnect.max_delay` | 30 s |
| `max_message_size` | 16 MiB |
| `max_buffered_bytes` | 32 MiB |

Reconnect uses the existing randomized exponential delay. Exceeding a message
or send-buffer limit fails the affected connection. Message size includes protocol
headers. The send-buffer limit bounds WebSocket's `bufferedAmount` plus the next
message. Transport and protocol errors close the socket with application code
`4002`, which the browser WebSocket API permits.

The [native WebSocket server](../../web/README.md#websocket-server) limits messages
to 8 MiB.

The native server uses `web::websocket_handler`, `web::protocol_handler`, and
`remote_service_handler`. Equal address strings share one connection. Each
connection carries multiple logical service clients.
Configure request replay and reply retention through
[`remote_service` options](../../../docs/development/design/services.md#remote-requestreply-services).

## Execution and ownership

The binding creates WebSocket in the module's JavaScript execution context,
including the graph worker. It passes binary messages directly between WebSocket
and the native queue source and writer.

The queue source creates transport runtime state during graph startup. Each host
owns separate sockets and queues, including hosts using the same compiled graph.
Per-address connection restarts preserve the outer queue source. Address removal
closes its socket and removes its queued input entry. Stop detaches socket handlers
before destroying their native owners.

Socket events submit native queue input and notify the host's `GraphHostWakeup`.
JavaScript schedules evaluation through the host's existing task scheduler.
The callback does not evaluate the graph.

## Buffer transfer

Receive copies the browser's `ArrayBuffer` into final native buffer storage.
The graph queue retains that buffer without another transport payload copy.
Receive storage uses the host allocator and counts toward its capacity limit.
Wire decoding can copy values into graph storage.

Send passes one contiguous segment directly to WebSocket. Gathered messages up
to 128 KiB are copied into one JavaScript array; larger messages use `Blob(parts)`
to avoid that extra coalescing copy. Each protocol record remains one binary
WebSocket message. The browser can copy supplied data internally.

The transport requires neither shared Wasm memory nor cross-origin isolation.
It uses the browser extension's wasm32 and Safari build settings. Safari and iOS
runtime compatibility require device validation.

## Test fixture

From the repository root, set `NATIVE_HG_PREFIX` and `WASM_HG_PREFIX` to installed
HG prefixes. The native prefix must include `hg::web`; the Wasm prefix must include
`hg::library`. Build the native server:

```sh
cmake -S extensions/browser/remote -B build/browser-remote-native \
  -DCMAKE_PREFIX_PATH="$NATIVE_HG_PREFIX" \
  -DHG_BROWSER_REMOTE_BUILD_TEST_SERVER=ON -DBUILD_TESTING=OFF
cmake --build build/browser-remote-native --target hg_browser_remote_test_server
```

With Emscripten active, build the browser fixture:

```sh
emcmake cmake -S extensions/browser/remote -B build/browser-remote-wasm \
  -DCMAKE_PREFIX_PATH="$WASM_HG_PREFIX" \
  -DCMAKE_FIND_ROOT_PATH="$WASM_HG_PREFIX" \
  -DHG_BROWSER_REMOTE_BUILD_WASM_TESTS=ON -DBUILD_TESTING=OFF
cmake --build build/browser-remote-wasm --target hg_browser_remote_wasm_integration
```

Run the fixture with Python Playwright and Chromium installed:

```sh
python extensions/browser/remote/tests/wasm/run_remote_validation.py \
  --build-dir build/browser-remote-wasm/tests/wasm \
  --server build/browser-remote-native/hg_browser_remote_test_server
```

The runner starts the native server and serves the browser fixture on loopback
ports. It closes both servers after validation.
