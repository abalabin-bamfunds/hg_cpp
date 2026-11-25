# TSW

## Purpose

`TSW` retains ordered scalar observations and their evaluation timestamps.
Consumers can read current observations and traverse additions and removals.
Observations with equal scalar values remain distinct.

## Configuration

`TSW<T, period, minimum>` accepts a scalar type, a positive period, and a
minimum readiness threshold. The minimum defaults to the period.

```cpp
using namespace std::chrono_literals;

TSW<double, 10>       // latest ten observations, ready after ten
TSW<double, 10, 2>    // latest ten observations, ready after two
TSW<double, 10s>      // observations in the last ten seconds
TSW<double, 10s, 2s>  // ten-second history, two-second initial warmup
```

Count minimums must be between one and the period. Duration minimums must be
between zero and the period. Durations normalize exactly to microseconds;
sub-microsecond values and overflow are rejected. Period and minimum must use
the same mode. Configuration and scalar type determine the semantic type;
occupancy and storage capacity do not.

`PERIOD` and `MIN_PERIOD` bind count or duration configurations through the
normal type map. A generic consumer can declare
`In<TSW<SCALAR, PERIOD, MIN_PERIOD>>`.

Python generic consumers use the corresponding `WindowSize` parameters:

```python
@hgraph.graph
def forward[T](value: hgraph.TSW[
    T,
    hgraph.WindowSize[hgraph.PERIOD],
    hgraph.WindowSize[hgraph.MIN_PERIOD],
]) -> hgraph.TSW[
    T,
    hgraph.WindowSize[hgraph.PERIOD],
    hgraph.WindowSize[hgraph.MIN_PERIOD],
]:
    return value
```

The same period variables bind count and duration windows through ordinary type
matching. Repeated uses must agree on both mode and value.

## Validity and readiness

The first observation makes the window valid. Count readiness requires the
configured minimum number of observations. Duration readiness requires elapsed
time since the first observation after initialization or explicit clear.
Warmup completion publishes a tick even when the source is silent.

Completed duration warmup persists when observations expire, including when
the window becomes empty. A new observation after that empty interval is
immediately usable. Explicit clear restarts warmup.

Source invalidation supplies no observation and preserves accumulated history.
Duration expiry continues while the source is invalid. Expiring the last
observation leaves a valid empty window.

## Duration ownership and scheduling

`to_window()` owns duration history and its timed schedule. Ordinary duration
output views expose reads and dispatch but no history mutation. Engine-facing
runtime operations support the owning operator. Graph compilation applies the
normal type checks and does not identify approved producers.

At evaluation time `t`, a duration window retains `(t - period, t]`.
An observation at `u` expires at `u + period`. The owning operator schedules
the earlier of the oldest expiry and pending warmup completion through the
[timed scheduler](evaluation.md#timed-scheduling).

Evaluation processes reset, expiry, and a simultaneous valid source tick in
that order. Timer-only evaluation never appends the held source value.
All changes publish in the same outer cycle. Stop cancels the pending timer.

## Reads and changes

`size()`, indexed scalar access, and `time_at(index)` read current observations
in arrival order. Value traversal and timestamp/value traversal expose current,
added, and removed observations. Change traversal is empty on quiet cycles.
`cleared()` distinguishes explicit clear from ordinary prefix eviction.

Removed observations follow the existing
[outer-cycle lifetime](time-series-references.md#outer-cycle-boundary).
Scalar views borrow storage for the callback. An owning scalar copy retains
the normal immutable scalar semantics.

## Count output commands

A count output appends at the current evaluation timestamp. Clear removes all
retained observations and publishes a valid empty window, including when it
was already empty. Clear may precede an append in the same outer cycle.
The output accepts one append per outer cycle and rejects clear after append.
Invalidation after an append, removal, or clear in the same cycle is rejected.
The owned mutation state enforces these rules across separate output views.

Count-output invalidation discards history and resets readiness and warmup.
A subsequent append or clear revalidates the root with new history.

A scalar literal represents one appended observation, including a structured
scalar literal. `literal::CLEAR` clears without appending;
`literal::CLEAR(value)` clears and appends. `SKIP` and `INVALID` retain their
existing meanings. An empty scalar collection remains an observation.

## Retained ticks

Recorded ticks preserve added and removed scalar values, their original
timestamps, and readiness metadata. Removal count also identifies the prefix
to evict during replay. Explicit clear remains observable when the previous
history was empty. History replacement and reference sampling preserve ordered
observations and warmup state.

Public deltas expose `cleared`, `added`, and `removed`. Added and removed
fields contain scalar values in observation order. Observations remain readable
without replaying earlier records. Timestamps remain available through the
time/value traversal APIs.

Test expectations use this public delta shape:

```cpp
CHECK(actual.equals({
    {{"added", {10}}},
    {{"added", {20}}, {"removed", {10}}},
    {{"cleared", true}, {"removed", {20}}},
}));
```

Omitted `cleared` means false; omitted `added` and `removed` mean empty.
`{}` expects a published empty delta, including a readiness-only tick.
Input literals use the append and clear commands described above.

Recording, inspection, comparison, and formatting use the existing tick
dispatch and scalar codecs. Count-window queues accept append and clear
commands. Duration output replay and queue commands cannot construct an
independently owned duration history.
