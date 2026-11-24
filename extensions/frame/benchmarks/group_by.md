# Incremental grouped aggregation benchmark

The [Arrow Compute comparison](group_by_arrow.md) applies the same workloads
through Acero and includes fresh native measurements from the same build.

## Measurement

[The benchmark](group_by_benchmark.cpp) measures `group_by(...).agg(...)` over
100,000 source rows. Grouping uses one non-null `i64` column. Workloads change
numeric values, move rows between groups, remove and add rows, or update a
captured scalar time series. The two-aggregation case sums the same source
column as `i64` and explicitly converted `double`. All measured graphs use
native frame batches; they perform no Arrow export.
Successive update batches start 7,919 row positions apart modulo 100,000;
rows within each batch are consecutive. This exercises the full row-ID range,
including for one-row updates.

Each workload first runs an untimed replay of the complete update sequence. Its
final group totals are checked against an independent full recomputation. Timed
cycles check the group count and use a sink that reads only the result size.

Complete-cycle samples cover one `RuntimeGraph::evaluate()` call, including
source mutation, allocation during evaluation, grouped aggregation, publication,
the sink, and cycle cleanup. Graph construction, source population in `start()`,
and destruction are excluded. Initial samples measure the first evaluation
after source population. Update samples exclude ten warmup cycles per graph.
Three graph instances supply 303 update samples and three initial samples.
Tables use the median and nearest-rank p95.

The `--profile-nodes` run uses HG's evaluation profiler to isolate the grouped
aggregation node. Each sample requires exactly one evaluation of that node.
Checkpoint intervals exclude source and sink evaluation. They include
intervening publication and scheduling before the group node, its invocation
and invocation-end callbacks, and end before its output publication. They
include profiling overhead. Timestamp-counter intervals are converted using
steady-clock cycle anchors for each repeat. These are separate runs from the
complete-cycle measurements. See HG's
[profiling contract](../../../docs/development/design/evaluation.md#evaluation-profiling).

The `--overflow-recovery` run measures only the aggregation adapter's result
sweep. Each group initially receives two `DBL_MAX` contributions. Changing one
to `-DBL_MAX` requires recovery to a sum of zero. Updates and setup run outside
the timer; it covers one `result()` call and result copy per group. Two warmup
sweeps precede nine measured sweeps. This is not a complete graph evaluation.

## Run

Configure a Release frame build with `HG_FRAME_BUILD_BENCHMARKS=ON`, then run:

```sh
cmake --build <release-build> --target hg_frame_group_by_benchmark -j12
<release-build>/hg_frame_group_by_benchmark
<release-build>/hg_frame_group_by_benchmark --profile-nodes
<release-build>/hg_frame_group_by_benchmark --overflow-recovery
```
