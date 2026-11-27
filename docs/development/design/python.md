# Python integration

The Python package provides initial graph authoring and node callbacks while
keeping Python and nanobind out of the `hg` engine target. Build it with
`HG_BUILD_PYTHON=ON`. The installed CMake package then provides `hg::python` in
addition to `hg::hg`.

## Build and install

The Python extension targets the CPython 3.12 Stable ABI (`abi3`) and requires
Python 3.12 or newer, its Stable ABI development module, and nanobind 3.1 or
newer in the selected Python environment. Python tests also require pytest.

```sh
python -m pip install nanobind pytest
cmake -S . -B build/python -DHG_BUILD_PYTHON=ON -DBUILD_TESTING=ON
cmake --build build/python
ctest --test-dir build/python --output-on-failure -R '^python_tests$'
```

The build-tree package is in `build/python/bindings/python`. A wheel can be
built with `scikit-build-core` by running `python -m pip wheel .`.

CMake consumers request the Python component with `find_package(hg COMPONENTS
python REQUIRED)` and link `hg::python` to use the Python-aware C++ support
headers and library. Consumers that do not request the component need neither
Python nor nanobind. The Python component resolves them from the Python
environment selected by CMake. A consumer building a nanobind module must also
use `nanobind_add_module(... NB_SHARED ...)` so that it shares nanobind's runtime
with `hg::python`.

## Distribution

The Python distribution is named `hg-cpp`; its import package is `hgraph`.
The distribution workflow builds one `cp312-abi3` wheel for Linux
`manylinux_2_28_x86_64`, macOS arm64, and Windows amd64, plus a source
distribution. It audits the wheel ABI and contents, repairs platform
dependencies, audits the source archive, and builds a wheel from the source
archive. Installed wheels are tested on Python 3.12, 3.13, and 3.14 on each
platform, including the full Python suite and C++ and Python SDK consumers.

Wheels include the native runtime dependencies, fmt headers/library/CMake
package, and HG CMake package and headers required by the installed SDK. The
workflow does not publish to PyPI.

## Graph authoring

The package exports time-series annotations, node and graph decorators,
`run_graph`, engine operators, `Symbol`, and `symbol`.

```python
import hgraph
from typing import TypeVar

@hgraph.source_node
def source() -> hgraph.TS[int]:
    return 1

@hgraph.compute_node
def add(value: hgraph.TS[int], amount: int = 2) -> hgraph.TS[int]:
    return value.value + amount

@hgraph.graph
def example() -> hgraph.TS[int]:
    return add(source())

assert hgraph.run_graph(example) == [3]
```

Use standard `typing.TypeVar` declarations for generic graph signatures. An
unbounded TypeVar in a scalar position or a scalar-constrained TypeVar represents
a scalar type; use it inside `TS[...]` or as a plain scalar graph parameter.
Bind a TypeVar to `hgraph.TimeSeries` when it represents an entire time-series
type:

```python
VALUE = TypeVar("VALUE")
SERIES = TypeVar("SERIES", bound=hgraph.TimeSeries)

@hgraph.graph
def identity(value: hgraph.TS[VALUE]) -> hgraph.TS[VALUE]:
    return value

@hgraph.graph
def forward(value: SERIES) -> SERIES:
    return value
```

Use `hgraph.SIGNAL` as a reusable TypeVar with the same `TimeSeries` bound.

A whole-time-series TypeVar captures the complete resolved type, including its
root guarantee, so repeated occurrences require that same type. A concrete
time-series bound or alternatives restrict the accepted category and component
types. For example, `TypeVar("BUNDLE", bound=TSB[TS_SCHEMA])` accepts bundles
with different schemas and rejects `TS[int]`.

A TypeVar bounded or constrained by `@schema` declarations represents a schema.
A TypeVar bounded or constrained by dataclass declarations represents a schema
in `TSB[S]`, `Frame[S]`, and `TSF[S]`. The dataclass remains a Python-owned
scalar type in ordinary positions such as `TS[S]`. An unbounded TypeVar also
represents a schema in schema positions such as `Bundle[S]`, `TSB[S]`,
`Frame[S]`, and `TSF[S]`; elsewhere it remains a scalar type variable. A
signature cannot use one TypeVar as both a scalar value type and a schema
type, or as both a scalar schema and a time-series schema.
`type[S]` uses the schema binding selected by the other occurrences of `S` in
the signature. Matching uses the same native type map as scalar and
whole-time-series variables. Each descriptor retains its own TypeMap binding
when descriptors share declaration identity for signature checks.

TypeVar identity determines which occurrences share a type mapping. Names are
descriptive only, so separate TypeVar objects with the same name remain
independent. `hgraph.TimeSeries` is a typing marker for the TypeVar bound; it is
not a value annotation.

For a Python generic function, explicit specialization follows its
`__type_params__` declaration order, including variables used only in the
output:

```python
@hgraph.graph
def select[VALUE, KEY](key: hgraph.TS[KEY], value: hgraph.TS[VALUE]) -> hgraph.TS[KEY]:
    return key

specialized = select[str, int]
```

Specialization supplies mappings to the native type resolver. Argument matching
checks those mappings during wiring.

A graph declared with ordinary `TypeVar` annotations retains specialization by
its fully resolved input types. Either form produces a graph definition that
can be called from normal wiring and passed to `run_graph`:

```python
specialized = graph[hgraph.TS[int], hgraph.TSD[int, hgraph.TS[str]]]
```

`type[T]` declares a scalar parameter whose value identifies a resolved graph
type. It uses native `TypeOf<T>` matching. An explicit type value contributes
type mappings and must agree with other arguments and specialization.
`type[TS[T]]` follows the same rules for a complete time series type.

Python 3.12 `type` aliases can name scalar, collection, schema, and time-series
annotations. A parameterized alias substitutes its declared type parameters
through nested Python annotations and native descriptors before signature
capture. An alias must provide every declared type argument.

Declare `= hgraph.AUTO_RESOLVE` so callers can omit a type-valued parameter.
Native wiring resolves its value from other arguments, specialization, or a
declared native variable resolver. Failure to resolve its type is a wiring
error. Graph bodies and node callbacks receive the Python type annotation:
for example, `int` for a scalar type or `hgraph.TS[int]` for a time series type.
See [native type-valued scalars](type-system.md#types-passed-as-scalars).

`TS[type[T]]` carries the actual type descriptor on each tick. Wiring resolves
`T`, and publication checks each value against that fixed declaration. Python
callbacks receive the corresponding type or annotation. Type-valued schema
fields follow the same conversion rules.

Python scalar defaults, including type-valued defaults, are registered in native
node and graph signatures. They apply when native overload selection or a
higher-order operator calls the definition. Defaults for explicit time-series
parameters and unresolved optional scalars such as `value: T | None = None`
remain handled by the Python argument binder. Supply those arguments explicitly
through native higher-order calls.

`hgraph.operators` is the shared namespace for engine and library operators,
including higher-order graph operators. Python exports `add` and `default` under
those names; the latter binds the C++ `default_` operator. Native operators use C++ overload
resolution for both explicit calls and wiring-point special methods.
Wiring-point arithmetic and comparison methods call the native operators and
preserve operand order. See the [standard library](library.md) for supported
types and wiring syntax.

Wiring points support `/`, `//`, `%`, and `**`; `round(point, ndigits)` and
`abs(point)` call the corresponding operators. `hgraph.operators.convert` takes an
explicit full result type descriptor:

```python
converted = hgraph.operators.convert[hgraph.TS[float]](integer_value)
```

The built-in conversions support `int` and `float`. C++ overload registration
can extend `convert` to other time-series inputs and collection outputs.
Positional and named arguments can contain wiring points or registered Python
scalar values. A sink operator returns `None`. The higher-order operators are
the same objects as `hgraph.map`, `hgraph.mesh`, `hgraph.switch_`, and `hgraph.reduce`.

```python
@hgraph.graph
def constant() -> hgraph.TS[int]:
    return hgraph.operators.const_(value=42)

item = collection[key]  # hgraph.operators.getitem(collection, key)
```

`getitem` and `getattr` also accept Python-object time series. `getitem` accepts
a scalar or time-series key. `getattr` accepts a scalar string or symbol name.
The output scalar type is inferred from the Python `__getitem__` return
annotation or the selected attribute's annotation; provide an explicit output
type when inference is unavailable, for example
`hgraph.operators.getitem[int](value, key)` or
`hgraph.operators.getattr[int](value, "count")`. The bracketed type is the scalar
value type; these overloads return `TS` of that type.
Time-series collection overloads do not accept a bracketed output type.

`hgraph.opt(point)` requires an optional receiving parameter. It returns a new
wiring proxy for the same time series and leaves `point` unchanged. It adds no
runtime node or fallback value. The selected node defines how it handles an
invalid input. See [optional arguments](operators.md#optional-arguments).

`Annotated[TSD[K, V], hgraph.valid_items]` declares a filtered input view.
`hgraph.valid_items(point)` requires that annotation on the receiving parameter:

```python
from typing import Annotated

@hgraph.compute_node
def count(values: Annotated[hgraph.TSD[int, hgraph.TS[int]], hgraph.valid_items]) -> hgraph.TS[int]:
    return len(values)

count(hgraph.valid_items(values))
```

The annotation adds no runtime node and leaves the original wiring point
unchanged. Its [input-view behavior](time-series-validity.md#collections)
matches C++, including immediate-item validity and physical `key_set` access.

`CONTEXT[TS[T]] = None` declares a named context input on a Python node or graph. The
parameter name is the context name. `with point as name:` binds a wiring point under
the assigned local name for the duration of the block. Python wiring activates the
native `ContextScope` before resolving each wiring operation; the nearest scope wins,
and an explicit named argument overrides it. Context parameters are keyword-only at
Python wiring call sites. The binding captures the caller frame at `__enter__` and
compares local names and values before and after the `as` assignment to identify the
name. Ambiguous changed aliases fail during graph construction.

`CONTEXT[T] = None` requests the current scalar value of a required context;
`CONTEXT[T | None] = None` permits a missing context. The default `None` is the
injection marker. Native name lookup and input validity determine binding and
availability. An incompatible nearest binding is an error even for an optional
context. Explicit `CONTEXT[TS[T]]` parameters retain input-view access.
Graph functions forward scalar contexts as time-series dependencies; they do
not read their runtime values during wiring.
Scalar context parameters are supported by `@node`, `@compute_node`, and graph
functions. Source, generator, and queue declarations reject them.

Python context-manager values are entered around the evaluation callback in
parameter order and exited in reverse order. Normal Python exception cleanup
and suppression rules apply. The callback receives its original argument, not
the result of `__enter__`. Activation does not cover wiring or lifecycle
callbacks. Definitions without scalar contexts use their ordinary callback path.

Node and graph functions accept positional and named arguments according to
their Python signatures, including positional-only, keyword-only, `*args`, and
`**kwargs` parameters. A graph function expands into the active graph while it
is being wired; it does not create a runtime nested-graph boundary.
Python graph wiring uses the local variable name of an assigned wiring point as
its node label. A node without an assigned local name keeps the generated label.
An explicit template label takes precedence.

For `@graph` and `@node`, a plain scalar annotation such as `int` accepts an
`int` scalar or a `TS[int]` wiring point. A graph function receives the scalar
value or wiring point supplied by its caller. `Scalar[int]` restricts a
parameter to an `int` scalar. In `@graph`, explicit time-series annotations
remain time-series-only and can be mixed with plain scalar annotations. `@node`
parameters must use scalar annotations rather than `TS[...]`. For
`@compute_node`, a plain scalar annotation remains scalar-only.

`Optional[T]` lets a plain graph or node parameter accept an absent scalar or
an optional time-series input. A graph receives `None` for an absent scalar;
it receives an optional wiring point for a time-series argument. A node
callback receives `None` when a scalar is absent or its time-series input is
invalid. `Optional[Scalar[T]]` accepts only an absent or present scalar. A
scalar return annotation on `@graph` declares a `TS[T]` output. The
graph may return a scalar value, which is wired through `const_`, or a
compatible time-series wiring point. An explicit `TS[T]` return annotation
requires a wiring point.

`TS[bytes]` outputs are read-only `memoryview` objects backed by native byte
storage and remain valid after graph execution. Python `bytes` and contiguous
memoryview inputs are copied into HG storage, except that a full memoryview
previously exported by HG reuses its native storage. Views that cover only part
of a buffer are copied, and non-contiguous memoryviews are rejected.

Variadic parameters use a collection annotation. The function body receives
one collection rather than expanded Python arguments:

```python
@hgraph.graph
def homogeneous(*values: hgraph.TSL[hgraph.TS[int], hgraph.SIZE]) -> hgraph.TS[int]:
    return values[0]

@hgraph.graph
def positional(*values: hgraph.TSB[hgraph.TS_SCHEMA]) -> hgraph.TS[int]:
    return values[0]

@hgraph.graph
def named(**values: hgraph.TSB[hgraph.TS_SCHEMA]) -> hgraph.TS[int]:
    return values["value"]
```

`TSL[..., SIZE]` accepts homogeneous time series. A TSB accepts time series and
scalars; scalar arguments are lifted to const time series. Positional TSB fields
use integer indices and named TSB fields use their argument names. A graph
receives a wiring-time collection. A node receives a materialized input view.
A prebuilt TSL or TSB supplied with the variadic parameter's name binds as the
complete collection.

`TS_SCHEMA` is one shared schema variable. Repeated `TSB[TS_SCHEMA]` inputs and
outputs use one schema binding. Use separate unbounded TypeVars for independent
schemas, including positional and named variadic captures.

`run_graph` accepts normal positional and named graph arguments. Top-level
parameter types must be concrete; specialize a generic graph before running it.
`Scalar[T]` parameters receive wiring-time values. For a time series parameter,
an argument matching its declared value type supplies one initial value through
normal constant lifting. Otherwise, a sequence supplies updates one microsecond
apart. Plain scalar annotations support both forms. Use `ticks(sequence)` when a sequence also
matches one value, including an empty collection. Each update is a value or
`None`; `None` skips that input's update for the cycle.

Collection annotations interpret sequence elements as deltas: TSD uses key-to-
item mappings with `REMOVE` for key removal; TSS uses sets or `SetDelta`, with
`Removed(value)` marking removals; TSL uses index-to-item mappings; TSB uses
field-name-to-item mappings. Nested collection deltas follow the declared item
type. `INVALID` invalidates TS, TSL, TSB, TSS, or TSD inputs. A scalar collection
such as `TS[dict[int, str]]` remains one scalar value and is not interpreted as
a TSD delta. Generic graph definitions
require explicit, fully resolved input types, for example
`run_graph(graph[hgraph.TS[int], hgraph.TSD[int, hgraph.TS[str]]], ...)`.
The graph can return `TS`, `TSS`, `TSL`, `TSD`, or `TSB`, including nested
collections. `GraphRunResult` stores timestamped output events. Its `events` contain
`(time, value)` pairs; `event_count` reports their count. `start_time` defines
the origin of dense indexing.
Length, indexing, iteration, and comparisons expose one entry per microsecond
position without allocating skipped positions. A valid published tick becomes
a scalar value or collection delta in the same format as input deltas; TSS
results use `SetDelta`. Skipped and invalid root ticks become `None`.
Invalidated collection items use `INVALID` and removed TSD keys use `REMOVE`.

```python
@hgraph.graph
def identity(values: hgraph.TSD[int, hgraph.TS[str]]) -> hgraph.TSD[int, hgraph.TS[str]]:
    return values

assert hgraph.run_graph(identity, [{1: "first"}, {1: hgraph.REMOVE}, None]) == [
    {1: "first"}, {1: hgraph.REMOVE}, None,
]
```

`run_graph` wires a graph with normal Python arguments and selects its engine
through `engine=hgraph.EvaluationEngine.simulation` or
`engine=hgraph.EvaluationEngine.realtime`. Simulation is the default. Scalar
arguments follow the declared parameter types. Returned output is captured by
default. Pass `capture_output=False` to omit the capture sink and storage.
Outputless graphs and runs with capture disabled return `None`.

`start_time` sets the first evaluation time using a timezone-naive UTC Python
`datetime`, as returned by `EvaluationClock`. When omitted, the defaults follow
[direct execution](graph-wiring.md#direct-execution).
`MIN_DT` is the native minimum evaluation time, represented as the Unix epoch.
`stop_time` accepts a timezone-naive `datetime`; `run_time` accepts a `timedelta`.
Both follow the shared [run limits](evaluation.md#run-limits).
Input sequences and output capture support both engines. Result positions are
relative to the run's start time.

Realtime execution waits for work until a run limit or `stop_token` ends the run.
Create a `hgraph.StopSource`, pass `source.get_token()` as `stop_token`, and call
`source.request_stop()` from a graph callback or another thread. Cancellation
follows the [engine lifecycle](evaluation.md#realtime-evaluation).

```python
stop_source = hgraph.StopSource()

@hgraph.node
def finish() -> int:
    stop_source.request_stop()
    return 42

@hgraph.graph
def realtime_example() -> hgraph.TS[int]:
    return finish()

hgraph.run_graph(realtime_example, engine=hgraph.EvaluationEngine.realtime,
             stop_token=stop_source.get_token())
```

`StopSource.stop_requested()` and `StopToken.stop_requested()` report whether
stop was requested. A token retains its shared stop state after its source is
destroyed. Simulation uses its normal termination condition and ignores a stop
token.

On Python's main thread, `run_graph` processes Python signals
through a [periodic callback](evaluation.md#periodic-callbacks). Ctrl+C raises
`KeyboardInterrupt` after graph cleanup. Realtime execution also checks during
idle and future-start waits. Checks run approximately every 50 milliseconds,
subject to completion of the current outer cycle. Python callbacks can process
signals during their own execution. Custom signal handlers retain their normal
Python behavior; a handler that returns normally lets execution continue.
Realtime graphs running on other threads use explicit stop requests for cancellation.

Pass an optional recorder created by `EvaluationProfiler.recorder()` through
the `recorder` keyword. Profiling follows the selected engine and start time.

```python
profiler = hgraph.EvaluationProfiler()
hgraph.run_graph(example, recorder=profiler.recorder())
print(profiler.report())
```

An `EvaluationProfiler` recorder records one graph run. Its `report()` formats
outer graph timing with UTC period labels. `outer_totals()` and `outer_periods()`
return outer-cycle timing. `root_graph_id()`, `graph_ids()`, and `graph(id)`
provide stable graph metadata and cumulative graph evaluation totals after the
run. `node_period_starts()` and `node_periods(graph_id, start)` query retained
node evaluation counts and checkpoint ticks. `graph_period(...)` and
`node_period(...)` query closed periods. Period lengths and retention counts
are configurable with `node_period`, `retained_node_periods`, `outer_period`,
and `retained_outer_periods`; period values are `datetime.timedelta` objects.

Wiring failures preserve an underlying Python exception's identity, type, and
traceback. Exception notes include the context described by
[wiring errors](graph-wiring.md#wiring-errors).

## Services

`@reference_service` declares a source-like service, `@subscription_service`
declares a keyed subscription, and `@service` declares a request/reply service.
Service inputs require annotations; scalar inputs use their scalar annotation
and time-series inputs use a time-series annotation. Service outputs use a
time-series annotation or a type parameter bound to `TimeSeries`.
An outputless `@service` declaration is a sink. Reference
and subscription services require an output. Calling a declaration wires a
service request and returns its output wiring point, or `None` for a sink.

Associate an implementation graph with its declarations using `@service_impl`,
then register it with `ServiceCatalogue.register_impl` and pass the catalogue to
`run_graph`:

```python
@hgraph.reference_service
def clock() -> hgraph.TS[int]:
    pass

@hgraph.source_node
def source() -> hgraph.TS[int]:
    return 42

@hgraph.service_impl(interfaces=clock)
def clock_implementation() -> hgraph.TS[int]:
    return source()

catalogue = hgraph.ServiceCatalogue()
catalogue.register_impl(clock_implementation)

@hgraph.graph
def client() -> hgraph.TS[int]:
    return clock()

assert hgraph.run_graph(client, catalogue=catalogue) == [42]
```

For a request/reply service, the implementation graph receives the request
time series as a `TSD` keyed by client id. When the service has an output, the
implementation returns a `TSD` delta with the same keys. A named registration
argument matching a scalar service parameter filters the implementation by
that parameter's value. Other registration arguments are passed to the
implementation graph as installation arguments. The catalogue retains the
Python service and graph wrappers while its native registrations are in use.

The decorator stores its declarations on the graph definition and preserves them
through graph specialization. It accepts a graph function, an existing graph
definition, or a node without injected parameters. One declared interface uses
ordinary implementation registration, including request sinks. Explicit
`register_impl(declaration, graph, ...)` remains available. See the
[service reference](../../user/reference/services.md#catalogue-registration) for
the public decorator contract.

Service declarations support explicit specialization in their `__type_params__`
order, including output-only parameters. Each specialization configures the native
service definition's type map and retains its declaration identity. Calls, scalar
argument conversion, split client methods, implementation request/reply methods,
and catalogue claims use that configuration. Native matching checks bounds and
conflicting mappings. Legacy free `TypeVar` declarations retain inferred calls;
explicit specialization requires declared function type parameters. The
[service model](services.md#implementation-multiplicity) defines instance sharing.

Wrap a request/reply or subscription implementation with
`hgraph.feedback_service_implementation(service, implementation)` to delay each
request by one cycle before the implementation receives it. The returned
service implementation keeps the service and graph alive. Pass it to
`ServiceCatalogue.register_impl` with the same scalar filters and installation
arguments:

```python
catalogue.register_impl(
    echo,
    hgraph.feedback_service_implementation(echo, echo_implementation),
    mode=2,
    factor=3,
)
```

The service must accept requests and declare an output. The implementation
graph must declare an output.

For several declared interfaces, catalogue registration installs one shared
graph and its service claims. Connect each service's requests and replies inside
the implementation:

```python
@hgraph.reference_service
def clock() -> hgraph.TS[int]:
    pass

@hgraph.subscription_service
def lookup(key: hgraph.TS[int, hgraph.final]) -> hgraph.TS[int]:
    pass

@hgraph.source_node
def clock_source() -> hgraph.TS[int]:
    return 5

@hgraph.compute_node
def answer(keys: hgraph.TSS[int]) -> hgraph.TSD[int, hgraph.TS[int]]:
    return {key: key * 10 for key in keys.value}

@hgraph.service_impl(interfaces=(clock, lookup))
def implementation() -> None:
    lookup.implementation_replies(answer(lookup.implementation_requests()))
    clock.implementation_replies(clock_source())

catalogue = hgraph.ServiceCatalogue()
catalogue.register_impl(implementation)
```

The catalogue binds graph installation arguments and defaults before registering
the claims. Matching scalar graph parameters supply each service's scalar filters;
unrelated parameters only configure the graph. Native signature reflection
identifies those parameter types and the graph's output. A graph with several
interfaces must have no output. Explicit `register_multiservice` registration
remains available. Both forms use the same native catalogue and runtime.

`implementation_requests` and `implementation_replies` take every scalar
service parameter as a positional or named argument. A request port is
available for `@service` and `@subscription_service`; a reply port is
available for services with an output. An outputless `@service` uses its
request port without a reply. Use the same service specialization for a
multiservice claim and its request/reply methods. Scalar filters passed to
`registration.register_impl(service, **filters)` must be named service
parameters.

A subscription key uses a final-or-stronger time series, for example
`hgraph.TS[int, hgraph.final]`. Its implementation receives `hgraph.TSS[int]` and returns
`hgraph.TSD[int, R]` for the declared result type `R`. See
[graph services](services.md) for the signatures and request behavior.

## Time-series types

Python declaration types and their referenced variables follow the
[type registration contract](type-system.md#type-model). Their metadata has
process lifetime. Definition and callback ownership follows the
[runtime boundary](#runtime-boundary).

Python definitions can use these annotations:

```python
hgraph.TS[int]
hgraph.REF[hgraph.TS[int]]
hgraph.TSS[int]
hgraph.TSL[hgraph.TS[int], 4]
hgraph.TSD[int, hgraph.TS[float]]
hgraph.TSB[Quote]
```

A time-series annotation can add a root guarantee, for example
`hgraph.TS[int, hgraph.final]` or `hgraph.TSD[int, hgraph.TS[float], hgraph.deduplicated]`.
The available values are `hgraph.ordinary`, `hgraph.deduplicated`, `hgraph.final`, and
`hgraph.const_`. An explicit input guarantee is a minimum: stronger sources also
match. An omitted input guarantee accepts and retains the source guarantee.
Guarantees can also qualify concrete collection items and schema fields.
The outer collection of a variadic `TSL[..., SIZE]` or `TSB[TS_SCHEMA]`
cannot be qualified. See [time series guarantees](type-system.md#time-series-guarantees).

A non-variadic TSL requires a fixed size. A Python schema declares scalar
bundle fields and their TSB projection:

```python
from typing import Optional

@hgraph.schema
class BaseQuote:
    bid: float

@hgraph.schema
class Quote(BaseQuote):
    ask: Optional[float]
```

`hgraph.Bundle[Quote]` is a scalar type for schemas whose fields are all scalar.
`hgraph.TSB[Quote]` is a time-series bundle type. A scalar field projects to a
time series of that scalar type; an explicit time-series field passes through.
The TSB projection does not preserve optional scalar presence. The scalar
`Bundle` retains it, and the generated constructor defaults an omitted optional
field to `None`.

Explicit time-series fields pass through to the TSB projection:

```python
@hgraph.schema
class MarketData:
    price: float
    venue: hgraph.TS[str]
```

`@hgraph.schema(metadata=...)` supplies generic schema metadata using the
[public metadata contract](../../user/reference/scalars.md#schema-metadata).
The binding converts values to owned native scalars before schema registration
and passes the same direct entries to the scalar and time-series projections.
The native schema registry merges inherited entries and retains metadata through
specialization. Core Python bindings do not interpret extension metadata names.

Schemas support single inheritance. Each declaration has one identity shared by
its scalar and TSB projections. The qualified Python name is descriptive.
Generic declarations use Python type parameters or `typing.Generic`:

```python
@hgraph.schema
class Request[T]:
    payload: T

assert Request[int] is Request[int]
assert type(Request[int](1)) is Request[int]
```

Specialization returns a cached class. `hgraph.Bundle[Request[T]]` and
`hgraph.TSB[Request[T]]` resolve through native schema matching. Explicit
specialization and graph type inference produce the same concrete schema and
Python class. Every declared type argument contributes to identity, including
arguments absent from the fields. Qualified names include the native argument
types, for example `module.Request<i64>`.
Type arguments cannot carry annotation modifiers such as `Optional` or input
guarantees.
Generic matching requires the same schema declaration; it does not infer base
schema arguments from a derived schema.

Optional direct self-fields support recursive scalar bundles:

```python
@hgraph.schema
class Node:
    value: int
    child: Optional["Node"]
```

`@schema` records the declaration. Native descriptors are created on first
native use. Module-level forward references resolve from the class module when
that happens. Local mutual references require an explicit namespace:

```python
@hgraph.schema
class Left:
    right: Optional["Right"]

@hgraph.schema
class Right:
    left: Optional["Left"]

hgraph.resolve_schemas(Left, Right, namespace=locals())
```

Resolution reserves reachable schemas together, converts their fields, then
publishes their Python conversion registrations. The namespace is used only
during that call. Scalar recursion refers to the schema class directly, and
recursion through scalar collections is supported. Recursive `Bundle[...]` and
`TSB[...]` fields are unsupported. Required by-value cycles are rejected
because they cannot be constructed. Generic schemas support self and mutual
recursion when each recursive reference preserves its type arguments. Resolution
rejects recursive references that change their type arguments.
Conversion back to Python allocates the declared class and assigns its schema
fields without calling its custom `__init__` method.

Authors must treat Python schema instances and their field values as immutable
when using them as graph scalars. String and schema conversion reuse Python objects and
native storage through the conversion cache described below. A native bundle
can therefore return the original published Python instance. Attribute hooks
run when conversion accesses fields; reading a cached instance does not repeat
conversion. Dataclasses decorated with `@schema` can use `frozen=True`;
native reconstruction initializes their fields without ordinary assignment.

## Python dataclass scalars

A standard dataclass is a scalar type that retains the Python instance.
Forwarding `TS[Model]` preserves object identity, descriptors, frozen behavior,
and Python inheritance. An explicit `@schema` declaration takes precedence and
keeps the native Bundle storage contract described above.

`TSB[Model]` lifts readable dataclass fields into time series. Discovery uses
dataclass field order and inherited field selection. It includes stored fields,
including `init=False`, and descriptor-backed `InitVar[T]` fields as `T`.
It excludes `ClassVar` and ordinary `InitVar` declarations. Discovery inspects
descriptors without evaluating them and does not modify the dataclass.
For multiple dataclass bases, discovery resolves annotations from the selected
`dataclasses.Field` declarations. It applies generic substitutions along each
base path and rejects conflicting specializations of a shared generic ancestor.
It resolves only selected field annotations, so an overridden field does not
require its discarded base annotation to be supported.

`hgraph.reflection.fields(Model)` returns scalar field annotations;
`hgraph.reflection.fields(TSB[Model])` returns their time-series annotations.
`hgraph.reflection.resolved_type` accepts a resolved native type or a live wiring
point. The module exposes collection component types, fixed TSL size, reference
dereferencing and category predicates, and registered Python operator overloads.
Collection reflection preserves contained reference wrappers.
`parsed_signature(definition)` exposes the native-normalized input types and output,
retaining unresolved variables, inferred guarantees, and explicit specialization.
`inspect.signature` retains Python annotations. `schema_type(TSB[Schema])` returns
the native schema independently of the bundle's guarantee.
The Python-owned scalar descriptor retains the readable native `Schema`.
`PythonScalarConversions::python_dataclass_schema` discovers it lazily during
wiring with the GIL held and resolves its variables through the native type
map. It returns null for non-dataclass scalars. Dataclass field inference reads
the native schema; Python properties retain annotation-based inference.

Registration and forwarding do not discover fields. A dataclass can therefore
pass through `TS[Model]` even when HG cannot lift its field annotations. Schema
discovery, field reflection, and TSB lifting require supported annotations.
Constructor signatures and Python annotations are cached separately from the
native schema and Python instance storage. Constructor annotations come from
the class that defines the effective `__init__`, with that class's generic
arguments applied. Custom constructor argument types remain independent of
field annotations.

### Generic dataclasses

Parameterized dataclasses retain their original Python class and object
identity. Their native scalar descriptors distinguish the declared type
arguments. `TS[Box[int]]` and `TS[Box[str]]` are distinct types even though Python
constructs both values as instances of `Box`.

Generic matching binds arguments through the native type map. Repeated
variables must agree, and declared bounds or alternatives constrain each
argument. `TSB[Box[T]]` substitutes `T` in field annotations and shares the
declaration identity used by concrete aliases such as `TSB[Box[int]]`.
Reflection, construction, and ordinary-field conversion preserve those
substitutions. As with native generic schemas, type arguments cannot carry
annotation modifiers such as `Optional` or input guarantees.

Top-level graph inputs supply concrete types. HG does not recover erased
generic arguments from Python instances; frozen instances need not retain a
`__orig_class__` attribute.

### Construction

`hgraph.operators.combine[TS[Model]](*args, **kwargs)` constructs a Python
instance from constructor arguments. Wiring binds arguments against
`inspect.signature(Model)` and validates supplied values against resolved
constructor annotations. It accepts scalar and scalar-valued time-series
arguments, including heterogeneous positional arguments.

Constructor arguments and readable fields have separate roles:

```python
from dataclasses import InitVar, dataclass, field

from hgraph import TS, graph, run_graph
from hgraph.operators import combine

@dataclass(frozen=True)
class Amount:
    raw: InitVar[int]
    value: int = field(init=False)

    def __post_init__(self, raw):
        object.__setattr__(self, "value", raw * 2)

@graph
def doubled(raw: TS[int]) -> TS[Amount]:
    return combine[TS[Amount]](raw=raw)

assert run_graph(doubled, [2, 5]) == [Amount(2), Amount(5)]
```

`TSB[Amount]` contains `value`; construction accepts `raw`. A custom constructor
controls which arguments it accepts, including names of fields declared
`init=False`. Positional-only and keyword-only parameters follow Python rules.

Each evaluation calls the class normally. The generated dataclass `__init__`
calls `__post_init__`; a custom constructor controls its own initialization.
Omitted arguments remain omitted so Python applies defaults and calls default
factories for each instance. An omitted computed override remains computed;
an explicit override reaches the constructor.

An explicit scalar `None` supplies native absence and overrides a constructor
default. Native binding determines its type from the destination declaration,
schema, or other arguments; absence supplies no type mappings. Required
destinations and ambiguous overloads fail during wiring.

A supplied invalid time series prevents construction until all supplied time
series are valid. It does not select a constructor default. Construction with
only scalar arguments, or no arguments, evaluates once at graph start.

`hgraph.operators.convert[TS[Model]](bundle)` passes the complete readable field
set to the constructor as keyword arguments. This conversion currently requires
stored `init=True` fields with scalar-valued time series and a constructor that
accepts those names. It rejects descriptor-backed InitVars, stored `init=False`
fields, and missing required constructor arguments during wiring. These
restrictions do not prevent schema discovery or forwarding existing instances.

Argument binding and type matching occur during wiring. Evaluation uses the
normal Python node evaluator to read values and call the constructor.

## Python nodes

`@source_node` declares a source whose decorated function is its evaluation
callback. The engine schedules it once at graph start. It accepts scalar wiring
arguments and returns a `TS[...]` delta. It can request `Scheduler` to schedule
later evaluations of the same function. An optional `@source.start` callback
runs before the first evaluation. `@compute_node` declares an input-driven
node. `@sink_node` declares an outputless input-driven node through the same
callback path. It accepts the same inputs, activity and validity options, and
lifecycle callbacks as `@compute_node`; omit its return annotation or use
`-> None`. It rejects output annotations and output-view parameters.
`@generator` declares a timed source that yields output deltas.

All Python node decorators expose `deduplicate=True` and follow
[node-call reuse](graph-wiring.md#node-call), including definitions with injected
state or generator frames. Set it to `False` when equal calls require independent
side effects. The native node definition retains this wiring policy when lifecycle
callbacks are registered and when the definition is retained for graph wiring.

`@node`, `@compute_node`, and `@sink_node` use their decorated function as the
evaluation callback. Register lifecycle callbacks with `@name.start`, `@name.stop`, and
`@name.on_invalidation`. A start callback runs before evaluation and is
side-effect-only; its return value is ignored. Each callback declares a subset
of the decorated function's parameters by name; arguments are passed in the
callback's declared order. A parameter name not present on the decorated
function is an error.

```python
@hgraph.node
def add(value: int, offset: int) -> int:
    return value + offset

@add.start
def start(offset: int):
    initialize(offset)
```

`@generator` yields `(datetime, delta)` at an absolute evaluation time or
`(timedelta, delta)` relative to the current evaluation time. Yielded times
must increase strictly. An empty generator is valid. The engine closes the
generator when its node stops. Exceptions from stop callbacks are reported
through Python's unraisable-exception hook after stop cleanup.

Nodes can request `hgraph.EvaluationClock`, `hgraph.Scheduler`, `hgraph.LOGGER`, or `hgraph.State[T]` as
parameters. Each injectable must have `= None` as its default and is omitted
from the wiring signature. Place positional injectables after required
positional parameters, or declare them keyword-only, because Python does not
allow a required positional parameter after a defaulted one.
An evaluation callback can also request `output: hgraph.Output = None`. This
provides the same read-only API as an input view, over the node's retained
output before the callback's returned delta is applied. `modified` and
`delta_value` keep their current-cycle meaning, so they are normally `False`
and `None` during evaluation. Output views are valid only during their callback;
the node publishes changes only by returning a delta. A lifecycle callback can
request the same view by selecting the `output` parameter by name. `@generator`
rejects `hgraph.Output` because its function parameters remain in the generator
frame between callback invocations.
`TSB_OUT[Schema] = None` requests the same retained output view with a bundle type
constraint. Native resolution matches it against the resolved node result, binding
variables that appear only in the injection before validating the constraint.
`EvaluationClock.evaluation_time` exposes the evaluation time. `EvaluationClock.now`
exposes the current time for the engine mode: evaluation time in simulation mode
and wall-clock time in real-time mode. Both are Python `datetime` values.
`Scheduler.schedule_at(time)` schedules that node at a later evaluation time.
`Scheduler.schedule_wall_clock_at(time)` schedules it when the wall clock
reaches the deadline. Both return a `hgraph.ScheduleHandle` and follow the
[timer semantics](evaluation.md#timed-scheduling).
`Scheduler.cancel(handle)` cancels a pending handle for the same node.
`Scheduler.timer_fired(handle)` reports whether that node's timer activated in
the current outer cycle. Both injected objects are valid only while the
callback runs. A schedule handle can be retained and used by a later invocation.
Only a node that declares `Scheduler` or uses `@generator` enables timed
scheduling; `EvaluationClock` alone does not. `@source_node` can use
`Scheduler` to schedule its evaluation callback. `@generator` uses yielded
times and rejects `Scheduler`.

`LOGGER` declares a logger injection independently of its implementation. The
current implementation sends messages to the native process logger through
`debug`, `info`, `warning`, `error`, and `critical`. Each message includes the
node's compiled wiring path and runtime graph instance ID. Python message
conversion and `%` argument formatting run during the callback, after checking
the native level filter. The asynchronous backend receives only an owned C++
string. The injected logger is valid only during its callback; a generator can
use it while advancing or closing. Configuration follows the
[logging API](../../user/reference/library-text.md#logging-configuration).

`STATE[T]` and `State[T]` name the same injection. It calls the zero-argument
callable or class `T` once on the first
invocation of each runtime node. The callback receives that object directly.
Each runtime node, including nodes in nested branches and separate graph runs,
has independent state. A node can declare at most one `State[T]` parameter.

`@node`, `@compute_node`, `@sink_node`, and `@source_node` accept these
injectables subject to the source restrictions above. `@sink_node` rejects
output-view parameters. `@generator` accepts `EvaluationClock`, `LOGGER`, and `State[T]`
but rejects `Scheduler` and `Output`. Graph definitions cannot request
injectables.

`@node` declares scalar-valued inputs and output. Each parameter annotated with
a scalar type accepts either a scalar wiring argument or a matching `TS[T]`
wiring point. Scalar arguments are passed unchanged. Time-series arguments are
passed as their current Python scalar value; an invalid optional time-series
input is passed as `None`. A scalar return annotation declares a `TS[T]` output.
Omitting the return annotation declares a sink. The node runs at graph start
only when all resolved inputs are scalar arguments.

```python
@hgraph.node
def add(value: int, offset: int) -> int:
    return value + offset

@hgraph.graph
def example(value: hgraph.TS[int]) -> hgraph.TS[int]:
    return add(value, 1)
```

`@node` parameters must use scalar annotations, not `TS[...]`. `Scalar[T]`
restricts a parameter to a scalar. `Optional[T]` marks a scalar argument as
optional and makes a time-series input optional if that parameter is wired to
a time series.

`@node`, `@compute_node`, and `@sink_node` accept `active`, `valid`, and
`all_valid` tuples of input names, either as configured decorators or with bare
decorator syntax.
Omitting an option preserves the existing policy. An explicit `active` tuple,
including `()`, selects the inputs that schedule evaluation; other inputs are
passive. An explicit `valid` tuple, including `()`, selects required inputs;
other inputs are optional. An `all_valid` name requires the input root and each
immediate contained time series to be valid. It can be combined with `valid`
for disjoint input names. Each tuple must contain unique names of declared
time-series-capable parameters. Unknown names, non-string entries, scalar-only
parameters, and injected parameters raise `TypeError`. A plain scalar
annotation on `@node` is time-series-capable; `Scalar[T]` and scalar-only
`@compute_node` and `@sink_node` parameters are not. When `valid` is omitted,
`@node` preserves the automatic optional validity from `Optional[T]`; an explicit
`valid` tuple determines validity for every input.

`dict[K, V]` declares a scalar dictionary. A plain `@node` callback receives a
read-only `hgraph.Dict` mapping view for a dictionary parameter, whether graph code
supplies a scalar or a `TS[dict[K, V]]`. The view expires when the callback returns.
Length and key lookup do not convert unrelated entries; `[]` and `get()` each
perform one dictionary lookup. Iterators advance a native cursor and convert
entries only as Python consumes them. Each iterator uses fixed-size storage
instead of snapshotting pointers proportional to the dictionary size. Each
iteration starts a new cursor, and the iterator remains callback-scoped.
`view.copy()` materializes the dictionary with direct native traversal.
`dict(view)` also works, but Python's mapping constructor iterates keys and
looks up each value. A dictionary output still uses an ordinary Python `dict`.
`@compute_node` exposes a dictionary through a lazy input value view.

A callback returns an output delta. Returning `None` requests no output change.
Sink nodes have no output annotation and must return `None`. An exception
raised by a callback propagates from `run_graph`. Each test run constructs and
destroys a new runtime graph.

An input view exposes `valid`, `modified`, `last_modified_time`, `value`, and
`delta_value`. Change queries follow the [node input API](node-api.md#complete-time-series-access).
`last_modified_time` is a Python `datetime` mapped from the engine update time.
An invalid view's `.value` returns `None` for every time-series shape, including
references and retained node outputs. Access checks the callback lifetime first.
Valid collection values remain read-only views.
Input views and their lazy values, change views, and
iterators expire when the callback returns.

`TSS` values are set-like. `added()` and `removed()` return lazy set-like
views, and `was_added(value)` and `was_removed(value)` test the current
change. A fixed `TSL` provides child input iteration. Fixed `TSL` and `TSB`
inputs provide child access through `keys()`, `values()`, `items()`,
`modified_*()`, and `valid_*()` methods. `TSB` fields also support attribute
access. `TSD` inputs provide mapping access, `key_set`, and separate
`added_*()`, `updated_*()`, `modified_*()`, `removed_*()`, and `valid_*()` methods.
The [input-view reference](../../user/reference/input-views.md#dictionary-change-selections)
defines the dictionary change selections. Collection
`value` and `delta_value` are lazy set, sequence, or mapping views according to
their time-series shape. Use `copy()`, `list(...)`, `set(...)`, or `dict(...)`
to materialize one.

Output deltas use these forms:

| Output | Delta |
| --- | --- |
| `TS[T]` | a `T` value |
| `REF[TS_T]` | `ReferenceValue` obtained from a reference input |
| `TSS[T]` | a `set` or `frozenset` of additions and `Removed(value)` markers, or `SetDelta(...)` |
| fixed `TSL[TS_T, N]` | `{index: item_delta}` |
| `TSB[Schema]` | `{field_name: item_delta}` |
| `TSD[K, TS_T]` | `{key: item_delta}`; use `REMOVE` as an item delta to remove a key |

`InputView.delta_value` uses the same mapping form for TSD changes. A removed
key maps to `REMOVE`; an added key maps to its complete current item value;
an updated key maps to its item delta. A TSS input delta has lazy `added` and
`removed` views. Collection item deltas recur through the same table.
TSS and TSD input deltas include removals when the collection root becomes
invalid. The delta is `None` on a later unchanged invalid cycle. This also
applies when a nested TSS or TSD item becomes invalid.

The built-in scalar annotations are `bool`, `int`, `float`, `str`,
`datetime.date`, `datetime.time`, `datetime.datetime`, `datetime.timedelta`, and `hgraph.Symbol`.
A `date` maps to `date_t`, independently of `datetime`. A `datetime`
maps to `EvaluationTime` as a timezone-naive UTC timestamp with microsecond
precision. Conversion uses UTC calendar fields and signed microseconds since
the Unix epoch. Scalar values and evaluation timestamps use the same conversion.
Timestamp conversion rejects timezone-aware values, `date`, and `time` objects.
See the [UTC datetime decision](../decisions/0099-utc-python-datetimes.md).
Durations map to signed 64-bit microseconds; conversion rejects values outside
that range.
A timezone-naive `time` maps to `time_of_day_t` with microsecond precision.
Conversion rejects timezone-aware times and preserves clock fields without a date.
`list[T]` declares an engine scalar list. Conversion copies its items using
the declared scalar type `T`; conversion back to Python produces a list.
`hgraph.Symbol` is a `str` subclass. Non-null symbols compare and
hash like their text; `hgraph.Symbol()` represents a null symbol and differs from
the empty string. `str(symbol)` returns ordinary Python text, so converting a
null symbol produces `""`. `hgraph.Symbol` cannot be subclassed. Python `int` maps
to the engine's signed 64-bit integer type.
Python `str` maps to `hg::string` and supports scalar arguments and `TS[str]`
inputs and outputs. Conversion uses strict UTF-8: lone surrogates raise
`UnicodeEncodeError`, and invalid UTF-8 from C++ raises `UnicodeDecodeError`.
C++ callers must provide valid UTF-8. For canonical strings whose storage has
no other final-release hook, the extension retains the originating Python
string object while the HG storage lives and removes the cache entry when that
storage is released. `hgraph.Symbol` values infer the engine symbol type, while ordinary
`str` values infer the engine string type. `hgraph.symbol` is an alias for the
`hgraph.Symbol` constructor. A `Symbol` supplied to a `str`-typed input is
normalized to ordinary Python text; a plain `str` supplied to a `Symbol`-typed
input is interned as a non-null symbol.

Each `Symbol` stores its immutable native symbol identifier. The Python binding
owns a table indexed by that identifier containing the native symbol and its
canonical Python object. Conversion in either direction uses this table without
encoding text, hashing text, or acquiring the native interning mutex. Python
construction from text interns it before selecting the canonical object.
The null symbol uses a separate entry because its identifier is `UINT32_MAX`.
The GIL protects table access. See the
[symbol identity decision](../decisions/0114-python-symbol-identity.md).

String, schema, List, Set, Dict, and fixed Tuple conversion share a bidirectional
identity cache owned by the Python binding. Native storage identity selects a
retained Python object; Python object identity and the actual native runtime type
select native storage. A hit retains live native storage without converting its
fields or items.
Native lookup follows the installed final-release hook to an association record.
The Python/runtime index points to the same record. The cache owns a pool for
these records; final native release returns each record to that pool.
If retention fails because final release has begun, lookup removes the index
entry while the record remains valid for its pending callback. That callback
removes the index entry only if it still selects the same record.
The first Python-to-native conversion still validates the supplied values.
Returning the original schema instance preserves its Python field objects;
native field access uses the converted fields. For example, a Python `set`
supplied for a `frozenset` field remains a `set` on the original instance,
while native field projection returns a `frozenset`.

The cache holds a native weak observation that prevents in-place mutation
without retaining native storage. Native mutation uses copy on write while the
observation exists. Final strong release removes the association and releases the
Python reference through the normal deferred-release mechanism when the GIL is
absent. Copies that share native storage share its cache entry. Equal values with
distinct storage have independent entries. Inline values and unique mutable
collection storage do not use this cache.
See [shared scalar storage lifetime](scalar-api.md#shared-scalar-storage-lifetime).

`PythonScalarConversions::with_identity_cache(false)` returns a converter that
bypasses this cache in both directions. Nested conversions retain that mode
through the existing converter argument. Applying a node conversion context
preserves the mode. Schema metadata construction and lookup use uncached
conversion because registered schema values live for the process lifetime.

Collection cache entries retain normalized Python materializations: tuples for
Lists and fixed Tuples, frozensets for Sets, and dictionaries for Dicts. Converting
one of these objects back to its native runtime type reuses live storage.
Assignment to a different runtime type still performs the normal scalar
representation conversion.
Authors must treat cached collection materializations and their items as
immutable. Copy a dictionary before editing it for a new output.
Uncached Python collection inputs construct snapshots and are not registered by
their original identity. This preserves normalization of nested mutable inputs.
The callback-scoped dictionary view follows its existing lifetime contract.

`tuple[T, ...]` declares the homogeneous scalar list `hg::List<T>`.
`typing.Tuple[T, ...]` declares the same type. The item annotation can contain
scalar type variables or nested scalar collections. Items require scalar types;
optional items are unsupported. For example:

```python
@hgraph.node
def total(values: tuple[int, ...]) -> int:
    return sum(values)
```

Fixed tuple annotations declare `hg::Tuple` with one scalar type per position.
Their item annotations can contain scalar type variables or nested scalar
collections. Items require scalar types; optional items are unsupported. Fixed
tuples support heterogeneous types, including the one-item form `tuple[T]` and
the empty form `tuple[()]`. `typing.Tuple` supports the same forms. For example:

```python
@hgraph.node
def describe(value: tuple[str, int]) -> str:
    return f"{value[0]}: {value[1]}"
```

List and fixed tuple values materialize as immutable Python tuples in node
arguments and graph results. The receiving collection declaration determines
whether a Python tuple or list supplies a homogeneous List or a fixed Tuple.
Wiring infers unresolved item types from the supplied values before conversion.
This applies to node, graph, and operator arguments, including collections
forwarded through graph parameters. Empty collections require their item types
to resolve from the declaration, explicit type arguments, or other arguments.
Conversion accepts Python tuples and lists, converts each item through its scalar
conversion, and owns the engine storage. Later mutations of the source Python
list do not change the stored value.

`list[T]` and `typing.List[T]` are unsupported annotations because they describe
mutable sequences. Bare `list` and `tuple` annotations are unsupported. Fixed
tuple conversion requires the declared number of items and converts each
position using its declared scalar type.

`frozenset[T]` and `typing.FrozenSet[T]` declare `hg::Set<T>`. The item annotation
can contain scalar type variables or nested scalar collections and must resolve
to a hashable scalar type. Optional items, bare `frozenset`, and mutable `set[T]`
annotations are unsupported. When the expected type is known, conversion accepts
Python sets and frozensets, converts each item through its scalar conversion,
and owns the engine storage. Node arguments and graph results materialize as
immutable frozensets. Later mutations of the source Python set do not change
the stored value. `TS[frozenset[T]]` holds a complete scalar set; `TSS[T]` uses
the collection delta contract described above.

Other Python classes can be used as scalar annotations and values. The first
use registers one semantic scalar type for that exact class. Python inheritance
defines scalar compatibility, including multiple inheritance; a derived value
retains its actual Python object when stored through a base annotation. Existing
built-in mappings and explicit extension registrations take precedence during
type inference.
A Python-object destination also accepts compatible values that have native
scalar mappings. For example, `dict[str, object]` retains Python floats as Python
objects.
Qualified type names use the class's module and qualified name recorded at
registration. Parameterized types append their arguments' qualified names.

Parameterized Python classes retain their origin class and declared arguments
in the native scalar descriptor. Matching and inference use the native type
map; generic arguments are invariant. An instance's erased arguments come from
the declared annotation. Conversion validates its class without inspecting its
contents. This also applies to aliases supplied by a class's `__class_getitem__`
without a `typing.Generic` base. Dataclass schema discovery remains separate
from object storage.

Python `None` remains a sentinel for no output change and skipped test-input
updates, not a Python-object scalar value.

Python object scalars retain their Python object by reference. Copying and
releasing an existing scalar handle does not acquire the Global Interpreter
Lock (GIL). A final Python reference is released immediately when the GIL is
held; otherwise, release is deferred until the next periodic Python callback or
graph-run boundary.
Python `__hash__` and `__eq__` run with the GIL and their exceptions propagate.
Python objects used as graph scalars must be immutable, including any state
that affects equality or hashing.

### Queue nodes

`@hgraph.queue` declares a queue node whose decorated function runs at graph start.
Its return annotation declares the output time series type; its return value is
ignored. The function declares exactly one `q: hgraph.Queue = None` parameter.
Graph code supplies its scalar parameters. A queue node has no evaluation
callback and runs in the outer graph. Register cleanup with `@name.stop`,
selecting parameters by name as for other Python nodes.
Queue callbacks can also request `State[T]` and `EvaluationClock`.

```python
@hgraph.queue(mode=hgraph.QueueMode.batch)
def values(count: int, q: hgraph.Queue = None) -> hgraph.TS[tuple[int, ...]]:
    for value in range(count):
        q.write(value)

@hgraph.graph
def example() -> hgraph.TS[tuple[int, ...]]:
    return values(3)

assert hgraph.run_graph(example) == [(0, 1, 2)]
```

The default mode is `hgraph.QueueMode.standard`. `hgraph.QueueMode.elide` and
`hgraph.QueueMode.batch` follow the [queue message rules](time-series-types.md#queue-messages).
Queue outputs use ordinary time series. Batch outputs have `TS[tuple[T, ...]]`
leaves, including leaves inside fixed `TSL`, `TSB`, and `TSD` collections.

`Queue.write(delta)` returns whether it committed a message. It accepts the
existing Python output delta forms. `None` requests no message and returns
`False`. Batch mode accepts one `T` for each updated `TS[tuple[T, ...]]` leaf.
Invalidation uses `hgraph.INVALID`; dictionary removal uses `hgraph.REMOVE`. An open
writer propagates conversion and serialization errors without committing a
partial message.

Retain a `Queue` after its callback returns to submit later messages. Use
`copy.copy(q)` to create another handle to the same destination for another
thread. Do not copy a handle during a write or use one handle from multiple
threads. Graph shutdown closes all writers before stop callbacks. Closed writes
return `False` without converting the delta. Retained handles remain safe after graph destruction.
Use [realtime execution](#graph-authoring) to wait for messages from producers.

## C++ extensions

Extension bindings use `hg::python::TypeDescriptor` from
`<hg/python/type_descriptor.hpp>` to accept or return normalized Python type
descriptors through nanobind. It carries a native type, annotation modifiers,
and any unresolved type mappings. It borrows native types and schemas, which
must outlive its use, and retains shared type mappings. The extension holds the
GIL when converting Python handles.

An extension can expose a process-lifetime operator without adding it to a
central registry:

```cpp
#include <hg/operators.hpp>
#include <hg/python/operator.hpp>

hg::python::export_operator(module, "getitem", hg::operators::getitem);
```

The wrapper observes overloads registered on that operator later. It uses the
same resolution cache, requirements, resolvers, adaptations, and diagnostics
as a C++ call.

Register a wiring-point convenience method with the same header:

```cpp
#include <hg/library/operators.hpp>

hg::python::register_wiring_method(hg::TS<hg::SCALAR>::type(), "plus", hg::operators::add);
```

Call registration while holding the GIL. The receiver constraint and operator
must remain alive for the process lifetime. Each method name identifies one
operator. Additional receiver constraints can register the same operator,
including overlapping constraints. Repeating an identical registration is
allowed; registering a different operator for the name raises an error.

Method lookup matches the receiver's semantic type with `Type::match` and
leaves its materialisation options open. Existing Python attributes take
precedence. An unknown name or unmatched receiver raises `AttributeError`.
`point.plus(rhs=5)` prepends `point` to the normal operator call, which selects
the overload and validates its arguments. A saved callable retains the receiver.
Calling it outside the receiver's graph construction raises a lifetime error.

Expose a native schema on a Python class with `<hg/python/schema.hpp>`:

```cpp
hg::python::export_schema(python_class, time_series_schema, &scalar_schema);
```

Call this while holding the GIL with process-lifetime schema descriptors.
Pass the existing TSB and scalar schema descriptors. Python then uses
`TSB[NativeClass]` and `Bundle[NativeClass]` with the native declaration identity.
With a scalar descriptor, `TS[NativeClass]` also selects the native scalar type.
Omit the scalar descriptor for a time-series-only schema. Do not apply `@schema`
to the exported class; that decorator declares a separate schema.
An exported class can be the base of a Python `@schema` subclass. With a scalar
descriptor, export supplies a field constructor unless the class declares
`__init__`. Conflicting schema registration raises an error.

For an unresolved time-series-only declaration, `__parameters__` identifies the
native template arguments. A class returned by a schema factory already
represents a specialization. Set its `_schema_origin` to the factory class before
exporting it. Its native fields can remain generic until graph wiring resolves
them.

Use `<hg/python/service.hpp>` to bind a Python service declaration to an existing
C++ service:

```cpp
hg::python::export_service(python_declaration, native_service);
```

Export before creating specializations, wiring, or registering implementations,
while holding the GIL. A specialization retains the definition it configures.
The declarations must agree on their signatures and whether they define a
request/reply, subscription, or reference service. Python then uses the C++
service identity. The native service must outlive the Python declaration.
Generic signatures match in both directions with independent type maps; their
variable declarations can differ while preserving shared-variable constraints
and nominal schema identity. Binding does not complete generic resolution.
Repeating the same export is allowed; binding an exported
declaration to a different service raises an error.

Native extensions can access a Python catalogue's existing C++ catalogue with
`hg::python::service_catalogue(wrapper)` from `<hg/python/service_catalogue.hpp>`.
Hold the GIL when calling it. The returned reference remains valid while the
Python wrapper lives.

`PythonScalarConversions::add_python_type` associates a Python class with a
scalar type. Lookup follows the Python method resolution order. Register the
corresponding Python-to-scalar conversion before values of a new scalar type
are wired. Registrations retain their Python classes and last for the process.
Extensions register scalar conversion operations once with
`scalar_conversions().add<SemanticClass>(PythonScalarOperations{...})`.
The class must derive from `ScalarType`. Registration applies to every descriptor
whose exact C++ class is `SemanticClass`, across schemas and runtime layouts.
The record supplies independent `from_python`, `accepts_python_value`,
`to_python`, and `to_python_view` callbacks. Omitted callbacks use the existing
conversion behavior. `accepts_python_value` lets a scalar provider identify its
Python input shape when `run_graph` distinguishes a scalar constant from a tick
sequence. It recognizes shape only; `from_python` validates and converts the
value. Without this callback, provider inputs are treated as one scalar value.
Presentation contexts cannot override input recognition.
Duplicate class registration returns `false`. Each conversion object owns one
`ScalarDispatch<PythonScalarOperations>` and uses its
[per-action selection rules](scalar-api.md#optional-operations). Python-to-scalar
lookup and input recognition use the expected semantic type; conversion to
Python uses the value's runtime type.

`PythonToScalar` callbacks receive the expected semantic type, including generic
types, and return an owning `ScalarValue<>`. The callback validates compatibility
and selects the result's concrete semantic and runtime types. Scalar-to-Python
callbacks receive the actual value and its runtime type.

`from_python_handler()` includes registered class callbacks. Callers that cache
a handler pass the expected type when invoking it. When lookup returns null,
call `from_python(type, ...)` for structural conversion.

Scalar-to-Python-view callbacks provide callback-scoped representations for
direct `@node` arguments. Borrowed views must check the supplied callback lifetime
and generation. When no view callback applies, conversion uses the ordinary
scalar-to-Python handler. Register callbacks during extension module
initialization, before affected values are exposed to Python.

Extensions register decorator options with
`hgraph._register_node_option_parser(name, parser, default=...)`. A parser
returns a `PythonScalarConversionContext` containing scalar presentation
overrides. Importing the extension installs its parser and optional process
default. Core bindings store and apply conversion contexts; the extension owns
option names, accepted settings, and representation-specific dependencies.

Node decorators combine the defining function's `__hg_node_options__` module
dictionary with explicit decorator options. Explicit options take precedence.
The resulting context remains attached to the node definition through generic
specialization and lifecycle registration. Compiled nodes share the converter
registry and retain their presentation overrides. Unspecified conversions use
the process defaults, then the registered scalar handlers. `run_graph` capture
uses the process defaults.

Presentation overrides apply recursively to nested scalar values. Identity
caching is bypassed for affected schemas and collections so a representation
created for one node cannot reach a node that selected another representation.
Contexts do not override Python-to-scalar conversion.

Native node declarations use `hg::python::PythonObject` to constrain a scalar
variable to Python-object values. User-defined Python classes represented by
Python-object scalars match the root `object` bound:

```cpp
using PYOBJECT = hg::ScalarVariable<"PYOBJECT", hg::python::PythonObject>;
hg::In<hg::TS<PYOBJECT>> input;
```

Python-to-scalar conversion during wiring receives a temporary allocator. A
conversion whose result can retain shared storage beyond wiring must allocate
that storage from a longer-lived owner or the current runtime allocation context.

For exact, unmapped built-in Python collection arguments, the bindings record the
structural source type and retain the Python value for conversion. Tuples and
lists with at most 16 items preserve each position's type. For longer sequences,
the bindings inspect the first 16 items. When those items have the same source
type, the descriptor records one item type, independent of sequence length.
Otherwise, inference uses the receiving declaration and the Python value.
The same rule applies to nested sequences. Empty collections use the receiving
declaration or other arguments to determine missing item types. Each wiring
call inspects the current value, including after mutation.

Homogeneous List inference inspects at most 16 items per sequence. Conversion
constructs every item using the resolved destination type and rejects values
its converter cannot accept. Fixed Tuple declarations check the complete arity
and each positional type. Sampled source types require value-based inference
when uninspected items can affect resolution, which excludes that resolution
from caching. Complete structural source types contribute to operator
resolution cache keys. Collection subclasses, custom mappings, and cyclic
collections also use value-based inference when their types provide
insufficient information.

Use the engine's [scalar inference registry](scalar-api.md#scalar-inference)
when a Python value needs a receiving declaration to infer its native type.
Register the pair of the source's Python-object scalar runtime descriptor and the
extension's destination scalar descriptor class. The extension's Python bindings
own these callbacks and acquire the GIL before accessing Python objects. The same
registration supports extension values nested in built-in scalar collections.
Dispatch uses the original Python value's runtime type. Register before wiring
values that require the conversion. Provide type-only inference
when the source type contains every fact needed to resolve the destination;
use value-based inference when values such as column names determine its type.

Type-only callbacks use `python_collection_source(source_type)` from
`<hg/python/scalar_conversion.hpp>` to inspect collection structure. The returned
`PythonCollectionSource` identifies the original Python class through
`python_type`. Its `visit()` selects `PythonSequenceSource`, `PythonSetSource`,
`PythonHomogeneousSequenceSource`, or `PythonDictionarySource`. Sequence `items`
retain positional types; homogeneous sequence `item_type` records the common
type of the first 16 items in a longer sequence. Set `items` retain distinct
item types; dictionary `entries` retain distinct key/value type pairs. Child
types can carry nested collection structure. A callback must return
`std::nullopt` when a homogeneous sample leaves facts required for resolution
unknown. A null descriptor means the source has no collection structure
recorded, so the callback can request value-based inference.

Python wiring points are temporary proxies used while a graph is being
constructed. They expire when graph construction returns.

## Feedback

`Feedback(time_series_type, name="")` owns the native `Feedback<TS_T>` wiring handle.
Its `output` property returns a Python wiring point; `bind(value)` assigns the native
capture sink once. The wrapper retains the graph's Python wiring lifetime and checks it
before accessing the handle. Binding also checks the active owning graph.

`feedback(value, name="")` uses native type inference and returns the delayed wiring
point. `hgraph.operators.feedback` aliases `hgraph.feedback`. Both forms use the existing
[feedback source and sink](evaluation.md#feedback). The
[public contract](../../user/reference/sources.md#feedback) defines types, timing, and
lifetime.

## Python wiring requirements

Python node and graph decorators register `requires=` through the native
`WiringTemplate::requirement(WiringArguments)` hook. The callback reads native scalar
values or resolved input types by parameter name and type mappings by variable.
It accepts with `True` and rejects with `False` or a diagnostic string.

The callback receives a borrowed view that expires on exit, including exception
exit. It reads the original `WiringArguments` so native scalar-read tracking and
lazy variable resolvers remain active. Type descriptors obtained from the view own any retained
type mappings independently of its callback lifetime. Python callback ownership follows
the existing definition and compiled-template lifetime rules.

## Higher-order graphs

`map`, `mesh`, `switch_`, and `reduce` accept decorated Python graph definitions and use
the engine's normal C++ implementations. `map`, `mesh`, and `switch_` also accept
ordinary callables. Native boundary inference supplies their input types; wiring
the body determines the output. The binding retains callable captures through
deferred compilation without adding runtime adapter nodes. An explicit `-> None`
annotation declares a sink. Pass a time-series point from the enclosing graph as a
branch argument with `pass_through(point)` when each branch shares it. Scalar, node,
and graph closure captures remain available.

```python
@hgraph.graph
def branch(key: hgraph.TS[int], value: hgraph.TS[float]) -> hgraph.TS[float]:
    return scale(value)

mapped = hgraph.map(branch, values, __key_arg__="key")
```

Map and mesh accept positional and named arguments. `pass_through(value)`
passes a complete time series to every branch. Their key and key-set selectors
use `__key_arg__` and `__key_set_arg__`.

`mesh()[key]` selects a branch from the current mesh.
`mesh("name")[key]` selects a named enclosing mesh. A mesh definition accepts
`name="name"`.
During graph wiring, `if mesh():` tests for any enclosing mesh and
`if mesh("name"):` tests for a matching named mesh. The check creates no
dependency and does not require the mesh output type.

Switch cases use a dictionary. A tuple groups keys that use the same graph, and
`DEFAULT` supplies the fallback graph:

```python
selected = hgraph.switch_(key, {(1, 2): first, 3: second, hgraph.DEFAULT: fallback}, value)
```

`hgraph.reduce(reducer, values, default=...)` uses the native
[reduce implementation](reduce.md). The binding specializes scalar-or-time-series
graph inputs to the dictionary's ordinary-guarantee item type before native signature
validation. For an undecorated callable, it creates a Python graph definition whose two
inputs and output use that item type. The callable receives wiring points during graph
construction. A private sentinel distinguishes an omitted default from explicit `None`.
See the [public contract](../../user/reference/higher-order.md#reduce) for defaults
and result types.

`@hgraph.dispatch` declares an input/output contract for runtime type selection.
Its function body is not called. Register decorated graph or node definitions
with `overload`; the declared input type is the fallback when an implementation
accepts it:

```python
@hgraph.dispatch
def choose(value: hgraph.TS[Base]) -> hgraph.TS[str]: ...

@choose.overload
@hgraph.compute_node
def base(value: hgraph.TS[Base]) -> hgraph.TS[str]:
    return "base"

@choose.overload
@hgraph.compute_node
def derived(value: hgraph.TS[Derived]) -> hgraph.TS[str]:
    return "derived"

result = choose(value)
```

Construct an explicit implementation list with
`choose = hgraph.dispatch(signature_function, [base, derived])`. Dispatch accepts
positional and named arguments and selects on covariance-capable time-series
inputs. An unmatched runtime type raises `IndexError` if no fallback
implementation applies. Other matching and output rules follow
[runtime dispatch](operators.md#runtime-dispatch).

Map, mesh, and switch support source and sink branch graphs. A sink call returns `None`.

## Runtime boundary

The `hg` engine does not depend on Python, nanobind, Python object ownership,
the Global Interpreter Lock (GIL), or Python exception types. The Python runner
releases the GIL while native graph evaluation runs. Each Python node callback
acquires it for argument conversion, callback execution, and output
conversion.

C++ nodes that call Python APIs use the Python wrapper: `hg::python::node<Definition>()`
for aggregate declarations, `hg::python::node(callable)` for callable nodes, and
`hg::python::node(definition)` for runtime-signature nodes. The wrapper acquires
the GIL for evaluation, cancellation, start, invalidation, stop, and finalization callbacks.
Exceptions from evaluation propagate through graph execution unless the node
or an enclosing graph invocation uses
[`try_except`](../../user/reference/nodes.md#captured-node-exceptions).
Its Python binding calls the same operator and capture implementation as C++.
`NodeError` uses the native scalar schema conversion registered to a Python
frozen dataclass. The engine retains no Python exception object in that value.
Exceptions from start propagate through graph execution. Invalidation exceptions
propagate unless an enclosing graph invocation captures them.
Since stop and finalization are `noexcept` engine callbacks,
pending Python exceptions from them are reported through `sys.unraisablehook`
after cleanup. Runtime-signature definitions wrapped this way must not be
declared `final`.

The current package does not expose dynamic Python node inputs.

Python definition wrappers retain their callbacks. A wired runtime graph also
retains each Python node callback that it uses. Destroy these graphs before
shutting down the Python interpreter.

The package registers interpreter cleanup with `atexit`. After the package's
other cleanup callbacks run, cleanup calls
`PythonScalarConversions::release_python_references()` and drains deferred
Python releases while holding the GIL. Registry cleanup detaches every retained
Python reference before releasing any of them. Native types and conversion
dispatch tables remain available to finalizers. Cleanup is idempotent and runs
after application callbacks registered after package import; graph execution
must finish before it runs.
