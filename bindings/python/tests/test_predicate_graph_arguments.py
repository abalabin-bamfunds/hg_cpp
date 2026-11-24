import gc
import subprocess
import sys
import textwrap
import weakref
from datetime import timedelta

import hgraph as hg
import pytest


def test_until_true_accepts_python_graph_and_node_predicates():
    @hg.graph
    def graph_predicate(value: hg.TS[int], threshold: int = 2) -> hg.TS[bool]:
        return value > threshold

    @hg.compute_node
    def node_predicate(value: hg.TS[int], threshold: int = 2) -> hg.TS[bool]:
        return value.value > threshold

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[bool]:
        return hg.operators.until_true(graph_predicate, value)

    @hg.graph
    def node(value: hg.TS[int]) -> hg.TS[bool]:
        return hg.operators.until_true(node_predicate, value)

    assert hg.run_graph(graph, [1, 2, 3, 4]) == [False, False, True, None]
    assert hg.run_graph(node, [1, 2, 3, 4]) == [False, False, True, None]


def test_until_true_accepts_scalar_sources_and_named_arguments_in_either_order():
    @hg.graph
    def predicate(value: hg.TS[int], threshold: int = 2) -> hg.TS[bool]:
        return value > threshold

    @hg.graph
    def named(value: hg.TS[int]) -> hg.TS[bool]:
        return hg.operators.until_true(value=value, condition=predicate)

    @hg.graph
    def reverse_named(value: hg.TS[int]) -> hg.TS[bool]:
        return hg.operators.until_true(condition=predicate, value=value)

    @hg.graph
    def scalar_source() -> hg.TS[bool]:
        return hg.operators.until_true(predicate, 3)

    assert hg.run_graph(named, [1, 2, 3, 4]) == [False, False, True, None]
    assert hg.run_graph(reverse_named, [1, 2, 3, 4]) == [False, False, True, None]
    assert hg.run_graph(scalar_source) == [True]


def test_until_true_accepts_plain_lambda_predicates_with_positional_and_named_arguments():
    predicate = lambda value: value > 2

    @hg.graph
    def positional(value: hg.TS[int]) -> hg.TS[bool]:
        return hg.operators.until_true(predicate, value)

    @hg.graph
    def named(value: hg.TS[int]) -> hg.TS[bool]:
        return hg.operators.until_true(value=value, condition=predicate)

    expected = [False, False, True, None]
    assert hg.run_graph(positional, [1, 2, 3, 4]) == expected
    assert hg.run_graph(named, [1, 2, 3, 4]) == expected


def test_until_true_plain_function_runs_during_wiring_only():
    calls = []

    def predicate(value):
        calls.append(None)
        return value > 2

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[bool]:
        return hg.operators.until_true(predicate, value)

    assert hg.run_graph(graph, [1, 2]) == [False, False]
    short_run_calls = len(calls)
    assert short_run_calls > 0
    calls.clear()

    assert hg.run_graph(graph, [1, 2, 3, 4, 5, 6]) == [False, False, True, None, None, None]
    assert len(calls) == short_run_calls


def test_until_true_accepts_a_specialized_node_predicate():
    @hg.compute_node
    def predicate[VALUE](value: hg.TS[VALUE], threshold: VALUE = 2) -> hg.TS[bool]:
        return value.value > threshold

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[bool]:
        return hg.operators.until_true(predicate[int], value)

    assert hg.run_graph(graph, [1, 2, 3, 4]) == [False, False, True, None]


def test_until_true_accepts_a_node_that_lifts_a_scalar_result():
    @hg.node
    def predicate(value: int, threshold: int = 2) -> bool:
        return value > threshold

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[bool]:
        return hg.operators.until_true(predicate, value)

    assert hg.run_graph(graph, [1, 2, 3, 4]) == [False, False, True, None]


def test_until_true_node_predicate_receives_context_inputs():
    @hg.compute_node
    def predicate(
        value: hg.TS[int], threshold: hg.CONTEXT[hg.TS[int]] = None
    ) -> hg.TS[bool]:
        return value.value > threshold.value

    @hg.graph
    def graph(value: hg.TS[int], threshold: hg.TS[int]) -> hg.TS[bool]:
        with threshold as threshold:
            return hg.operators.until_true(predicate, value)

    assert hg.run_graph(graph, [3, None, None], [4, 2, 2]) == [False, True, None]


def test_freeze_accepts_a_python_graph_predicate():
    @hg.graph
    def predicate(value: hg.TS[int]) -> hg.TS[bool]:
        return value > 2

    @hg.graph
    def graph(value: hg.TS[int], signal: hg.TS[int]) -> hg.TS[int]:
        return hg.operators.sample(signal, hg.operators.freeze(predicate, value))

    @hg.graph
    def reverse_named(value: hg.TS[int], signal: hg.TS[int]) -> hg.TS[int]:
        frozen = hg.operators.freeze(value=value, condition=predicate)
        return hg.operators.sample(signal, frozen)

    assert hg.run_graph(graph, [1, 2, 3, 4], [0, 1, 2, 3]) == [1, 2, 3, 3]
    assert hg.run_graph(reverse_named, [1, 2, 3, 4], [0, 1, 2, 3]) == [1, 2, 3, 3]


def test_freeze_accepts_plain_lambda_predicates_with_positional_and_named_arguments():
    predicate = lambda value: value > 2

    @hg.graph
    def positional(value: hg.TS[int], signal: hg.TS[int]) -> hg.TS[int]:
        return hg.operators.sample(signal, hg.operators.freeze(predicate, value))

    @hg.graph
    def named(value: hg.TS[int], signal: hg.TS[int]) -> hg.TS[int]:
        frozen = hg.operators.freeze(value=value, condition=predicate)
        return hg.operators.sample(signal, frozen)

    expected = [1, 2, 3, 3]
    assert hg.run_graph(positional, [1, 2, 3, 4], [0, 1, 2, 3]) == expected
    assert hg.run_graph(named, [1, 2, 3, 4], [0, 1, 2, 3]) == expected


def test_freeze_with_a_python_graph_predicate_snapshots_a_collection():
    @hg.graph
    def predicate(values: hg.TS[dict[int, int]]) -> hg.TS[bool]:
        return hg.operators.len_(values) > 1

    @hg.graph
    def graph(values: hg.TS[dict[int, int]], signal: hg.TS[int]) -> hg.TS[int]:
        return hg.operators.sample(signal, hg.operators.sum_(hg.operators.freeze(predicate, values)))

    assert hg.run_graph(
        graph,
        [{1: 1}, {1: 2}, {1: 3, 2: 30}, {1: 4, 2: 40}],
        [0, 1, 2, 3],
    ) == [1, 2, 33, 33]


def test_predicate_owner_survives_deferred_evaluation():
    predicate_owner_refs = []

    def make_predicate():
        @hg.compute_node
        def predicate(value: hg.TS[int]) -> hg.TS[bool]:
            assert predicate_owner_refs[-1]() is not None
            return value.value > 2

        predicate_owner_refs.append(weakref.ref(predicate))
        return predicate

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[bool]:
        local_predicate = make_predicate()
        result = hg.operators.until_true(local_predicate, value)
        del local_predicate
        return result

    assert hg.run_graph(graph, [1, 2, 3, 4]) == [False, False, True, None]


def test_plain_lambda_closure_owner_survives_runtime_evaluation():
    predicate_owners = []

    @hg.compute_node
    def observe(value: hg.TS[bool]) -> hg.TS[bool]:
        assert predicate_owners[-1]() is not None
        return value.value

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[bool]:
        threshold = 2
        predicate = lambda current: observe(current > threshold)
        predicate_owners.append(weakref.ref(predicate))
        result = hg.operators.until_true(predicate, value)
        del predicate
        gc.collect()
        return result

    assert hg.run_graph(graph, [1, 2, 3, 4]) == [False, False, True, None]


def test_predicate_graph_rejects_plain_lambda_with_non_boolean_output():
    @hg.graph
    def until_true(value: hg.TS[int]) -> hg.TS[bool]:
        return hg.operators.until_true(lambda current: current + 1, value)

    @hg.graph
    def freeze(value: hg.TS[int]) -> hg.TS[int]:
        return hg.operators.freeze(lambda current: current + 1, value)

    with pytest.raises(ValueError, match="until_true requires a Boolean graph result"):
        hg.run_graph(until_true, [1])

    with pytest.raises(ValueError, match="until_true requires a Boolean graph result"):
        hg.run_graph(freeze, [1])


def test_predicate_graph_rejects_non_boolean_outputs():
    @hg.graph
    def predicate(value: hg.TS[int]) -> hg.TS[int]:
        return value

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[bool]:
        return hg.operators.until_true(predicate, value)

    with pytest.raises(ValueError, match="until_true requires a Boolean graph result"):
        hg.run_graph(graph, [1])


def test_predicate_operators_remain_native_operators_with_overload_registration():
    assert type(hg.operators.until_true) is type(hg.operators.add)
    assert type(hg.operators.freeze) is type(hg.operators.add)
    assert callable(hg.operators.until_true._register_overload)
    assert callable(hg.operators.freeze._register_overload)


def test_callable_instances_remain_python_scalar_values():
    class CallableValue:
        def __call__(self):
            raise AssertionError("callable scalar values must not be treated as graph functions")

    value = CallableValue()

    @hg.graph
    def graph() -> hg.TS[CallableValue]:
        return hg.operators.const_(value)

    assert hg.run_graph(graph)[0] is value


@pytest.mark.parametrize("decorator", [hg.graph, hg.node])
def test_until_true_forwards_multiple_positional_named_and_default_arguments(decorator):
    if decorator is hg.node:
        @decorator
        def predicate(left: int, right: int, *, offset: hg.Scalar[int] = 1) -> bool:
            return left + offset > right
    else:
        @decorator
        def predicate(left: hg.TS[int], right: hg.TS[int], *, offset: int = 1) -> hg.TS[bool]:
            return left + offset > right

    @hg.graph
    def positional(left: hg.TS[int], right: hg.TS[int]) -> hg.TS[bool]:
        return hg.operators.until_true(predicate, left, right)

    @hg.graph
    def named(left: hg.TS[int], right: hg.TS[int]) -> hg.TS[bool]:
        return hg.operators.until_true(right=right, offset=2, condition=predicate, left=left)

    assert hg.run_graph(positional, [1, 2, 3, 4], [3, 3, 3, 3]) == [False, False, True, None]
    assert hg.run_graph(named, [1, 2, 3, 4], [3, 3, 3, 3]) == [False, True, None, None]


def test_until_true_forwards_plain_function_defaults_and_keyword_only_arguments():
    def predicate(current, limit=2, *, offset=1):
        assert isinstance(offset, int)
        return current + offset > limit

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[bool]:
        return hg.operators.until_true(predicate, value, offset=0)

    assert hg.run_graph(graph, [1, 2, 3, 4]) == [False, False, True, None]


def test_until_true_preserves_scalar_arguments_until_inner_binding():
    received = []

    @hg.node
    def scalar_predicate(value: hg.Scalar[int], threshold: hg.Scalar[int]) -> bool:
        received.append((value, threshold))
        return value > threshold

    @hg.graph
    def graph() -> hg.TS[bool]:
        return hg.operators.until_true(scalar_predicate, 3, threshold=2)

    assert hg.run_graph(graph) == [True]
    assert received == [(3, 2)]


def test_until_true_rejects_unknown_forwarded_keyword_names():
    def predicate(current):
        return current > 2

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[bool]:
        return hg.operators.until_true(condition=predicate, value=value)

    with pytest.raises(ValueError, match="unknown named argument"):
        hg.run_graph(graph, [1])


def test_until_true_accepts_a_bound_method_without_treating_its_owner_as_a_graph():
    class Threshold:
        def __init__(self, limit):
            self.limit = limit

        def reached(self, current):
            return current > self.limit

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[bool]:
        return hg.operators.until_true(Threshold(2).reached, value)

    assert hg.run_graph(graph, [1, 2, 3, 4]) == [False, False, True, None]


def test_until_true_invalidates_and_revalidates_before_stopping():
    @hg.node
    def predicate(current: int) -> bool:
        return current > 2

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[bool]:
        return hg.operators.valid(hg.operators.until_true(predicate, value))

    assert hg.run_graph(graph, [1, hg.INVALID, 2, 3, hg.INVALID, 1]) == [True, False, True, None, None, None]


def test_until_true_timer_graph_ticks_without_input_ticks_and_stops_at_true():
    calls = []
    stopped = []

    @hg.node
    def timer(
        clock: hg.EvaluationClock = None,
        scheduler: hg.Scheduler = None,
        state: hg.State[list] = None,
    ) -> bool:
        calls.append(clock.now)
        state.append(None)
        scheduler.schedule_at(clock.now + timedelta(microseconds=1))
        return len(state) == 3

    @timer.stop
    def stop():
        stopped.append(True)

    @hg.graph
    def predicate() -> hg.TS[bool]:
        return timer()

    @hg.graph
    def graph() -> hg.TS[bool]:
        return hg.operators.until_true(predicate)

    assert hg.run_graph(graph) == [False, False, True]
    assert len(calls) == 3
    assert stopped == [True]


def test_until_true_observes_independent_graph_sources():
    @hg.graph
    def predicate(value: hg.TS[int]) -> hg.TS[bool]:
        return hg.operators.delay(value > 2, timedelta(microseconds=2))

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[bool]:
        return hg.operators.until_true(predicate, value)

    assert hg.run_graph(graph, [1, 3]) == [None, None, False, True]


def test_freeze_callable_snapshots_a_reference_target_and_ignores_later_updates():
    @hg.graph
    def graph(values: hg.TSD[int, hg.TS[int]], signal: hg.TS[int]) -> hg.TS[int]:
        item = values[1]
        frozen = hg.operators.freeze(lambda current: current > 15, item)
        return hg.operators.sample(signal, frozen)

    assert hg.run_graph(graph, [{1: 10}, {1: 20}, {1: 30}, {1: hg.REMOVE}], [0, 1, 2, 3]) == [10, 20, 20, 20]


def test_freeze_callable_snapshots_time_series_collections():
    @hg.graph
    def predicate(values: hg.TSD[int, hg.TS[int]]) -> hg.TS[bool]:
        return hg.operators.sum_(values) > 20

    @hg.graph
    def graph(values: hg.TSD[int, hg.TS[int]], signal: hg.TS[int]) -> hg.TS[int]:
        frozen = hg.operators.freeze(predicate, values)
        return hg.operators.sample(signal, hg.operators.sum_(frozen))

    assert hg.run_graph(graph, [{1: 10}, {2: 20}, {1: 100}, {2: hg.REMOVE}], [0, 1, 2, 3]) == [10, 30, 30, 30]


@pytest.mark.parametrize("decorator", [hg.graph, hg.node])
def test_until_true_rejects_a_predicate_without_an_output(decorator):
    @decorator
    def predicate() -> None:
        pass

    @hg.graph
    def graph() -> hg.TS[bool]:
        return hg.operators.until_true(predicate)

    with pytest.raises(ValueError, match="until_true requires a Boolean graph result"):
        hg.run_graph(graph)


def test_predicate_graph_wrapper_survives_collection_before_compilation_and_runtime():
    owners = []

    @hg.node
    def collect(current: int) -> bool:
        gc.collect()
        assert owners[-1]() is not None
        return current > 2

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[bool]:
        @hg.graph
        def predicate(current: hg.TS[int]) -> hg.TS[bool]:
            return collect(current)

        owners.append(weakref.ref(predicate))
        result = hg.operators.until_true(predicate, value)
        del predicate
        gc.collect()
        assert owners[-1]() is not None
        return result

    assert hg.run_graph(graph, [1, 2, 3, 4]) == [False, False, True, None]
    gc.collect()
    assert owners[-1]() is None


def test_shared_predicate_has_independent_state_per_call_and_run():
    @hg.node
    def predicate(value: int, state: hg.State[list] = None) -> bool:
        state.append(value)
        return len(state) == 2

    @hg.node
    def count(left: bool, right: bool) -> int:
        return int(left) + int(right)

    @hg.graph
    def graph(left: hg.TS[int], right: hg.TS[int]) -> hg.TS[int]:
        first = hg.operators.until_true(predicate, left)
        second = hg.operators.until_true(predicate, right)
        return count(first, second)

    expected = [0, 1, 2, None]
    for _ in range(2):
        assert hg.run_graph(graph, [1, 2, 3, 4], [1, None, 3, 4]) == expected


@pytest.mark.parametrize("definition_kind", ["graph", "node", "function"])
def test_generic_graph_argument_conversion_supports_a_non_predicate_operator(definition_kind):
    from hgraph._hg_test_extension import native_apply_graph

    if definition_kind == "graph":
        @hg.graph
        def increment(value: hg.TS[int]) -> hg.TS[int]:
            return value + 1
    elif definition_kind == "node":
        @hg.node
        def increment(value: int) -> int:
            return value + 1
    else:
        increment = lambda value: value + 1

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[int]:
        return native_apply_graph(function=increment, value=value)

    assert hg.run_graph(graph, [1, hg.INVALID, 3]) == [2, None, 4]


def test_generic_graph_owner_initializes_a_constant_result_without_repeating_unchanged_ticks():
    from hgraph._hg_test_extension import native_apply_graph

    @hg.graph
    def constant(value: hg.TS[int]) -> hg.TS[int]:
        return hg.operators.const_(7)

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[int]:
        return native_apply_graph(constant, value)

    assert hg.run_graph(graph, [1, 2, hg.INVALID, 3]) == [7, None, None, None]


@pytest.mark.parametrize("kind", ["function", "method"])
def test_explicit_callable_scalar_registration_takes_precedence(kind):
    script = """
        import hgraph as hg
        from hgraph._hg_test_extension import register_python_type_alias

        class StoredCallable:
            pass

        class Owner:
            def method(self):
                raise AssertionError("a registered scalar must not be called")

        def function():
            raise AssertionError("a registered scalar must not be called")

        value = function if KIND == "function" else Owner().method
        assert register_python_type_alias(type(value), StoredCallable)

        @hg.graph
        def graph() -> hg.TS[StoredCallable]:
            return hg.operators.const_(value)

        assert hg.run_graph(graph)[0] is value
    """
    result = subprocess.run(
        [sys.executable, "-c", "KIND = " + repr(kind) + "\n" + textwrap.dedent(script)],
        capture_output=True, text=True, timeout=30,
    )
    assert result.returncode == 0, result.stdout + result.stderr
    assert "nanobind: leaked" not in result.stderr


def test_until_true_preserves_specialized_graph_type_arguments():
    @hg.graph
    def predicate[VALUE](current: hg.TS[VALUE], threshold: VALUE = 2) -> hg.TS[bool]:
        return current > threshold

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[bool]:
        return hg.operators.until_true(predicate[int], value)

    assert hg.run_graph(graph, [1, 2, 3, 4]) == [False, False, True, None]


def test_until_true_preserves_scalar_and_time_series_inner_overload_selection():
    @hg.operator
    def predicate(current: hg.TS[int]) -> hg.TS[bool]:
        pass

    @predicate.overload
    @hg.graph
    def scalar(current: int) -> bool:
        assert isinstance(current, int)
        return current == 3

    @predicate.overload
    @hg.graph
    def series(current: hg.TS[int]) -> hg.TS[bool]:
        return current > 2

    @hg.graph
    def scalar_graph() -> hg.TS[bool]:
        return hg.operators.until_true(lambda current: predicate(current), 3)

    @hg.graph
    def series_graph(value: hg.TS[int]) -> hg.TS[bool]:
        return hg.operators.until_true(lambda current: predicate(current), value)

    assert hg.run_graph(scalar_graph) == [True]
    assert hg.run_graph(series_graph, [1, 2, 3, 4]) == [False, False, True, None]


def test_freeze_accepts_a_node_predicate_and_recovers_before_the_snapshot():
    @hg.node
    def predicate(current: int) -> bool:
        return current > 2

    @hg.graph
    def graph(value: hg.TS[int], signal: hg.TS[int]) -> hg.TS[int]:
        return hg.operators.sample(signal, hg.operators.freeze(predicate, value))

    assert hg.run_graph(graph, [1, hg.INVALID, 2, 3, 4], [0, 1, 2, 3, 4]) == [1, None, 2, 3, 3]


def test_until_true_rejects_a_node_predicate_with_a_non_boolean_output():
    @hg.node
    def predicate(current: int) -> int:
        return current + 1

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[bool]:
        return hg.operators.until_true(predicate, value)

    with pytest.raises(ValueError, match="until_true requires a Boolean graph result"):
        hg.run_graph(graph, [1])


@pytest.mark.parametrize("result", [False, True])
@pytest.mark.parametrize("definition_kind", ["function", "graph"])
def test_until_true_accepts_a_constant_graph_result(result, definition_kind):
    @hg.graph
    def predicate() -> bool:
        return result

    @hg.graph
    def graph() -> hg.TS[bool]:
        return hg.operators.until_true(predicate if definition_kind == "graph" else lambda: result)

    assert hg.run_graph(graph) == [result]
