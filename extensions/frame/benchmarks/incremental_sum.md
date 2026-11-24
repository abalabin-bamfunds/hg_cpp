# Incremental column sum benchmark

## Measurement

[The benchmark](incremental_sum_benchmark.cpp) compares `operators::sum_` with
an ordinary node that sums every current cell through native column batches.
Both graphs use the same `i64` source workload and validate every result outside
the timed interval.

Each measured cycle increments the first row. The direct case uses a native TSC.
The filtered case uses a keyed TSF, selects alternating rows with a fixed
predicate, and sums its value column. The changed row remains selected.
Active rows are the rows presented to the sum.

Complete-cycle times cover one `RuntimeGraph::evaluate()` call, including source mutation,
filtering where applicable, sum, downstream publication, and cycle cleanup.
Allocation during evaluation is included. Graph construction, initialization,
and destruction are excluded. Each case runs three graph instances, with ten
warmup cycles and 101 measured cycles per instance. Median and nearest-rank p95
use the combined 303 samples.

## Sum-node profiling

The `--profile-nodes` mode records HG's `EvaluationProfile` and reads
`EvaluationProfiler::node_totals()` after each cycle. The selected sum node's
wiring identity is mapped to its compiled node index. Each sample requires
exactly one evaluation of that node. Reader processing, result validation, and
profiler queries run between evaluations. Warmup and sample counts match the
complete-cycle measurement.

These intervals exclude source, filter, and sink evaluation and cycle cleanup.
HG checkpoints occur before output publication, so each interval includes
intervening publication and scheduling and ends before the sum's publication.
Profiling overhead is included. See HG's
[profiling contract](../../../docs/development/design/evaluation.md#evaluation-profiling).

## Run

Configure a Release frame build with `HG_FRAME_BUILD_BENCHMARKS=ON`, then run:

```sh
cmake --build <release-build> --target hg_frame_incremental_sum_benchmark -j12
<release-build>/hg_frame_incremental_sum_benchmark
<release-build>/hg_frame_incremental_sum_benchmark --profile-nodes
```
