# Browser remote pivot example

The native server publishes a keyed inventory frame through a request/reply
service. The service maps each active client to the server graph's shared frame.
The source updates one warehouse bin every 250 ms.
The Wasm graph receives the frame over the browser WebSocket transport and
computes a flat warehouse/category pivot in C++.

The graph reads its WebSocket endpoint from the `remote_pivot_endpoint`
implementation result queue. It calls the remote inventory stream service and
computes the pivot in graph code. The `remote_pivot_result` client publishes
the pivot through its result sink. The page discovers both services through
`graph.services` and writes the endpoint when connecting.

Build the native server from a native HG prefix that contains `hg::web`:

```sh
cmake -S extensions/browser/examples/remote_pivot -B build/remote-pivot-native \
  -DCMAKE_PREFIX_PATH="$NATIVE_HG_PREFIX" -DBUILD_TESTING=OFF
cmake --build build/remote-pivot-native --target hg_browser_remote_pivot_server
```

Activate the project's Emscripten toolchain, then build the Wasm graph from its HG prefix:

```sh
emcmake cmake -S extensions/browser/examples/remote_pivot -B build/remote-pivot-wasm \
  -DCMAKE_PREFIX_PATH="$WASM_HG_PREFIX" -DCMAKE_FIND_ROOT_PATH="$WASM_HG_PREFIX" \
  -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
cmake --build build/remote-pivot-wasm --target hg_browser_remote_pivot_wasm
```

From the repository root, start the native server and open the printed page:

```sh
build/remote-pivot-native/hg_browser_remote_pivot_server
```

The server serves the page and WebSocket endpoint on port 8765 by default. Its
positional arguments select the bind host, port, and site directory. The default
site directory is `build/remote-pivot-wasm/site`; pass custom arguments in that
order. The worker graph is the default; set `route=direct` in the page URL to
run the graph on the UI thread.

Run the worker and direct browser checks, including late attachment and
reconnection against the continuing server source, with:

```sh
python extensions/browser/remote/tests/wasm/run_remote_pivot_validation.py
```
