# Calculations over successive updates

Use these operators for a history over updates to one value. Each runtime node retains
its own state. Repeated calls that HG reuses during graph construction share that node;
separate runtime graph instances have separate state.

## to_window

To retain recent observations, use `to_window(value, period, minimum)`.
An integer period keeps the latest observations. A duration period keeps observations
in `(now - period, now]` and expires them on timers. The optional minimum defaults
to the period. It controls readiness, measured as an observation count or initial
elapsed time. See [observation histories](types.md#observation-histories).

The optional named `reset` signal clears history before processing a simultaneous
source tick. Source invalidation supplies no observation and preserves history.
Use [collection reductions](library-collections.md#collection-reductions) to calculate
over the retained observations.

```python
recent = to_window(value, 10)
timed = to_window(value, timedelta(seconds=10), timedelta(seconds=2), reset=reset)
```

```cpp
auto recent = to_window(value, 10);
auto timed = to_window(value, 10s, 2s, "reset"_n = reset);
```

## count

To track the number of updates received, use `count(value)`. It publishes `1` on the first valid
input tick and increments on each later valid tick. Invalidation invalidates the output and resets
the count; revalidation starts at `1`. It counts root ticks, not collection items, and propagates
the observed input's root guarantee. Incrementing uses the [`i64` wrapping
policy](library-numeric.md#arithmetic).

Use `count(value, reset=reset)` to restart counting. Any valid reset tick clears
the count and publishes `0`; a simultaneous valid value tick publishes `1`.
Reset invalidation has no effect. This form produces an ordinary output.

## random

If each trigger event needs a random sample, use `random(trigger, seed=...)`. It emits one `double`
in `[0, 1)` for each valid trigger tick. Trigger invalidation invalidates the output and does not
advance the generator. A supplied `i64` seed makes each node's sequence repeatable within the same
standard-library implementation; without a seed, the node initializes its generator from system
entropy. Each call creates an independent generator.

## lag

If a calculation needs an earlier event, use `lag(value, n=1)`. With a fixed nonnegative integer
`n`, it publishes the input event from `n` events earlier whenever the input changes;
zero returns the input unchanged. A scalar or time-series duration selects the same
event scheduling behavior as [`delay`](library-time.md#delay). It retains
owning values. Invalidation is also an event.
With `n=1`:

```text
input:   10   20   invalid   30        40
output:  —    10   20        invalid   30
```

Lag does not schedule on start. Skipped cycles do not advance its history. Ordinary
equal-valued ticks remain separate events. Positive lag produces an ordinary output;
the first `n` events produce no output, and the final `n` events remain unpublished
unless more input events arrive.

For TSL, TSB, TSS, and TSD inputs, each root tick advances the history once.
Partial item changes, additions, removals, and invalidation are replayed in
their original order. Items do not maintain independent event counts.

Keep a two-event separation from the current value:

<!-- runnable-example -->
::::::{tab-set}
:sync-group: language

:::::{tab-item} Python
:sync: python

```python
from hgraph import graph, run_graph
from hgraph.operators import lag

@graph
def previous(value: int) -> int:
    return lag(value, 2)

print(run_graph(previous, [10, 11, None, 12, 13]))
```

Output:

```text
[None, None, None, 10, 11]
```
:::::

:::::{tab-item} C++
:sync: cpp

::::{tab-set}

:::{tab-item} Code

```cpp
#include <hg/library.hpp>
#include <hg/run_graph.hpp>
#include <iostream>

using namespace hg;
using namespace hg::operators;
using namespace literal;

auto previous(wp<TS<i64>> value) {
    return lag(value, 2);
}

int main() {
    std::cout << run_graph(previous, {10, 11, SKIP, 12, 13}) << '\n';
}
```

Output:

```text
[None, None, None, 10, 11]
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

## sums, mins, maxs, means

For an accumulated total, historical extrema, or running mean, use `sums(value)`,
`mins(value)`, `maxs(value)`, or `means(value)`. They calculate over successive ticks
of one `TS<i64>` or `TS<double>`. `sums`, `mins`, and `maxs` retain the
input scalar type. `means` returns `double` and accumulates in `double`, independently
of the integer sum's wrapping policy.

Each valid input tick contributes, including equal ordinary ticks. Skipped cycles do not
advance the calculation. Invalidation clears history and invalidates the output;
revalidation starts a new history. No operator schedules on start. `mins` and `maxs`
publish the first value and then publish only when a comparison establishes a new
extremum.

`mins` and `maxs` use ordinary floating-point comparisons. An initial NaN remains the
result until history is cleared; a later NaN produces no tick. NaN is a valid scalar
value, not time series invalidity.

Without reset, `sums` and `means` propagate the observed input guarantee. `mins` and
`maxs` provide at least `deduplicated` and retain `final` or `const` inputs. With reset,
`sums` and `means` produce ordinary outputs, while `mins` and `maxs` produce
deduplicated outputs. Reset can invalidate these outputs independently of the value
input's guarantee.

Each operator accepts an optional `reset` time series argument. Any valid tick on that
input clears history, regardless of its value. A simultaneous valid `value` tick starts
the new history. Reset alone invalidates the output rather than sampling an unchanged
input. Invalidating `reset` does not clear history or contribute another value.

::::{tab-set}
:sync-group: language

:::{tab-item} Python
:sync: python

```python
from hgraph.operators import sums

total = sums(value)
restarted_total = sums(value, reset=reset)
```
:::

:::{tab-item} C++
:sync: cpp

```cpp
using namespace hg::literals;

auto total = sums(value);
auto restarted_total = sums(value, "reset"_n = reset);
```
:::
::::

## diff

To measure the change between successive readings, use `diff(value)` to subtract
the previous valid value from the current one. It accepts
integer and floating-point time series and returns the same scalar type with an
ordinary guarantee. The first value after start or invalidation produces no result.
Skipped positions do not advance history.

<!-- runnable-example -->
::::::{tab-set}
:sync-group: language

:::::{tab-item} Python
:sync: python

```python
from hgraph import graph, run_graph
from hgraph.operators import diff

@graph
def change(value: int) -> int:
    return diff(value)

print(run_graph(change, [10, 13, None, 12]))
```

Output:

```text
[None, 3, None, -1]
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

auto change(wp<TS<i64>> value) {
    return diff(value);
}

int main() {
    const auto result = run_graph(change, {10, 13, SKIP, 12});
    std::cout << result << '\n';
}
```

Output:

```text
[None, 3, None, -1]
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

## ewma

To smooth changing readings while giving more recent values greater influence, use
`ewma(value, alpha, min_periods=0)`. It maintains an exponentially weighted moving
average of floating-point values. `alpha` is a fixed finite value in `[0, 1]`. The first
valid value seeds the average; each later value applies
`average += alpha * (value - average)`.

A nonnegative `min_periods` suppresses that many initial valid ticks. Invalidation
clears the average and warmup count and invalidates the result. Skipped positions
preserve state. Zero warmup retains the input guarantee; positive warmup limits const
to final.

<!-- runnable-example -->
::::::{tab-set}
:sync-group: language

:::::{tab-item} Python
:sync: python

```python
from hgraph import graph, run_graph
from hgraph.operators import ewma

@graph
def smoothed(value: float) -> float:
    return ewma(value, 0.5)

print(run_graph(smoothed, [10.0, 14.0, 16.0]))
```

Output:

```text
[10.0, 12.0, 14.0]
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

auto smoothed(wp<TS<double>> value) {
    return ewma(value, 0.5);
}

int main() {
    const auto result = run_graph(smoothed, {10.0, 14.0, 16.0});
    std::cout << result << '\n';
}
```

Output:

```text
[10, 12, 14]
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
