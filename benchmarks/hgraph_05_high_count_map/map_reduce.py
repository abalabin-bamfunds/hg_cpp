#!/usr/bin/env python3
"""Measure the same Python-authored map and reduce graph on hgraph 0.5."""

from __future__ import annotations

import argparse
from datetime import datetime
import importlib.metadata
import json
import logging
import os
from pathlib import Path
import subprocess
import sys
import tomllib
from time import perf_counter_ns

import hgraph as hg


START_TIME = datetime(1970, 1, 1, 0, 0, 0, 1)


def source_revision(path: Path) -> str | None:
    try:
        return subprocess.check_output(
            ["git", "-C", str(path), "rev-parse", "HEAD"], text=True, stderr=subprocess.DEVNULL
        ).strip()
    except (OSError, subprocess.CalledProcessError):
        return None


def expected_output_values(count: int, iterations: int, changing_values: bool) -> list[int]:
    initial_sum = count * (count - 1) // 2
    return [initial_sum + (count * cycle if changing_values else 0) for cycle in range(iterations + 1)]


def cpu_affinity() -> list[int] | None:
    try:
        return sorted(os.sched_getaffinity(0))
    except (AttributeError, OSError):
        return None


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--count", type=int, default=10_000)
    parser.add_argument("--iterations", type=int, default=10)
    parser.add_argument("--changing-values", action="store_true")
    parser.add_argument("--no-cycle-timing", action="store_true")
    arguments = parser.parse_args()
    if arguments.count < 1:
        parser.error("--count must be positive")
    if arguments.iterations < 0:
        parser.error("--iterations must not be negative")

    from hgraph._feature_switch import is_feature_enabled

    use_cpp_runtime = is_feature_enabled("use_cpp")
    runtime_extension = None
    if use_cpp_runtime:
        if (
            not hg.GraphEngineFactory.is_declared()
            or hg.GraphEngineFactory.declared().__module__ != "hgraph._use_cpp_runtime"
        ):
            raise RuntimeError("use_cpp is enabled but the C++ graph engine factory is not active")
        import hgraph._hgraph as runtime_extension

        observer_base = runtime_extension.EvaluationLifeCycleObserver
    else:
        observer_base = hg.EvaluationLifeCycleObserver

    observed_values: list[int] = []
    output_times_ns: list[int] = []

    @hg.generator
    def source(start_time: datetime) -> hg.TSD[int, hg.TS[int]]:
        yield start_time, {key: key for key in range(arguments.count)}
        for cycle in range(1, arguments.iterations + 1):
            offset = cycle if arguments.changing_values else 0
            yield hg.MIN_TD, {key: key + offset for key in range(arguments.count)}

    @hg.graph
    def identity(value: hg.TS[int]) -> hg.TS[int]:
        return value

    @hg.graph
    def mapped(values: hg.TSD[int, hg.TS[int]]) -> hg.TS[int]:
        return hg.reduce(hg.add_, hg.map_(identity, values))

    @hg.sink_node
    def sink(value: hg.TS[int]) -> None:
        output_times_ns.append(perf_counter_ns())
        observed_values.append(value.value)

    @hg.graph
    def run() -> None:
        sink(mapped(source(START_TIME)))

    observer = None
    if not arguments.no_cycle_timing:
        class RootEvaluationTimer(observer_base):
            def __init__(self) -> None:
                super().__init__()
                self.started_ns: int | None = None
                self.cycles_ns: list[int] = []

            def on_before_graph_evaluation(self, evaluated_graph) -> None:
                if evaluated_graph.graph_id == ():
                    self.started_ns = perf_counter_ns()

            def on_after_graph_evaluation(self, evaluated_graph) -> None:
                if evaluated_graph.graph_id == ():
                    if self.started_ns is None:
                        raise AssertionError("root graph evaluation ended without a start timestamp")
                    self.cycles_ns.append(perf_counter_ns() - self.started_ns)
                    self.started_ns = None

        observer = RootEvaluationTimer()

    logger = logging.getLogger("map_reduce_benchmark")
    logger.handlers[:] = [logging.NullHandler()]
    logger.propagate = False
    logger.setLevel(logging.CRITICAL)
    config = hg.GraphConfiguration(
        run_mode=hg.EvaluationMode.SIMULATION,
        start_time=START_TIME,
        life_cycle_observers=() if observer is None else (observer,),
        graph_logger=logger,
    )
    wall_started_ns = perf_counter_ns()
    hg.evaluate_graph(run, config)
    wall_finished_ns = perf_counter_ns()
    wall_run_ns = wall_finished_ns - wall_started_ns

    expected_values = expected_output_values(arguments.count, arguments.iterations, arguments.changing_values)
    if observed_values != expected_values:
        raise AssertionError(
            f"expected output sequence {expected_values}; observed {len(observed_values)} ticks: {observed_values}"
        )
    if len(output_times_ns) != len(expected_values):
        raise AssertionError(f"expected {len(expected_values)} output timestamps, observed {len(output_times_ns)}")

    output_intervals_ns = [later - earlier for earlier, later in zip(output_times_ns, output_times_ns[1:])]
    start_first_tick_ns = output_times_ns[0] - wall_started_ns
    steady_total_ns = output_times_ns[-1] - output_times_ns[0]
    steady_mean_ns = steady_total_ns / arguments.iterations if arguments.iterations else None
    finish_ns = wall_finished_ns - output_times_ns[-1]
    if len(output_intervals_ns) != arguments.iterations or sum(output_intervals_ns) != steady_total_ns:
        raise AssertionError("output intervals do not match the steady output duration")
    if start_first_tick_ns + steady_total_ns + finish_ns != wall_run_ns:
        raise AssertionError("startup, steady, and finish durations do not sum to wall_run_ns")

    cycle_ns = None
    outer_cycles = None
    total_ns = None
    mean_ns = None
    first_cycle_ns = None
    later_mean_ns = None
    if observer is not None:
        expected_cycles = arguments.iterations + 1
        if len(observer.cycles_ns) != expected_cycles:
            raise AssertionError(f"expected {expected_cycles} outer cycles, observed {len(observer.cycles_ns)}")
        cycle_ns = observer.cycles_ns
        outer_cycles = len(cycle_ns)
        total_ns = sum(cycle_ns)
        mean_ns = total_ns / outer_cycles
        first_cycle_ns = cycle_ns[0]
        later_mean_ns = sum(cycle_ns[1:]) / (outer_cycles - 1) if outer_cycles > 1 else None

    source_path = Path(hg.__file__).resolve().parents[1]
    try:
        engine_version = importlib.metadata.version("hgraph")
    except importlib.metadata.PackageNotFoundError:
        project = tomllib.loads((source_path / "pyproject.toml").read_text(encoding="utf-8"))["project"]
        engine_version = project["version"]
    engine_factory = (
        hg.GraphEngineFactory.declared()
        if hg.GraphEngineFactory.is_declared()
        else hg.GraphEngineFactory.default()
    )

    print(
        json.dumps(
            {
                "benchmark": "map_reduce",
                "engine": "hgraph_0_5",
                "count": arguments.count,
                "iterations": arguments.iterations,
                "changing_values": arguments.changing_values,
                "expected_sum_values": sorted(set(expected_values)),
                "observed_output_tick_count": len(observed_values),
                "observed_output_values": observed_values,
                "timing": {
                    "cycle_timing_enabled": not arguments.no_cycle_timing,
                    "outer_cycles": outer_cycles,
                    "total_outer_ns": total_ns,
                    "mean_outer_ns": mean_ns,
                    "first_cycle_ns": first_cycle_ns,
                    "later_mean_ns": later_mean_ns,
                    "wall_run_ns": wall_run_ns,
                    "start_first_tick_ns": start_first_tick_ns,
                    "steady_total_ns": steady_total_ns,
                    "steady_mean_ns": steady_mean_ns,
                    "finish_ns": finish_ns,
                    "output_intervals_ns": output_intervals_ns,
                    "cycle_ns": cycle_ns,
                },
                "notes": [
                    "Outer cycle timing excludes graph wiring, start, and stop.",
                    "hgraph 0.5 schedules the generator during start.",
                    "Its first cycle builds the initial and next source dictionaries.",
                    "Startup includes wiring, start, and the first output.",
                    "Steady output timing is separate from outer-cycle timing.",
                ],
                "metadata": {
                    "import_path": str(Path(hg.__file__).resolve()),
                    "python_version": sys.version,
                    "engine_version": engine_version,
                    "runtime": "cpp" if use_cpp_runtime else "python",
                    "runtime_factory": f"{engine_factory.__module__}.{engine_factory.__name__}",
                    "runtime_extension_path": (
                        str(Path(runtime_extension.__file__).resolve()) if runtime_extension is not None else None
                    ),
                    "source_revision": source_revision(source_path),
                    "cpu_affinity": cpu_affinity(),
                },
            },
            sort_keys=True,
        )
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
