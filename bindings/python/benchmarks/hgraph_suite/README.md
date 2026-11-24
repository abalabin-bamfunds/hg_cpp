# hgraph comparative suite

This harness runs the hgraph comparative benchmark pack on HG and on hgraph, so both
implementations are timed and measured with the same workloads.

| File | Content |
| --- | --- |
| `hg_scenarios.py` | HG port of `hgraph/benchmarks/scenarios.py`; same identifiers, sizes, and cycle counts |
| `hgraph_variants.py` | hgraph side of workloads changed on both implementations |
| `runner.py` | One scenario, one implementation, one process; timing or memory |
| `compare.py` | Interleaved samples for both implementations; JSON and Markdown reports |

Each HG scenario has a fidelity. `same` uses the same nodes and operator semantics.
`adapted` performs equivalent work with different HG operators and names the change.
`matched` changes the workload on both sides; hgraph runs the matching graph from
`hgraph_variants.py`. The change can reduce an unsupported workload or align
behavior that differs between the implementations. `UNSUPPORTED` in
`hg_scenarios.py` lists scenarios the HG port does not express, with the reason.

The matched `mesh_std` workload makes each cell compute
`(source[key] if valid else 0) + dependency`. The source fallback gives a removed
key the same explicit value in both engines, so its dependency branch remains
valid and downstream cells do not depend on each engine's required-input
invalidation policy. The workload keeps the sliding key window and predecessor
dependencies.

## Running

Install the HG wheel and `psutil` in one interpreter, and an hgraph wheel and `psutil`
in another. Both interpreters must use the same Python version. Pass the hgraph
checkout's `benchmarks` directory, which supplies the original scenarios and the memory
profiles:

```sh
python compare.py --hg-python VENV_HG/bin/python --hgraph-python VENV_HGRAPH/bin/python \
  --hgraph-benchmarks HGRAPH/benchmarks --samples 5
python compare.py ... --memory --samples 3
python compare.py ... --scenario tsd_sparse_std --samples 9
```

`--cycle-scale` and `--size-scale` follow the hgraph orchestrator. Reports are written
to `results/` unless `--out` names another directory. Set `HG_SOURCE_COMMIT` and
`HGRAPH_SOURCE_COMMIT` when the sources are not Git checkouts.

## Measurement

Every sample starts a new interpreter, and the implementation order alternates between
samples. Timing covers the complete `run_graph` call: wiring, construction, start,
evaluation, and teardown. hgraph runs to `MIN_ST + (cycles + 2) * MIN_TD`; HG runs for
`cycles + 2` microseconds.

Memory mode samples RSS every 5 ms during each run. Growth is peak RSS minus RSS after
import and graph-definition construction. Retained is RSS after teardown and two GC
passes minus the same baseline. Profiles with repetitions report the retained value
after the last run.

hgraph terminates outputs with a native `null_sink`. HG evaluates nodes without
consumers, so the HG port leaves terminal outputs unconsumed.
