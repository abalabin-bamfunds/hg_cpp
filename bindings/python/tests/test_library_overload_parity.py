from datetime import timedelta

import hgraph as hg


def test_count_counts_tss_membership_changes():
    @hg.graph
    def count(values: hg.TSS[int]) -> hg.TS[int]:
        return hg.operators.count(values)

    updates = [
        {1},
        {2},
        {3, hg.Removed(1)},
        {hg.Removed(2), hg.Removed(3)},
    ]
    assert hg.run_graph(count, updates) == [1, 2, 3, 4]


def test_fixed_tsl_reductions_accept_required_and_optional_items():
    @hg.graph
    def required_sum(values: hg.TSL[hg.TS[int], 2]) -> hg.TS[int]:
        return hg.operators.sum_(values)

    @hg.graph
    def optional_sum(values: hg.TSL[hg.TS[int], 2]) -> hg.TS[int]:
        return hg.operators.sum_(hg.opt(values))

    updates = [
        {0: 1, 1: 10},
        {0: 2},
        {0: hg.INVALID, 1: 20},
    ]
    assert hg.run_graph(required_sum, updates) == [11, 12, None]
    assert hg.run_graph(optional_sum, updates) == [11, 12, 20]


def test_duration_lag_preserves_partial_fixed_tsl_updates():
    @hg.graph
    def delayed_sum(values: hg.TSL[hg.TS[int], 2]) -> hg.TS[int]:
        return hg.operators.sum_(hg.operators.lag(values, timedelta(microseconds=1)))

    updates = [
        {0: 1, 1: 10},
        {0: 2},
        {1: 20},
    ]
    assert hg.run_graph(delayed_sum, updates) == [None, 11, 12, 22]
