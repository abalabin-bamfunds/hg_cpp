#!/usr/bin/env python3
"""Exercise the installed wheel so GCC can record profiles for its native modules."""

import argparse
from pathlib import Path
import sys


TRAINING_SCENARIOS = (
    "construct_std",
    "construct_py",
    "tick_std",
    "tick_py",
    "type_cs_std",
    "type_cs_py",
    "tsd_dense_std",
    "tsd_dense_py",
    "tsd_sparse_std",
    "tsd_churn_std",
    "mesh_std",
    "python_generator_boundary",
    "python_sink_boundary",
    "service_reference_std",
    "audit_eq_tuple_std",
)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source-dir", type=Path, required=True)
    args = parser.parse_args()

    benchmark_dir = args.source_dir.resolve() / "bindings" / "python" / "benchmarks" / "hgraph_suite"
    if not (benchmark_dir / "runner.py").is_file() or not (benchmark_dir / "hg_scenarios.py").is_file():
        raise SystemExit(f"The HG benchmark scenarios are missing from the source archive: {benchmark_dir}")
    sys.path.insert(0, str(benchmark_dir))

    import hg_web  # noqa: F401 - load the web extension's native modules into the training process
    from runner import hg_adapter

    for scenario_id in TRAINING_SCENARIOS:
        _metadata, build, run = hg_adapter(scenario_id)
        workload = build(0.1, 0.05)
        run(workload)
        print(f"Trained {scenario_id}", flush=True)


if __name__ == "__main__":
    main()
