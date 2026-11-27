# Browser extension

The experimental `extensions/browser` project connects JavaScript code to graph
services, queues, and sinks. Applications declare service implementations and
clients in graph code. The extension owns conversion, execution, and payload
lifetime.

## Dependency boundary

```text
hg::browser      -> hg::hg + hg::library
hg::browser_wasm -> hg::browser + Emscripten bindings
```

Browser operation records, registrations, bindings, and JavaScript codecs belong
to the browser extension or its provider bridges. Core, library, web, and frame
have no browser dependencies. Emscripten support in core and library is independent
of the browser extension.

The optional [frame bridge](../../../extensions/browser/frame/README.md) links
`hg::browser` and `hg::frame`. It registers provider codecs for column and frame
scalars and time series. Frame itself has no browser dependency.

The optional [remote transport](../../../extensions/browser/remote/README.md) links
`hg::browser` and `hg::library`. It connects remote services through browser
WebSocket using the wire protocol.

The [remote pivot example](../../../extensions/browser/examples/remote_pivot/README.md)
combines the browser frame bridge, remote transport, and frame pivot operations.

`extensions/browser/frame` and `extensions/browser/remote` are optional CMake
subprojects. Applications add and link the targets they use.

`hg::browser_wasm` links reusable bindings. Applications register graph factories
with `register_graph_factory(name, factory)` and supply their own executable.
The echo graph belongs to `examples/`.

Build against an installed Emscripten HG package:

```sh
emcmake cmake -S extensions/browser -B build/browser-wasm \
  -DCMAKE_PREFIX_PATH=/absolute/path/to/hg-wasm-prefix \
  -DCMAKE_FIND_ROOT_PATH=/absolute/path/to/hg-wasm-prefix \
  -DBUILD_TESTING=OFF -DHG_BROWSER_BUILD_EXAMPLES=ON
cmake --build build/browser-wasm --parallel 2
python -m http.server 8000 --directory build/browser-wasm
```

Open `http://localhost:8000`. The generated module, wasm binary, JavaScript
modules, and example assets are served together. Applications can link
`hg::library` independently. Its Emscripten build requires matching full ICU data
through `HG_WASM_ICU_DATA_FILE`.

Set `HG_BROWSER_BUILD_WASM_TESTS=ON` to build the integration fixture. Serve the
build directory and open `tests/wasm/integration.html` to run its browser checks.
Run JavaScript tests with `node --test extensions/browser/js/*.test.mjs`.

## Graph binding

`browser::implementation(service)` declares the service implementation boundary.
Its request inputs become sinks and its results become queues. `browser::client`
declares a root graph service client. Its requests become queues and its results
become sinks. `browser::register_graph(name, application, catalogue)` compiles the
application and registers independent hosts for that graph.

```cpp
auto echo = service<auto(TS<i64>) -> TS<i64>>{"echo", {"value"}};
catalogue.register_impl(echo, browser::implementation(echo));
auto application = graph([&] { static_cast<void>(browser::client(echo)); });
browser::register_graph("demo", application, catalogue);
```

After `init()`, `graph.services` lists each service adaptor's `key`, `contract`,
`role`, scalar `arguments`, `requests`, and `results`. The role names the adaptor's
graph perspective. `arguments` is a `Map<name, {type, value}>`. The `requests` and
`results` maps contain named queue or sink objects according to the role: client
requests are queues and client results are sinks; implementation requests are
sinks and implementation results are queues. JavaScript writes service requests
and implementation results, then observes implementation requests and client
results.

Declare browser service adaptors in the root `GraphWiring`. `graph()` expansion
stays in the current wiring. Ordinary service clients may run in nested graphs.
Types written to browser queues must have ordinary guarantee, contain no
references, and have supported browser codecs.

Use `AdaptorDefinition` for a boundary that is not a service. It declares named
queues and sinks, an instance key, a contract, and optional typed configuration.
`freeze` records resolved port types and assigns unique port IDs after graph
wiring finalization and service expansion.

`GraphHost` injects one owning `Adaptor` per instance into
[global state](global-state.md). Queue and sink nodes cache that binding during
startup. Queue startup attaches a normal graph `Queue`; stop detaches it. Sink
evaluation captures the input into the current `CycleOutputs`.

JavaScript discovers descriptions before start, binds queue ports by name, and
subscribes to sink ports. HG owns [service attachment](services.md), collection
lifecycle, reference routing, and [input sampling](time-series-references.md#input-sampling).
JavaScript subscriptions observe sink publication.

`createLocalGraph(module, name, options)` creates the direct wasm API. `Graph`
provides the worker API. `init()` discovers services and ports before `start()`
opens queue admission. `queue(adaptor, port).write(change)` submits a change;
`sink(adaptor, port).subscribeCycleOutputs(callback)` observes captured changes.
`graph.onCycleOutputs(callback)` observes outputs from all sinks.
`writeBatch(changes)` returns admission results in input order. If a later write
fails, earlier accepted writes remain scheduled for evaluation. Stop is terminal.

Mapped subscription clients follow the same dependency rules as graph service
clients. When an output implementation reads its own subscription requests,
register it with `feedback_service_implementation`, as described in
[graph services](services.md). Other service calls use ordinary registration.

| Time series | JavaScript input |
| --- | --- |
| `TS<T>` | Scalar value |
| Fixed `TSL` | `Map<index, change>`; an array updates its present indices |
| `TSB` | Object fields; omitted fields remain unchanged |
| `TSS` | `{add: iterable, remove: iterable}` |
| `TSD` | `{add: Map, update: Map, remove: iterable}` |

`null` invalidates a time series. `skip()` submits no update. Child changes use
the same forms. Sparse `TSL` ports, nested references, and `hg::buffer` scalar
values are not supported by the browser boundary.
Sink binding dereferences root graph references through HG. JavaScript receives
the target's values and changes.

## Queue format

Queue input crosses the browser boundary as a JavaScript value and a stable type
descriptor. The wasm binding prepares the value, constructs a native
`TimeSeriesLiteral`, and writes it through the attached HG `Queue`. HG owns queue
framing, admission, and queue consumption.

For `QueueMode::batch`, `BrowserTypes` describes each `TS<List<T>>` input leaf
with scalar child `T`. Descriptor construction propagates this input shape
through fixed `TSL`, `TSB`, and `TSD`. Input descriptors remain distinct from
output descriptors for the same declared type. Queue binding retains the
declared output runtime; it creates no synthetic input types or runtimes.
Scalar leaves construct typed values using their prepared descriptor IDs.
HG validates destination compatibility and retains shared scalar storage.

Sinks serialize captured ticks into retained `CycleOutputs`. Evaluation calls
no JavaScript. The host publishes outputs after successful complete outer
cycles and discards staged output when a cycle fails.

## Conversion

`BrowserTypes` owns stable type descriptors and cached operation pointers.
Descriptors preserve field order, optional fields, concrete scalar types, fixed
list extents, and provider codec identifiers and versions. Recursive scalar
descriptors reject initialization. Resolve each operation through HG's
[runtime and semantic dispatch](scalar-api.md#optional-operations). Validate
ports before start and newly encountered runtime types before use.

| Operation record | Hooks |
| --- | --- |
| `BrowserScalarOperations` | `describe`, `construct`, `view` |
| `BrowserTimeSeriesOperations` | `describe`, `construct`, `read` |
| Native `ScalarBufferOperations` | `project`, `write`, `read`, `discard` |
| Native `TimeSeriesQueueOperations` | `project`, `write`, `conflicts`, `apply`, `discard` for provider queue input |
| Native `TimeSeriesTickOperations` | `write`, `replay`, `discard` for retained ticks |

The browser extension traverses built-in scalar and time series families and
dispatches provider leaves through their registered hooks. Provider browser
bridges register browser hooks and matching JavaScript codec factories. Native
providers own their queue and retained-tick operations. HG owns the enclosing
tick headers and validity transitions.

Scalar `describe(type, descriptor, types)` resolves child descriptors through
`BrowserTypes`. `construct(runtime, prepared, values, allocator)` resolves reserved
payload handles through `BrowserValues`. Time-series `construct(type, prepared,
builder, values, allocator)` constructs provider queue values using the resolved
time series type. `read(reader, runtime,
values)` exposes provider tick values captured in `CycleOutputs`. Both operation
records use browser-neutral prepared values. `BrowserPreparedValue` stores its category,
descriptor ID, and one active payload in a `std::variant`.
`BrowserPreparedValueItems` holds scalar collection items and ordered record
fields; scalar dictionaries alternate keys and values. Optional record fields use
`missing` for absence; `null_value` represents time series invalidation.

`typedValue(descriptor, value)` supplies a concrete hierarchical scalar on a port
with a base type. Decoding preserves that wrapper when the actual type differs
from the declared type, including inside scalar collections. Optional fields
remain absent.

Validate JavaScript types, integer bounds, string surrogates, and collection
operations. Native construction validates keys through the runtime type's hash
and equality operations. Queue writes convert prepared values to native
literals before calling `Queue::write`. Retain values produced by scalar read
callbacks inside the callback.

`BrowserTypes::view_scalar` converts native scalars for sink reads and value-table
reads. `CycleOutputs::Frame::read` returns the decoded value and its native handles.
The caller releases those handles or transfers them to JavaScript `CycleOutputs` ownership.

Provider codec modules export `registerBrowserCodecs(registry)` and call
`registry.register(codecId, encodingVersion, factory)`. `codecModules` loads them
before port validation. Duplicate registrations and missing codecs reject
initialization. Factories receive a descriptor and produce its `encode` and
`decode` functions. A codec may provide `encodeOutput(value, type)` to return the
prepared sink representation for worker transfer. Without that hook, the browser
uses `encode` for sink output, so codecs with matching input and output forms
need only `encode`. Prepared values carry descriptor IDs, field presence, and
owning bulk handles independently of Emscripten types.

JavaScript codecs reuse unchanged collections and allocate replacements when
normalization changes their contents or shape. Conversion preserves caller input.

## Payload ownership

```text
receive: browser buffer -> final native allocation -> queue owner -> graph owner
send:    graph owner -> captured sink owner -> borrowed JavaScript view
```

`BrowserValues` stores native reservations and scalar values. Its table indices
remain internal to the browser implementation. Byte and string reservations
expose final builder storage. `seal()` transfers the sealed native scalar to the
returned JavaScript object; subsequent `reservation.release()` calls return false.
Do not modify the reserved bytes after sealing. Strings require valid UTF-8.

The sealed object owns the native value until `value.release()`. Queue writes
check that object's release state and acquire the ownership required by the
queue. Each write keeps the sealed values it resolves alive until admission
completes, including during provider codec calls. Releasing the object preserves
storage owned by a write, queue, graph value, or reader. Local reservations use:

```js
const reservation = graph.values.reserveBytes(body.byteLength);
let value;
try {
    reservation.bytes.set(body);
    value = reservation.seal(body.byteLength);
    const service = graph.services.find(item => item.role === "client" &&
                                                  item.contract === "demo_bytes");
    await service.requests.get("bytes").write(value);
} finally {
    value?.release();
    reservation.release();
}
```

`reserveString` exposes UTF-8 storage with the same reservation operations.
A sealed value belongs to one graph value table. Nested fields accept sealed
values. They must be used through the direct wasm API beside their graph.

Each `CycleOutputs` owns immutable captured payloads. `outputs.retain()` returns an
independent reader; `reader.release()` ends that reader's ownership. Retained readers
keep the compiled graph, descriptors, allocator, and constructed payload fields alive after host disposal. Provider
views read captured data, because live graph storage changes in later cycles.
Borrowed typed arrays remain valid until their owner is released; callers must
not modify them.

Run limits bound values, native allocation capacity, unreleased cycle outputs, and
frame bytes. Native allocations remain charged until their final native owner
releases them. Provider storage allocated outside the run resource requires
provider capacity accounting.

## Execution

`GraphHost::evaluate(now, cycle_budget)` runs ready work for at most
`cycle_budget` complete outer cycles. It returns `EvaluationResult` with
`outputs`, `next_deadline`, `cycles`, and `output_pressure`. Each `outputs` entry
contains the sink ticks from one completed outer cycle.

JavaScript schedules evaluation calls and yields between them. Use
high-resolution microsecond time and immediate task scheduling for due work.
When idle, schedule the next graph deadline. Output pressure pauses evaluation
between cycles; reader release schedules further evaluation. Stop closes queue
admission. Dispose releases host ownership and preserves outstanding readers,
reservations, and sealed values. It completes before those owners release their
storage.

The running graph owns one timer and one `MessageChannel`. An immediate message
requests evaluation of current ready work. Stop cancels the timer, removes the
message handler, and closes both ports. Further starts and scheduling are rejected.

`GraphHost::set_wakeup_callback` binds the scheduler callback before start.
`GraphHost` injects its shared `internal::GraphHostWakeup` into global state.
Native browser transports obtain it through `internal::graph_host_wakeup(context)`
and notify it after queue submission. The callback runs while `GraphHostWakeup`
holds its mutex and schedules evaluation; it must not reenter the host. Stop, failure, and
disposal close `GraphHostWakeup` before runtime cleanup and wait for any callback
to finish. Transport queue failures stop the host at its next evaluation and
rethrow the first recorded exception.

Unshared wasm memory requires no cross-origin isolation. Run network transports
beside wasm in the worker to fill native input storage directly. Sending output
to a separate UI thread requires a copy with unshared memory. Browser network
APIs may copy supplied buffers.

`transportModules` loads application modules beside wasm. Each module exports
`attach(graph, signal)` and returns its cleanup function. It receives the direct
queue, sink, and value-reservation API, plus an `AbortSignal`. Startup owns
attachment cleanup until the graph starts. Failed or cancelled startup completes
cleanup before settling. Successful startup transfers cleanup to the running
graph. Stop aborts the signal and waits for startup before releasing graph resources;
it also runs the running graph's transport cleanup to cancel pending network work.
An attachment that fails must release resources acquired before it could return
a cleanup function.

The initial wasm32 build uses fixed memory to preserve borrowed typed-array
views and legacy wasm exception handling for the Safari 15.2 baseline. Runtime
verification on Safari and iOS remains a separate device check.
