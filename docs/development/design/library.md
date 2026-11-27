# Standard library

## Public surface

C++ graph code includes `<hg/library.hpp>` and links `hg::library`. Python
graph code uses `hgraph.operators`. Both surfaces expose native library operators
and the engine's `const_`, `default_`, `getitem`, `getattr`, `map`, `mesh`, and
`switch_` operators. All use normal overload resolution.

```cpp
#include <hg/library.hpp>

using namespace hg;

const auto calculate = graph([](wp<TS<double>> x, wp<TS<double>> y) {
    return (x + 2.0) * y;
});
```

```python
import hgraph

@hgraph.graph
def calculate(x: hgraph.TS[float], y: hgraph.TS[float]) -> hgraph.TS[float]:
    return (x + 2.0) * y
```

## Scalar operators

Built-in operands can be scalars or time series. Numeric operands have exact
types; an integer operand does not convert to double to match an overload.

| Operators | Supported scalar types |
| --- | --- |
| `add` | `i64`, `double`, `timedelta_t`, `string`; date or timestamp plus duration in either order |
| `sub` | `i64`, `double`, `timedelta_t`; date or timestamp minus duration; two dates or two timestamps produce a duration |
| `mul` | `i64`, `double`; string or symbol repeated by an `i64` in either order; duration scaling |
| `div` | `i64`, `double`; result is `double`; duration scaling or ratio |
| `divmod` | `i64`/`i64` and `double`/`double`; fixed two-item TSL of floor quotient and remainder; ordinary root guarantee |
| `floordiv` | `i64` to `i64`, `double` to `double`, duration ratio to `i64` |
| `lshift`, `rshift` | `i64` |
| `ln` | `double`; positive input |
| `mod` | `i64` to `i64`, `double` to `double` |
| `pow` | `i64` to `i64`, `double` to `double` |
| `round` | `double`, with an optional decimal digit count; result is `double` |
| `sign` | `i64`, `double` |
| `neg`, `pos`, `abs` | `i64`, `double`, `timedelta_t` |
| `eq`, `ne` | Compatible values of an equality-comparable scalar type |
| `lt`, `le`, `gt`, `ge` | `i64`, `double`, `string`, `date_t`, `time_of_day_t`, `date_time_t`, `timedelta_t` |
| `and_`, `or_`, `not_` | `bool` |

Numeric `div` overloads for `i64` and `double` also accept a required scalar
`DivideByZero` argument. The policy is read only for a zero divisor; the existing
two-argument overloads retain error behavior. `NONE` emits no update and retains the
last output value. This policy does not apply to duration division, `floordiv`, or
`mod`.

Generic `eq` and `ne` overloads accept two time series of the same
equality-comparable scalar type. Each operand can also be a scalar of that type.
When a scalar requires registered inference to determine its type, another
operand or an explicit type argument can supply the needed type information.

Timestamp subtraction produces a duration. Timestamp minus duration produces a
timestamp. Integer, timestamp, and duration arithmetic wraps at the underlying integer
width. Negation and absolute value of the minimum integer or duration return
that same minimum value. Floating-point arithmetic uses normal C++ operations.
String concatenation, text repetition, string comparison, and substring search process
UTF-8 bytes, including embedded NUL bytes. Character operations follow the
[text rules](#text-operations). Temporal operators are native C++ overloads.
Python `datetime.date`, `datetime.time`, `datetime.datetime`, and `datetime.timedelta` map to
`date_t`, `time_of_day_t`, `date_time_t`, and `timedelta_t`; datetime values use timezone-naive UTC conversion.

The operator behavior and supported temporal fields are specified in the public
[numeric reference](../../user/reference/library-numeric.md) and
[temporal reference](../../user/reference/library-temporal.md).

`convert` requires an explicit full result time-series type:

```cpp
operators::convert[type<TS<double>>](integer_value);
```

The built-in overloads convert between `i64` and `double`. Converting `double`
to `i64` truncates toward zero; NaN raises `domain_error`, and infinities or
values outside the `i64` range raise `overflow_error`. The public operator
accepts overloads for other source time-series types, including collections;
each overload's output must be compatible with the requested result type. The
engine declares the operator identity; `hg::library` supplies the conversion
overloads.
Usually the requested type only checks compatibility; scalar Dict to TSD
conversion also uses its requested root and item guarantees. See
[collection conversion](#collection-conversion-and-construction) for the
collection overloads.

Date construction, date arithmetic, and temporal parsing follow the
[temporal reference](../../user/reference/library-temporal.md). Date arithmetic
rejects a result outside the `date_t` day-count range. Date subtraction rejects a
duration outside the signed 64-bit microsecond range.

Required operands gate evaluation. Their invalidation invalidates the result,
and revalidation permits another calculation. Equal results from ordinary
inputs still produce ticks. Required calculations propagate the weakest
observed input guarantee; output publication enforces it. Reference inputs
follow the [reference guarantee rules](type-system.md#reference-guarantees).

Scalar-only calls, except string concatenation, use the same node implementations
and evaluate once in the first cycle. Required calculations infer a `const`
output. Compilation retains the calculation node. Scalar-only string
concatenation currently calculates during wiring and returns `const_`.

## Range membership

`in_range(value, lower, upper, closed)` tests an ordered value against two bounds.
The [range contract](../../user/reference/library-numeric.md#in_range) defines supported
types, endpoint choices, and invalidity. Built-in implementations select their
comparisons during wiring and perform one node evaluation per input change.
Extension libraries can register overloads for their scalar types.

## Optional arithmetic

`opt()` selects optional overloads. Addition substitutes zero, or the empty
string, for invalid operands. Multiplication substitutes one. These overloads
accept two optional operands and produce ordinary outputs. Marking either
operand optional selects that behavior for both operands.

```cpp
auto total = opt(x) + opt(y);
auto product = opt(x) * opt(y);
auto with_fallback = operators::default_(x, 10.0) + y;
```

Time series calls do not schedule on start. An input change can calculate a
result while either operand is invalid. No input change means no calculation.
`default_()` supplies a caller-selected fallback; it does not select optional
arithmetic. Other arithmetic operators reject `opt()` arguments.

## Collection conversion and construction

The [`copy_with` operator](../../user/reference/library-collections.md#copy_with)
replaces named fields through the normal overload interface. TSB replacement
constructs a free collection during wiring. Scalar overloads construct a new
value from the source and replacement inputs.

`convert[OUT](value)` copies the current value into the requested time series
shape. C++ uses `convert[type<OUT>](value)`; Python uses `convert[OUT](value)`.
The collection overloads support these conversions:

| Source | Result |
| --- | --- |
| `TS<V>` | Singleton `TS<List<V>>`, `TS<Set<V>>`, or `TSS<V>` |
| `TS<List<V>>` | Fixed `TSL<TS<V>, N>` or `TSS<V>` |
| `TS<List<K>>` | `TS<Set<K>>` |
| `TS<Set<K>>` | `TS<List<K>>` or `TSS<K>` |
| `TSS<K>` | `TS<List<K>>` or `TS<Set<K>>` |
| `TSL<TS<V>, N>` | `TS<List<V>>` |
| `TS<Dict<K, V>>` | `TSD<K, TS<V>>` |
| `TSD<K, TS<V>>` | `TS<Dict<K, V>>` |
| `TS<Bundle<SCHEMA>>` | Named TSB with matching scalar-valued fields |
| Named TSB with scalar-valued fields | `TS<Bundle<SCHEMA>>` |

Python uses `tuple[T, ...]` for scalar List annotations and `frozenset[T]` for
scalar Set annotations. See the
[Python type mappings](python.md).

Scalar collection conversion retains exact item types. The result type
distinguishes converting collection items from wrapping the complete collection
as one item. Converting a List to a Set removes duplicate items. Converting a
Set or TSS to a List does not define item order.

Set items and dictionary keys must support hashing. List-to-TSL conversion
requires exactly `N` items and reports a size mismatch during evaluation.
Bundle fields match by name and use directional scalar compatibility. An
absent optional scalar field invalidates its destination TSB item.
Bundle-to-TSB conversion resolves field indices during wiring.

Conversions to scalar collections or a scalar Bundle require a valid root and
valid immediate time series items. Sparse TSL-to-List conversion includes only
occupied indices; an empty sparse TSL produces an empty List. Other conversions
require a valid source value. Conversions propagate the weakest observed input guarantee by default.
Scalar Dict to TSD conversion can instead request `deduplicated` on the TSD
root or its items. The scalar Dict input keeps its guarantee; the TSD output
applies the requested guarantee during normal item mutation. Each requested
result must accept the resolved output type. Publication and invalidation use
the destination's normal mutation rules.

`combine[OUT](...)` requires an explicit result type with compatible items.
Scalar arguments become const time series when needed.

| Result | Arguments and behavior |
| --- | --- |
| Fixed TSL | Positional arguments; constructs a free collection during wiring |
| Named TSB | Named arguments; constructs a free collection during wiring |
| `TS<List<V>>` | Positional arguments; publishes their current values in argument order |
| `TSS<K>` | Positional arguments; maintains their distinct current values |
| `TS<Bundle<SCHEMA>>` | Named arguments; publishes fields in schema order |

For example:

```cpp
auto pair = operators::combine[type<TSL<TS<i64>, 2>>](x, y);
```

For an empty TSL, pass a typed empty pack as `"values"_n = tsl<TS<i64>>()`.

Free TSL and TSB items alias the supplied time series and retain their normal
validity and change information. These forms add no copying node or owned item values.
The requested guarantees must be compatible with the free collection.
TSB construction uses the result schema's declaration order, including inherited
fields. Omitted fields bind to typed `nothing` series. Unknown field names and
incompatible supplied field types are wiring errors.
Validity requirements are opt-in: a consuming node declares `all_valid` when
it needs every immediate item to be valid. Collection materialization follows
the normal [free-collection wiring rules](graph-wiring.md).

Scalar snapshot and TSS forms require every supplied unmarked argument to be
valid. Invalid `opt()` arguments are omitted. A Bundle permits omission only
for optional schema fields; a required field cannot receive an `opt()` argument.
Missing required fields and incompatible item types are wiring errors.
Input changes schedule evaluation; these forms do not schedule on start.
Scalar snapshots with optional arguments have ordinary output guarantees.

`combine(columns)` infers a TSD of bundles from a nonempty TSB of dictionaries
with one common key type. It preserves field names and uses the union of input
keys. Missing keys and invalid values produce invalid bundle fields. An output
key remains present while at least one input dictionary contains it.

Wiring adapts the input dictionaries to dictionaries of references. One node
maintains bundle fields containing those references. Initialization and
whole-dictionary changes sample the dictionaries; other changes process affected keys only.
Ordinary target updates propagate through the
[reference representations](time-series-references.md#collection-item-selection)
without evaluating the node. The public result exposes the referenced values
through ordinary collection adaptation.

## Collection accumulation and emission

`collect[OUT](value, reset=...)` accumulates valid value ticks into a scalar
List, scalar Set, or TSS. Dictionary results use
`collect[OUT](key=key, value=value, reset=...)` and support scalar Dict and TSD
outputs. The key input is passive: only a value tick inserts or replaces an
entry, and an invalid key ignores that value tick.

Collect requires an explicit result type. It supports ordinary and
deduplicated guarantees, including TSD item guarantees. It does not schedule
on start. Source invalidation preserves history. Any valid reset tick clears
history, regardless of its payload; a simultaneous valid value contributes
after the reset. Reset alone produces a valid empty collection.

Scalar collection results publish complete snapshots. Ordinary scalar Set and
Dict results publish even when insertion leaves the value unchanged;
deduplicated results suppress equal snapshots. TSS and TSD results publish
their normal membership and item changes.

`emit(value, reset=...)` publishes collection items as successive ordinary ticks.
The optional reset input discards pending items on a valid tick before accepting
the current input's new items. Reset alone publishes no event.

| Source | Events |
| --- | --- |
| `TS<List<V>>`, `TS<Set<V>>` | Every item in each new scalar value |
| `TS<Dict<K, V>>` | Every key-value entry in each new scalar value |
| `TSS<V>` | Added items |
| Fixed `TSL<TS<V>, N>` | Modified valid items |
| `TSD<K, TS<V>>` | Added or modified valid entries |

Dictionary events use the public `operators::key_value` schema, exposed as
`hgraph.KeyValue` in Python. Its `key` and `value` field types resolve from the
source dictionary. A downstream node can name the schema directly:

```cpp
const auto read_value = node(
    [](In<TSB<operators::key_value>> entry, Out<TS<operators::KEY_VALUE_VALUE>> output) {
        output.copy(entry->value);
    });
```

```python
@hgraph.compute_node
def read_value(entry: hgraph.TSB[hgraph.KeyValue]) -> hgraph.TS[int]:
    return entry.value.value
```

Both declarations use the native schema's identity. A separately declared
schema with the same field names is a different named type.

Other events are `TS<V>`. Emit publishes the first pending event immediately
and schedules remaining events one microsecond apart. New events append behind
pending events. Lists use index order; set and dictionary enumeration order is
unspecified.

Emit retains owning scalar snapshots until publication. Empty inputs,
removals, and invalidations contribute no events; input invalidation preserves
the output and pending events. Stopping the owning graph releases the queue
and its retained values. Emit infers its result type; an explicit result, when
supplied, must be compatible and have ordinary guarantees.

## Validity and tick selection

`valid(value)` reports root validity. `all_valid(value)` reports whether the
root and every immediate contained time series are valid, following the
[validity rules](time-series-validity.md#nodes). Both evaluate in the first
cycle, accept initially invalid inputs, and produce deduplicated Boolean
outputs. Reference arguments observe their targets through normal input
bindings.

`sample(signal, value)` copies the complete current value when a valid signal
ticks and `value` is valid. Changes to `value` alone do not schedule evaluation.
Invalidating either input preserves the last sampled output. The output has
ordinary guarantees, including its contained time series, so a later signal
can sample an unchanged value again. Copying uses the normal collection
mutation rules: unchanged set membership and already-valid empty dictionaries
do not publish another tick. Contained references copy reference values, not
their target values. See [output copying](node-api.md#output-parameters).

`dedup(value)` forwards changes through an output with at least the
deduplicated guarantee. Equality is exact and uses the scalar type's equality
operation; floating-point values use no tolerance. Inputs already observed as
deduplicated, final, or const are returned without adding a node. Invalidation
and revalidation follow the normal output rules. Collection outputs apply the
guarantee recursively and retain stronger contained guarantees.

`filter_(condition, value)` forwards changes while the condition is valid and
true. It preserves its output while closed. Opening publishes the current value
if it has changed since the last forwarding; repeated true condition ticks do
not republish an unchanged value. Reopening reconciles the complete collection,
including removals while closed. Input invalidation propagates while open.
The output retains the input's root guarantee up to `final`. Contained time
series are limited to that same guarantee because reopening can copy unchanged
items. A const input becomes final because its first forwarding can be delayed.

The predicate forms of [`until_true` and `freeze`](../../user/reference/library-selection.md#until_true)
use shared [nested graph execution](nested-graphs.md#node-definitions).
The `until_true` node forwards Boolean results and stops its inner graph after
true. `freeze` composes that result with its condition-based overload.
Argument binding and execution mode selection belong to the framework.

`gate(condition, value, buffer_length=max_i64)` retains each input tick while
the condition is invalid or false. Opening replays the oldest retained tick
immediately, then replays at most one tick per microsecond. New ticks join the
end of the queue. A valid reset tick discards retained ticks and cancels the
drain timer before handling a value tick in the same cycle. Reset preserves the
output and does not change the condition state. Closing pauses replay without
clearing the queue. Value
invalidation is retained as an event; condition invalidation closes the gate
and preserves its output and queue. An open gate with no queue forwards directly.
The positive `buffer_length` limits retained events; overflow raises an error.
Retained collection deltas require the matching output baseline. Input
references are dereferenced by normal input binding. The output guarantee is
limited to `final`.

`batch(condition, value, delay, buffer_length=max_i64)` collects valid scalar
input ticks into an owning `TS<List<V>>`. A condition opening publishes all
queued values immediately. While open, the first new value starts the delay;
the timer publishes all queued values together. Repeated true condition ticks do
not flush early. Closing cancels the timer but retains queued values; reopening
publishes them immediately. An invalidated value is not appended. Delay and
buffer length must be positive. Buffer overflow raises an error. The output
guarantee is ordinary.

`if_then_else(condition, true_value, false_value)` selects an input by reference.
Changing the condition exposes the selected input's current value. Updates to
that input remain observable without copying. An invalid condition or selected
input makes the observed result invalid. Updates to the other input and
repeated identical condition values do not publish additional ticks. Selection
applies to the whole collection. Both inputs must have a
[common time series type](type-system.md#time-series-guarantees).

These operators are available under `hg::operators` in C++ and `hgraph.operators`
in Python.

## Merge

`merge(values...)` requires at least one input. It merges compatible time
series of the same shape. With multiple inputs, it weakens the common output
guarantee to ordinary; one input is forwarded unchanged.

For scalar time series, each tick selects the leftmost valid input that
changed. If no input changes, the result keeps its previous value. An invalid
input is skipped. The result remains invalid until a valid input first ticks.

For collections, `merge` combines matching fields or items recursively. TSS
inputs produce the union of their keys. TSD inputs produce the union of their
keys and merge the corresponding values. TSB fields merge by name. TSL inputs
merge corresponding items and must have fixed size; sparse TSL inputs are not
supported. A named `values` argument can supply a prebuilt TSL of inputs.

The dictionary overload with `disjoint=true` requires distinct keys across its
inputs. It returns `TSD<K, REF<V>>` and forwards item references instead of
recursively merging values. One node processes membership and reference changes;
updates to referenced values reach consumers directly. Removals are processed
before assignments, including when a key moves between inputs in one cycle.
Invalidating an input withdraws its keys. The output becomes valid when an input
first becomes valid and remains valid when empty.

## Counting and lag

`count(value)` publishes `1` on the first valid input tick and increments on
each later valid tick. Invalidation invalidates the output and resets the
count; revalidation starts at `1`. It counts root ticks, not collection items,
and propagates the observed input's root guarantee. Incrementing uses the
`i64` wrapping policy described above.

`count(value, reset=reset)` clears the count on any valid reset tick. Reset
alone publishes zero; a simultaneous valid value tick publishes one. Reset
invalidation has no effect. This overload produces an ordinary output.

The [lag reference](../../user/reference/library-stateful.md#lag) defines
event-counted lag, including invalidation. Wiring returns the input for zero
lag and uses the single-value implementation for one-event scalar lag.
Collection lag counts root ticks. Other positive lags reuse tick capture and
replay to retain bounded event history without shifting stored values.

`random(trigger, seed)` emits one `double` in `[0, 1)` for each valid trigger
tick. Trigger invalidation invalidates the output without advancing the node's
generator. A supplied seed initializes a repeatable per-node sequence; an
omitted seed initializes from system entropy. Random calls do not
wiring-deduplicate, so each call owns an independent generator. Exact seeded
values are specific to the standard-library implementation.

## Analytical operators

`diff(value)` accepts `TS<i64>` and `TS<double>`. It subtracts the previous
valid input value from each current value. The first value after graph start or
input invalidation has no difference. Skipped cycles do not advance the
calculation; equal-valued input ticks remain separate events. The output has
the ordinary guarantee.

`clip(value, min_, max_)` accepts `i64` or `double` values. Each argument can
be a scalar or a time series of the matching type. It clamps each result to
the inclusive bounds. Required time series arguments gate evaluation;
invalidating any required input invalidates the output. When all
inputs are valid, `min_ > max_` raises an evaluation error. Time series
arguments propagate their weakest observed guarantee.
Floating-point bounds and values use ordinary comparisons.

`ewma(value, alpha, min_periods=0)` accepts `TS<double>` and scalar
configuration. `alpha` must be finite and in `[0, 1]`; `min_periods` must be
nonnegative. The first valid value seeds the average. Each later valid value
updates it as `average += alpha * (value - average)`. The operator suppresses
the first `min_periods` valid ticks and publishes on the next valid tick.
Invalidation invalidates the output and clears the average and warmup state;
revalidation starts a new average and repeats the warmup threshold. Skipped
cycles do not advance the state.
With zero warmup, EWMA retains the input guarantee. Positive warmup limits the
output guarantee for a `const` input to `final` because its only tick may be
suppressed. Other input guarantees are retained.
## Counted tick selection

`take(value, n)` forwards the first `n` valid input ticks, then preserves its
output. `drop(value, n)` skips the first `n` valid input ticks and forwards
subsequent ticks. `step(value, n)` forwards the first valid input tick and then
every `n`th valid tick: positions `0`, `n`, `2n`, and so on.

These operators count valid root ticks, not collection items. Equal ordinary
ticks count separately. Skipped cycles and root invalidation neither advance
nor reset the count. Revalidation resumes the existing count.

`take` propagates invalidation until its count is complete; later invalidation
preserves its output. `drop` propagates invalidation after forwarding begins.
`step` propagates invalidation independently of valid-tick selection, following
the normal [copying rules](node-api.md#output-parameters).

The first forwarded collection value includes changes made while ticks were
skipped. Each selected `step` tick copies the complete current collection,
including removals, rather than only the latest delta.
`take` forwards deltas. `drop` copies the complete value when forwarding begins
and forwards deltas afterward.

Counts are scalar arguments. `take` and `drop` require `n >= 0`; `take(value, 0)`
publishes nothing, and `drop(value, 0)` forwards every tick. `step` requires
`n > 0`; `step(value, 1)` forwards every tick. Invalid counts fail during wiring.
None of these operators schedules on start.

The [selection reference](../../user/reference/library-selection.md#take-drop-step)
also defines duration-based take and drop. The
[slice reference](../../user/reference/library-selection.md#slice_) defines
bounded, stepped tick selection through composition of these operators.

`take` retains the observed input type and its guarantees, except that a zero
count limits const guarantees to final. `drop` and `step` retain the observed
root guarantee up to final and limit contained guarantees to that same level.
 This permits complete-value copies of unchanged items after skipped ticks.

## Timed operators

`last_modified_time(value)` emits the input's latest update time on each valid
input event and invalidates with the input. Its output retains the input
guarantee.

`elapsed(value)` emits the duration between consecutive valid input update
times. The first valid event establishes the baseline without publishing.
Input invalidation resets the baseline and invalidates the output; the next
valid event establishes a new baseline. The output retains the input guarantee
up to final.

The [delay reference](../../user/reference/library-time.md#delay) defines scalar
and time-series durations, event ordering, validity, and output guarantees.
Both overloads use the same retained-tick implementation. Duration changes do
not subscribe the node to ordinary updates. Retained events have strictly
increasing deadlines, separated by at least the minimum tick interval.
Contained references are dereferenced before ticks reach delay, so
it retains target values and collection deltas rather than reference bindings.
If a referenced TSS or TSD target becomes invalid, delay retains and replays
its invalidation. Delay rejects sparse TSL values.
Retained ticks follow the supported types and ownership rules in
[retaining ticks](time-series-types.md#retaining-ticks). Initially unbound
references are supported.

`schedule(period, initial_delay=true, max_ticks=...)` publishes ordinary
`TS<bool>` ticks whose value is true. The first tick occurs one period after
graph start. `initial_delay=false` produces the first tick at graph start.
`max_ticks` limits the number of ticks; zero produces none. Without a limit,
the source continues until its graph stops. Period must be positive and
`max_ticks` must be nonnegative.

`throttle(value, period, delay_first_tick=false)` passes the first event
immediately and starts a period. Events during that period coalesce. At its
end, throttle publishes the latest pending state and starts another period.
With no pending event, it stops scheduling until the input changes again.
`delay_first_tick=true` also delays the first event by one period. Period must
be positive.

Throttle applies the same timing to invalidation. An input change at the
publication time contributes to that publication. Collection publication
reconciles the complete current value, so changes that cancel within the
period need not produce an output tick. The output retains input guarantees up
to final. Throttle retains timing state, not a copy of the input value.

`debounce(value, period)` publishes the complete latest value after a period
without input events. Every event restarts the timer, including invalidation
and collection or reference changes. An event at expiry restarts the timer
without publishing. Debounce does not schedule on start. Period must be
positive; the output guarantee is limited to final, including contained time
series.

`timeout(value, period)` publishes an ordinary `TS<bool>` tick with value true
after a period without input events. Every event restarts the timer, including
invalidation and collection or reference changes. An event at expiry restarts
the timer without publishing. Timeout does not schedule on start. After the
first expiry, its output remains valid and true; each later expiry publishes
another true tick. Period must be positive.

`resample(value, period)` composes `schedule(period)` and `sample`. Its first
sampling time is one period after graph start. Each scheduled tick samples the
complete current valid value; input changes alone do not publish. Invalid input
preserves the previous output, following `sample` above. Collection mutation
rules still apply, so an unchanged collection need not publish another root tick.

Durations are scalar arguments: use `hg::timedelta_t` in C++ and
`datetime.timedelta` in Python. Timed work uses evaluation time and stops with
the owning graph, including inner graphs. Choose durations that keep scheduled
times within the supported [evaluation-time range](evaluation.md#evaluation-time).

## Running calculations

`sums(value)`, `mins(value)`, `maxs(value)`, and `means(value)` calculate over
successive ticks of one `TS<i64>` or `TS<double>`. `sums`, `mins`, and `maxs`
retain the input scalar type. `means` returns `double` and accumulates in
`double`, independently of the integer sum's wrapping policy.

Each valid input tick contributes, including equal ordinary ticks. Skipped
cycles do not advance the calculation. Invalidation clears history and
invalidates the output; revalidation starts a new history. No operator
schedules on start. `mins` and `maxs` publish the first value and then publish
only when a comparison establishes a new extremum.

`mins` and `maxs` use ordinary floating-point comparisons. An initial NaN
remains the result until history is cleared; a later NaN produces no tick.
NaN is a valid scalar value, not time series invalidity.

Without reset, `sums` and `means` propagate the observed input guarantee.
`mins` and `maxs` provide at least `deduplicated` and retain `final` or `const`
inputs. With reset, `sums` and `means` produce ordinary outputs, while `mins`
and `maxs` produce deduplicated outputs. Reset can invalidate these outputs
independently of the value input's guarantee.

Each operator accepts an optional `reset` time series argument. Any valid tick
on that input clears history, regardless of its value. A simultaneous valid
`value` tick starts the new history. Reset alone invalidates the output rather
than sampling an unchanged input. Invalidating `reset` does not clear history
or contribute another value.

```cpp
auto total = operators::sums(value);
auto restarted_total = operators::sums(value, "reset"_n = reset);
```

```python
total = hgraph.operators.sums(value)
restarted_total = hgraph.operators.sums(value, reset=reset)
```

## Collection reductions

`sum_(values)`, `min_(values)`, `max_(values)`, and `mean(values)` calculate
over the current items of a numeric fixed-size TSL, TSD, TSS, or scalar list, set,
or dictionary time series. They accept `i64` and `double` items. Scalar dictionary
reductions use values and ignore keys. Sums and extrema retain the item
scalar type. `mean` returns `double` and accumulates in `double`; integer sums use
the wrapping policy described above.

A required overload needs a valid collection and valid immediate items.
`opt(values)` selects an optional overload that skips invalid items:

```cpp
auto complete_total = operators::sum_(values);
auto available_total = operators::sum_(opt(values));
```

```python
complete_total = hgraph.operators.sum_(values)
available_total = hgraph.operators.sum_(hgraph.opt(values))
```

With no contributing items, sum publishes zero and the other reductions
invalidate their output. An invalid optional collection has no contributing
items. These nodes do not schedule on start; an input change schedules the
calculation. Skipped cycles preserve the previous result.

Explicit extrema fallbacks use separate overloads with ordinary outputs. The
[collection reference](../../user/reference/library-collections.md#collection-reductions)
defines fallback selection and validity requirements.

Each evaluation reads the complete current collection. Item updates,
invalidations, additions, removals, and reference changes therefore contribute
to the next result without retaining previous item values. Ordinary outputs
publish on each permitted evaluation, including equal results. Extrema use
ordinary floating-point comparisons in enumeration order. TSD and TSS
enumeration order is unspecified.

The `all_valid` sum propagates the observed collection guarantee. Optional sum
always has an ordinary output and publishes on each evaluation, including
equal results. For example, binding an invalid set and then observing `{0}`
publishes `0` twice.

The other reductions retain ordinary, deduplicated, and final guarantees, and
limit const to final because an empty collection has no result. This applies
to both overload versions. Each evaluation takes O(N) work and O(1) auxiliary
storage.

## Boolean collection reductions

`all_(values)` and `any_(values)` reduce a Boolean fixed-size TSL, TSD, TSS, or scalar
list, set, or dictionary time series. Scalar dictionary reductions use values and
ignore keys.
`all_` tests whether every contributing value is true; `any_` tests whether at
least one is true. They accept one collection argument. A required overload
needs a valid root and valid immediate items. `opt(values)` selects an
overload that skips invalid items and treats an invalid root as empty:

```cpp
auto complete = operators::all_(values);
auto available = operators::any_(opt(values));
```

```python
complete = hgraph.operators.all_(values)
available = hgraph.operators.any_(hgraph.opt(values))
```

Use `valid_items(values)` to exclude invalid TSD items while still requiring
root validity, following the [valid-item rules](operators.md#valid-item-arguments).
It can also be combined with `opt()`.

With no contributing items, `all_` publishes true and `any_` publishes false.
Input changes recalculate the result, including item validity changes and
removals. Neither operator schedules on start. Ordinary outputs publish equal
results on separate evaluations. Required overloads propagate the observed
collection guarantee; optional overloads produce ordinary outputs.

Each calculation retains no state. TSL, TSD, and scalar dictionary evaluation takes
O(N) work in the worst case; scalar lists take O(N) work with early termination. TSS
and scalar sets use one Boolean membership lookup.

## Scalar dictionary subtraction

`TS<Dict<K, L>> - TS<Dict<K, R>>` keeps left entries whose keys are absent from the
right dictionary. Key types must match and be hashable; value types may differ, and
right values are ignored. `opt()` on either input selects optional handling: an
invalid left input produces an empty dictionary, and an invalid right input leaves
the left dictionary unchanged. Required outputs propagate the weakest observed
input guarantee; optional outputs are ordinary. Ordinary outputs publish equal
results, while deduplicated outputs suppress them.

## Collection queries

The [collection query reference](../../user/reference/library-collections.md#collection-queries)
defines public query behavior, including TSD physical-key and valid-item counts.

`len_(value)` returns an `i64` length. It counts current TSS membership, physical
TSD keys, or the items in `TS<List<T>>`, `TS<Set<T>>`, and `TS<Dict<K, V>>`. Use
`len_(valid_items(dictionary))` to count valid immediate items. For fixed TSL
and TSB, it returns the declared item count as a wiring-time constant,
independent of item validity. These fixed-size queries add no runtime query
node. Sparse TSL length is not supplied.

`contains_(collection, key)` tests current membership in TSS, TSD, or a scalar
list, set, or dictionary time series. Dictionaries test keys. The key can be a
scalar or a time series. List membership requires equality; set and dictionary
lookup also requires hashing.

TSS and TSD queries subscribe to the selected key. Unrelated key changes do not
schedule the query. Ordinary TSD membership ignores item validity and value
updates. Use `contains_(valid_items(collection), key)` to require a valid
immediate item, following the [valid-item rules](time-series-validity.md#collections).
A valid collection with no matching key produces `false`; an invalid collection
has no membership result. A time series key tick recomputes membership,
including an equal-valued ordinary tick.

String and symbol overloads count Unicode code points with `len_` and test
substrings with `contains_`, including embedded NUL bytes. Both substring
operands have the same scalar type. These overloads accept scalars and time
series.

Runtime queries require valid time series inputs and propagate their weakest
observed guarantee. An initially invalid collection does not produce a result.
Ordinary inputs can publish equal query results on successive changes;
deduplicated outputs suppress equal results.

Use named calls in Python. Its `len()` and `in` syntax cannot return wiring
points. See the [scalar annotation mappings](../../user/reference/scalars.md#built-in-mappings).

## Collection selection

The [collection selection reference](../../user/reference/library-collections.md#collection-queries)
defines the public key projection and selection behavior.

`keys_(dictionary)` returns the dictionary's key-set time series. It selects the
existing key-set item, so key additions and removals update the result while
dictionary value updates do not. The result follows dictionary reference
switching and preserves the dictionary guarantee.

The valid-item projection filters keys by immediate item validity and follows
item invalidation and revalidation. It preserves root invalidation. See the
[collection query reference](../../user/reference/library-collections.md#collection-queries)
for its public behavior.

`keys_where_true(mask)` returns a TSS containing the keys whose current TSD
Boolean items are valid and true. False or invalid items are absent. The output
follows item additions, updates, removals, and reference target validity changes.
It remains invalid until the mask is valid; an invalid mask clears an existing
output.

TSD `getitem` accepts a TSS of keys. It returns a dictionary of references for
the selected keys. A selected key absent from the source dictionary remains in
the result with an invalid reference. This composes with `keys_where_true`:
C++ uses `values[operators::keys_where_true(mask)]`; Python uses
`values[hgraph.operators.keys_where_true(mask)]`.

## Text operations

Character operations interpret strings and symbols as UTF-8. `len_`, indexing,
and `substr` count Unicode code points, not bytes or grapheme clusters.
Combining marks count separately. These operations and case conversion reject
malformed UTF-8; string storage itself does not validate or normalize text.

`substr(text, start, end)` selects the half-open range `[start, end)`.
Omitting `end` selects through the end of the text. Negative positions count
from the end; slice bounds clamp to the available code points. Reversed bounds
produce an empty string. `text[index]` returns one code point as a string and
raises an error for an out-of-range index.

`lower(text)`, `upper(text)`, and `casefold(text)` use Unicode case mappings
independent of the process locale. Case conversion can change the number of
code points. `casefold` provides caseless comparison text; it does not perform
Unicode normalization. ICU limits case-conversion input to 2,147,483,647 bytes.

Multiplying text by an integer repeats it. Zero and negative counts produce
an empty string. Oversized results fail before allocating the result. Text-producing
operations on symbols return strings rather than interned symbols.

These operations accept scalar or time-series arguments, require valid time
series inputs, and propagate the weakest observed input guarantee. Invalidating
a required input invalidates the result. Ordinary inputs can publish equal
results on separate ticks. Unicode operations use ICU, linked by `hg::library`.

`str_(value)` returns Python-style text for built-in scalar values and nested
scalar collections. Extension scalar values use their registered
`ScalarFormatOperations` formatter, including when they appear inside a
collection. `format_` uses the same formatter for extension scalar arguments.
See the [scalar formatting contract](scalar-api.md#scalar-formatting).
`format_(pattern, *values, **named)` uses `{fmt}` format strings and preserves
argument types for format specifications. It evaluates scalar-only calls at
graph start. The pattern and every formatting argument must be valid.
`print_(pattern, *values, **named)` writes the formatted text and a
newline to standard output. Set `__std_err__=True` to write to standard error;
`__std_err__` must be a scalar Boolean. Print nodes are not deduplicated during
wiring.

`print_(series)` writes the current tick. Formatting arguments to `print_` also
accept collection time series. Collection arguments use the
[tick formatter](time-series-types.md#tick-formatting) to print changes, including removals and
invalidation. Valid scalar arguments retain native `{fmt}` format specifications.
Tick views, including `SKIP` and `INVALID`, accept only an empty specification.
Unchanged collection arguments print `SKIP`; valid scalar arguments use their
current values.
A lone string time series is tick data; a scalar string is a format pattern.
A string-series pattern requires at least one formatting argument.

`log_(series)` and `log_(pattern, *values, **named)` use the same argument and
tick formatting rules as `print_`. The scalar string option `__level__` selects
severity and defaults to `"info"`. Logging nodes are not deduplicated.

Logging uses the process-level HG logger named `hg`. The node checks its
enabled level before capturing data. Enabled messages own their pattern,
argument names, scalar values, and serialized ticks. The logging thread builds
the format arguments and calls the existing scalar and
[serialized tick formatters](time-series-types.md#tick-formatting).
Captured ticks use the existing serializer representation and reader cleanup.
This is required to release encoded scalar payloads even when formatting fails.
Changed invalid inputs retain an invalid tick header so collection invalidation
uses the same formatting rules as `print_`.
Extension type descriptors and registered callbacks must remain available until
queued messages have been released.

`<hg/logging.hpp>` exposes HG levels, configuration, `hg::log` formatting
functions, and `HG_LOG_*` statement macros. The macros check the level before
evaluating arguments and call the corresponding formatting function.
See the [public logging API](../../user/reference/library-text.md)
for configuration fields and defaults. `initialize` rejects late or repeated
configuration. `set_level` changes the runtime filter; `flush` waits for queued
messages. Initialization paths are serialized and logging uses a cached backend.

Quill is a private implementation dependency of the core shared library.
Graph logging and node logging submit owning, move-only formatting callbacks
through the same HG boundary. The backend invokes each callback after dequeueing
its message. Node logging captures argument values, including owning copies of
string views and C strings. The enabled-level check precedes these captures.
The backend adapter translates HG pattern fields into its private formatter
syntax. Public headers and installed target interfaces do not expose Quill.

### Regular expressions

`matches(pattern, text)` returns whether the pattern occurs anywhere in the
text. Use anchors to constrain the match position. It returns a Boolean without
extracting or storing capture strings.

`match_(pattern, text)` returns a fixed TSL of string captures. Group 1 is at
index 0; the complete match is not included. The scalar pattern determines the
TSL size during wiring. A pattern without capture groups is a wiring error;
use `matches` instead. Unmatched groups are invalid, while a matched empty
group contains a valid empty string. Losing the match invalidates every item.
If all groups are absent, the TSL is invalid under the normal
[TSL validity rule](time-series-validity.md#collections), even when the search
succeeds. Capture output guarantees limit const to final.

```python
found = hgraph.operators.matches(r"(\w+)-(\d+)", text)
captures = hgraph.operators.match_(r"(\w+)-(\d+)", text)
word, number = captures[0], captures[1]
```

`replace(pattern, replacement, text)` replaces every non-overlapping match.
Patterns use ICU syntax, including `(?<name>...)` for named groups.
Replacement templates use Python-style references:
`\1`, `\g<name>`, and `\g<0>` for the complete match. An unmatched group
contributes an empty string. `$` is literal. Invalid patterns and replacement
templates raise errors during wiring.

Pattern and replacement arguments are scalars. Text accepts a string or symbol,
supplied as a scalar or time series. Wiring prepares the immutable compiled
pattern and replacement template. The compiled graph owns them and shares them
across its runtime instances. Each runtime node creates a separate mutable
matcher at startup and reuses it across ticks. All three operators reject
malformed UTF-8 and use required inputs. `matches` and `replace` propagate the
observed text guarantee.

### Split and join

`split(text, separator)` returns `TS<List<string>>`. A supplied `maxsplit`
limits the number of separators consumed; a negative limit means unlimited.
An empty separator raises an error. Leading, trailing, and adjacent separators
produce empty pieces. Split and join preserve bytes without normalization.

An explicit `TSL<TS<string>, N>` result requires `N > 0`. Split consumes at
most `N - 1` separators and retains the remaining text in the final item.
A smaller explicit `maxsplit` still limits consumption. Producing fewer than
`N` pieces raises an error.

Select the result type through the operator's explicit type argument:

```cpp
auto pieces = operators::split[type<TSL<TS<string>, 3>>](text, ",");
```

```python
pieces = split[TSL[TS[str], 3]](text, ",")
```

`join(values, separator)` joins a scalar list or fixed time series list in item
order. The default TSL overload requires the root and all immediate items
to be valid. `join(opt(values), separator)` skips invalid items and treats
an invalid root as empty. Optional join publishes an ordinary output on
input changes; it does not schedule an initial evaluation. Empty input
produces an empty string. Both strings and symbols produce string output.

## Scalar list operators

The [scalar list operator reference](../../user/reference/library-collections.md#scalar-list-operators)
defines concatenation, append, repetition, and item removal for `TS<List<T>>`.
The implementations read borrowed scalar views and construct the complete output
through `Out<TS<List<T>>>::set(range)`. They retain no state. Concatenation,
append, and removal use lazy indexed ranges; repetition uses a joined range.

Right-hand scalar item, list, and repeat-count arguments are converted to const
time series during wiring and use the same runtime overloads as time-series
operands.
Required overloads propagate the weakest observed guarantee. Optional overloads
produce ordinary outputs and use the empty-list behavior documented in the
reference.

## Scalar collection indexing

The [collection indexing reference](../../user/reference/library-collections.md#getitem-and-getattr)
defines indexing for scalar Lists, Tuples, and Dicts. Tuple positions resolve
during wiring because the selected item determines the output type. List
indices and Dict keys can change at runtime; each evaluation reads the current
collection view and invalidates the output when the selected item is absent.

## Scalar set operations

The [scalar set operation reference](../../user/reference/library-collections.md#scalar-set-operations)
defines native `TS<Set<K>>` set operations, including Python `TS[frozenset[K]]`.
Implementations construct the result through scalar output APIs and retain no state.

## Time series set operations

The [time series set operation reference](../../user/reference/library-collections.md#time-series-set-operations)
defines the public TSS and TSD operator behavior.

Two `TSS<K>` inputs support union (`bit_or`, `|`), intersection (`bit_and`,
`&`), difference (`sub`, `-`), and symmetric difference (`bit_xor`, `^`).
Both inputs must have the same key type. `eq` and `ne` compare membership;
`is_empty` tests whether a set has no members.

Inputs are required by default. An invalid required input invalidates the
result. Revalidation computes the result from the current sets.

For TSS operations, `opt()` selects overloads that treat invalid inputs as
empty sets. Marking either binary operand selects that behavior for both
operands. Optional overloads evaluate on input changes, without startup
scheduling. TSD set operations require both roots to be valid; `opt()` does
not select optional TSD set operations.

```cpp
auto shared = lhs & rhs;
auto available = opt(lhs) | opt(rhs);
auto empty = operators::is_empty(available);
```

```python
shared = lhs & rhs
available = hgraph.opt(lhs) | hgraph.opt(rhs)
empty = hgraph.operators.is_empty(available)
```

TSS set results publish only actual membership changes, including a first
valid empty result. Updating one operand without changing the result membership
does not publish another set tick. See the public reference for TSD result
selection and validity.

Required TSS overloads propagate the weakest observed input guarantee. Optional
TSS overloads produce ordinary outputs. Boolean outputs publish on each evaluation
unless their resolved guarantee suppresses an equal result.

Set operations and equality process changed keys incrementally. Initial
evaluation and recovery enumerate current membership. Equality retains a
mismatch count; neither implementation retains a second set of keys.

TSD intersection and difference compose key-set operations with dictionary
selection. Union and symmetric difference maintain reference outputs from key
changes and reference changes. Target updates reach consumers directly. The
results expose ordinary dictionary guarantees. Union and symmetric difference
use ordinary item-reference guarantees. Intersection and difference preserve
the selected item-reference guarantees. Selected reference targets retain their
guarantees.

## Dictionary transform implementation

The [dictionary transform contracts](../../user/reference/library-collections.md#dictionary-transforms)
define routing, invalidation, and collision behavior. Transforms process changes
incrementally. `rekey`, `partition`, and `flip` retain previous destinations for
routed source keys so changes and removals can remove old routes. They retain no
collision-owner index. Reference outputs route target updates directly to consumers.

## Wiring syntax

C++ wiring points support binary `+`, `-`, `*`, `/`, `%`, `|`, `&`, `^`, unary `+` and `-`,
and `==`, `!=`, `<`, `<=`, `>`, `>=`. Use `operators::floordiv()`,
`operators::pow()`, `operators::round()`, and `operators::abs()` for operations
without C++ wiring syntax.
These operations also accept scalar operands and return `wp<>`.

For Boolean graph operations, C++ `!`, `&&`, and `||` call `not_`, `and_`, and
`or_`. Named calls are also available:

```cpp
auto bounded = (x > i64{0}) && (x < i64{10});
auto negated = !bounded;
```

Python uses `/`, `//`, `%`, and `**` for division, floor division, modulo, and
power. `round(point, ndigits)` and `abs(point)` call their corresponding
operators. Python uses the named Boolean operators because its `and`, `or`,
and `not` keywords cannot be overloaded. Write two comparisons explicitly:

```python
bounded = hgraph.operators.and_(x > 0, x < 10)
negated = hgraph.operators.not_(bounded)
```

Boolean graph operations do not short-circuit. C++ evaluates both operand
expressions during wiring. Every time series operand must be valid before the
node evaluates.

C++ `wp<T>` and `wp<>` do not convert to native `bool`. Python truth conversion
raises `TypeError`. Test output presence with `point.has_output()` in C++ or
`point.has_output` in Python.

See the [implementation guidelines](../library-implementation.md) when adding an
overload, and the [operator contract](operators.md) for selection and extension.
