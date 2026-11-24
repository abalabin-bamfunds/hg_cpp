# Evaluation context benchmark

`hg_evaluation_context_benchmark` measures child-context construction and graph
evaluation that reads evaluation time. Build it with the `benchmark` preset:

```sh
cmake --preset benchmark
cmake --build --preset benchmark --target hg_evaluation_context_benchmark
build/benchmark/benchmarks/hg_evaluation_context_benchmark
```

Each workload reports nine samples and their median, minimum, and maximum.
Construction creates one million child contexts. Flat evaluation runs 200,000
cycles through a node that reads evaluation time and schedules its next cycle.
Nested evaluation runs the same node through an owner-bound inner graph.
Checksums verify construction counts, evaluation counts, and evaluation times.
Timings include engine startup and shutdown.
