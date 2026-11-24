from collections.abc import Callable
from dataclasses import FrozenInstanceError
from datetime import datetime, timedelta
from typing import get_args, get_origin, get_type_hints
import gc
import inspect
import weakref

import pytest

import hgraph as hg


@pytest.mark.parametrize("options", [{}, {"invalidate_output": None, "keep_running": None}])
def test_try_except_captures_failure_recovery_and_publishes_node_error(options):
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
        captured = hg.try_except(risky, value, **options)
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


@pytest.mark.parametrize("options", [{}, {"invalidate_output": None, "keep_running": None}])
@pytest.mark.parametrize("plain_callable", [False, True])
def test_try_except_graph_defaults_to_invalidating_output_and_stopping_after_failure(options, plain_callable):
    evaluations = 0
    stop_calls = 0

    @hg.compute_node
    def risky(value: hg.TS[int]) -> hg.TS[int]:
        nonlocal evaluations
        evaluations += 1
        if value.value == 2:
            raise ValueError("expected graph failure")
        return value.value * 10

    @risky.stop
    def stop():
        nonlocal stop_calls
        stop_calls += 1

    @hg.graph
    def child(value: hg.TS[int]) -> hg.TS[int]:
        return risky(value)

    definition = (lambda value: risky(value)) if plain_callable else child

    @hg.compute_node(valid=())
    def observe(
        output: hg.TS[int], exception: hg.TS[hg.NodeError], trigger: hg.TS[int]
    ) -> hg.TS[object]:
        return (
            output.value if output.valid else None,
            exception.value if exception.valid else None,
        )

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[object]:
        captured = hg.try_except(definition, value, **options)
        return observe(
            hg.operators.getattr(captured, hg.symbol("out")),
            hg.operators.getattr(captured, hg.symbol("exception")),
            value,
        )

    result = hg.run_graph(graph, [1, 2, 3])
    assert [output for output, _ in result] == [10, None, None]
    assert result[0][1] is None
    assert all("expected graph failure" in error.message for _, error in result[1:])
    assert evaluations == 2
    assert stop_calls == 1


@pytest.mark.parametrize("plain_callable", [False, True])
def test_try_except_graph_can_continue_after_a_failure(plain_callable):
    evaluations = 0

    @hg.compute_node
    def risky(value: hg.TS[int], state: hg.State[list] = None) -> hg.TS[int]:
        nonlocal evaluations
        evaluations += 1
        state.append(value.value)
        if value.value == 2:
            raise ValueError("expected graph failure")
        return len(state) * 10

    @hg.graph
    def child(value: hg.TS[int]) -> hg.TS[int]:
        return risky(value)

    definition = (lambda value: risky(value)) if plain_callable else child

    @hg.compute_node(valid=())
    def observe(
        output: hg.TS[int], exception: hg.TS[hg.NodeError], trigger: hg.TS[int]
    ) -> hg.TS[object]:
        return (
            output.value if output.valid else None,
            exception.value if exception.valid else None,
        )

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[object]:
        captured = hg.try_except(definition, value, keep_running=True)
        return observe(
            hg.operators.getattr(captured, hg.symbol("out")),
            hg.operators.getattr(captured, hg.symbol("exception")),
            value,
        )

    result = hg.run_graph(graph, [1, 2, 3])
    assert [output for output, _ in result] == [10, None, 30]
    assert result[0][1] is None
    assert all("expected graph failure" in error.message for _, error in result[1:])
    assert evaluations == 3


def test_try_except_graph_reports_first_failure_in_each_cycle():
    attempts = []

    @hg.compute_node
    def fail_first(value: hg.TS[int]) -> hg.TS[int]:
        attempts.append(("first", value.value))
        raise ValueError(f"first failure {value.value}")

    @hg.compute_node
    def fail_second(value: hg.TS[int]) -> hg.TS[int]:
        attempts.append(("second", value.value))
        raise ValueError(f"second failure {value.value}")

    @hg.compute_node
    def sibling(value: hg.TS[int]) -> hg.TS[int]:
        attempts.append(("sibling", value.value))
        return value.value

    @hg.graph
    def child(value: hg.TS[int]) -> hg.TS[int]:
        return fail_first(value) + fail_second(value) + sibling(value)

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[hg.NodeError]:
        captured = hg.try_except(child, value, keep_running=True)
        return hg.operators.getattr(captured, hg.symbol("exception"))

    result = hg.run_graph(graph, [1, 2])

    assert attempts == [
        ("first", 1),
        ("second", 1),
        ("sibling", 1),
        ("first", 2),
        ("second", 2),
        ("sibling", 2),
    ]
    assert "ValueError: first failure 1" in result[0].message
    assert "ValueError: first failure 2" in result[1].message


def test_try_except_graph_does_not_capture_an_inner_node_exception():
    @hg.compute_node
    def risky(value: hg.TS[int]) -> hg.TS[int]:
        if value.value == 2:
            raise ValueError("inner node failure")
        return value.value

    @hg.graph
    def child(value: hg.TS[int]) -> hg.TS[hg.NodeError]:
        captured = hg.try_except(risky, value)
        return hg.operators.getattr(captured, hg.symbol("exception"))

    @hg.compute_node(valid=())
    def observe(
        inner_error: hg.TS[hg.NodeError], outer_error: hg.TS[hg.NodeError], trigger: hg.TS[int]
    ) -> hg.TS[object]:
        return (
            inner_error.value if inner_error.valid else None,
            outer_error.value if outer_error.valid else None,
        )

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[object]:
        captured = hg.try_except(child, value, keep_running=True)
        return observe(
            hg.operators.getattr(captured, hg.symbol("out")),
            hg.operators.getattr(captured, hg.symbol("exception")),
            value,
        )

    result = hg.run_graph(graph, [1, 2])

    assert result[0] == (None, None)
    assert "inner node failure" in result[1][0].message
    assert result[1][1] is None


def test_try_except_graph_does_not_capture_an_inner_graph_exception():
    @hg.compute_node
    def risky(value: hg.TS[int]) -> hg.TS[int]:
        if value.value == 2:
            raise ValueError("inner graph failure")
        return value.value

    @hg.graph
    def failing_child(value: hg.TS[int]) -> hg.TS[int]:
        return risky(value)

    @hg.graph
    def child(value: hg.TS[int]) -> hg.TS[hg.NodeError]:
        captured = hg.try_except(failing_child, value)
        return hg.operators.getattr(captured, hg.symbol("exception"))

    @hg.compute_node(valid=())
    def observe(
        inner_error: hg.TS[hg.NodeError], outer_error: hg.TS[hg.NodeError], trigger: hg.TS[int]
    ) -> hg.TS[object]:
        return (
            inner_error.value if inner_error.valid else None,
            outer_error.value if outer_error.valid else None,
        )

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[object]:
        captured = hg.try_except(child, value, keep_running=True)
        return observe(
            hg.operators.getattr(captured, hg.symbol("out")),
            hg.operators.getattr(captured, hg.symbol("exception")),
            value,
        )

    result = hg.run_graph(graph, [1, 2])

    assert result[0] == (None, None)
    assert "inner graph failure" in result[1][0].message
    assert result[1][1] is None


def test_try_except_graph_stops_after_a_dynamic_map_branch_start_failure():
    starts = 0
    evaluations = 0

    @hg.compute_node
    def risky(value: hg.TS[int]) -> hg.TS[int]:
        nonlocal evaluations
        evaluations += 1
        return value.value

    @risky.start
    def start():
        nonlocal starts
        starts += 1
        raise RuntimeError("dynamic branch start failure")

    @hg.graph
    def branch(value: hg.TS[int]) -> hg.TS[int]:
        return risky(value)

    @hg.graph
    def child(values: hg.TSD[int, hg.TS[int]]) -> hg.TSD[int, hg.TS[int]]:
        return hg.map(branch, values)

    @hg.compute_node(valid=())
    def observe(exception: hg.TS[hg.NodeError], trigger: hg.TS[int]) -> hg.TS[object]:
        return trigger.value, exception.value.message if exception.valid else None

    @hg.graph
    def graph(values: hg.TSD[int, hg.TS[int]], trigger: hg.TS[int]) -> hg.TS[object]:
        captured = hg.try_except(child, values, keep_running=True)
        return observe(hg.operators.getattr(captured, hg.symbol("exception")), trigger)

    result = hg.run_graph(graph, [{1: 10}, None], [1, 2])

    assert starts == 1
    assert evaluations == 0
    assert result[0][0] == 1
    assert "dynamic branch start failure" in result[0][1]
    assert result[1][0] == 2
    assert "dynamic branch start failure" in result[1][1]


def test_try_except_graph_keep_running_resumes_child_timer_after_failure():
    evaluations = []
    starts = 0
    stops = 0

    @hg.compute_node
    def risky(
        value: hg.TS[int],
        state: hg.State[list] = None,
        clock: hg.EvaluationClock = None,
        scheduler: hg.Scheduler = None,
    ) -> hg.TS[int]:
        state.append(clock.evaluation_time)
        evaluations.append((clock.evaluation_time, value.value, len(state)))
        if len(state) == 1:
            scheduler.schedule_at(clock.evaluation_time + timedelta(microseconds=1))
            raise ValueError("failure before scheduled recovery")
        return value.value + len(state) * 10

    @risky.start
    def start():
        nonlocal starts
        starts += 1

    @risky.stop
    def stop():
        nonlocal stops
        stops += 1

    @hg.graph
    def child(value: hg.TS[int]) -> hg.TS[int]:
        return risky(value)

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[int]:
        captured = hg.try_except(child, value, keep_running=True)
        return hg.operators.getattr(captured, hg.symbol("out"))

    result = hg.run_graph(graph, [1], run_time=timedelta(microseconds=2))
    assert starts == 1
    assert stops == 1
    assert len(evaluations) == 2
    assert evaluations[0][1:] == (1, 1)
    assert evaluations[1][1:] == (1, 2)
    assert evaluations[1][0] - evaluations[0][0] == timedelta(microseconds=1)
    assert result == [None, 21]


def test_try_except_graph_preserves_output_when_requested():
    @hg.compute_node
    def risky(value: hg.TS[int]) -> hg.TS[int]:
        if value.value == 2:
            raise ValueError("expected graph failure")
        return value.value * 10

    @hg.graph
    def child(value: hg.TS[int]) -> hg.TS[int]:
        return risky(value)

    @hg.compute_node(valid=())
    def observe(
        output: hg.TS[int], exception: hg.TS[hg.NodeError], trigger: hg.TS[int]
    ) -> hg.TS[object]:
        return (
            output.value if output.valid else None,
            exception.value if exception.valid else None,
        )

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[object]:
        captured = hg.try_except(child, value, invalidate_output=False)
        return observe(
            hg.operators.getattr(captured, hg.symbol("out")),
            hg.operators.getattr(captured, hg.symbol("exception")),
            value,
        )

    result = hg.run_graph(graph, [1, 2, 3])
    assert [output for output, _ in result] == [10, 10, 10]
    assert result[0][1] is None
    assert all("expected graph failure" in error.message for _, error in result[1:])


def test_try_except_graph_forwards_named_scalar_arguments_and_defaults():
    @hg.graph
    def child(value: hg.TS[int], factor: int = 2, offset: int = 5) -> hg.TS[int]:
        return value * factor + offset

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[int]:
        captured = hg.try_except(child, value, factor=3)
        return hg.operators.getattr(captured, hg.symbol("out"))

    assert hg.run_graph(graph, [1, 2]) == [8, 11]


def test_try_except_graph_forwards_named_wiring_input_to_plain_callable():
    @hg.graph
    def graph(value: hg.TS[int], amount: hg.TS[int]) -> hg.TS[int]:
        captured = hg.try_except(lambda item, *, offset: item + offset, value, offset=amount)
        return hg.operators.getattr(captured, hg.symbol("out"))

    assert hg.run_graph(graph, [1, 2], [10, 20]) == [11, 22]


def test_try_except_graph_rejects_preserving_a_forwarded_reference():
    @hg.graph
    def child(value: hg.REF[hg.TS[int]]) -> hg.REF[hg.TS[int]]:
        return value

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[int]:
        captured = hg.try_except(child, value, invalidate_output=False)
        return hg.operators.getattr(captured, hg.symbol("out"))

    with pytest.raises(ValueError, match="cannot preserve a graph reference output"):
        hg.run_graph(graph, [1])


def test_try_except_graph_sinks_publish_only_the_exception():
    @hg.compute_node
    def sink(value: hg.TS[int]) -> None:
        if value.value == 2:
            raise LookupError("graph sink failure")

    @hg.graph
    def child(value: hg.TS[int]) -> None:
        sink(value)

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[hg.NodeError]:
        return hg.try_except(child, value, invalidate_output=True)

    result = hg.run_graph(graph, [1, 2])
    assert result[0] is None
    assert "graph sink failure" in result[1].message


def test_try_except_does_not_capture_graph_child_start_failures():
    @hg.compute_node
    def identity(value: hg.TS[int]) -> hg.TS[int]:
        return value.value

    @identity.start
    def start():
        raise RuntimeError("graph child start failure")

    @hg.graph
    def child(value: hg.TS[int]) -> hg.TS[int]:
        return identity(value)

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[hg.NodeError]:
        captured = hg.try_except(child, value)
        return hg.operators.getattr(captured, hg.symbol("exception"))

    with pytest.raises(RuntimeError, match="graph child start failure"):
        hg.run_graph(graph, [1])


def test_try_except_validates_options_for_nodes_and_graphs():
    @hg.node
    def identity(value: int) -> int:
        return value

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[int]:
        return value

    signature = inspect.signature(hg.try_except)
    annotations = get_type_hints(hg.try_except)
    assert any(get_origin(annotation) is Callable for annotation in get_args(annotations["definition"]))
    for name in ("invalidate_output", "keep_running"):
        assert signature.parameters[name].default is None
        assert annotations[name] == bool | None

    with pytest.raises(TypeError, match="only for graph definitions"):
        hg.try_except(identity, keep_running=False)
    with pytest.raises(TypeError, match="invalidate_output must be a bool"):
        hg.try_except(graph, invalidate_output=1)
    with pytest.raises(TypeError, match="keep_running must be a bool"):
        hg.try_except(graph, keep_running=1)


def test_try_except_rejects_noncallables_and_is_reexported():
    with pytest.raises(TypeError, match="higher-order graph functions must be decorated graphs or callables"):
        hg.try_except(object())

    assert hg.operators.try_except is hg.try_except
    assert inspect.signature(hg.try_except).parameters["definition"].kind is inspect.Parameter.POSITIONAL_ONLY
