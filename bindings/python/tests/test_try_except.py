from dataclasses import FrozenInstanceError
from datetime import datetime, timedelta
import gc
import inspect
import weakref

import pytest

import hgraph as hg


def test_try_except_captures_failure_recovery_and_publishes_node_error():
    @hg.node
    def risky(value: int) -> int:
        if value == 2:
            raise ValueError("expected failure")
        return value * 10

    @hg.compute_node(valid=())
    def observe(output: hg.TS[int], exception: hg.TS[hg.NodeError]) -> hg.TS[object]:
        return output.value, exception.value if exception.valid else None

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[object]:
        captured = hg.try_except(risky, value)
        return observe(
            hg.operators.getattr(captured, hg.symbol("out")),
            hg.opt(hg.operators.getattr(captured, hg.symbol("exception"))),
        )

    start_time = datetime(2025, 1, 1)
    result = hg.run_graph(graph, [1, 2, 3], start_time=start_time)

    assert result[0] == (10, None)
    error = result[1][1]
    assert isinstance(error, hg.NodeError)
    assert "expected failure" in error.message
    assert error.wiring_path
    assert error.evaluation_time == start_time + timedelta(microseconds=1)
    assert result[1] == (10, error)
    assert result[2] == (30, error)
    assert not hasattr(error, "__traceback__")
    with pytest.raises(FrozenInstanceError):
        error.message = "changed"


def test_try_except_forwards_node_arguments_and_explicit_none():
    @hg.node
    def add(value: int, node: int, node_template: int = 5, amount: int | None = 20) -> int:
        return value + node + node_template + (amount or 0)

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[int]:
        captured = hg.try_except(add, value, node=5, node_template=7, amount=None)
        return hg.operators.getattr(captured, hg.symbol("out"))

    assert hg.run_graph(graph, [1, 2]) == [13, 14]


def test_try_except_uses_node_defaults_and_accepts_compute_nodes():
    @hg.compute_node
    def add(value: hg.TS[int], amount: int = 4) -> hg.TS[int]:
        return value.value + amount

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[int]:
        return hg.operators.getattr(hg.try_except(add, value), hg.symbol("out"))

    assert hg.run_graph(graph, [1, 2]) == [5, 6]


def test_try_except_can_invalidate_an_output_on_failure():
    @hg.compute_node
    def risky(value: hg.TS[int]) -> hg.TS[int]:
        if value.value == 2:
            raise ValueError("expected failure")
        return value.value

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[int]:
        captured = hg.try_except(risky, value, invalidate_output=True)
        return observe(hg.opt(hg.operators.getattr(captured, hg.symbol("out"))), value)

    @hg.compute_node(valid=("trigger",))
    def observe(output: hg.TS[int], trigger: hg.TS[int]) -> hg.TS[int]:
        return output.value if output.valid else -1

    assert hg.run_graph(graph, [1, 2, 3]) == [1, -1, 3]


def test_try_except_sinks_publish_only_the_exception():
    @hg.compute_node
    def sink(value: hg.TS[int]) -> None:
        if value.value == 2:
            raise LookupError("sink failure")

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[hg.NodeError]:
        return hg.try_except(sink, value)

    result = hg.run_graph(graph, [1, 2, 3])
    assert result[0] is None
    assert "sink failure" in result[1].message
    assert result[2] is None


def test_try_except_keeps_partial_tsd_changes_when_result_conversion_fails():
    output_state = []

    @hg.compute_node
    def update(value: hg.TS[int], output: hg.Output = None) -> hg.TSD[int, hg.TS[int]]:
        if value.value == 1:
            return {1: 10}
        if value.value == 2:
            return {1: hg.REMOVE, 2: "not an integer"}
        output_state.append((1 in output, 2 in output, output[2].valid))
        return {3: 30}

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TSD[int, hg.TS[int]]:
        return hg.operators.getattr(hg.try_except(update, value), hg.symbol("out"))

    result = hg.run_graph(graph, [1, 2, 3])
    assert result == [{1: 10}, {1: hg.REMOVE, 2: hg.INVALID}, {3: 30}]
    assert output_state == [(False, True, False)]


def test_try_except_does_not_capture_start_or_invalidation_failures():
    @hg.source_node
    def source() -> hg.TS[int]:
        return 1

    @source.start
    def start():
        raise RuntimeError("start failure")

    @hg.graph
    def start_graph() -> hg.TS[hg.NodeError]:
        return hg.operators.getattr(hg.try_except(source), hg.symbol("exception"))

    with pytest.raises(RuntimeError, match="start failure"):
        hg.run_graph(start_graph)

    @hg.compute_node
    def identity(value: hg.TS[int]) -> hg.TS[int]:
        return value.value

    @identity.on_invalidation
    def invalidated():
        raise RuntimeError("invalidation failure")

    @hg.graph
    def invalidation_graph(value: hg.TS[int]) -> hg.TS[hg.NodeError]:
        return hg.operators.getattr(hg.try_except(identity, value), hg.symbol("exception"))

    with pytest.raises(RuntimeError, match="invalidation failure"):
        hg.run_graph(invalidation_graph, [1, hg.INVALID])


def test_try_except_does_not_retain_the_original_exception_or_traceback():
    class Payload:
        pass

    payloads = []

    @hg.compute_node
    def fail(value: hg.TS[int]) -> hg.TS[int]:
        payload = Payload()
        payloads.append(weakref.ref(payload))
        raise ValueError("failure without retained payload")

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[hg.NodeError]:
        return hg.operators.getattr(hg.try_except(fail, value), hg.symbol("exception"))

    result = hg.run_graph(graph, [1])
    gc.collect()

    assert "failure without retained payload" in result[0].message
    assert payloads[0]() is None


def test_try_except_requires_a_python_node_definition_and_is_reexported():
    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[int]:
        return value

    with pytest.raises(TypeError, match="Python node definition"):
        hg.try_except(graph)

    with pytest.raises(TypeError, match="Python node definition"):
        hg.try_except(hg.operators.add)

    assert hg.operators.try_except is hg.try_except
    assert inspect.signature(hg.try_except).parameters["node"].kind is inspect.Parameter.POSITIONAL_ONLY
