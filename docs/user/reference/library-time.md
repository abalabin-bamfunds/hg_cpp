# Time operators

Timed operators use evaluation time. C++ durations use `timedelta_t`; Python uses
`datetime.timedelta`. Arguments such as a period are fixed during construction.
For calculations on timestamp and duration values, see
[timestamps and durations](library-temporal.md).

## last_modified_time

To use a source's latest update time in another calculation, call `last_modified_time(value)`. It
publishes that time on each valid input event. The output invalidates with the input and retains its
guarantee. C++ returns `date_time_t`; Python returns a timezone-naive `datetime`.

## last_modified_wall_clock_time

Use `last_modified_wall_clock_time(value)` to read the wall clock when `value` changes, including
invalidation. Simulation uses evaluation time as its wall clock. Realtime execution uses system
wall-clock time.

## modified

Use `modified(value)` when a Boolean pulse should cover each update or invalidation. The output
starts false, becomes true on an input change, and resets to false one microsecond later. A new
change at the reset time keeps the output true for another microsecond.

## elapsed

To measure the spacing between input events, use `elapsed(value)` to publish the duration between
consecutive valid input update times. The first valid event establishes the baseline without
publishing. Input invalidation resets the baseline and invalidates the output; the next valid event
establishes a new baseline. Skipped cycles do not affect the duration. Ordinary equal-valued ticks
are separate events. The output guarantee retains the input guarantee up to final.

Measure spacing between input updates in microseconds. Each literal position is one microsecond:

<!-- runnable-example -->
::::::{tab-set}
:sync-group: language

:::::{tab-item} Python
:sync: python

```python
from datetime import timedelta
from hgraph import node, graph, run_graph
from hgraph.operators import elapsed

@node
def microseconds(value: timedelta) -> int:
    return value // timedelta(microseconds=1)

@graph
def spacing(value: int) -> int:
    return microseconds(elapsed(value))

print(run_graph(spacing, [10, None, 20, 30, None, 40]))
```

Output:

```text
[None, None, 2, 1, None, 2]
```
:::::

:::::{tab-item} C++
:sync: cpp

::::{tab-set}

:::{tab-item} Code

```cpp
#include <hg/library.hpp>
#include <hg/run_graph.hpp>
#include <hg/node.hpp>
#include <iostream>

using namespace hg;
using namespace hg::operators;
using namespace literal;
using namespace hg::literals;

auto microseconds = node([](timedelta_t value) { return value.count(); });

auto spacing(wp<TS<i64>> value) {
    return microseconds(elapsed(value));
}

int main() {
    std::cout << run_graph(spacing, {10, SKIP, 20, 30, SKIP, 40}) << '\n';
}
```

Output:

```text
[None, None, 2, 1, None, 2]
```
:::

:::{tab-item} Build and run

The [C++ example project](../guide/installation.md#c-example-project) builds this code as `main.cpp`.

```sh
cmake -S . -B build -DCMAKE_PREFIX_PATH="/path/to/site-packages"
cmake --build build --config Release
```

Run `./build/example` on Linux or macOS, or `build/Release/example.exe` on Windows.
:::
::::
:::::
::::::

## delay

If each event should be replayed later, use `delay(value, duration)`. The duration can be a scalar
or `TS<timedelta>`. Delay samples it when each input event arrives and retains the event, including
invalidation and collection deltas, for publication at that evaluation time plus the duration.
Duration changes alone neither create events nor retime retained events. Events received while
the duration is invalid are skipped; retained events continue to publish.

Input order and separate ticks are preserved. If a shorter duration makes a later event due before
an earlier event, the later event publishes at least one minimum tick interval after the earlier
event. A time-series duration of zero publishes immediately when no older event is pending.
Scalar zero duration returns the input unchanged. Negative scalar duration is a wiring error;
negative time-series duration raises an error when sampled. Other forms limit const guarantees
to final, including contained time series. See [retained events](#retained-events) for supported
types and restrictions.

## schedule

To trigger a calculation periodically, use
`schedule(period, initial_delay=true, max_ticks=...)`. It publishes ordinary `TS<bool>`
ticks whose value is true. The first tick occurs one period after graph start.
`initial_delay=false` produces the first tick at graph start. `max_ticks` limits the
number of ticks; zero produces none. Without a limit, the source continues until its
graph stops. Period must be positive and `max_ticks` must be nonnegative.

## throttle

To limit publication frequency while keeping the latest pending value, use
`throttle(value, period, delay_first_tick=false)`. It passes the first event immediately
and starts a period. Events during that period coalesce. At its end, throttle publishes the
latest pending state and starts another period. With no pending event, it stops
scheduling until the input changes again. `delay_first_tick=true` also delays the first
event by one period. Period must be positive.

Throttle applies the same timing to invalidation. An input change at the publication
time contributes to that publication. Collection publication reconciles the complete
current value, so changes that cancel within the period need not produce an output tick.
The output retains input guarantees up to final. Throttle retains timing state, not a
copy of the input value.

## debounce

If a calculation should wait until a burst of updates settles, use
`debounce(value, period)`. It publishes the complete latest value after the input has
been unchanged for `period`. Every input event restarts the period, including
equal ordinary ticks, invalidation, collection changes, and reference changes.
An event at the expiry time restarts the period without publishing. Debounce
does not schedule an initial publication. Period must be positive. The output
guarantee is limited to final, including contained time series.

## timeout

To detect when a source stops sending updates, use `timeout(value, period)`. It publishes an
ordinary `TS[bool]` tick with value true after a period without input events. Every input event
restarts the period, including equal ordinary ticks, invalidation, collection changes, and reference
changes. An event at expiry restarts the period without publishing. Timeout does not schedule an
initial tick. After its first expiry, the output remains valid and true; each later expiry publishes
another true tick. Period must be positive.

Timed work uses evaluation time and stops with the owning graph, including inner
graphs. Choose durations that keep scheduled times within the supported
[evaluation-time range](execution.md).

## batch

To process several incoming values together, use
`batch(condition, value, delay, buffer_length=...)`. It collects valid scalar values
into an owning `TS<List<V>>`. Opening publishes all queued values immediately. While open,
the first new value starts the timer; the timer publishes all queued values together.
Repeated true condition ticks do not flush early. Closing cancels the timer and retains
queued values; reopening publishes them immediately. Invalidated values are not
appended. `delay` and `buffer_length` must be positive; overflow raises an error. The
output guarantee is ordinary. For event-by-event retention, see [`gate`](library-selection.md#gate).

## Retained events

If later processing must see each event as it was received, choose an operator that
retains event data rather than reading the source again. Delay retains owning tick
data for supported scalar, set, dictionary, bundle, and fixed or sparse list
shapes, including invalidation. Contained references are dereferenced before
capture. Initially unbound references are supported. A retained scalar refers
to its owned value at the input event, not
the source's later current value. Throttle retains timing state and reads the
current source at publication, reconciling collection state then.

Gate retains input events using the same ownership and reference rules as delay.
Retained collection deltas require a matching output baseline. Batch copies each
valid scalar value into its output list; later source updates cannot change queued
values.

## resample

For a snapshot at regular intervals, use `resample(value, period)`, which composes
a periodic `schedule` signal with `sample`.
The first sample occurs one period after graph start. It republishes the current
valid value on each signal; source changes alone do not publish a sample.
The period must be positive. A finite run limit is required when no other stop
condition ends the periodic source.

The [sampling example](../guide/graphs/updates.md#signal-driven-publication) shows the
publication rule; the [periodic example](../guide/execution/time.md#periodic-signals)
shows period and run-limit syntax.


<!-- runnable-example -->
::::::{tab-set}
:sync-group: language

:::::{tab-item} Python
:sync: python

```python
from datetime import timedelta
from hgraph import graph, run_graph
from hgraph.operators import resample

@graph
def snapshots(value: int) -> int:
    return resample(value, timedelta(microseconds=2))

result = run_graph(snapshots, [10, None, None, 20], run_time=timedelta(microseconds=5))
print(result)
```

Output:

```text
[None, None, 10, None, 20]
```
:::::

:::::{tab-item} C++
:sync: cpp

::::{tab-set}

:::{tab-item} Code

```cpp
#include <hg/library.hpp>
#include <hg/node.hpp>
#include <hg/run_graph.hpp>
#include <iostream>

using namespace hg;
using namespace hg::operators;
using namespace literal;

auto snapshots(wp<TS<i64>> value) {
    return resample(value, timedelta_t{2});
}

int main() {
    const auto result = run_graph(snapshots, GraphRunOptions{.run_time = EvaluationTime::duration{5}}, {10, SKIP, SKIP, 20});
    std::cout << result << '\n';
}
```

Output:

```text
[None, None, 10, None, 20]
```
:::

:::{tab-item} Build and run

The [C++ example project](../guide/installation.md#c-example-project) builds this code as `main.cpp`.

```sh
cmake -S . -B build -DCMAKE_PREFIX_PATH="/path/to/site-packages"
cmake --build build --config Release
```

Run `./build/example` on Linux or macOS, or `build/Release/example.exe` on Windows.
:::
::::
:::::
::::::
