import hgraph as hg
import pytest


def test_convert_between_scalar_list_and_set():
    @hg.compute_node
    def sum_list(value: hg.TS[tuple[int, ...]]) -> hg.TS[int]:
        return sum(value.value)

    @hg.graph
    def list_to_set(value: hg.TS[tuple[int, ...]]) -> hg.TS[frozenset[int]]:
        return hg.operators.convert[hg.TS[frozenset[int]]](value)

    @hg.graph
    def set_to_list(value: hg.TS[frozenset[int]]) -> hg.TS[int]:
        return sum_list(hg.operators.convert[hg.TS[tuple[int, ...]]](value))

    assert hg.run_graph(list_to_set, [(1, 2, 2), (4, 5)]) == [frozenset({1, 2}), frozenset({4, 5})]
    assert hg.run_graph(set_to_list, [frozenset({1, 2}), frozenset({4, 5})]) == [3, 9]


def test_convert_tss_snapshot_to_scalar_list():
    @hg.compute_node
    def sum_list(value: hg.TS[tuple[int, ...]]) -> hg.TS[int]:
        return sum(value.value)

    @hg.graph
    def convert_tss(value: hg.TSS[int]) -> hg.TS[int]:
        return sum_list(hg.operators.convert[hg.TS[tuple[int, ...]]](value))

    assert hg.run_graph(
        convert_tss,
        [hg.SetDelta(added={1, 2}), hg.SetDelta(added={3}, removed={1}), hg.INVALID, set(), {4}],
    ) == [3, 5, None, 0, 4]


def test_convert_scalar_value_to_singleton_collections():
    @hg.compute_node
    def sum_tss(value: hg.TSS[int]) -> hg.TS[int]:
        return sum(value.value)

    @hg.graph
    def singleton_list(value: hg.TS[int]) -> hg.TS[tuple[int, ...]]:
        return hg.operators.convert[hg.TS[tuple[int, ...]]](value)

    @hg.graph
    def singleton_set(value: hg.TS[int]) -> hg.TS[frozenset[int]]:
        return hg.operators.convert[hg.TS[frozenset[int]]](value)

    @hg.graph
    def singleton_tss(value: hg.TS[int]) -> hg.TS[int]:
        return sum_tss(hg.operators.convert[hg.TSS[int]](value))

    assert hg.run_graph(singleton_list, [1, 2]) == [(1,), (2,)]
    assert hg.run_graph(singleton_set, [1, 2]) == [frozenset({1}), frozenset({2})]
    assert hg.run_graph(singleton_tss, [1, 2, 2, 3]) == [1, 2, None, 3]


def test_convert_wraps_a_scalar_list_value_in_an_outer_list():
    @hg.graph
    def wrap(value: hg.TS[tuple[int, ...]]) -> hg.TS[tuple[tuple[int, ...], ...]]:
        return hg.operators.convert[hg.TS[tuple[tuple[int, ...], ...]]](value)

    assert hg.run_graph(wrap, [(1, 2), (4,)]) == [((1, 2),), ((4,),)]


def test_convert_rejects_an_incompatible_requested_item_type():
    @hg.graph
    def invalid(value: hg.TS[tuple[int, ...]]) -> hg.TS[frozenset[float]]:
        return hg.operators.convert[hg.TS[frozenset[float]]](value)

    with pytest.raises(ValueError):
        hg.run_graph(invalid, [(1, 2)])


def test_singleton_list_conversion_propagates_invalidation_and_revalidation():
    @hg.compute_node
    def first_item(value: hg.TS[tuple[int, ...]]) -> hg.TS[int]:
        return value.value[0]

    @hg.graph
    def singleton(value: hg.TS[int]) -> hg.TS[int]:
        converted = hg.operators.convert[hg.TS[tuple[int, ...]]](value)
        return first_item(converted)

    assert hg.run_graph(singleton, [1, hg.INVALID, 2]) == [1, None, 2]
