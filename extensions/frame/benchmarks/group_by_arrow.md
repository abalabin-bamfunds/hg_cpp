# Grouped aggregation: BG and Arrow Compute

## Comparison

The benchmark applies the same grouping and sums to the same sequence of
100,000-row frame values. BG retains row membership and contributions between
evaluations. Arrow rebuilds its groups from the current frame value on each
evaluation. Small updates therefore compare different amounts of work;
scalar-parameter updates make BG recalculate every row's contribution.

BG publishes an incremental native frame and retains aggregation state for the
next evaluation. Arrow returns a new full result table; converting that result
to a native frame is outside this comparison.

Arrow uses the public Acero aggregate node with Compute's `hash_sum` kernel.
Execution uses `use_threads=false`. Conversion to double and multiplication
for captured scalar parameters execute in an Arrow projection within the
measured query. The two-sum case calculates an integer sum and a double sum.

The input contains one `i64` grouping column and one `i64` value column. Values
and expected sums are exactly representable in both integer and double form.
The benchmark uses the same update schedule and independent final-state
recomputation as the [native group-by benchmark](group_by.md).

Two input layouts distinguish Arrow execution from frame export:

- Borrowed columns retain the frame's chunks without copying cell buffers.
  Each view is created and consumed within its node invocation.
- Dense copied columns use one owned chunk per column. Preparation includes
  allocation and copying from the current frame value.

Only the grouping and value columns are exported. The user-key column used
by the mutation source is not needed by either aggregation.

## Timing

Preparation measures construction of the Arrow input columns and table.
Query time includes Acero plan construction, projection where required,
group-state construction, aggregation, and result allocation. The result is
available when that interval ends. Total time includes preparation, query,
and destruction of input and result tables. BG source mutation and scheduling
are outside these Arrow intervals.

BG node intervals come from the evaluation profiler and include the invocation
and invocation-end callbacks. Checkpoints include preceding publication and
scheduling and end before the node's output publication. Source and sink
evaluation are excluded. The profiling run also records complete-cycle
durations to check node intervals against their corresponding cycles.

Each workload first runs an untimed replay and checks its final group totals
against an independent full recomputation. Timed evaluations check the group
count. Ten warmup updates precede 101 measured updates on each of three graph
instances, giving 303 update samples per case. The initial evaluation is
recorded separately.

## Run

Configure a Release frame build with `HG_FRAME_BUILD_ARROW=ON` and
`HG_FRAME_BUILD_BENCHMARKS=ON`. Arrow Compute and Acero CMake packages must be
available, then run:

```sh
cmake --build <release-build> --target hg_frame_group_by_arrow_benchmark hg_frame_group_by_benchmark -j12
<release-build>/hg_frame_group_by_arrow_benchmark --smoke
<release-build>/hg_frame_group_by_arrow_benchmark
<release-build>/hg_frame_group_by_benchmark
<release-build>/hg_frame_group_by_benchmark --profile-nodes
```

Run the timing commands sequentially.
