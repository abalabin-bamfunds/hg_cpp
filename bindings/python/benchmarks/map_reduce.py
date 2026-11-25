"""Measure a Python-authored map and reduce graph.

Run from the repository root with the built Python binding on ``PYTHONPATH``::

    PYTHONPATH=build/benchmark/bindings/python python bindings/python/benchmarks/map_reduce.py
"""

from __future__ import annotations

import argparse
from datetime import datetime, timedelta
import json
import os
from pathlib import Path
import subprocess
import sys
from time import perf_counter_ns

import hgraph as hg


REPOSITORY_ROOT = Path(__file__).resolve().parents[3]
START_TIME = datetime(1970, 1, 1, 0, 0, 0, 1)
MIN_TD = timedelta(microseconds=1)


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


def make_graph(
    count: int,
    iterations: int,
    changing_values: bool,
    observed_values: list[int],
    output_times_ns: list[int],
):
    @hg.generator
    def source(start_time: datetime) -> hg.TSD[int, hg.TS[int]]:
        yield start_time, {key: key for key in range(count)}
        for cycle in range(1, iterations + 1):
            offset = cycle if changing_values else 0
            yield MIN_TD, {key: key + offset for key in range(count)}

    @hg.graph
    def identity(value: hg.TS[int]) -> hg.TS[int]:
        return value

    @hg.graph
    def mapped(values: hg.TSD[int, hg.TS[int]]) -> hg.TS[int]:
        return hg.reduce(hg.operators.add, hg.map(identity, values))

    @hg.sink_node
    def sink(value: hg.TS[int]) -> None:
        output_times_ns.append(perf_counter_ns())
        observed_values.append(value.value)

    @hg.graph
    def graph() -> None:
        sink(mapped(source(START_TIME)))

    return graph


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--count", type=int, default=10_000)
    parser.add_argument("--iterations", type=int, default=10)
    parser.add_argument("--changing-values", action="store_true")
    arguments = parser.parse_args()
    if arguments.count < 1:
        parser.error("--count must be positive")
    if arguments.iterations < 0:
        parser.error("--iterations must not be negative")

    observed_values: list[int] = []
    output_times_ns: list[int] = []
    graph = make_graph(
        arguments.count,
        arguments.iterations,
        arguments.changing_values,
        observed_values,
        output_times_ns,
    )
    profiler = hg.EvaluationProfiler(
        outer_period=MIN_TD,
        retained_outer_periods=arguments.iterations + 2,
    )
    wall_started_ns = perf_counter_ns()
    hg.run_graph(
        graph,
        start_time=START_TIME,
        recorder=profiler.recorder(),
        capture_output=False,
    )
    wall_finished_ns = perf_counter_ns()
    wall_run_ns = wall_finished_ns - wall_started_ns

    totals = profiler.outer_totals()
    periods = sorted(profiler.outer_periods(), key=lambda period: period["start"])
    expected_cycles = arguments.iterations + 1
    if totals["cycles"] != expected_cycles:
        raise AssertionError(f"expected {expected_cycles} outer cycles, observed {totals['cycles']}")
    retained_cycles = sum(period["timing"]["cycles"] for period in periods)
    if retained_cycles != totals["cycles"]:
        raise AssertionError(f"profiler retained {retained_cycles} of {totals['cycles']} outer cycles")
    if len(periods) != totals["cycles"] or any(period["timing"]["cycles"] != 1 for period in periods):
        raise AssertionError("expected one profiler period for every outer cycle")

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

    cycle_ns = [period["timing"]["total_nanoseconds"] for period in periods]
    first_cycle_ns = cycle_ns[0]
    total_ns = totals["total_nanoseconds"]
    cycle_count = totals["cycles"]
    later_mean_ns = sum(cycle_ns[1:]) / (cycle_count - 1) if cycle_count > 1 else None

    print(
        json.dumps(
            {
                "benchmark": "map_reduce",
                "engine": "hg",
                "count": arguments.count,
                "iterations": arguments.iterations,
                "changing_values": arguments.changing_values,
                "expected_sum_values": sorted(set(expected_values)),
                "observed_output_tick_count": len(observed_values),
                "observed_output_values": observed_values,
                "timing": {
                    "outer_cycles": cycle_count,
                    "total_outer_ns": total_ns,
                    "mean_outer_ns": total_ns / cycle_count,
                    "first_cycle_ns": first_cycle_ns,
                    "later_mean_ns": later_mean_ns,
                    "wall_run_ns": wall_run_ns,
                    "start_first_tick_ns": start_first_tick_ns,
                    "steady_total_ns": steady_total_ns,
                    "steady_mean_ns": steady_mean_ns,
                    "finish_ns": finish_ns,
                    "output_intervals_ns": output_intervals_ns,
                    "profiler_period_count": len(periods),
                    "cycle_ns": cycle_ns,
                },
                "notes": [
                    "Outer cycle timing excludes graph wiring, start, and stop.",
                    "HG builds the first source dictionary during start.",
                    "Later source dictionaries are built during evaluation.",
                    "Startup includes wiring, start, and the first output.",
                    "Steady output timing is separate from outer-cycle timing.",
                ],
                "metadata": {
                    "import_path": str(Path(hg.__file__).resolve()),
                    "python_version": sys.version,
                    "engine_version": hg.version(),
                    "source_revision": source_revision(REPOSITORY_ROOT),
                    "cpu_affinity": cpu_affinity(),
                },
            },
            sort_keys=True,
        )
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
