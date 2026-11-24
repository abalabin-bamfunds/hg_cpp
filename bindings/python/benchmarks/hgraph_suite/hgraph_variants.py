"""hgraph graphs that match modified workloads in the HG benchmark port.

The comparison runs these factories instead of the original hgraph workload when
both implementations need the same workload change. This module imports hgraph
and the hgraph benchmark scenarios; it is loaded only in the hgraph process.
"""

from typing import Tuple

import hgraph as hg
from hgraph import TS, TSD, graph, null_sink

import scenarios as sc  # hgraph benchmarks/scenarios.py


def audit_convert_collect_std(scale: float, _size_scale: float):
    cycles = int(2_000 * scale)

    @graph
    def g():
        null_sink(hg.collect[TS[Tuple[int, ...]]](sc._int_pulse(cycles)))

    return g, cycles


def audit_map_transform_std(scale: float, _size_scale: float):
    cycles = int(10_000 * scale)

    @graph
    def g():
        m = sc._audit_mapping_pulse(cycles, 8)
        null_sink(hg.flip(hg.convert[TSD[str, TS[int]]](m)))
        null_sink(hg.keys_(m))
        null_sink(hg.values_(m))

    return g, cycles


def audit_eq_tuple_std(scale: float, _size_scale: float):
    cycles = int(20_000 * scale)

    @graph
    def g():
        null_sink(hg.eq_(sc._audit_tuple_pulse(cycles), sc._audit_tuple_pulse(cycles)))

    return g, cycles


@graph
def _mesh_root(k: TS[int]) -> TS[int]:
    return hg.const(0)


@graph
def _mesh_predecessor(k: TS[int]) -> TS[int]:
    return hg.default(sc._mesh_self(_mesh_cell, k - 1), hg.const(0))


@graph
def _mesh_cell(key: TS[int], value: TS[int]) -> TS[int]:
    dependency = hg.switch_(
        key % 8 == 0,
        {
            True: _mesh_root,
            False: _mesh_predecessor,
        },
        k=key,
    )
    return hg.default(value, hg.const(0)) + dependency


def mesh_std(cycle_scale: float, size_scale: float):
    cycles = int(500 * cycle_scale)
    live = max(8, int(50 * size_scale))
    churn = 2

    @graph
    def g():
        values = sc._tsd_churn_pulse(cycles, live, churn)
        null_sink(hg.reduce(hg.add_, hg.mesh_(_mesh_cell, values), 0))

    return g, cycles


FACTORIES = {
    "audit_convert_collect_std": audit_convert_collect_std,
    "audit_map_transform_std": audit_map_transform_std,
    "audit_eq_tuple_std": audit_eq_tuple_std,
    "mesh_std": mesh_std,
}
