from __future__ import annotations

import pytest

import hgraph as hg


@hg.schema
class Result:
    value: hg.TS[int]


def test_sink_node_runs_with_input_views_and_lifecycle_callbacks():
    calls = []

    @hg.sink_node
    def observe(value: hg.TS[int]):
        calls.append(("evaluate", value.value))

    @observe.start
    def start():
        calls.append(("start",))

    @observe.stop
    def stop():
        calls.append(("stop",))

    @hg.graph
    def graph(value: hg.TS[int]) -> None:
        observe(value)

    assert hg.run_graph(graph, [1, 2]) is None
    assert calls == [("start",), ("evaluate", 1), ("evaluate", 2), ("stop",)]


def test_sink_node_forwards_activity_and_validity_options():
    calls = []

    @hg.sink_node(active=("trigger",), valid=("trigger",))
    def observe(trigger: hg.TS[int], sample: hg.TS[int]) -> None:
        calls.append((trigger.value, sample.value if sample.valid else None))

    @hg.graph
    def graph(trigger: hg.TS[int], sample: hg.TS[int]) -> None:
        observe(trigger, hg.opt(sample))

    assert hg.run_graph(graph, [1, None, 2], [None, 10, None]) is None
    assert calls == [(1, None), (2, 10)]


@pytest.mark.parametrize("output", [int, hg.TS[int]])
def test_sink_node_rejects_return_annotations(output):
    def invalid(value: hg.TS[int]):
        return value

    invalid.__annotations__["return"] = output

    with pytest.raises(TypeError, match="sink_node callbacks cannot declare an output"):
        hg.sink_node(invalid)


def test_sink_node_rejects_output_injection():
    def invalid(value: hg.TS[int], output: hg.Output = None):
        pass

    with pytest.raises(TypeError, match="sink_node callbacks cannot declare an output parameter"):
        hg.sink_node(invalid)


def test_sink_node_rejects_tsb_out_before_it_can_infer_an_output():
    def invalid(value: hg.TS[int], output: hg.TSB_OUT[Result] = None):
        pass

    with pytest.raises(TypeError, match="sink_node callbacks cannot declare an output parameter"):
        hg.sink_node(invalid)
