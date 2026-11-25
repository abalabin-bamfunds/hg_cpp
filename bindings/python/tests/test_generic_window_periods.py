from datetime import timedelta

import pytest

import hgraph as hg


def test_count_period_variables_bind_through_graph_inputs_and_outputs():
    @hg.graph
    def forward(
        value: hg.TSW[int, hg.WindowSize[hg.PERIOD], hg.WindowSize[hg.MIN_PERIOD]],
    ) -> hg.TSW[int, hg.WindowSize[hg.PERIOD], hg.WindowSize[hg.MIN_PERIOD]]:
        return value

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TSW[int, hg.WindowSize[2], hg.WindowSize[1]]:
        window = hg.operators.to_window(value, period=2, minimum=1)
        return forward(window)

    assert hg.run_graph(graph, [10, 20, 30]) == [
        {"added": (10,)},
        {"added": (20,)},
        {"added": (30,), "removed": (10,)},
    ]


def test_duration_period_variables_bind_to_duration_windows():
    period = timedelta(microseconds=2)
    minimum = timedelta(microseconds=1)

    @hg.graph
    def forward(
        value: hg.TSW[int, hg.WindowSize[hg.PERIOD], hg.WindowSize[hg.MIN_PERIOD]],
    ) -> hg.TSW[int, hg.WindowSize[hg.PERIOD], hg.WindowSize[hg.MIN_PERIOD]]:
        return value

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TSW[
        int, hg.WindowSize[period], hg.WindowSize[minimum]
    ]:
        return forward(hg.operators.to_window(value, period=period, minimum=minimum))

    result = hg.run_graph(graph, [10])

    assert any(delta.get("added") == (10,) for _, delta in result.events)


def test_repeated_period_variable_rejects_different_counts():
    @hg.compute_node
    def same_period(
        first: hg.TSW[int, hg.WindowSize[hg.PERIOD]],
        second: hg.TSW[int, hg.WindowSize[hg.PERIOD]],
    ) -> hg.TS[int]:
        return first.value[-1] + second.value[-1]

    @hg.graph
    def matching(value: hg.TS[int]) -> hg.TS[int]:
        first = hg.operators.to_window(value, period=2)
        return same_period(first, first)

    assert hg.run_graph(matching, [10, 20]) == [20, 40]

    @hg.graph
    def mismatching(value: hg.TS[int]) -> hg.TS[int]:
        first = hg.operators.to_window(value, period=2)
        second = hg.operators.to_window(value, period=3)
        return same_period(first, second)

    with pytest.raises((TypeError, ValueError)):
        hg.run_graph(mismatching, [10])


def test_period_variables_keep_count_and_duration_modes_distinct():
    @hg.compute_node
    def same_period(
        first: hg.TSW[int, hg.WindowSize[hg.PERIOD]],
        second: hg.TSW[int, hg.WindowSize[hg.PERIOD]],
    ) -> hg.TS[int]:
        return first.value[-1] + second.value[-1]

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[int]:
        first = hg.operators.to_window(value, period=2)
        second = hg.operators.to_window(value, period=timedelta(seconds=2))
        return same_period(first, second)

    with pytest.raises((TypeError, ValueError)):
        hg.run_graph(graph, [10])


def test_repeated_minimum_period_variable_rejects_different_minimums():
    @hg.compute_node
    def same_minimum(
        first: hg.TSW[int, hg.WindowSize[hg.PERIOD], hg.WindowSize[hg.MIN_PERIOD]],
        second: hg.TSW[int, hg.WindowSize[hg.PERIOD], hg.WindowSize[hg.MIN_PERIOD]],
    ) -> hg.TS[int]:
        return first.value[-1] + second.value[-1]

    @hg.graph
    def matching(value: hg.TS[int]) -> hg.TS[int]:
        window = hg.operators.to_window(value, period=3, minimum=1)
        return same_minimum(window, window)

    assert hg.run_graph(matching, [10]) == [20]

    @hg.graph
    def mismatching(value: hg.TS[int]) -> hg.TS[int]:
        first = hg.operators.to_window(value, period=3, minimum=1)
        second = hg.operators.to_window(value, period=3, minimum=2)
        return same_minimum(first, second)

    with pytest.raises((TypeError, ValueError)):
        hg.run_graph(mismatching, [10])
