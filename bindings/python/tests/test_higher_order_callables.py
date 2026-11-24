import hgraph as hg


def test_map_accepts_an_unannotated_callable():
    @hg.graph
    def graph(values: hg.TSD[int, hg.TS[int]]) -> hg.TS[int]:
        return hg.map(lambda value: value + 1, values)[1]

    assert hg.run_graph(graph, [{1: 3, 2: 7}, {1: 10}]) == [4, 11]


def test_switch_accepts_unannotated_callables_and_infers_the_output():
    @hg.graph
    def graph(key: hg.TS[int], value: hg.TS[int]) -> hg.TS[int]:
        return hg.switch_(key, {1: lambda item: item + 1, hg.DEFAULT: lambda item: item - 1}, value)

    assert hg.run_graph(graph, [1, 2, 1], [10, 20, 30]) == [11, 19, 31]


def test_mesh_accepts_an_unannotated_callable():
    @hg.graph
    def graph(values: hg.TSD[int, hg.TS[int]]) -> hg.TS[int]:
        return hg.mesh(lambda value: value * 2, values)[1]

    assert hg.run_graph(graph, [{1: 3, 2: 7}, {1: 10}]) == [6, 20]


def test_nested_map_callable_keeps_free_bundles_across_branch_removal():
    @hg.schema
    class Adjustment:
        amount: hg.TS[int]

    @hg.schema
    class Limit:
        maximum: hg.TS[int]

    @hg.compute_node
    def values(trigger: hg.TS[int]) -> hg.TSD[int, hg.TS[int]]:
        if trigger.value == 2:
            return {1: hg.REMOVE}
        return {1: trigger.value}

    @hg.graph
    def inner(
        trigger: hg.TS[int], amount: hg.TS[int], maximum: hg.TS[int]
    ) -> hg.TS[int]:
        adjustment = hg.operators.combine[hg.TSB[Adjustment]](amount=amount)
        limit = hg.operators.combine[hg.TSB[Limit]](maximum=maximum)
        mapped = hg.map(
            lambda value, adjustment, limit: hg.operators.min_(
                value + adjustment.amount, limit.maximum
            ),
            values(trigger),
            adjustment=hg.pass_through(adjustment),
            limit=hg.pass_through(limit),
        )
        return mapped[1]

    @hg.graph
    def outer(
        trigger: hg.TS[int], amount: hg.TS[int], maximum: hg.TS[int]
    ) -> hg.TS[int]:
        return inner(trigger, amount, maximum)

    assert hg.run_graph(
        outer,
        [1, 2, 3],
        [10, 20, 30],
        [100, 100, 20],
    ) == [11, None, 20]


def test_callable_sources_and_sinks_keep_their_output_contracts():
    observed = []

    def source():
        return 7

    def sink(value: hg.TS[int]) -> None:
        observe(value)

    @hg.compute_node
    def observe(value: hg.TS[int]) -> None:
        observed.append(value.value)

    @hg.graph
    def select(key: hg.TS[int]) -> hg.TS[int]:
        return hg.switch_(key, {1: source})

    @hg.graph
    def consume(values: hg.TSD[int, hg.TS[int]]) -> None:
        hg.map(sink, values)

    assert hg.run_graph(select, [1]) == [7]
    assert hg.run_graph(consume, [{1: 3, 2: 5}]) is None
    assert observed == [3, 5]


def test_try_except_callable_defaults_preserve_generic_scalar_or_time_series_binding():
    def increment(value, offset=2):
        return value + offset

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[int]:
        result = hg.try_except(increment, value)
        return hg.operators.getattr(result, hg.symbol("out"))

    @hg.graph
    def override(value: hg.TS[int], offset: hg.TS[int]) -> hg.TS[int]:
        result = hg.try_except(increment, value, offset=offset)
        return hg.operators.getattr(result, hg.symbol("out"))

    assert hg.run_graph(graph, [1, 2]) == [3, 4]
    assert hg.run_graph(override, [1, 2], [3, 4]) == [4, 6]
