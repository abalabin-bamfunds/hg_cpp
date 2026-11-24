import pytest

import hgraph as hg


def test_scalar_list_getitem_supports_scalar_and_time_series_indices():
    @hg.graph
    def scalar_index(values: hg.TS[tuple[int, ...]]) -> hg.TS[int]:
        return values[1]

    @hg.graph
    def time_series_index(values: hg.TS[tuple[int, ...]], key: hg.TS[int]) -> hg.TS[int]:
        return hg.operators.getitem(collection=values, key=key)

    assert hg.run_graph(scalar_index, [hg.INVALID, (10, 20), (30,), (40, 50)]) == [None, 20, None, 50]
    assert hg.run_graph(
        time_series_index,
        [(10, 20, 30)] * 7,
        [-1, hg.INVALID, -2, 1, 2**63 - 1, -(2**63), -3],
    ) == [30, None, 20, 20, None, None, 10]


def test_scalar_list_getitem_invalidates_after_shrink_and_recovers_after_growth():
    @hg.graph
    def get_second(values: hg.TS[tuple[int, ...]]) -> hg.TS[int]:
        return values[1]

    assert hg.run_graph(get_second, [(10, 20), (30,), (40, 50), (60, 70), (80,)]) == [20, None, 50, 70, None]


def test_scalar_tuple_getitem_resolves_fixed_and_nested_items_at_wiring():
    @hg.graph
    def last_item(values: hg.TS[tuple[int, str]]) -> hg.TS[str]:
        return values[-1]

    @hg.graph
    def nested_item(values: hg.TS[tuple[int, tuple[int, ...]]]) -> hg.TS[int]:
        return values[1][1]

    assert hg.run_graph(last_item, [(1, "first"), (2, "second")]) == ["first", "second"]
    assert hg.run_graph(nested_item, [(1, (2, 3)), (4, (5, 6))]) == [3, 6]

    @hg.graph
    def invalid_index(values: hg.TS[tuple[int, str]]) -> hg.TS[int]:
        return values[2]

    with pytest.raises(ValueError, match="scalar Tuple index is out of range"):
        hg.run_graph(invalid_index, [(1, "first")])


def test_scalar_dict_getitem_handles_absent_keys_and_reuses_the_latest_root():
    @hg.graph
    def scalar_key(values: hg.TS[dict[int, int]]) -> hg.TS[int]:
        return values[7]

    @hg.graph
    def string_key(values: hg.TS[dict[str, int]]) -> hg.TS[int]:
        return values["a"]

    @hg.graph
    def time_series_key(values: hg.TS[dict[int, tuple[int, ...]]], key: hg.TS[int]) -> hg.TS[int]:
        return hg.operators.getitem(values, key)[1]

    assert hg.run_graph(scalar_key, [{}, {7: 10}, {}, {7: 20}, hg.INVALID, {7: 30}]) == [None, 10, None, 20, None, 30]
    assert hg.run_graph(string_key, [{"a": 10}]) == [10]
    assert hg.run_graph(
        time_series_key,
        [
            {1: (2, 3), 2: (4, 5)},
            {1: (6, 7), 2: (8, 9)},
            {1: (10, 11)},
            {1: (12, 13), 2: (14, 15)},
        ],
        [1, 2, 2, 2],
    ) == [3, 9, None, 15]


def test_scalar_list_getitem_works_in_references_maps_and_switches():
    @hg.graph
    def first_item(values: hg.TS[tuple[int, ...]]) -> hg.TS[int]:
        return values[0]

    @hg.graph
    def last_item(values: hg.TS[tuple[int, ...]]) -> hg.TS[int]:
        return values[-1]

    @hg.compute_node
    def make_values(trigger: hg.TS[int]) -> hg.TSD[int, hg.TS[tuple[int, ...]]]:
        return {1: (trigger.value, trigger.value + 1), 2: (trigger.value * 10, trigger.value * 10 + 1)}

    @hg.graph
    def mapped(trigger: hg.TS[int]) -> hg.TS[int]:
        return hg.map(first_item, make_values(trigger))[2]

    @hg.graph
    def switched(selector: hg.TS[int], values: hg.TS[tuple[int, ...]]) -> hg.TS[int]:
        return hg.switch_(selector, {0: first_item, 1: last_item}, values)

    @hg.graph
    def retargeted(selector: hg.TS[bool], first: hg.TS[tuple[int, ...]], second: hg.TS[tuple[int, ...]]) -> hg.TS[int]:
        selected = hg.operators.if_then_else(selector, first, second)
        return selected[-1]

    assert hg.run_graph(mapped, [1, 3]) == [10, 30]
    assert hg.run_graph(switched, [0, 1, 0], [(1,), (2, 3), (4, 5)]) == [1, 3, 4]
    assert hg.run_graph(
        retargeted,
        [False, True, False],
        [(1, 2), (3, 4), (5, 6)],
        [(7, 8), (9, 10), (11, 12)],
    ) == [8, 4, 12]


def test_scalar_list_operators_concatenate_append_repeat_and_remove():
    @hg.graph
    def concatenate(lhs: hg.TS[tuple[int, ...]], rhs: hg.TS[tuple[int, ...]]) -> hg.TS[tuple[int, ...]]:
        return lhs + rhs

    @hg.graph
    def append(values: hg.TS[tuple[int, ...]], item: hg.TS[int]) -> hg.TS[tuple[int, ...]]:
        return values + item

    @hg.graph
    def repeat(values: hg.TS[tuple[int, ...]], count: hg.TS[int]) -> hg.TS[tuple[int, ...]]:
        return values * count

    @hg.graph
    def remove(values: hg.TS[tuple[int, ...]], item: hg.TS[int]) -> hg.TS[tuple[int, ...]]:
        return values - item

    assert hg.run_graph(concatenate, [(1, 2), (), (4,)], [(3,), (5, 6), ()]) == [
        (1, 2, 3), (5, 6), (4,)
    ]
    assert hg.run_graph(append, [(1, 2), (), (4,)], [3, 5, 6]) == [(1, 2, 3), (5,), (4, 6)]
    assert hg.run_graph(repeat, [(1, 2), (), (3,), (4,)], [3, 100, 0, -2]) == [
        (1, 2, 1, 2, 1, 2), (), (), ()
    ]
    assert hg.run_graph(remove, [(1, 2, 2, 3), (4, 4), ()], [2, 4, 7]) == [(1, 3), (), ()]


def test_optional_scalar_list_operators_handle_invalid_values():
    @hg.graph
    def concatenate(lhs: hg.TS[tuple[int, ...]], rhs: hg.TS[tuple[int, ...]]) -> hg.TS[tuple[int, ...]]:
        return hg.operators.add(hg.opt(lhs), rhs)

    @hg.graph
    def repeat(values: hg.TS[tuple[int, ...]], count: hg.TS[int]) -> hg.TS[tuple[int, ...]]:
        return hg.operators.mul(hg.opt(values), count)

    @hg.graph
    def optional_count(values: hg.TS[tuple[int, ...]], count: hg.TS[int]) -> hg.TS[tuple[int, ...]]:
        return hg.operators.mul(values, hg.opt(count))

    @hg.graph
    def remove(values: hg.TS[tuple[int, ...]], item: hg.TS[int]) -> hg.TS[tuple[int, ...]]:
        return hg.operators.sub(values, hg.opt(item))

    assert hg.run_graph(concatenate, [(1,), hg.INVALID, (3,), hg.INVALID], [(2,), (4,), hg.INVALID, hg.INVALID]) == [
        (1, 2), (4,), (3,), ()
    ]
    assert hg.run_graph(repeat, [(1, 2), hg.INVALID, (3,), (4,)], [2, 3, 3, hg.INVALID]) == [
        (1, 2, 1, 2), (), (3, 3, 3), None
    ]
    assert hg.run_graph(optional_count, [(1, 2), (3,), (4,)], [2, hg.INVALID, 0]) == [
        (1, 2, 1, 2), None, ()
    ]
    assert hg.run_graph(remove, [(1, 2, 2), hg.INVALID, (3, 3), (4,)], [2, 2, hg.INVALID, hg.INVALID]) == [
        (1,), (), (3, 3), (4,)
    ]


def test_scalar_list_operators_accept_scalar_right_arguments():
    @hg.graph
    def append(values: hg.TS[tuple[str, ...]]) -> hg.TS[tuple[str, ...]]:
        return values + "end"

    @hg.graph
    def repeat(values: hg.TS[tuple[int, ...]]) -> hg.TS[tuple[int, ...]]:
        return hg.operators.mul(lhs=values, rhs=2)

    @hg.graph
    def remove(values: hg.TS[tuple[int, ...]]) -> hg.TS[tuple[int, ...]]:
        return values - 2

    @hg.graph
    def optional_append(values: hg.TS[tuple[str, ...]]) -> hg.TS[tuple[str, ...]]:
        return hg.opt(values) + "end"

    assert hg.run_graph(append, [(), ("start",)]) == [("end",), ("start", "end")]
    assert hg.run_graph(repeat, [(1, 2), ()]) == [(1, 2, 1, 2), ()]
    assert hg.run_graph(remove, [(1, 2, 2, 3), (2,)]) == [(1, 3), ()]
    assert hg.run_graph(optional_append, [hg.INVALID, ("start",)]) == [("end",), ("start", "end")]


def test_nested_scalar_list_operators_keep_list_items_intact():
    @hg.graph
    def concatenate(
        lhs: hg.TS[tuple[tuple[int, ...], ...]], rhs: hg.TS[tuple[tuple[int, ...], ...]]
    ) -> hg.TS[tuple[tuple[int, ...], ...]]:
        return lhs + rhs

    @hg.graph
    def append(
        values: hg.TS[tuple[tuple[int, ...], ...]], item: hg.TS[tuple[int, ...]]
    ) -> hg.TS[tuple[tuple[int, ...], ...]]:
        return values + item

    assert hg.run_graph(concatenate, [((1,), (2,))], [((3,), (4,))]) == [((1,), (2,), (3,), (4,))]
    assert hg.run_graph(append, [((1,), (2,))], [(3, 4)]) == [((1,), (2,), (3, 4))]


def test_scalar_set_operators_publish_complete_results():
    @hg.graph
    def union(lhs: hg.TS[frozenset[int]], rhs: hg.TS[frozenset[int]]) -> hg.TS[frozenset[int]]:
        return lhs | rhs

    @hg.graph
    def intersection(lhs: hg.TS[frozenset[int]], rhs: hg.TS[frozenset[int]]) -> hg.TS[frozenset[int]]:
        return lhs & rhs

    @hg.graph
    def difference(lhs: hg.TS[frozenset[int]], rhs: hg.TS[frozenset[int]]) -> hg.TS[frozenset[int]]:
        return lhs - rhs

    @hg.graph
    def symmetric_difference(
        lhs: hg.TS[frozenset[int]], rhs: hg.TS[frozenset[int]]
    ) -> hg.TS[frozenset[int]]:
        return lhs ^ rhs

    lhs = [{1, 2}, {1}, hg.INVALID, {3}, {3}]
    rhs = [{2, 3}, {1, 4}, {2}, {3, 4}, {3, 4}]

    assert hg.run_graph(union, lhs, rhs) == [{1, 2, 3}, {1, 4}, None, {3, 4}, {3, 4}]
    assert hg.run_graph(intersection, lhs, rhs) == [{2}, {1}, None, {3}, {3}]
    assert hg.run_graph(difference, lhs, rhs) == [{1}, set(), None, set(), set()]
    assert hg.run_graph(symmetric_difference, lhs, rhs) == [{1, 3}, {4}, None, {4}, {4}]

    @hg.graph
    def string_union(lhs: hg.TS[frozenset[str]], rhs: hg.TS[frozenset[str]]) -> hg.TS[frozenset[str]]:
        return lhs | rhs

    assert hg.run_graph(string_union, [{"a", "b"}], [{"b", "c"}]) == [{"a", "b", "c"}]


def test_optional_scalar_set_operators_treat_invalid_inputs_as_empty():
    @hg.graph
    def union(lhs: hg.TS[frozenset[int]], rhs: hg.TS[frozenset[int]]) -> hg.TS[frozenset[int]]:
        return hg.operators.bit_or(hg.opt(lhs), rhs)

    assert hg.run_graph(union, [{1}, hg.INVALID, {2}], [{2}, {3}, hg.INVALID]) == [
        {1, 2},
        {3},
        {2},
    ]


def test_scalar_list_and_set_numeric_reductions_include_empty_values():
    @hg.graph
    def list_sum(values: hg.TS[tuple[int, ...]]) -> hg.TS[int]:
        return hg.operators.sum_(values)

    @hg.graph
    def set_sum(values: hg.TS[frozenset[int]]) -> hg.TS[int]:
        return hg.operators.sum_(values)

    @hg.graph
    def list_min(values: hg.TS[tuple[int, ...]]) -> hg.TS[int]:
        return hg.operators.min_(values)

    @hg.graph
    def set_max(values: hg.TS[frozenset[int]]) -> hg.TS[int]:
        return hg.operators.max_(values)

    @hg.graph
    def list_mean(values: hg.TS[tuple[int, ...]]) -> hg.TS[float]:
        return hg.operators.mean(values)

    @hg.graph
    def optional_list_min(values: hg.TS[tuple[int, ...]]) -> hg.TS[int]:
        return hg.operators.min_(hg.opt(values))

    @hg.graph
    def optional_set_max(values: hg.TS[frozenset[int]]) -> hg.TS[int]:
        return hg.operators.max_(hg.opt(values))

    @hg.graph
    def optional_list_mean(values: hg.TS[tuple[int, ...]]) -> hg.TS[float]:
        return hg.operators.mean(hg.opt(values))

    values = [(1, 2, 3), (), (4, 5)]
    assert hg.run_graph(list_sum, values) == [6, 0, 9]
    assert hg.run_graph(set_sum, [{1, 2, 3}, set(), {4, 5}]) == [6, 0, 9]
    assert hg.run_graph(list_min, values) == [1, None, 4]
    assert hg.run_graph(set_max, [{1, 2, 3}, set(), {4, 5}]) == [3, None, 5]
    assert hg.run_graph(list_mean, values) == [2.0, None, 4.5]
    optional_values = [(), hg.INVALID, (4,)]
    assert hg.run_graph(optional_list_min, optional_values) == [None, None, 4]
    assert hg.run_graph(optional_list_mean, optional_values) == [None, None, 4.0]
    assert hg.run_graph(optional_set_max, [set(), hg.INVALID, {4}]) == [None, None, 4]


def test_scalar_list_and_set_double_reductions():
    @hg.graph
    def list_sum(values: hg.TS[tuple[float, ...]]) -> hg.TS[float]:
        return hg.operators.sum_(values)

    @hg.graph
    def list_min(values: hg.TS[tuple[float, ...]]) -> hg.TS[float]:
        return hg.operators.min_(values)

    @hg.graph
    def list_max(values: hg.TS[tuple[float, ...]]) -> hg.TS[float]:
        return hg.operators.max_(values)

    @hg.graph
    def list_mean(values: hg.TS[tuple[float, ...]]) -> hg.TS[float]:
        return hg.operators.mean(values)

    @hg.graph
    def set_sum(values: hg.TS[frozenset[float]]) -> hg.TS[float]:
        return hg.operators.sum_(values)

    @hg.graph
    def set_min(values: hg.TS[frozenset[float]]) -> hg.TS[float]:
        return hg.operators.min_(values)

    @hg.graph
    def set_max(values: hg.TS[frozenset[float]]) -> hg.TS[float]:
        return hg.operators.max_(values)

    @hg.graph
    def set_mean(values: hg.TS[frozenset[float]]) -> hg.TS[float]:
        return hg.operators.mean(values)

    list_values = [(1.5, 2.5), (), (-3.0, 4.0)]
    set_values = [{1.5, 2.5}, set(), {-3.0, 4.0}]
    assert hg.run_graph(list_sum, list_values) == [4.0, 0.0, 1.0]
    assert hg.run_graph(list_min, list_values) == [1.5, None, -3.0]
    assert hg.run_graph(list_max, list_values) == [2.5, None, 4.0]
    assert hg.run_graph(list_mean, list_values) == [2.0, None, 0.5]
    assert hg.run_graph(set_sum, set_values) == [4.0, 0.0, 1.0]
    assert hg.run_graph(set_min, set_values) == [1.5, None, -3.0]
    assert hg.run_graph(set_max, set_values) == [2.5, None, 4.0]
    assert hg.run_graph(set_mean, set_values) == [2.0, None, 0.5]


def test_ordered_scalar_extrema_accept_scalar_and_time_series_arguments():
    @hg.graph
    def unary() -> hg.TS[int]:
        return hg.operators.min_(7)

    @hg.graph
    def pairwise(value: hg.TS[int]) -> hg.TS[int]:
        return hg.operators.min_(value, 2)

    @hg.graph
    def variadic(value: hg.TS[int]) -> hg.TS[int]:
        return hg.operators.max_(5, value, 3)

    assert hg.run_graph(unary) == [7]
    assert hg.run_graph(pairwise, [4, 1, 3]) == [2, 1, 2]
    assert hg.run_graph(variadic, [1, 8, 3]) == [5, 8, 5]


def test_ordered_scalar_max_accepts_three_and_four_scalar_arguments():
    @hg.graph
    def three_values() -> hg.TS[int]:
        return hg.operators.max_(1, 2, 3)

    @hg.graph
    def four_values() -> hg.TS[int]:
        return hg.operators.max_(1, 2, 3, 4)

    assert hg.run_graph(three_values) == [3]
    assert hg.run_graph(four_values) == [4]


def test_ordered_scalar_extrema_publish_default_after_all_optional_inputs_invalidate():
    @hg.graph
    def minimum(lhs: hg.TS[int], rhs: hg.TS[int], fallback: hg.TS[int]) -> hg.TS[int]:
        return hg.operators.min_(hg.opt(lhs), hg.opt(rhs), default_value=fallback)

    assert hg.run_graph(minimum, [1, None, None, hg.INVALID], [2, None, None, hg.INVALID], [9, 8, 7, 6]) == [
        1,
        None,
        None,
        6,
    ]


def test_ordered_scalar_extrema_preserve_strict_and_optional_inputs():
    @hg.graph
    def optional_left(lhs: hg.TS[int], rhs: hg.TS[int]) -> hg.TS[int]:
        return hg.operators.min_(hg.opt(lhs), rhs)

    @hg.graph
    def optional_right(lhs: hg.TS[int], rhs: hg.TS[int]) -> hg.TS[int]:
        return hg.operators.min_(lhs, hg.opt(rhs))

    @hg.graph
    def optional_both(lhs: hg.TS[int], rhs: hg.TS[int]) -> hg.TS[int]:
        return hg.operators.min_(hg.opt(lhs), hg.opt(rhs))

    assert hg.run_graph(optional_left, [1, 3, hg.INVALID], [2, hg.INVALID, 4]) == [1, None, 4]
    assert hg.run_graph(optional_right, [1, hg.INVALID, 3], [2, 4, hg.INVALID]) == [1, None, 3]
    assert hg.run_graph(optional_both, [1, hg.INVALID, 3], [2, 4, hg.INVALID]) == [1, 4, 3]


def test_ordered_scalar_extrema_default_value_handles_empty_and_updates():
    @hg.graph
    def minimum(lhs: hg.TS[int], rhs: hg.TS[int], fallback: hg.TS[int]) -> hg.TS[int]:
        return hg.operators.min_(hg.opt(lhs), hg.opt(rhs), default_value=fallback)

    assert hg.run_graph(minimum, [1, hg.INVALID, hg.INVALID], [2, hg.INVALID, hg.INVALID], [99, 98, hg.INVALID]) == [
        1,
        98,
        None,
    ]


def test_scalar_list_and_set_boolean_reductions_use_empty_identities():
    @hg.graph
    def all_list(values: hg.TS[tuple[bool, ...]]) -> hg.TS[bool]:
        return hg.operators.all_(values)

    @hg.graph
    def any_list(values: hg.TS[tuple[bool, ...]]) -> hg.TS[bool]:
        return hg.operators.any_(values)

    @hg.graph
    def all_set(values: hg.TS[frozenset[bool]]) -> hg.TS[bool]:
        return hg.operators.all_(values)

    @hg.graph
    def optional_any(values: hg.TS[frozenset[bool]]) -> hg.TS[bool]:
        return hg.operators.any_(hg.opt(values))

    @hg.graph
    def optional_all_list(values: hg.TS[tuple[bool, ...]]) -> hg.TS[bool]:
        return hg.operators.all_(hg.opt(values))

    @hg.graph
    def optional_any_list(values: hg.TS[tuple[bool, ...]]) -> hg.TS[bool]:
        return hg.operators.any_(hg.opt(values))

    @hg.graph
    def optional_all_set(values: hg.TS[frozenset[bool]]) -> hg.TS[bool]:
        return hg.operators.all_(hg.opt(values))

    values = [(True, False), (), (True,), hg.INVALID]
    set_values = [{True, False}, set(), {True}, hg.INVALID]

    assert hg.run_graph(all_list, values) == [False, True, True, None]
    assert hg.run_graph(any_list, values) == [True, False, True, None]
    assert hg.run_graph(all_set, set_values) == [False, True, True, None]
    assert hg.run_graph(optional_any, set_values) == [True, False, True, False]
    assert hg.run_graph(optional_all_list, values) == [False, True, True, True]
    assert hg.run_graph(optional_any_list, values) == [True, False, True, False]
    assert hg.run_graph(optional_all_set, set_values) == [False, True, True, True]


def test_scalar_set_operations_follow_reference_retargeting():
    @hg.graph
    def union(select_lhs: hg.TS[bool], lhs: hg.TS[frozenset[int]], rhs: hg.TS[frozenset[int]]) -> hg.TS[frozenset[int]]:
        selected = hg.operators.if_then_else(select_lhs, lhs, rhs)
        return hg.operators.bit_or(lhs, selected)

    assert hg.run_graph(union, [False, True, False], [{1}, {1, 3}, {2}], [{2}, {4}, {2, 4}]) == [
        {1, 2},
        {1, 3},
        {2, 4},
    ]


def test_scalar_collection_integer_sums_wrap_at_i64_width():
    @hg.graph
    def list_sum(values: hg.TS[tuple[int, ...]]) -> hg.TS[int]:
        return hg.operators.sum_(values)

    @hg.graph
    def set_sum(values: hg.TS[frozenset[int]]) -> hg.TS[int]:
        return hg.operators.sum_(values)

    @hg.graph
    def dictionary_sum(values: hg.TS[dict[int, int]]) -> hg.TS[int]:
        return hg.operators.sum_(values)

    largest_i64 = (1 << 63) - 1
    smallest_i64 = -(1 << 63)
    assert hg.run_graph(list_sum, [(largest_i64, 1)]) == [smallest_i64]
    assert hg.run_graph(set_sum, [{largest_i64, 1}]) == [smallest_i64]
    assert hg.run_graph(dictionary_sum, [{100: largest_i64, 200: 1}]) == [smallest_i64]


def test_scalar_dictionary_reductions_use_values_and_handle_empty_or_invalid_roots():
    @hg.graph
    def sum_values(values: hg.TS[dict[int, int]]) -> hg.TS[int]:
        return hg.operators.sum_(values)

    @hg.graph
    def minimum(values: hg.TS[dict[int, int]]) -> hg.TS[int]:
        return hg.operators.min_(values)

    @hg.graph
    def maximum(values: hg.TS[dict[int, int]]) -> hg.TS[int]:
        return hg.operators.max_(values)

    @hg.graph
    def mean(values: hg.TS[dict[int, int]]) -> hg.TS[float]:
        return hg.operators.mean(values)

    @hg.graph
    def optional_sum(values: hg.TS[dict[int, int]]) -> hg.TS[int]:
        return hg.operators.sum_(hg.opt(values))

    values = [{101: 7, 202: 2}, {}, hg.INVALID, {303: -4, 404: 8}]
    assert hg.run_graph(sum_values, values) == [9, 0, None, 4]
    assert hg.run_graph(minimum, values) == [2, None, None, -4]
    assert hg.run_graph(maximum, values) == [7, None, None, 8]
    assert hg.run_graph(mean, values) == [4.5, None, None, 2.0]
    assert hg.run_graph(optional_sum, values) == [9, 0, 0, 4]


def test_scalar_dictionary_boolean_reductions_use_empty_identities():
    @hg.graph
    def all_values(values: hg.TS[dict[int, bool]]) -> hg.TS[bool]:
        return hg.operators.all_(values)

    @hg.graph
    def any_values(values: hg.TS[dict[int, bool]]) -> hg.TS[bool]:
        return hg.operators.any_(values)

    @hg.graph
    def optional_all(values: hg.TS[dict[int, bool]]) -> hg.TS[bool]:
        return hg.operators.all_(hg.opt(values))

    @hg.graph
    def optional_any(values: hg.TS[dict[int, bool]]) -> hg.TS[bool]:
        return hg.operators.any_(hg.opt(values))

    values = [{100: True, 200: False}, {}, hg.INVALID, {300: True}]
    assert hg.run_graph(all_values, values) == [False, True, None, True]
    assert hg.run_graph(any_values, values) == [True, False, None, True]
    assert hg.run_graph(optional_all, values) == [False, True, True, True]
    assert hg.run_graph(optional_any, values) == [True, False, False, True]


def test_scalar_dictionary_subtraction_matches_keys_and_preserves_nested_values():
    @hg.graph
    def difference(
        lhs: hg.TS[dict[str, tuple[int, int]]], rhs: hg.TS[dict[str, str]]
    ) -> hg.TS[dict[str, tuple[int, int]]]:
        return lhs - rhs

    @hg.graph
    def optional_difference(
        lhs: hg.TS[dict[str, tuple[int, int]]], rhs: hg.TS[dict[str, str]]
    ) -> hg.TS[dict[str, tuple[int, int]]]:
        return hg.opt(lhs) - rhs

    @hg.graph
    def optional_rhs_difference(
        lhs: hg.TS[dict[str, tuple[int, int]]], rhs: hg.TS[dict[str, str]]
    ) -> hg.TS[dict[str, tuple[int, int]]]:
        return lhs - hg.opt(rhs)

    lhs = [
        {"remove": (1, 2), "keep": (3, 4)},
        {"remove": (5, 6)},
        hg.INVALID,
        {"keep": (7, 8)},
    ]
    rhs = [{"remove": "ignored"}, {"keep": "ignored"}, {}, hg.INVALID]

    assert hg.run_graph(difference, lhs, rhs) == [
        {"keep": (3, 4)}, {"remove": (5, 6)}, None, None
    ]
    assert hg.run_graph(optional_difference, lhs, rhs) == [
        {"keep": (3, 4)}, {"remove": (5, 6)}, {}, {"keep": (7, 8)}
    ]
    assert hg.run_graph(optional_rhs_difference, lhs, rhs) == [
        {"keep": (3, 4)}, {"remove": (5, 6)}, {}, {"keep": (7, 8)}
    ]
