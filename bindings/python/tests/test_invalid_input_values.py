import pytest

import hgraph as hg


@hg.schema
class _BundleValue:
    value: hg.TS[int]


@pytest.mark.parametrize(
    ("input_type", "ticks"),
    [
        (hg.TS[int], [None, 10]),
        (hg.TSW[int, hg.WindowSize[2]], [None, 10]),
        (hg.TSS[int], [None, {10}]),
        (hg.TSL[hg.TS[int], 2], [None, {0: 10}]),
        (hg.TSB[_BundleValue], [None, {"value": 10}]),
        (hg.TSD[int, hg.TS[int]], [None, {1: 10}]),
    ],
    ids=["TS", "TSW", "TSS", "TSL", "TSB", "TSD"],
)
def test_invalid_input_value_is_none(input_type, ticks):
    @hg.compute_node(valid=("trigger",))
    def observe(trigger: hg.TS[int], value: input_type) -> hg.TS[bool]:
        return value.value is None

    @hg.graph
    def graph(trigger: hg.TS[int], value: input_type) -> hg.TS[bool]:
        return observe(trigger, value)

    assert hg.run_graph(graph, [1, 2], ticks) == [True, False]


def test_invalid_reference_value_is_none():
    @hg.compute_node(valid=("trigger",))
    def observe(trigger: hg.TS[int], value: hg.REF[hg.TS[int]]) -> hg.TS[bool]:
        return not value.valid

    @hg.compute_node
    def route(trigger: hg.TS[int], value: hg.REF[hg.TS[int]]) -> hg.REF[hg.TS[int]]:
        if trigger.value == 1:
            return None
        return value.value

    @hg.graph
    def graph(trigger: hg.TS[int], value: hg.TS[int]) -> hg.TS[bool]:
        return observe(trigger, route(trigger, value))

    assert hg.run_graph(graph, [1, 2], [None, 10]) == [True, False]
