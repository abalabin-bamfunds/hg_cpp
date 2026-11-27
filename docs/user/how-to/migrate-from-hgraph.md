# Migrate Python graph code from hgraph

HG uses the `hgraph` import package, with operators in `hgraph.operators` and
schema reflection in `hgraph.reflection`. Migrate application code explicitly
and retain its test assertions. A matching operator name alone does not establish
matching argument or update behavior.

## Imports and execution

Use these replacements for existing graph and test code:

| Existing call or import | HG replacement |
| --- | --- |
| `from hgraph import const` | `from hgraph.operators import const_` |
| Root imports of `add_`, `sub_`, `mul_`, `div_` | `add`, `sub`, `mul`, `div` from `hgraph.operators`, or graph arithmetic |
| `from hgraph import default` | `from hgraph.operators import default` |
| `from hgraph.test import eval_node` | `from hgraph import graph, run_graph` |
| `eval_node(graph_definition, ...)` | `run_graph(graph_definition, ...)` |
| `eval_node(node_or_operator, ...)` | Wrap the call in a concrete `@graph`, then call `run_graph` |
| `end_time=...` | `stop_time=...`, an exclusive boundary |

Use [captured results](../reference/testing.md#python-results) to preserve the
test's distinction between updates and skipped positions. Dense comparison
retains gaps. Sparse `.events` retains each publication's timestamp. Do not
remove `None` values from results when timing is part of the assertion.
See [execution options](../reference/execution.md#options) for start time,
duration, and service registration.

Access an `if_` result through `routed.true_value` and `routed.false_value`
instead of unpacking its wiring point. See [conditional routing](../reference/library-selection.md#if_).

## Time and outputless nodes

Use `hgraph.MIN_DT` for the engine's Unix epoch. Python's default simulation
start is `hgraph.MIN_DT + timedelta(microseconds=1)` because `MIN_DT` is
reserved before valid evaluation times. For fixtures that assert event
timestamps, pass an explicit `start_time` and use `timedelta` for the intended
spacing between updates. Omit `start_time` when the default simulation start is
appropriate.

Keep a legacy `@sink_node` for outputless input-view callbacks. Retain its
time-series parameter annotations and input-view access; omit its return
annotation or declare `-> None`:

```python
from hgraph import TS, sink_node


@sink_node
def report(value: TS[int]) -> None:
    print(value.value)
```

## Services

Keep `@service_impl(interfaces=...)` on the implementation. Create a
`ServiceCatalogue`, call `catalogue.register_impl(implementation, **configuration)`,
and pass `catalogue=catalogue` to `run_graph`. Move registration out of the client
graph. For a shared implementation, the catalogue reads its declared interfaces;
separate service claim registrations are unnecessary.

| Existing API | HG replacement |
| --- | --- |
| `@request_reply_service` | `@service` |
| `register_service(path, implementation, **configuration)` | `catalogue.register_impl(implementation, path=path, **configuration)` |
| `default_path` or a `None` path default | An explicit string default for the service's `path` parameter |
| `interface.wire_impl_inputs_stub(path)` | `interface.implementation_requests(path)` |
| `interface.wire_impl_out_stub(path, output)` | `interface.implementation_replies(output, path)` |
| `WiringGraphContext.instance().build_services()` | Service finalization performed by `run_graph` |

`path` is an ordinary scalar parameter. Declare it on the implementation when
the service requires it. Request/reply implementation requests contain a
dictionary for each named request parameter. Subscription implementation requests
are a `TSS[K]` directly, without the old one-field bundle.

Subscription keys require `TS[K, final]` or a stronger guarantee. For a
changing string key, keep the service key final and map a named service call over
the current singleton key set:

```python
from hgraph import TS, TSS, final, graph, subscription_service
from hgraph.operators import convert, map


@subscription_service
def value_by_name(key: TS[str, final]) -> TS[str]:
    ...


@graph
def value_for_key(key: TS[str]) -> TS[str]:
    keys = convert[TSS[str]](key)
    replies = map(lambda key: value_by_name(key), __keys__=keys)
    return replies[key]
```

`map` supplies each branch a constant key. An unchanged key keeps its client; a
changed or invalid key removes the old client, and revalidation subscribes again.
Register the implementation against `value_by_name` so service identity
stays the same across key changes.

Declare service type parameters in the function signature before using explicit
specialization. For example, migrate `ORDER = TypeVar("ORDER", bound=Order)` to
`def order_states[ORDER: Order](path: str) -> TSD[str, TSB[OrderState[ORDER]]]`,
where `Order` is the base schema.
`order_states[SingleLegOrder]` then binds `ORDER` in calls, catalogue registrations,
and implementation request/reply methods. Preserve each parameter's bounds in the
new declaration. Legacy free `TypeVar` annotations still support inference from
arguments. See the [service reference](../reference/services.md#generic-service-declarations).

## Python domain models

Keep Python-owned dataclasses as ordinary dataclasses. `TS[Model]` retains the
Python object; `TSB[Model]` derives a time-series schema from its readable fields.
Use `@schema` when the application requires HG's native Bundle storage.
See the [scalar reference](../reference/scalars.md) for the storage contract.

Import Stream APIs from `hg_adaptors.stream` instead of `hgraph.stream` or
`hgraph.stream.stream`. `TSB[Stream[Model]]` adds status and message fields to
the lifted payload. The payload dataclass remains Python-owned. See
[Stream status and payloads](../extensions/stream.md).

Replace collection `.from_ts` calls with `combine` and an explicit output type:

| Existing construction | HG replacement |
| --- | --- |
| `TSB[Model].from_ts(left=left, right=right)` | `combine[TSB[Model]](left=left, right=right)` |
| `TSL[TS[int], 2].from_ts(left, right)` | `combine[TSL[TS[int], 2]](left, right)` |
| Construct a Python dataclass from changing arguments | `combine[TS[Model]](*args, **kwargs)` |
| Convert a complete ordinary-field bundle to its dataclass | `convert[TS[Model]](bundle)` |

Replace `hgraph.nodes.make_tsd(key, value)` with
`collect[TSD[Key, Value]](key=passive(key), value=value)`. Import `collect` from
`hgraph.operators` and `passive` from `hgraph`. `Value` can be a scalar or
composite time series, such as `TSB[Price]`. Composite value updates contribute
their changed fields and items to the selected key. Omitting `passive` also
allows key-only updates to sample the current value.

Use [`copy_with(value, field=replacement)`](../reference/library-collections.md#copy_with)
to replace named fields without changing the original value. Python also accepts
`value.copy_with(field=replacement)`. For a TSB, unchanged fields retain their
wiring points.

For example, this test replaces bundle construction and test execution while
keeping the expected updates explicit:

```python
from dataclasses import dataclass

from hgraph import TS, TSB, graph, run_graph
from hgraph.operators import combine, convert


@dataclass(frozen=True)
class Quantity:
    amount: float
    unit: str


@graph
def quantity(amount: TS[float], unit: TS[str]) -> TS[Quantity]:
    fields = combine[TSB[Quantity]](amount=amount, unit=unit)
    return convert[TS[Quantity]](fields)


result = run_graph(quantity, [1.5, None, 2.0], ["kg", "lb", None])
assert result == [Quantity(1.5, "kg"), Quantity(1.5, "lb"), Quantity(2.0, "lb")]
print(result)
```

Output:

```text
[Quantity(amount=1.5, unit='kg'), Quantity(amount=1.5, unit='lb'), Quantity(amount=2.0, unit='lb')]
```

Constructor parameters and readable fields can differ. Use
`combine[TS[Model]]` for constructor-only `InitVar` arguments, custom
constructors, or computed overrides. It calls the Python class normally and
preserves omitted defaults and default factories. Conversion from a complete
bundle currently requires ordinary fields; descriptor-backed `InitVar` fields
and stored `init=False` fields require explicit construction.

Pass an explicit scalar `None` to supply absence to an optional constructor
parameter. Omitting the argument selects its default instead. The destination
type must resolve from annotations or other arguments; `None` contributes no
type inference. A supplied invalid time series waits for validity and does not
select a default.

## Generic definitions and type arguments

Use Python generic function declarations to define the order of explicit type
arguments. Declaration order includes variables used only in the output:

```python
from hgraph import TS, graph, run_graph


@graph
def select[VALUE, KEY](key: TS[KEY], value: TS[VALUE]) -> TS[KEY]:
    return key


result = run_graph(select[str, int], [4, 9], ["a", "b"])
assert result == [4, 9]
print(result)
```

Output:

```text
[4, 9]
```

Declare a type-valued scalar as `type[T]` or `type[TS[T]]`. Set its default to
`AUTO_RESOLVE` from `hgraph` when other arguments or explicit specialization
should determine its value. Graph bodies and node callbacks receive the
resolved Python annotation. Explicit type values must agree with the other
arguments. Matching and inference use the native C++ type resolver.

Replace named specialization such as `conversion_ratio[NUMBER:tp]` with
`conversion_ratio[tp]` after declaring the function's type parameters explicitly:

```python
def conversion_ratio[NUMBER: (int, float)](
    fr: TS[Unit], to: TS[Unit], tp: type[NUMBER] = AUTO_RESOLVE,
) -> TS[NUMBER]:
    ...
```

Supply the complete type argument list in declaration order. Partial and named
specialization are unsupported. Use the resolved `tp` when constructing a
concrete type inside the graph body, for example `TSL[TS[tp], 3]`.

Scalar defaults, including type-valued defaults, apply to direct calls, selected
operator overloads, and graphs passed to higher-order operators. An optional
scalar default such as `value: T | None = None` leaves `T` to resolve from other
arguments or specialization. Defaults for explicit time-series parameters are
not registered in native signatures; supply those arguments explicitly through
native higher-order operators.

Existing graph declarations using ordinary `TypeVar` annotations retain
specialization by complete input types, such as `identity[TS[int]]`.
`DEFAULT` continues to select the default switch case.

## Node state, output, and reflection

`STATE[Factory] = None` requests per-node Python state. `TSB_OUT[Schema] = None`
requests the node's retained bundle output as a read-only input view and checks its
type against the resolved result. Publication uses the returned delta. Invalid input
and previous-output `.value` accesses return `None`; valid collection values remain
read-only views. Copy them before modifying or retaining them.

Use `hgraph.reflection.parsed_signature(definition)` when an application inspects
normalized engine types. It returns `.input_types` and `.output_type`, including
unresolved variables and explicit specialization. `inspect.signature` returns the
original Python annotations. Compare `schema_type(dereference(bundle))` when a check
is about the schema rather than the bundle's guarantee.

For `requires=`, read scalar arguments by name from the callback's mapping-like view.
Read type mappings by their type variables. Return `True`, `False`, or a rejection
message. See [wiring requirements](../reference/operators.md#wiring-requirements).

## Named contexts

Give each lexical graph context the name requested by its consumers. Replace
`with position.instrument:` with `with position.instrument as context:` when
the receiving parameter is named `context`. Lookup uses that name.

Declare an optional scalar context as `context: CONTEXT[T | None] = None`.
`CONTEXT[T] = None` requires a binding. Python context-manager activation lasts
for each evaluation callback. See [context inputs](../reference/graph-code.md#context-inputs)
for lookup, override, and activation rules.
