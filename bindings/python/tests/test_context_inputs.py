import os
import subprocess
import sys

import pytest

import hgraph as hg


@hg.compute_node
def add_context(value: hg.TS[int], offset: hg.CONTEXT[hg.TS[int]] = None, amount: int = 0) -> hg.TS[int]:
    return value.value + offset.value + amount


@hg.compute_node
def add_context_only(value: hg.TS[int], offset: hg.CONTEXT[hg.TS[int]] = None) -> hg.TS[int]:
    return value.value + offset.value


optional_context_values = []


@hg.node
def add_optional_context(value: int, offset: hg.CONTEXT[int | None] = None) -> int:
    optional_context_values.append(offset)
    return value + (offset if offset is not None else 0)


@hg.compute_node
def make_values(trigger: hg.TS[int]) -> hg.TSD[int, hg.TS[int]]:
    return {1: trigger.value}


def test_context_node_input_uses_the_name_assigned_by_with_as():
    @hg.graph
    def graph(value: hg.TS[int], source: hg.TS[int]) -> hg.TS[int]:
        with source as offset:
            return add_context(value)

    assert hg.run_graph(graph, [1, 2], [10, 20]) == [11, 22]


def test_ordinary_positional_argument_after_context_input_keeps_its_binding():
    @hg.graph
    def graph(value: hg.TS[int], source: hg.TS[int]) -> hg.TS[int]:
        with source as offset:
            return add_context(value, 5)

    assert hg.run_graph(graph, [1], [10]) == [16]


def test_context_graph_input_is_available_while_wiring_its_body():
    @hg.graph
    def inner(value: hg.TS[int], offset: hg.CONTEXT[hg.TS[int]] = None) -> hg.TS[int]:
        return add_context(value)

    @hg.graph
    def outer(value: hg.TS[int], source: hg.TS[int]) -> hg.TS[int]:
        with source as offset:
            return inner(value)

    assert hg.run_graph(outer, [1, 2], [10, 20]) == [11, 22]


def test_context_input_can_be_overridden_by_name_and_cannot_bind_positionally():
    @hg.graph
    def explicit(value: hg.TS[int], source: hg.TS[int], override: hg.TS[int]) -> hg.TS[int]:
        with source as offset:
            return add_context(value, offset=override)

    @hg.graph
    def positional(value: hg.TS[int], source: hg.TS[int]) -> hg.TS[int]:
        return add_context_only(value, source)

    assert hg.run_graph(explicit, [1, 2], [10, 20], [100, 200]) == [101, 202]
    with pytest.raises(TypeError, match="positional"):
        hg.run_graph(positional, [1], [10])


def test_explicit_none_overrides_lexical_optional_context():
    @hg.graph
    def graph(value: hg.TS[int], source: hg.TS[int]) -> hg.TS[int]:
        with source as offset:
            return add_optional_context(value, offset=None)

    optional_context_values.clear()
    assert hg.run_graph(graph, [1, 2], [10, 20]) == [1, 2]
    assert optional_context_values == [None, None]


def test_missing_optional_scalar_context_is_none():
    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[int]:
        return add_optional_context(value)

    optional_context_values.clear()
    assert hg.run_graph(graph, [1, 2]) == [1, 2]
    assert optional_context_values == [None, None]


def test_scalar_context_managers_wrap_evaluation_in_parameter_order():
    events = []

    class First:
        def __enter__(self):
            events.append("enter first")
            return self

        def __exit__(self, exc_type, exc_value, traceback):
            events.append("exit first")

    class Second:
        def __enter__(self):
            events.append("enter second")
            return self

        def __exit__(self, exc_type, exc_value, traceback):
            events.append("exit second")

    expected_first = First()
    expected_second = Second()

    @hg.compute_node
    def evaluate(
        value: hg.TS[int],
        clock: hg.EvaluationClock = None,
        first: hg.CONTEXT[First] = None,
        *,
        second: hg.CONTEXT[Second] = None,
    ) -> hg.TS[int]:
        events.append(("evaluate", first is expected_first, second is expected_second))
        return value.value

    @evaluate.start
    def start():
        events.append("start")

    @evaluate.stop
    def stop():
        events.append("stop")

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[int]:
        return evaluate(value, first=expected_first, second=expected_second)

    assert hg.run_graph(graph, [1]) == [1]
    assert events == [
        "start",
        "enter first",
        "enter second",
        ("evaluate", True, True),
        "exit second",
        "exit first",
        "stop",
    ]


@pytest.mark.parametrize("suppress", [True, False])
def test_scalar_context_manager_applies_exception_suppression_after_cleanup(suppress):
    events = []

    class SuppressingContext:
        def __enter__(self):
            events.append("enter")
            return self

        def __exit__(self, exc_type, exc_value, traceback):
            events.append(("exit", exc_type))
            return suppress

    context = SuppressingContext()

    @hg.compute_node
    def fail_on_first(
        value: hg.TS[int], context: hg.CONTEXT[SuppressingContext] = None
    ) -> hg.TS[int]:
        if value.value == 1:
            raise RuntimeError("evaluation failed")
        return value.value

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[int]:
        return fail_on_first(value, context=context)

    if suppress:
        assert hg.run_graph(graph, [1, 3]) == [None, 3]
        assert events == ["enter", ("exit", RuntimeError), "enter", ("exit", None)]
    else:
        with pytest.raises(RuntimeError, match="evaluation failed"):
            hg.run_graph(graph, [1, 3])
        assert events == ["enter", ("exit", RuntimeError)]


def test_scalar_context_managers_are_rejected_for_sources_generators_and_queues():
    with pytest.raises(TypeError, match="scalar contexts are not supported"):
        @hg.source_node
        def source(context: hg.CONTEXT[int] = None) -> hg.TS[int]:
            return 1

    with pytest.raises(TypeError, match="scalar contexts are not supported"):
        @hg.generator
        def generator(context: hg.CONTEXT[int] = None) -> hg.TS[int]:
            yield 1

    with pytest.raises(TypeError, match="scalar contexts are not supported"):
        @hg.queue
        def queue(context: hg.CONTEXT[int] = None) -> hg.TS[int]:
            return 1


def test_run_graph_binds_contexts_in_declaration_order():
    class Offset:
        def __init__(self, value: int):
            self.value = value

    @hg.compute_node
    def combine(
        value: hg.TS[int], scale: hg.TS[int], offset: hg.CONTEXT[Offset | None] = None
    ) -> hg.TS[int]:
        return value.value * scale.value + (offset.value if offset is not None else 0)

    @hg.graph
    def graph(
        value: hg.TS[int], offset: hg.CONTEXT[Offset | None] = None, *, scale: hg.TS[int]
    ) -> hg.TS[int]:
        return combine(value, scale)

    assert hg.run_graph(graph, [1, 2], scale=[2, 3]) == [2, 6]
    assert hg.run_graph(graph, [1, 2], offset=Offset(10), scale=[2, 3]) == [12, 16]


def test_native_operator_context_overload_exits_cleanly():
    script = (
        "import hgraph as hg\n"
        "class Context: pass\n"
        "@hg.compute_node(overloads=hg.operators.add)\n"
        "def add_bool(lhs: hg.TS[bool], rhs: hg.TS[bool], context: hg.CONTEXT[Context] = None) -> hg.TS[bool]:\n"
        "    return lhs.value and rhs.value\n"
        "@hg.graph\n"
        "def graph(lhs: hg.TS[bool], rhs: hg.TS[bool], value: Context) -> hg.TS[bool]:\n"
        "    with hg.operators.const_(value) as context:\n"
        "        return hg.operators.add(lhs, rhs)\n"
        "assert hg.run_graph(graph, [True], [True], value=Context()) == [True]\n"
    )
    process = subprocess.run(
        [sys.executable, "-c", script],
        capture_output=True,
        env=os.environ.copy(),
        text=True,
        check=False,
    )

    assert process.returncode == 0, process.stderr
    assert "nanobind: leaked" not in process.stderr


def test_missing_context_input_fails_during_wiring():
    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[int]:
        return add_context(value)

    with pytest.raises(ValueError, match="required context 'offset' is not available"):
        hg.run_graph(graph, [1])


def test_context_is_removed_after_the_context_body_raises_during_wiring():
    @hg.graph
    def failing(value: hg.TS[int], source: hg.TS[int]) -> hg.TS[int]:
        with source as offset:
            add_context(value)
            raise RuntimeError("wiring failed")

    @hg.graph
    def missing(value: hg.TS[int]) -> hg.TS[int]:
        return add_context(value)

    with pytest.raises(RuntimeError, match="wiring failed"):
        hg.run_graph(failing, [1], [10])

    with pytest.raises(ValueError, match="required context 'offset' is not available"):
        hg.run_graph(missing, [1])


def test_nested_context_scopes_restore_the_outer_binding():
    @hg.graph
    def graph(value: hg.TS[int], outer: hg.TS[int], inner: hg.TS[int]) -> hg.TS[int]:
        with outer as offset:
            with inner as offset:
                inner_value = add_context(value)
            outer_value = add_context(value)
            return inner_value + outer_value

    assert hg.run_graph(graph, [1], [10], [100]) == [112]


def test_context_input_crosses_a_map_graph_boundary():
    @hg.graph
    def branch(key: hg.TS[int], value: hg.TS[int], offset: hg.CONTEXT[hg.TS[int]] = None) -> hg.TS[int]:
        return add_context(value)

    @hg.graph
    def graph(trigger: hg.TS[int], source: hg.TS[int]) -> hg.TS[int]:
        with source as offset:
            mapped = hg.map(branch, make_values(trigger), __key_arg__=0)
            return mapped[1]

    assert hg.run_graph(graph, [1, 2], [10, 20]) == [11, 22]
