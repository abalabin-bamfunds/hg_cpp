import operator
from datetime import timedelta
from typing import TypeVar

import pytest

import hgraph as hg


def test_reduce_combines_dictionary_values_and_tracks_sparse_updates():
    @hg.graph
    def add(left: hg.TS[int], right: hg.TS[int]) -> hg.TS[int]:
        return left + right

    @hg.graph
    def graph(values: hg.TSD[int, hg.TS[int]]) -> hg.TS[int]:
        return hg.reduce(add, values)

    assert hg.run_graph(graph, [{1: 1, 2: 4}, {1: 2}, {1: hg.REMOVE}, {1: 7}]) == [5, 6, 4, 11]


def test_reduce_accepts_keyword_arguments_and_is_exported_from_operators():
    @hg.graph
    def add(left: int, right: int) -> int:
        return left + right

    @hg.graph
    def graph(values: hg.TSD[int, hg.TS[int]]) -> hg.TS[int]:
        return hg.operators.reduce(function=add, values=values)

    assert hg.reduce is hg.operators.reduce
    assert hg.run_graph(graph, [{1: 2, 2: 5}]) == [7]


def test_reduce_accepts_lambdas_and_builtin_binary_callables():
    @hg.graph
    def product(values: hg.TSD[int, hg.TS[int]]) -> hg.TS[int]:
        return hg.reduce(lambda left, right: left * right, values, default=1)

    @hg.graph
    def total(values: hg.TSD[int, hg.TS[int]]) -> hg.TS[int]:
        return hg.reduce(operator.add, values)

    assert hg.run_graph(product, [{}, {1: 2, 2: 3}, {1: 4}]) == [1, 6, 12]
    assert hg.run_graph(total, [{1: 2, 2: 5}]) == [7]


def test_reduce_callable_can_capture_values():
    mask = 8

    @hg.graph
    def graph(values: hg.TSD[int, hg.TS[int]]) -> hg.TS[int]:
        return hg.reduce(lambda left, right: left | right | mask, values)

    assert hg.run_graph(graph, [{1: 1, 2: 2}]) == [11]


def test_reduce_accepts_a_callable_instance_without_weak_references():
    class UnionWithMask:
        __slots__ = ("mask",)

        def __init__(self, mask: int):
            self.mask = mask

        def __call__(self, left: hg.TS[int], right: hg.TS[int]) -> hg.TS[int]:
            return left | right | self.mask

    combine = UnionWithMask(8)

    @hg.graph
    def graph(values: hg.TSD[int, hg.TS[int]]) -> hg.TS[int]:
        return hg.reduce(combine, values)

    assert hg.run_graph(graph, [{1: 1, 2: 2}]) == [11]


def test_reduce_specializes_a_generic_time_series_reducer():
    VALUE = TypeVar("VALUE")

    @hg.graph
    def add(left: hg.TS[VALUE], right: hg.TS[VALUE]) -> hg.TS[VALUE]:
        return left + right

    @hg.graph
    def graph(values: hg.TSD[int, hg.TS[int]]) -> hg.TS[int]:
        return hg.reduce(add, values)

    assert hg.run_graph(graph, [{1: 3, 2: 4}]) == [7]


def test_reduce_uses_the_default_for_valid_empty_or_all_invalid_values():
    @hg.graph
    def add(left: hg.TS[int], right: hg.TS[int]) -> hg.TS[int]:
        return left + right

    @hg.graph
    def graph(values: hg.TSD[int, hg.TS[int]]) -> hg.TS[int]:
        return hg.reduce(add, values=values, default=20)

    assert hg.run_graph(graph, [{}, hg.INVALID, {1: hg.INVALID}, {1: 4}]) == [20, None, 20, 4]


def test_reduce_without_a_default_has_no_result_for_empty_values():
    @hg.graph
    def add(left: hg.TS[int], right: hg.TS[int]) -> hg.TS[int]:
        return left + right

    @hg.graph
    def graph(values: hg.TSD[int, hg.TS[int]]) -> hg.TS[int]:
        return hg.reduce(add, values)

    assert hg.run_graph(graph, [{}, {1: 1}, {1: hg.REMOVE}]) == [None, 1, None]


def test_reduce_rejects_none_as_an_explicit_default():
    @hg.graph
    def add(left: hg.TS[int], right: hg.TS[int]) -> hg.TS[int]:
        return left + right

    @hg.graph
    def graph(values: hg.TSD[int, hg.TS[int]]) -> hg.TS[int]:
        return hg.reduce(add, values, None)

    with pytest.raises(ValueError, match="reduce default cannot be None"):
        hg.run_graph(graph, [{}])


def test_reduce_retains_a_scalar_collection_default_after_wiring():
    @hg.graph
    def first(left: hg.TS[tuple[int, ...]], right: hg.TS[tuple[int, ...]]) -> hg.TS[tuple[int, ...]]:
        return left

    @hg.graph
    def graph(values: hg.TSD[int, hg.TS[tuple[int, ...]]]) -> hg.TS[tuple[int, ...]]:
        return hg.reduce(first, values, default=(8, 9))

    assert hg.run_graph(graph, [{}]) == [(8, 9)]


@pytest.mark.parametrize("use_callable", [False, True])
def test_reduce_accepts_a_time_series_default_and_tracks_reference_updates(use_callable):
    @hg.compute_node
    def values(trigger: hg.TS[int]) -> hg.TSD[int, hg.TSS[int]]:
        if trigger.value == 1:
            return {1: {1, 2}, 2: {2, 3}}
        if trigger.value == 2:
            return {1: hg.REMOVE, 2: hg.REMOVE}
        return None

    @hg.compute_node
    def fallback(trigger: hg.TS[int]) -> hg.TSS[int]:
        if trigger.value <= 2:
            return {8}
        if trigger.value == 3:
            return {8, 9}
        return {8, 9, 10}

    @hg.graph
    def union(left: hg.TSS[int], right: hg.TSS[int]) -> hg.TSS[int]:
        return left | right

    reducer = (lambda left, right: left | right) if use_callable else union

    @hg.graph
    def graph(trigger: hg.TS[int]) -> hg.TS[int]:
        return hg.operators.len_(hg.reduce(reducer, values(trigger), default=fallback(trigger)))

    assert hg.run_graph(graph, [1, 2, 3, 4]) == [3, 1, 2, 3]


@pytest.mark.parametrize("use_callable", [False, True])
def test_reduce_observes_updates_through_reference_backed_items(use_callable):
    @hg.compute_node
    def make_references(
        trigger: hg.TS[int], left: hg.REF[hg.TS[int]], right: hg.REF[hg.TS[int]]
    ) -> hg.TSD[int, hg.REF[hg.TS[int]]]:
        if trigger.value == 1:
            return {1: left.value, 2: right.value}
        return None

    @hg.graph
    def add(left: int, right: int) -> int:
        return left + right

    reducer = (lambda lhs, rhs: lhs + rhs) if use_callable else add

    @hg.graph
    def graph(trigger: hg.TS[int], left: hg.TS[int], right: hg.TS[int]) -> hg.TS[int]:
        return hg.reduce(reducer, make_references(trigger, left, right))

    assert hg.run_graph(graph, [1, 2, 3], [10, 20, 30], [1, 2, 3]) == [11, 22, 33]


def test_reduce_tracks_membership_removed_from_mapped_dictionaries():
    @hg.graph
    def identity(value: hg.TS[int]) -> hg.TS[int]:
        return value

    @hg.graph
    def mapped(values: hg.TSD[int, hg.TS[int]]) -> hg.TS[int]:
        return hg.reduce(lambda left, right: left + right, hg.map(identity, values), default=0)

    @hg.graph
    def total(values: hg.TSD[int, hg.TS[int]]) -> hg.TS[int]:
        return hg.reduce(lambda left, right: left + right, values, default=0)

    @hg.graph
    def nested(values: hg.TSD[int, hg.TSD[int, hg.TS[int]]]) -> hg.TS[int]:
        totals = hg.map(total, values)
        return hg.reduce(lambda left, right: left + right, totals, default=0)

    updates = [{1: 1, 2: 2}, {1: 3, 2: hg.REMOVE}, {2: 4, 3: 5}, {1: hg.REMOVE, 2: hg.REMOVE}]
    assert hg.run_graph(mapped, updates) == [3, 3, 12, 5]
    assert hg.run_graph(
        nested,
        [
            {1: {1: 1, 2: 2}, 2: {1: 10}},
            {1: {2: 5}, 2: {1: 20}},
            {1: hg.REMOVE, 2: {1: 30}},
            {2: hg.REMOVE},
        ],
    ) == [13, 26, 30, 0]


@pytest.mark.parametrize(
    "values, expected",
    [
        pytest.param([{1: 1, 2: 2}], [None, None, 3], id="pair"),
        pytest.param([{1: 1, 2: 2, 3: 3, 4: 4}], [None, None, None, None, 10], id="two-level-tree"),
        pytest.param([{1: 1, 2: 2}, {2: hg.REMOVE}, None], [None, 1, None], id="retired-pair"),
    ],
)
def test_reduce_inner_timers_wake_the_tree_and_retired_pairs_do_not_publish(values, expected):
    @hg.graph
    def delayed_add(left: hg.TS[int], right: hg.TS[int]) -> hg.TS[int]:
        return hg.operators.delay(left + right, timedelta(microseconds=2))

    @hg.graph
    def reduction(items: hg.TSD[int, hg.TS[int]]) -> hg.TS[int]:
        return hg.reduce(delayed_add, items, default=99)

    assert hg.run_graph(reduction, values) == expected


@pytest.mark.parametrize("singleton", [False, True], ids=["paired-items", "singleton"])
def test_reduce_follows_retargeted_reference_items(singleton):
    @hg.compute_node
    def route_item(
        use_second: hg.TS[bool],
        first: hg.REF[hg.TS[int]],
        second: hg.REF[hg.TS[int]],
        sibling: hg.REF[hg.TS[int]],
    ) -> hg.TSD[int, hg.REF[hg.TS[int]]]:
        return {1: second.value if use_second.value else first.value, 2: sibling.value}

    @hg.compute_node
    def route_singleton(
        use_second: hg.TS[bool], first: hg.REF[hg.TS[int]], second: hg.REF[hg.TS[int]]
    ) -> hg.TSD[int, hg.REF[hg.TS[int]]]:
        return {1: second.value if use_second.value else first.value}

    @hg.graph
    def paired(
        use_second: hg.TS[bool], first: hg.TS[int], second: hg.TS[int], sibling: hg.TS[int]
    ) -> hg.TS[int]:
        return hg.reduce(lambda left, right: left + right, route_item(use_second, first, second, sibling), default=99)

    @hg.graph
    def single(use_second: hg.TS[bool], first: hg.TS[int], second: hg.TS[int]) -> hg.TS[int]:
        return hg.reduce(lambda left, right: left + right, route_singleton(use_second, first, second), default=99)

    if singleton:
        actual = hg.run_graph(single, [False, True, None], [10, None, 100], [20, None, 25])
        assert actual == [10, 20, 25]
    else:
        actual = hg.run_graph(paired, [False, True, None], [10, None, 100], [20, None, 25], [1, None, None])
        assert actual == [11, 21, 26]


@pytest.mark.parametrize(
    "replacement, update, expected",
    [
        pytest.param({3: 100, 4: 1000}, {3: 1100}, [11, 1100, 2100], id="disjoint-keys-reused-ids"),
        pytest.param({2: 1000, 1: 100}, {2: 1100}, [11, 1100, 1200], id="same-keys-reordered"),
        pytest.param({3: 100, 2: 1000}, {3: 1100}, [11, 1100, 2100], id="retained-key-same-id"),
        pytest.param({2: 100, 3: 1000}, {2: 1100}, [11, 1100, 2100], id="retained-key-remapped-id"),
        pytest.param(
            {1: hg.INVALID, 2: 100}, {1: 1000}, [11, 100, 1100], id="valid-membership-changed"
        ),
        pytest.param(
            {2: 100, 1: hg.INVALID}, {1: 1000}, [11, 100, 1100], id="valid-membership-changed-reordered"
        ),
        pytest.param(
            {1: hg.INVALID, 2: hg.INVALID}, {1: 1000}, [11, 99, 1000], id="all-items-invalid"
        ),
    ],
)
def test_reduce_rebuilds_membership_when_dictionary_reference_changes(replacement, update, expected):
    @hg.compute_node
    def select_dictionary(
        use_second: hg.TS[bool],
        first: hg.REF[hg.TSD[int, hg.TS[int]]],
        second: hg.REF[hg.TSD[int, hg.TS[int]]],
    ) -> hg.REF[hg.TSD[int, hg.TS[int]]]:
        return second.value if use_second.value else first.value

    @hg.graph
    def reduction(
        use_second: hg.TS[bool],
        first: hg.TSD[int, hg.TS[int]],
        second: hg.TSD[int, hg.TS[int]],
    ) -> hg.TS[int]:
        return hg.reduce(
            lambda left, right: left + right,
            select_dictionary(use_second, first, second),
            default=99,
        )

    actual = hg.run_graph(reduction, [False, True, None], [{1: 1, 2: 10}, None, None], [replacement, None, update])
    assert actual == expected


def test_reduce_does_not_use_empty_default_for_an_invalid_nonempty_result():
    @hg.compute_node
    def dictionary_reference(
        value: hg.REF[hg.TSD[int, hg.TS[int]]],
    ) -> hg.REF[hg.TSD[int, hg.TS[int]]]:
        return value.value

    @hg.graph
    def combine(left: hg.TS[int], right: hg.TS[int]) -> hg.TS[int]:
        total = left + right
        selected = hg.operators.if_(total != 0, total)
        return hg.operators.getattr(selected, hg.symbol("true_value"))

    @hg.graph
    def reduction(values: hg.TSD[int, hg.TS[int]]) -> hg.TS[int]:
        return hg.reduce(combine, dictionary_reference(values), default=99)

    actual = hg.run_graph(reduction, [{1: 1, 2: 2}, {1: -2}, {1: 4}, {1: hg.REMOVE, 2: hg.REMOVE}, hg.INVALID, {}])
    assert actual == [3, None, 6, 99, None, 99]


@pytest.mark.parametrize("use_callable", [False, True])
@pytest.mark.parametrize("map_values", [False, True])
def test_reduce_observes_simultaneous_updates_from_four_reference_targets(use_callable, map_values):
    @hg.compute_node
    def make_references(
        trigger: hg.TS[int],
        first: hg.REF[hg.TS[int]],
        second: hg.REF[hg.TS[int]],
        third: hg.REF[hg.TS[int]],
        fourth: hg.REF[hg.TS[int]],
    ) -> hg.TSD[int, hg.REF[hg.TS[int]]]:
        if trigger.value == 1:
            return {0: first.value, 1: second.value, 2: third.value, 3: fourth.value}

    @hg.compute_node
    def copy_value_node(value: hg.TS[int]) -> hg.TS[int]:
        return value.value

    @hg.graph
    def copy_value(value: hg.TS[int]) -> hg.TS[int]:
        return copy_value_node(value)

    @hg.compute_node
    def add(left: hg.TS[int], right: hg.TS[int]) -> hg.TS[int]:
        return left.value + right.value

    reducer = (lambda left, right: left + right) if use_callable else add

    @hg.graph
    def graph(
        trigger: hg.TS[int],
        first: hg.TS[int],
        second: hg.TS[int],
        third: hg.TS[int],
        fourth: hg.TS[int],
    ) -> hg.TS[int]:
        values = make_references(trigger, first, second, third, fourth)
        if map_values:
            values = hg.map(copy_value, values)
        return hg.reduce(reducer, values, default=0)

    assert hg.run_graph(
        graph,
        [1, 2, 3],
        [10, 11, 12],
        [20, 21, 22],
        [30, 31, 32],
        [40, 41, 42],
    ) == [100, 104, 108]
    assert hg.run_graph(
        graph,
        [1, 2, 3],
        [10, hg.INVALID, 12],
        [20, hg.INVALID, 22],
        [30, hg.INVALID, 32],
        [40, hg.INVALID, 42],
    ) == [100, 0, 108]


@pytest.mark.parametrize("use_callable", [False, True])
def test_reduce_weakens_final_item_guarantees_for_tree_reuse(use_callable):
    @hg.compute_node
    def values(trigger: hg.TS[int]) -> hg.TSD[int, hg.TS[int, hg.final]]:
        if trigger.value == 1:
            return {1: 10}
        if trigger.value == 2:
            return {1: 10, 2: 20}
        return {1: 10, 2: 20, 3: 30}

    @hg.graph
    def add(left: int, right: int) -> int:
        return left + right

    reducer = (lambda left, right: left + right) if use_callable else add

    @hg.graph
    def graph(trigger: hg.TS[int]) -> hg.TS[int]:
        return hg.reduce(reducer, values(trigger))

    assert hg.run_graph(graph, [1, 2, 3]) == [10, 30, 60]


def test_reduce_preserves_python_exceptions_from_reducer_wiring():
    class ReducerError(Exception):
        pass

    error = ReducerError("reducer wiring failed")

    @hg.graph
    def fail(left: hg.TS[int], right: hg.TS[int]) -> hg.TS[int]:
        raise error

    @hg.graph
    def graph(values: hg.TSD[int, hg.TS[int]]) -> hg.TS[int]:
        return hg.reduce(fail, values)

    with pytest.raises(ReducerError, match="reducer wiring failed") as caught:
        hg.run_graph(graph, [{1: 2, 2: 3}])
    assert caught.value is error


def test_reduce_rejects_reducer_with_the_wrong_number_of_inputs():
    @hg.graph
    def identity(value: hg.TS[int]) -> hg.TS[int]:
        return value

    @hg.graph
    def graph(values: hg.TSD[int, hg.TS[int]]) -> hg.TS[int]:
        return hg.reduce(identity, values)

    with pytest.raises(ValueError, match="exactly two time-series inputs"):
        hg.run_graph(graph, [{1: 2, 2: 3}])


def test_reduce_rejects_a_sink_reducer():
    @hg.graph
    def sink(left: hg.TS[int], right: hg.TS[int]) -> None:
        pass

    @hg.graph
    def graph(values: hg.TSD[int, hg.TS[int]]) -> hg.TS[int]:
        return hg.reduce(sink, values)

    with pytest.raises(ValueError, match="output must be a time series"):
        hg.run_graph(graph, [{1: 2, 2: 3}])


def test_reduce_rejects_incompatible_reducer_input_types():
    @hg.graph
    def concatenate(left: hg.TS[str], right: hg.TS[str]) -> hg.TS[str]:
        return left + right

    @hg.graph
    def graph(values: hg.TSD[int, hg.TS[int]]) -> hg.TS[int]:
        return hg.reduce(concatenate, values)

    with pytest.raises(ValueError, match="expected TS<string, left>"):
        hg.run_graph(graph, [{1: 2, 2: 3}])


def test_reduce_rejects_an_incompatible_reducer_output_type():
    @hg.graph
    def concatenate(left: hg.TS[int], right: hg.TS[int]) -> hg.TS[str]:
        return hg.operators.str_(left + right)

    @hg.graph
    def graph(values: hg.TSD[int, hg.TS[int]]) -> hg.TS[int]:
        return hg.reduce(concatenate, values)

    with pytest.raises(ValueError, match="output must have the TSD item value type"):
        hg.run_graph(graph, [{1: 2, 2: 3}])


def test_reduce_rejects_a_mismatched_scalar_default():
    @hg.graph
    def add(left: hg.TS[int], right: hg.TS[int]) -> hg.TS[int]:
        return left + right

    @hg.graph
    def graph(values: hg.TSD[int, hg.TS[int]]) -> hg.TS[int]:
        return hg.reduce(add, values, default="not an integer")

    with pytest.raises(TypeError, match="expected an integer for hgraph.i64"):
        hg.run_graph(graph, [{}])


def test_reduce_rejects_a_time_series_default_for_scalar_items():
    @hg.graph
    def add(left: hg.TS[int], right: hg.TS[int]) -> hg.TS[int]:
        return left + right

    @hg.graph
    def graph(values: hg.TSD[int, hg.TS[int]], fallback: hg.TS[int]) -> hg.TS[int]:
        return hg.reduce(add, values, default=fallback)

    with pytest.raises(ValueError, match="default must be a scalar value matching the TSD item type"):
        hg.run_graph(graph, [{}], [7])


def test_reduce_callable_must_accept_two_inputs():
    @hg.graph
    def graph(values: hg.TSD[int, hg.TS[int]]) -> hg.TS[int]:
        return hg.reduce(lambda value: value, values)

    with pytest.raises(TypeError, match="takes 1 positional argument but 2 were given"):
        hg.run_graph(graph, [{1: 2, 2: 3}])


def test_reduce_callable_must_return_a_wiring_point():
    @hg.graph
    def graph(values: hg.TSD[int, hg.TS[int]]) -> hg.TS[int]:
        return hg.reduce(lambda left, right: 17, values)

    with pytest.raises(ValueError, match="must return a wiring point"):
        hg.run_graph(graph, [{1: 2, 2: 3}])


def test_reduce_callable_must_return_the_item_type():
    @hg.graph
    def graph(values: hg.TSD[int, hg.TS[int]]) -> hg.TS[int]:
        return hg.reduce(lambda left, right: hg.operators.str_(left + right), values)

    with pytest.raises(ValueError, match="expected TS<i64>, received TS<string>"):
        hg.run_graph(graph, [{1: 2, 2: 3}])


def test_reduce_preserves_exceptions_from_an_ordinary_callable():
    class ReducerError(Exception):
        pass

    error = ReducerError("callable reducer failed")

    def fail(left, right):
        raise error

    @hg.graph
    def graph(values: hg.TSD[int, hg.TS[int]]) -> hg.TS[int]:
        return hg.reduce(fail, values)

    with pytest.raises(ReducerError, match="callable reducer failed") as caught:
        hg.run_graph(graph, [{1: 2, 2: 3}])
    assert caught.value is error


def test_reduce_rejects_a_non_callable_reducer():
    @hg.graph
    def graph(values: hg.TSD[int, hg.TS[int]]) -> hg.TS[int]:
        return hg.reduce(42, values)

    with pytest.raises(TypeError, match="decorated @graph definition or callable"):
        hg.run_graph(graph, [{1: 2, 2: 3}])
