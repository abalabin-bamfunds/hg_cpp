# Profiling

If a graph does more work than expected, attach an `EvaluationProfiler` recorder to
measure the run. Its outer-cycle durations, per-node evaluation counts, and checkpoint
ticks help identify where the work occurs; each recorder belongs to one graph run.

## Finite run

To check how input events translate into evaluations, this finite run includes three
reading updates, a repeated value, and a skipped position. The gap creates no evaluation
work, while a one-microsecond node period keeps the separate input times visible in
the recorded node history.

<!-- runnable-example -->
::::::{tab-set}
:sync-group: language

:::::{tab-item} Python
:sync: python

```python
from datetime import timedelta
from hgraph import EvaluationProfiler, graph, run_graph

@graph
def temperature(reading: int) -> int:
    return reading + 2

profiler = EvaluationProfiler(node_period=timedelta(microseconds=1))
result = run_graph(temperature, [18, 18, None, 19], recorder=profiler.recorder())
print(result)
print(profiler.report(0), end="")

graph_id = profiler.root_graph_id()
periods = profiler.node_period_starts()
for period in periods:
    nodes = profiler.node_periods(graph_id, period)
    for node in nodes:
        print(f"node {node['node_index']}: {node['evaluations']} evaluation(s)")
```

Output (ellipsis):

```text
[20, 20, None, 21]
Outer graph: 3 cycles, average ... ns, min ... ns, max ... ns
node 1: 1 evaluation(s)
node 2: 1 evaluation(s)
node 0: 1 evaluation(s)
node 1: 1 evaluation(s)
node 2: 1 evaluation(s)
node 0: 1 evaluation(s)
node 1: 1 evaluation(s)
node 2: 1 evaluation(s)
```
:::::

:::::{tab-item} C++
:sync: cpp

::::{tab-set}

:::{tab-item} Code

```cpp
#include <hg/library.hpp>
#include <hg/run_graph.hpp>
#include <hg/evaluation_profiler.hpp>
#include <chrono>
#include <iostream>

using namespace hg;
using namespace hg::operators;
using namespace literal;

auto temperature(wp<TS<i64>> reading) {
    return reading + 2;
}

int main() {
    auto profiler = EvaluationProfiler{{.node_period = std::chrono::microseconds{1}}};
    const auto result = run_graph(
        temperature, GraphRunOptions{.recorder = profiler.recorder()}, {18, 18, SKIP, 19});
    std::cout << result << '\n';
    std::cout << profiler.report(0);

    const auto graph_id = *profiler.root_graph_id();
    for (const auto period : profiler.node_period_starts()) {
        const auto nodes = profiler.node_periods(graph_id, period);
        for (const auto& node : nodes) {
            std::cout << "node " << node.node_index << ": " << node.totals.evaluations << " evaluation(s)\n";
        }
    }
}
```

Output (ellipsis):

```text
[20, 20, None, 21]
Outer graph: 3 cycles, average ... ns, min ... ns, max ... ns
node 1: 1 evaluation(s)
node 2: 1 evaluation(s)
node 0: 1 evaluation(s)
node 1: 1 evaluation(s)
node 2: 1 evaluation(s)
node 0: 1 evaluation(s)
node 1: 1 evaluation(s)
node 2: 1 evaluation(s)
```
:::

:::{tab-item} Build and run

The [C++ example project](../guide/installation.md#c-example-project)
builds this example as `main.cpp`, linked to `hg::library`.
:::
::::
:::::
::::::

The numeric timing fields vary by run; `...` stands for those measurements.
`report(0)` prints cumulative timing without recent-period rows. `report()`
also lists recent outer periods.

## Scheduled node reports

Register reports before starting the run. Each registration accumulates an
independent interval. The profiler supplies borrowed graph and node views;
the report chooses grouping and calculates own and total time.

```cpp
#include <hg/evaluation_profiler_report.hpp>
#include <fmt/chrono.h>
#include <fstream>
#include <iostream>

using namespace std::chrono_literals;

auto profiler = hg::EvaluationProfiler{};
profiler.add_report(1min, [](const hg::EvaluationProfilerInterval& interval) {
    const auto report = hg::EvaluationProfilerReport{
        interval, {.nested_labels = true}};
    auto file = std::ofstream{
        fmt::format("profile-{:%Y%m%dT%H%M%S}.csv", interval.end())};
    report.write(file);
});
profiler.add_report(30min, [](const hg::EvaluationProfilerInterval& interval) {
    const auto report = hg::EvaluationProfilerReport{
        interval, {.nested_labels = false}};
    report.write(std::cout);
});
```

Python uses `timedelta` intervals and the same report grouping option:

```python
from datetime import timedelta
from hgraph import EvaluationProfiler, EvaluationProfilerReport

profiler = EvaluationProfiler()
profiler.add_report(
    timedelta(minutes=1),
    lambda interval: print(EvaluationProfilerReport(interval, nested_labels=True).text(), end=""),
)
profiler.add_report(
    timedelta(minutes=30),
    lambda interval: print(EvaluationProfilerReport(interval).text(), end=""),
)
```

With nested labels, the report separates map and mesh keys and switch selections.
Without nested labels, it combines instances at the same wiring location.
Static wiring labels remain part of the path in both views. Report entries form
a wiring-containment tree; input dependencies do not define report parents.
`interval.graphs()` order defines each graph's zero-based row index. The C++
`parent_index()` method and Python `parent_index` property identify the parent
row, or are empty/`None` for a root graph. A graph ID can occur more than once
when it is reused with a different compiled graph, owner node, label, or parent,
so use the parent index to resolve a parent row. Instances with the same
resulting path combine.

In C++, `report.write(stream)` writes CSV directly to an output stream, including
`std::cout` or an `std::ofstream`. The caller owns and flushes the stream.
`report.text()` returns the same CSV as a string in C++ and Python. The columns
are `path`, `total_nanoseconds`, `own_nanoseconds`, and `evaluations`.
Each row contains its full wiring path
without indentation. Path segments omit brackets when they have no label.
CSV fields containing commas, quotes, or line breaks are quoted; embedded
quotes are doubled. For example, with illustrative timings:

```text
path,total_nanoseconds,own_nanoseconds,evaluations
pricing[main]/map,9000,2000,100
"pricing[main]/map/branch[""AAPL""]/calculate",4500,4500,100
```

The callback receives the measured interval's wall-clock boundaries through
`interval.start()` and `interval.end()` in C++, or `interval.start` and
`interval.end` in Python. Use the end timestamp to name the report. Timestamps
have microsecond precision. `final()` (`final` in Python) identifies the last
partial interval delivered at graph shutdown.

Callbacks run on the profiler reader thread. Borrowed interval data remains
valid until the callback returns. Compiled graphs provide node names and wiring
paths directly. Construct an owning report inside the callback to keep results
after the run.

Python interval, graph, node, and iterator objects also borrow callback data.
Access after the callback returns raises `RuntimeError`. An owning report and
its rows remain usable after the callback.

Custom reports can read counters and wiring paths directly:

```cpp
#include <hg/graph/compiled_graph.hpp>

profiler.add_report(1min, [](const hg::EvaluationProfilerInterval& interval) {
    for (const auto graph : interval.graphs()) {
        const auto& compiled = graph.compiled_graph();
        for (const auto node : graph.nodes()) {
            std::cout << compiled.wiring_path(node.node_index()).text()
                      << ": " << node.evaluations() << " evaluation(s)\n";
        }
    }
});
```

Python exposes interval times, `final`, the conversion factor, and counters as
read-only attributes. `graphs()` and `nodes()` return borrowed ranges.
`graph.wiring_path(node.node_index)` returns the node's wiring path as a string.

The schedule uses committed outer-cycle wall-clock times. Simulation supplies
its simulation clock; realtime supplies system wall time. A cycle belongs wholly
to the interval in which it starts. Interval delivery waits for committed work;
idle polling alone does not close an interval.

At shutdown the profiler consumes the remaining records, delivers final partial
intervals, and joins its reader before compiled graphs are released. All callbacks
have completed when `run_graph` returns.

A throwing callback is disabled. The reader drains the recording and finishes
the other reports before the runner rethrows the error. A graph evaluation
error takes precedence when both fail.

## Timing report

To compare cycle costs or find occasional expensive cycles, inspect the outer timing
report. It measures computation within each cycle rather than waits between inputs:

| Field | Meaning | Useful for |
| --- | --- | --- |
| Cycles | Completed outer cycles | Checking the amount of input-driven work |
| Average | Total elapsed computation time divided by cycle count | Comparing typical cycle cost for the same workload |
| Min | Shortest cycle duration | Identifying variation against the maximum |
| Max | Longest cycle duration | Finding occasional expensive cycles |

For programmatic access, `outer_totals()` returns `cycles`, `total_nanoseconds`,
`min_nanoseconds`, and `max_nanoseconds` as a Python dictionary or C++ struct.
An outer cycle includes work in its inner graphs.

Simulation advances event time without wall-clock waits. The one-microsecond
input spacing is an evaluation-time interval, not a promised computation time.
Realtime uses the same cycle measurements under its delivery schedule.

## Evaluation counts

To check whether a filter, sample, or deduplication suppresses the intended work,
compare per-node evaluation counts from `node_periods(graph_id, period)`. It returns
rows containing `node_index`, `evaluations`, and `checkpoint_ticks`. In Python these
are dictionary entries; in C++ the counts are in each row's `totals` field.
The example prints per-node counts for each closed period. Node 1,
the addition in this compiled graph, evaluates once for each reading update,
including the repeated `18`. Test inputs and output recording also contribute
nodes: these indices are specific to this example.

Checkpoint ticks measure work between node checkpoints, including publication
and scheduling, and exclude nested graph execution. They are not isolated
callback times. Scheduled reports use these values as own time and add directly
owned nested graph time to calculate total time.

To locate work inside a mapped branch or another inner graph, use `graph_ids()` and
`graph(id)` to identify each instance's parent, owner, and label. Map branches use
their key as the label. Node indices are local to
a compiled graph; do not compare an index across changed graph constructions.
Scheduled callbacks access compiled-graph metadata before overall graph shutdown.

## History retention

If you need recent performance history, choose period lengths and retention before
the run. Period queries return closed periods, and the runner finishes recording
before returning, so the finite run above can query its final periods. Node history
defaults to one-minute periods with 30 retained closed periods; outer timing
defaults to one-second periods with 86,400 retained closed periods. A current
period is retained in addition to those limits.

After a graph stops, query retained node periods; cumulative active-node counters
have been released.
Keep the workload, engine, profiling configuration, and machine consistent when
comparing performance. See [execution reference](../reference/execution.md#results-and-profiling).
