# Sources, feedback, timers, and queues

If a graph needs to supply its own values or receive external events, use a source
to introduce updates without changing graph inputs. Use library `const_` and
`schedule` for fixed values and periodic signals. Custom sources supply
application-specific values or external events.

## const_

To supply fixed configuration or another known graph value, use `const_(value)`.
It creates a time series whose scalar type is inferred from `value`. It
publishes once at the start when observable and never changes. It accepts registered
scalar values, including scalar collections; it does not split them into independently
updating items. Python imports it from `hgraph.operators`; C++ uses `hg::operators::const_`
from `<hg/library.hpp>`.

## nothing

If an optional graph output should remain unavailable, use `nothing[TS[int]]()`
to create a series that never becomes valid. It has the final
guarantee. Required inputs connected to it remain blocked; optional inputs can
evaluate from another active input and observe `valid == False`. It produces no
updates and compiles without a runtime producer node.

Python imports `nothing` from `hgraph.operators`. C++ supplies the time-series type
explicitly:

```cpp
auto missing = operators::nothing[type<TS<i64>>]();
```

The type argument retains its supplied type. Therefore,
`nothing[REF[TS[int]]]()` creates an invalid reference series. To create a valid
reference to an invalid target series, supply `nothing[TS[int]]()` where a
reference is expected; normal reference wiring creates the reference.

## Feedback

To use a result in a later evaluation or connect a bounded loop, use
`feedback(value, name="")`. It returns a time series that replays the input's final change
state from each evaluation cycle at the next minimum evaluation time, one microsecond
later. It is initially invalid. Replay preserves invalidation,
revalidation, and collection deltas. Python imports `Feedback` and `feedback` from `hgraph`;
`hgraph.operators.feedback` is the same function. C++ includes `<hg/feedback.hpp>` and uses
`hg::feedback`.

To wire a loop before its input exists, Python creates `Feedback(TS[int], name="loop")`.
Use its `.output` connection in downstream graph code, then call `.bind(value)` once to
connect the capture sink. C++ creates `feedback<TS<i64>>("loop")`, uses the handle as a
wiring point, and assigns its input once. The source and sink must belong to the same
graph. Python handles expire when their graph construction returns.

An explicit output type must be a resolved time-series type with no contained
references and no root `const` guarantee. The input must satisfy that type, including
its guarantees. `feedback(value)` infers the reference-free value type and changes a
root `const` guarantee to `final`. The optional name labels the source and capture sink.

A loop continues while it produces changes. Stop publication when the computation
finishes or supply a runner time limit. See the
[bounded loop example](../guide/advanced-graphs/dependencies.md#feedback-loops).

## Callback sources

For values produced by application logic rather than a changing input, declare a
source callback. Python `@source_node` evaluates once at graph start. It accepts scalar arguments and an
explicit time series output annotation. It can request `Scheduler` to schedule later
evaluations. A plain `@node` with only scalar arguments also runs at start. C++
aggregate sources use a start callback, startup evaluation, or explicit scheduling.

If a source needs to read time or request another evaluation, declare a clock or
scheduler injectable. Python injectables have `= None` defaults and are absent from
graph-call arguments. `EvaluationClock` exposes `evaluation_time` and `now`.
`Scheduler` provides `schedule_at`, `schedule_wall_clock_at`, `cancel`, and `timer_fired`. Clock and
scheduler objects expire after the callback. A schedule handle can be retained. A node
may schedule only if it declares scheduling support; requesting a clock alone does not
enable it.

C++ aggregates declare `static constexpr bool uses_timed_scheduling = true` and use
`EvaluationContext` timer methods. Timer activation schedules the owning node; input
validity constraints still apply. Pending timers belong to that node and stop with its
graph.

## Python generators

To describe a finite sequence of timed values in Python, use `@generator`. It
yields `(datetime, delta)` for absolute evaluation time or `(timedelta,
delta)` relative to current evaluation time. Times increase strictly. An empty generator
is valid. Exhaustion ends its events; graph shutdown closes its frame. Generators accept
clock, [logger](library-text.md#python-node-logging), and state, but cannot request
`Scheduler` or `Output`.

Calls to the same generator follow [wiring reuse](nodes.md#wiring-reuse).
Pass distinct scalar arguments or set `deduplicate=False` when sources
must own independent iterators.

## Queues

To receive events from an external producer, use a queue source. Python `@queue`
declares a start callback with exactly one `q: Queue = None` and an
explicit time series output. Its return is ignored. C++ `queue<OutputType>` constructs a
queue source from a start callable taking `Queue`. Use queue handles to submit messages
from external producers.

`write(delta)` returns whether a message committed. A no-update delta commits nothing.
Conversion or serialization failure leaves no partial message. Closed handles return
false before inspecting the delta. Shutdown closes handles before stop callbacks.
Handles remain safe after graph destruction.

Copies share the destination's concurrent writer state. Use a separate copy for each
producer; do not copy a handle or overlap writes through one handle during a write.
Python uses `copy.copy(q)`; C++ copies `Queue`. Retaining a queue handle beyond its
callback is supported, unlike retaining an input view.

Choose a queue mode according to whether consumers need every message, the latest
pending state, or a batch of values:

| Mode | Effect |
| --- | --- |
| standard | Preserves individual messages for delivery |
| elide | Combines pending messages into the latest state |
| batch | Delivers a group of scalar messages as one scalar list at each leaf |

Python selects `QueueMode.standard`, `.elide`, or `.batch` on `@queue(mode=...)`. C++
uses `QueueMode::standard`, `::elide`, or `::batch`. Batch outputs declare list leaves,
`TS[tuple[T, ...]]` in Python or `TS<List<T>>` in C++, but writers submit individual `T`
leaf values. Realtime execution waits for producers; simulation can finish when no
pending work remains.
