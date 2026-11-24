import hgraph as hg


def test_fixed_list_keeps_invalid_positions_and_held_values():
    @hg.compute_node(active=("clock",), valid=("clock",))
    def observe(
        clock: hg.TS[int], values: hg.TSL[hg.TS[int], 2], all_valid: hg.TS[bool]
    ) -> hg.TS[object]:
        return tuple(values.value), len(values), values[0].valid, all_valid.value

    @hg.graph
    def graph(clock: hg.TS[int], values: hg.TSL[hg.TS[int], 2]) -> hg.TS[object]:
        return observe(clock, values, hg.operators.all_valid(values))

    assert hg.run_graph(
        graph,
        [None, 1, None, 1, 1, None, 1],
        [{0: 7, 1: 100}, None, {0: hg.INVALID}, None, None, {0: 9}, None],
    ) == [
        None,
        ((7, 100), 2, True, True),
        None,
        ((None, 100), 2, False, False),
        ((None, 100), 2, False, False),
        None,
        ((9, 100), 2, True, True),
    ]


def test_dictionary_keeps_invalid_member_and_held_values():
    @hg.compute_node(active=("clock",), valid=("clock",))
    def observe(
        clock: hg.TS[int], values: hg.TSD[int, hg.TS[int]], all_valid: hg.TS[bool]
    ) -> hg.TS[object]:
        return dict(values.value), 1 in values, values[1].valid, all_valid.value

    @hg.graph
    def graph(clock: hg.TS[int], values: hg.TSD[int, hg.TS[int]]) -> hg.TS[object]:
        return observe(clock, values, hg.operators.all_valid(values))

    assert hg.run_graph(
        graph,
        [None, 1, None, 1, 1, None, 1],
        [{1: 7, 2: 100}, None, {1: hg.INVALID}, None, None, {1: 9}, None],
    ) == [
        None,
        ({1: 7, 2: 100}, True, True, True),
        None,
        ({1: None, 2: 100}, True, False, False),
        ({1: None, 2: 100}, True, False, False),
        None,
        ({1: 9, 2: 100}, True, True, True),
    ]
