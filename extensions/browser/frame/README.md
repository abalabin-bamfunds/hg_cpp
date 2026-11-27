# Browser frame bridge

`hg::browser_frame` registers browser codecs for `frame::Column<T>`,
`frame::Frame<Schema>`, `frame::TSC<T>`, and `frame::TSF<Schema>`. It links
`hg::browser` and `hg::frame`; neither dependency links back to the bridge.

The bridge supports flat schemas with Boolean, `i64`, `double`, string, and
symbol cells. Grouped schemas are rejected during initialization, following
the frame extension's [queue limits](../../frame/README.md#queued-literals).

## Setup

Add the source projects after finding an installed Emscripten HG package:

```cmake
find_package(hg CONFIG REQUIRED)
add_subdirectory("${HG_SOURCE_DIR}/extensions/browser" browser)
add_subdirectory("${HG_SOURCE_DIR}/extensions/frame" frame)
add_subdirectory("${HG_SOURCE_DIR}/extensions/browser/frame" browser_frame)
target_link_libraries(app PRIVATE hg::browser_frame hg::browser_wasm)
```

Register the bridge before creating a graph host:

```cpp
#include <hg/browser_frame/register.hpp>

hg::browser_frame::register_codecs();
```

Serve the generated `browser_frame/frame-codecs.mjs` with the application. Load
it through `codecModules` for both direct and worker graphs:

```js
const codecModules = [new URL("./frame-codecs.mjs", import.meta.url).href];
```

## JavaScript values

Column snapshots use `{values, valid}`. `valid` is a `Uint8Array` with one
entry per cell: `1` means a value and `0` means null. Ignore `values[i]` when
`valid[i]` is zero. Frame snapshots use
`{rowCount, columns: {name: column}}`. Every column has `rowCount` cells.

Numeric columns use `BigInt64Array` or `Float64Array`. Boolean columns use
`Uint8Array` entries with values `0` or `1`. String and symbol columns use
arrays. A valid default symbol is `undefined`; an interned empty symbol is
`""`. Cell validity distinguishes either value from a null cell.

Column time series accept an array of nullable cells to append. Frame time
series accept ordered row operations:

```js
await queue.write([
    {operation: "upsert", row: {id: 1n, units: 20n}},
    {operation: "upsert", row: {id: 1n, units: null}},
    {operation: "remove", row: {id: 1n}},
]);
```

A keyed row operation supplies every key field. An upsert inserts an absent
key or updates its supplied non-key fields. Omitted non-key fields are null
on insertion and unchanged on update. A removal supplies only key fields.
For unkeyed frames, each upsert appends a row. `null` invalidates the root time series.

Incremental output uses these columnar changes:

```js
// TSC
{rowIds, operations, remapFrom, remapTo, values, valid}
// TSF
{rowIds, operations, remapFrom, remapTo, changedColumns,
 columns: {name: {indices, values, valid}}}
```

`rowIds` and `operations` identify changed rows. `remapFrom` and `remapTo`
report simultaneous row-ID remappings. `changedColumns` contains published
schema field indices, including columns with no changed cells. Each column's
`indices` selects positions in `rowIds`. An omitted cell is unchanged;
an included cell with zero validity becomes null.

Row IDs, remappings, changed-column indices, and cell indices use `Uint32Array`.
`operations` uses `Uint8Array`.

Operation codes are `0` for addition, `1` for update, and `2` for removal.
Apply removals, apply all remappings simultaneously, then apply additions and
updates. Root invalidation discards the accumulated rows.

These outputs use the browser extension's
[retained-reader lifetime](../../../docs/development/design/browser.md#payload-ownership).
Retain `CycleOutputs` while reading its borrowed typed arrays, and release the
reader after use.

## Test fixture

From the repository root, set `NATIVE_HG_PREFIX` and `WASM_HG_PREFIX` to
installed HG prefixes built for the native and Emscripten targets. Configure
and run the native bridge tests:

```sh
cmake -S extensions/browser/frame/tests -B build/browser-frame-native \
  -DCMAKE_PREFIX_PATH="$NATIVE_HG_PREFIX" -DBUILD_TESTING=ON
cmake --build build/browser-frame-native --target hg_browser_frame_test hg_browser_test
ctest --test-dir build/browser-frame-native --output-on-failure -R 'hg_browser_test|hg_browser_frame'
```

With Emscripten active in the environment, build the WebAssembly graph fixture:

```sh
cmake -S extensions/browser/frame/tests -B build/browser-frame-wasm \
  -DCMAKE_TOOLCHAIN_FILE="$EMSDK/upstream/emscripten/cmake/Modules/Platform/Emscripten.cmake" \
  -DCMAKE_PREFIX_PATH="$WASM_HG_PREFIX" \
  -DCMAKE_FIND_ROOT_PATH="$WASM_HG_PREFIX" \
  -DHG_BROWSER_BUILD_WASM_TESTS=ON -DBUILD_TESTING=OFF
cmake --build build/browser-frame-wasm --target hg_browser_frame_wasm_integration
```

Run the generated local and worker fixtures in Chromium. Python Playwright must
be installed in the selected Python environment:

```sh
python extensions/browser/frame/tests/wasm/run_frame_validation.py \
  --build-dir build/browser-frame-wasm/browser_frame/tests/wasm
```

## Conversion

`frame-codecs.mjs` exports `registerBrowserCodecs(registry)`. The codecs use
byte payload descriptors and preserve the resolved cell types, schema fields,
and key fields.

Queue construction produces frame literals for the existing graph queue
protocol. Sink decoding reads frame's captured native ticks. The bridge copies
cells into packed buffers; numeric and Boolean cell arrays borrow those
buffers. Each decoded value retains its original packed buffer through a
`WeakMap`. Its `encodeOutput` codec hook returns that buffer, so worker delivery
copies the tick bytes once for transfer to the UI thread without repacking the
decoded changes.
