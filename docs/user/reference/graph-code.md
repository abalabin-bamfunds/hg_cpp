# Graph declarations and calls

To reuse connected calculations, define graph functions and call them from other
graph code. These calls construct connections without creating a runtime graph
boundary; node callbacks perform the calculations later, during evaluation.

## Declarations

To package a calculation for reuse and check the inputs it accepts, declare a graph
function with the appropriate parameter and result types:

| Purpose | Python | C++ |
| --- | --- | --- |
| Composable graph | `@graph` | Ordinary graph function |
| Checked, named graph boundary | `@graph` | `graph(callable)` |
| Changing integer input | Plain `int` or explicit `TS[int]` | `wp<TS<i64>>` |
| Scalar-only input | `Scalar[int]` | Scalar parameter on a checked graph template |
| Inferred output | Plain scalar return annotation declares `TS` | Inferred callable return |
| No output | `-> None` | `void` |

Python plain graph annotations accept fixed scalars or matching `TS` connections.
Explicit time series parameters also accept compatible scalar arguments. Graph
parameters preserve scalars through forwarding; node time series inputs lift
them through `const_`. Passing `const_(value)` explicitly preserves a time-series
argument. An explicit `TS` return
requires a connection; a plain scalar return can also lift a returned scalar through
`const_`. C++ plain functions receive exactly the arguments from their callers.
Checked C++ graphs declare time series parameters with `wp<>`.

A graph call expands its body into the current graph. Equal output-producing node calls
normally reuse one wired node when their definition, resolved types, inputs, state
types, and scalar arguments match. Outputless calls are not reused. Sharing an existing
connection reuses that connection. `map`, `mesh`, and `switch_` create runtime inner
graphs; an ordinary graph call does not.

## Arguments

When a call has several inputs or configuration values, named arguments make their
roles explicit. Python follows its usual positional, named, positional-only, and
keyword-only parameter rules. C++ uses `"name"_n = argument`; import `hg::literals`
for `_n`. Checked C++ declarations can label parameters with
`wp<TS<i64>, "reading"_n>` or provide parameter names when declaring a template.

A scalar argument is fixed during construction. A time series argument supplies a
connection whose current value can change. A scalar can be lifted to a constant time
series where the receiving signature permits it.

For C++ initial collection values, pass `hg::Literal{...}` or use braces in a
named argument. See [initial values in wiring](literals.md#initial-values-in-wiring)
for type selection, ownership, and forwarding.

### Positional-only parameters

To keep a fixed input's name available for named variadic arguments, declare
that input positional-only. Python uses `/` in the function signature. C++
uses `{"value"_n, positional_only}` in the parameter-declaration list of a node,
graph, or operator. Other parameters continue to accept named arguments.

For example, `copy_with` declares its source positional-only, so
`copy_with(source, value=replacement)` replaces the field named `value`.
C++ spells this call `copy_with(source, "value"_n = replacement)`.
An omitted positional-only input uses its declared default or fails wiring.

## Optional arguments

If a caller needs a calculation to accept an unavailable input, `opt(point)`
requests an optional receiving parameter. It creates no node and supplies
no fallback. It leaves the original connection unchanged. A receiver that requires a
current value rejects that request.

A plain optional parameter accepts an absent scalar or an optional time series input.
Node code receives absence when no value exists. Graph code receives the supplied scalar
or optional connection. See [nodes](nodes.md).

Pass `None` in Python or `std::nullopt` in C++ to supply an absent scalar.
Absence contributes no type inference; the destination must resolve from its
declaration, specialization, or other arguments. An explicit absence overrides a parameter's
default. A C++ `std::optional<T>{}` retains its declared `T` for inference.

To pass only available dictionary items, use `valid_items(point)` with an accepting
filtered dictionary input. See
[collection input views](input-views.md#collection-views).

## Context inputs

To share a named dependency through an enclosing C++ graph scope, request a context
input with `In<TS_T, "name"_n, context>`. A graph parameter can
request the same binding through `wp<TS_T, "name"_n, context>`. `with_context("name"_n =
point, callable)` establishes a lexical binding while constructing the callable's graph.
Python declares the same input with `CONTEXT[TS[T]] = None` and uses `with point as name:`
to bind the point under the local variable name:

```python
@hgraph.compute_node
def add_offset(value: hgraph.TS[int], offset: hgraph.CONTEXT[hgraph.TS[int]] = None) -> hgraph.TS[int]:
    return value.value + offset.value

@hgraph.graph
def graph(value: hgraph.TS[int], source: hgraph.TS[int]) -> hgraph.TS[int]:
    with source as offset:
        return add_offset(value)
```

The nearest binding wins. A named argument supplied directly to the receiving call takes
priority over the lexical binding. Context parameters are keyword-only; positional
binding is rejected. Python selects the context name from the `as` variable after Python
assigns it. When the point has multiple changed local aliases, construction fails as
ambiguous.

Scalar bindings become constant time series. An incompatible nearest binding fails
during construction, including when an outer scope has a compatible binding.
See the [shared-input example](../guide/advanced-graphs/sharing.md#context-time-series).

Python nodes can request a context's current scalar value with `CONTEXT[T]`.
Use `CONTEXT[T | None] = None` when the context may be absent; a missing
`CONTEXT[T] = None` is a wiring error. The default `None` marks context injection;
the annotation determines whether absence is allowed. `CONTEXT[TS[T]]` retains
input-view access. Graph functions forward scalar contexts as time-series
dependencies.
Scalar contexts are supported by `@node`, `@compute_node`, and graph functions.

When a valid Python context value implements the context-manager protocol, HG
enters it for the evaluation callback and exits it afterward. Multiple contexts
enter in parameter order and exit in reverse order, with Python exception cleanup
and suppression semantics. The callback receives its original argument rather
than the value returned by `__enter__`. Ordinary Python `with` statements in a
graph body execute during wiring; use `with point as name:` to bind a graph context.

## Generic signatures

To reuse a calculation across scalar types, declare a Python type variable with
`TypeVar("VALUE")` and use it in `TS[VALUE]` or a plain scalar signature.
Bind a TypeVar to `TimeSeries` for a complete time series type.
`definition[TS[int], ...]` specializes a generic graph by its resolved input types, as
required by `run_graph`.

Python generic functions such as `def identity[VALUE](...)` specialize by
their declared type variables: `identity[int]`. The order follows the function's
type parameter declaration, including variables used only in its output.
Explicit bracket arguments retain their supplied type, including references at
the root or inside collections.
See the [generic migration example](../how-to/migrate-from-hgraph.md#generic-definitions-and-type-arguments).

C++ `ScalarVariable<"VALUE">` declares a scalar variable and
`TimeSeriesVariable<"SERIES">` declares a complete time series variable. Explicit type
mappings use `type<VARIABLE> = type<ConcreteType>` on parameterized APIs. Repeated
occurrences share one mapping. Resolution fails when no compatible mapping or operator
overload exists.

When an extension supplies a resolved runtime type descriptor, C++ also accepts
`type<VARIABLE> = descriptor`. To select a guarantee explicitly, use
`G = TimeSeriesGuarantee::ordinary`, where `G` is a `guarantee_variable`
declaration. Type and guarantee mappings can share the same `[]`. Explicit
guarantees must satisfy their declared minimum; conflicting bindings fail wiring.

## Variadic parameters

If a graph accepts a variable number of arguments, use a variadic declaration to
capture them into one collection. Python bodies receive that
collection, rather than normal expanded `args` or `kwargs`.

| Capture | Python annotation | C++ declaration |
| --- | --- | --- |
| Homogeneous positional inputs | `*values: TSL[TS[int], SIZE]` | `wp<TSL<TS<i64>, SIZE>, var_args>` |
| Heterogeneous positional inputs | `*values: TSB[TS_SCHEMA]` | `wp<TSB<SCHEMA>, var_args>` |
| Named inputs | `**values: TSB[TS_SCHEMA]` | `wp<TSB<SCHEMA>, var_kwargs>` |

TSL capture requires matching time series item types. TSB capture permits scalars, which
become const time series, and uses positions or names as fields. Supplying a prebuilt
collection by the variadic parameter's name binds the whole collection. Node callbacks
receive a materialized collection view. Graph code receives wiring-time collection
access.

## Connection operations

To derive a result from connections, use arithmetic, comparisons, and graph Boolean
operations. These construct graph operations rather than reading current values.
A connection cannot be converted to a native Boolean; use `if_then_else` for changing
conditions. To check whether a call produces an output during construction, use
`point.has_output` in Python or `point.has_output()` in C++.

C++ `.as<TS<T>>()` supplies a checked type for an untyped connection. A checked
graph boundary needs a concrete output type; use `.as` when its return expression
otherwise retains an unresolved type variable. It does not perform a scalar conversion. Use [`convert`](library-numeric.md#convert) for that.
Python connections expire when construction returns; they are not runtime input views.
See [errors](../how-to/errors.md) for signature and overload failures.

### cast

To expose a derived value through a compatible base declaration, use `cast` with
the full result time series type. Downstream overload resolution uses that type.
For example, when `Add` and `Remove` derive from `Request`, select a common
declaration explicitly before merging their dictionaries:

```python
from hgraph import Bundle, TS, TSD
from hgraph.operators import cast, merge

merge(cast[TSD[str, TS[Bundle[Request]]]](adds),
      cast[TSD[str, TS[Bundle[Request]]]](removes))
```

```cpp
using namespace hg;

operators::merge(
    operators::cast[type<TSD<string, TS<Bundle<Request>>>>](adds),
    operators::cast[type<TSD<string, TS<Bundle<Request>>>>](removes));
```

The requested type must accept the source type. An incompatible cast or a cast
that requires checking a value's runtime subtype fails during wiring. Stronger
source guarantees are retained, including guarantees on contained time series;
requested guarantees are minimum requirements. Reference guarantees follow the
normal [observation rules](types.md#references).

The cast retains the source values, including derived fields, and its `opt` and
`valid_items` annotations. It reuses the source bindings without copying values.
If the input originally came from a scalar, the explicit cast forwards its result
as a time series argument.
Reference and collection adaptations use the normal wiring operations. C++
`.as<T>()` supplies a checked C++ view and retains its existing adaptation behavior;
use `cast` when downstream wiring must see a different semantic type.

### downcast

To access a derived scalar through a time series declared with its base type,
use `downcast` with the full result time series type:

```python
from hgraph import Bundle, TS
from hgraph.operators import downcast

adds = downcast[TS[Bundle[Add]]](requests)
```

```cpp
using namespace hg;

auto adds = operators::downcast[type<TS<Bundle<Add>>>](requests);
```

The default `unchecked=False` checks the runtime scalar type. A matching value
retains its derived fields. A type mismatch or invalid input invalidates the
result; a later matching value revalidates it. Checked narrowing adds one native
node. Shared scalar values retain their shared storage. When the declared source
type already satisfies the requested type, wiring uses `cast` directly.

Use `downcast[TYPE](value, unchecked=True)` when the caller has established that
every valid value has the requested subtype for the lifetime of the target. This
form performs no runtime subtype check. It preserves source bindings and applies
normal reference adaptation; TS-to-REF adaptation can create the usual
reference-making node. In C++, pass `"unchecked"_n = true` with
`using namespace hg::literals;`.

Checked narrowing supports covariant scalar `TS` types and returns a `TS` value.
To use its result as a reference, let normal reference wiring adapt the checked
output. REF narrowing requires `unchecked=True`, which supports covariant scalar
`REF<TS>` types. Both modes reject unrelated types and unsupported narrowing
forms during wiring. Requested guarantees are minima. Checked `TS` results retain
the observed source guarantee up to `final`, because a subtype mismatch can
suppress the first matching publication. Unchecked results retain source
guarantees through the normal [reference observation rules](types.md#references).

Both modes preserve `opt` and `valid_items` annotations. An explicit result type
keeps scalar-origin arguments in time series form for downstream wiring.
