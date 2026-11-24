import gc
import weakref

import hgraph as hg
import pytest


def test_count_counts_valid_updates_and_resets_after_invalidation():
    @hg.graph
    def count(value: hg.TS[int]) -> hg.TS[int]:
        return hg.operators.count(value)

    @hg.graph
    def constant_count() -> hg.TS[int]:
        return hg.operators.count(hg.operators.const_(7))

    assert hg.run_graph(count, [hg.INVALID, None, 7, 7, hg.INVALID, None, 9]) == [
        None,
        None,
        1,
        2,
        None,
        None,
        1,
    ]
    assert hg.run_graph(constant_count) == [1]


def test_count_accepts_a_reset_signal():
    @hg.graph
    def count(value: hg.TS[int], reset: hg.TS[bool]) -> hg.TS[int]:
        return hg.operators.count(value, reset=reset)

    assert hg.run_graph(
        count,
        [10, None, 11, 12, hg.INVALID, 13, None, 14],
        [None, False, None, True, False, None, hg.INVALID, None],
    ) == [1, 0, 1, 1, 0, 1, None, 2]


def test_count_reset_before_first_value_publishes_zero():
    @hg.graph
    def count(value: hg.TS[int], reset: hg.TS[bool]) -> hg.TS[int]:
        return hg.operators.count(value, reset=reset)

    assert hg.run_graph(count, [None, 10], [True, None]) == [0, 1]


def test_lag_delays_values_invalidations_and_revalidations():
    @hg.graph
    def lag(value: hg.TS[int]) -> hg.TS[int]:
        return hg.operators.lag(value)

    @hg.graph
    def valid_lag(value: hg.TS[int]) -> hg.TS[bool]:
        return hg.operators.valid(hg.operators.lag(value))

    assert hg.run_graph(lag, [None, 10, 20, hg.INVALID, None, 30, hg.INVALID, 40]) == [
        None,
        None,
        10,
        20,
        None,
        None,
        30,
        None,
    ]
    assert hg.run_graph(valid_lag, [10, 20, hg.INVALID, 30, 40]) == [False, True, None, False, True]


def test_lag_accepts_event_count_and_zero_is_identity():
    @hg.graph
    def lag_two(value: hg.TS[int]) -> hg.TS[int]:
        return hg.operators.lag(value, 2)

    @hg.graph
    def lag_zero(value: hg.TS[int]) -> hg.TS[int]:
        return hg.operators.lag(value, 0)

    @hg.graph
    def lag_negative(value: hg.TS[int]) -> hg.TS[int]:
        return hg.operators.lag(value, -1)

    @hg.graph
    def valid_lag_two(value: hg.TS[int]) -> hg.TS[bool]:
        return hg.operators.valid(hg.operators.lag(value, 2))

    assert hg.run_graph(lag_two, [None, 10, 20, hg.INVALID, None, 30]) == [
        None,
        None,
        None,
        10,
        None,
        20,
    ]
    assert hg.run_graph(lag_zero, [None, 10, hg.INVALID, 20]) == [None, 10, None, 20]
    assert hg.run_graph(valid_lag_two, [10, 20, hg.INVALID, 30, 40]) == [
        False,
        None,
        True,
        None,
        False,
    ]
    with pytest.raises(ValueError):
        hg.run_graph(lag_negative, [1])


def test_lag_owns_collection_scalar_snapshots():
    @hg.graph
    def lag(value: hg.TS[dict[int, str]]) -> hg.TS[dict[int, str]]:
        return hg.operators.lag(value)

    assert hg.run_graph(lag, [{1: "old"}, {1: "new"}, {2: "last"}]) == [
        None,
        {1: "old"},
        {1: "new"},
    ]


def test_lag_counts_fixed_tsl_root_ticks_and_replays_partial_updates():
    @hg.graph
    def lag(values: hg.TSL[hg.TS[int], 2]) -> hg.TSL[hg.TS[int], 2]:
        return hg.operators.lag(values, 1)

    assert hg.run_graph(lag, [{0: 1, 1: 10}, {0: 2}, {1: 20}, hg.INVALID, {0: 3, 1: 30}]) == [
        None,
        {0: 1, 1: 10},
        {0: 2},
        {1: 20},
        None,
    ]


def test_lag_counts_tsd_root_ticks_and_replays_membership_changes():
    @hg.graph
    def lag(values: hg.TSD[int, hg.TS[int]]) -> hg.TSD[int, hg.TS[int]]:
        return hg.operators.lag(values, 1)

    assert hg.run_graph(
        lag,
        [{1: 10}, {2: 20}, {1: 11}, {2: hg.REMOVE}, hg.INVALID, {3: 30}],
    ) == [None, {1: 10}, {2: 20}, {1: 11}, {2: hg.REMOVE}, None]


def test_lag_counts_tss_root_ticks_and_replays_additions_and_removals():
    @hg.graph
    def lag(values: hg.TSS[int]) -> hg.TSS[int]:
        return hg.operators.lag(values, 1)

    assert hg.run_graph(lag, [{1}, {2}, {hg.Removed(1)}, hg.INVALID, {3}]) == [
        None,
        hg.SetDelta(added={1}),
        hg.SetDelta(added={2}),
        hg.SetDelta(removed={1}),
        None,
    ]


def test_multi_event_tsl_lag_counts_root_ticks():
    @hg.graph
    def lag(values: hg.TSL[hg.TS[int], 2]) -> hg.TSL[hg.TS[int], 2]:
        return hg.operators.lag(values, 2)

    assert hg.run_graph(lag, [{0: 1, 1: 10}, {0: 2}, {1: 20}, {0: 3}]) == [
        None,
        None,
        {0: 1, 1: 10},
        {0: 2},
    ]


def test_lag_releases_final_python_object_snapshot_after_graph_teardown():
    class Value:
        pass

    @hg.graph
    def lag(value: hg.TS[Value]) -> hg.TS[Value]:
        return hg.operators.lag(value)

    def run():
        first = Value()
        final = Value()
        first_reference = weakref.ref(first)
        final_reference = weakref.ref(final)
        result = hg.run_graph(lag, [first, final])

        assert result[0] is None
        assert result[1] is first
        return first_reference, final_reference, result

    first_reference, final_reference, result = run()
    gc.collect()

    assert first_reference() is result[1]
    assert final_reference() is None


def test_multi_event_lag_releases_unread_owned_values_after_graph_teardown():
    class Value:
        pass

    @hg.graph
    def lag(value: hg.TS[Value]) -> hg.TS[Value]:
        return hg.operators.lag(value, 2)

    def run():
        first = Value()
        middle = Value()
        final = Value()
        first_reference = weakref.ref(first)
        middle_reference = weakref.ref(middle)
        final_reference = weakref.ref(final)
        result = hg.run_graph(lag, [first, middle, final])

        assert result == [None, None, first]
        return first_reference, middle_reference, final_reference, result

    first_reference, middle_reference, final_reference, result = run()
    gc.collect()

    assert first_reference() is result[2]
    assert middle_reference() is None
    assert final_reference() is None


def test_lag_follows_reference_retargeting():
    @hg.source_node
    def first() -> hg.TS[int]:
        return 10

    @hg.source_node
    def second() -> hg.TS[int]:
        return 20

    @hg.compute_node
    def select(use_second: hg.TS[bool], lhs: hg.REF[hg.TS[int]], rhs: hg.REF[hg.TS[int]]) -> hg.REF[hg.TS[int]]:
        return (rhs if use_second.value else lhs).value

    @hg.graph
    def lag_selected(use_second: hg.TS[bool]) -> hg.TS[int]:
        return hg.operators.lag(select(use_second, first(), second()))

    assert hg.run_graph(lag_selected, [False, True, False]) == [None, 10, 20]


def test_lag_state_is_independent_across_graph_calls():
    @hg.graph
    def delayed(value: hg.TS[int]) -> hg.TS[int]:
        return hg.operators.lag(value)

    @hg.graph
    def combine(lhs: hg.TS[int], rhs: hg.TS[int]) -> hg.TS[int]:
        return delayed(lhs) + delayed(rhs)

    assert hg.run_graph(combine, [1, 2, 3], [10, 20, 30]) == [None, 11, 22]
