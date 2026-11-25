# Extensions

If your graph needs status-bearing data, network requests, or changing tables,
extensions add those capabilities alongside the core library. Each extension has
its own build requirements and provides types and operations for its use case.

| Extension | Use | Python | C++ |
| --- | --- | --- | --- |
| [Adaptors](stream.md) | Stream payloads, statuses, messages, and origins | Supported | Supported |
| [Web](web.md) | HTTP services, requests, authentication, and WebSocket connections | [HTTP](web.md) and [WebSocket](websocket.md) | HTTP and WebSocket |
| [Frame](frame.md) | Nullable columns, keyed tables, row updates, expressions, and grouped totals | Optional scalar conversion and type declarations | Supported |

The web extension uses [services](../reference/services.md) to connect transport
implementations to graph code. Its examples use the realtime engine because network
events arrive in wall-clock time.

The frame extension adds scalar and time series types. Its examples use
`run_graph` with literal inputs, as in [changing inputs](../guide/graphs/updates.md).
The optional Python module exposes `hg_frame.Frame` and `hg_frame.TSF` for
declaration and wiring. [Python frame values](frame.md#python-frame-values) can
use native, Arrow, Polars, or Pandas representations.

## Build requirements

The `hg-cpp` wheel supplies the adaptors and web extensions alongside the core
SDK. The frame library requires its source directory. Source builds use the setup
below.

### Adaptors

Import `hg_adaptors.stream` in Python or link `hg::adaptors` in C++. A source
build enables `HG_BUILD_ADAPTORS=ON` and, for Python bindings,
`HG_BUILD_PYTHON=ON`. The extension requires only the HG SDK.

### Web

To use HTTP and WebSocket transports, import `hg_web` in Python or link `hg::web`
in C++; both are included in the `hg-cpp` wheel. If building HG from source, enable
`HG_BUILD_WEB=ON` and, for Python bindings, `HG_BUILD_PYTHON=ON`:

```sh
cmake -S . -B build/web -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF -DHG_BUILD_WEB=ON -DHG_BUILD_PYTHON=ON -DCMAKE_INSTALL_PREFIX=install
cmake --build build/web --config Release
cmake --install build/web --config Release
```

Source configuration requires libcurl 7.85 or later, Boost 1.87 or later, and OpenSSL.
CMake can download the required Boost
components when a suitable installation is unavailable.
The installation includes `hg_web`, `<hg/web/...>` headers, and the `hg::web` target
in the HG CMake package. Python must be able to import packages from the installation
prefix and requires `certifi` for the default WSS CA bundle. Installing the wheel
installs this dependency; a direct CMake installation requires `python -m pip install certifi`.

The [C++ example project](../guide/installation.md#c-example-project) uses this target
for web examples:

```cmake
target_link_libraries(example PRIVATE hg::web)
```

### Frame

To use columns and frames in a C++ application, add the frame source directory to
the consuming project and link its target against the installed HG SDK:

```cmake
cmake_minimum_required(VERSION 3.31)
project(example LANGUAGES CXX)
find_package(hg CONFIG REQUIRED)
set(BUILD_TESTING OFF CACHE BOOL "Build tests")
add_subdirectory("${HG_SOURCE_DIR}/extensions/frame" frame)
add_executable(example main.cpp)
target_link_libraries(example PRIVATE hg::frame)
```

```sh
cmake -S . -B build -DCMAKE_PREFIX_PATH="/path/to/site-packages" -DHG_SOURCE_DIR=/absolute/path/to/hg
cmake --build build --config Release
```

The native frame implementation requires no Arrow installation. The optional
[Arrow adapter](frame-nodes.md#arrow-interchange) adds that dependency.

To install the optional Python bridge, build against an installed HG SDK
that includes Python support, then install the extension into that SDK prefix:

```sh
cmake -S extensions/frame -B build/frame-python \
  -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF \
  -DCMAKE_PREFIX_PATH=/path/to/hg-sdk -DHG_FRAME_BUILD_PYTHON=ON \
  -DCMAKE_INSTALL_PREFIX=/path/to/hg-sdk
cmake --build build/frame-python --config Release
cmake --install build/frame-python --config Release
PYTHONPATH=/path/to/hg-sdk python -c 'import hg_frame; import hgraph'
```

The install prefix must be the same prefix as the HG SDK so the frame module
and library resolve the HG shared libraries. Use the SDK's Python environment
to build and import the module.
