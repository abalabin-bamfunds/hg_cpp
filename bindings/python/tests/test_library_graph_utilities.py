from datetime import datetime, timedelta

import pytest

import hgraph as hg


def test_assert_accepts_scalar_and_time_series_messages():
    @hg.graph
    def scalar_message(condition: hg.TS[bool], value: hg.TS[int]) -> hg.TS[int]:
        hg.operators.assert_(condition, "condition is false")
        return value

    @hg.graph
    def time_series_message(condition: hg.TS[bool], message: hg.TS[str], value: hg.TS[int]) -> hg.TS[int]:
        hg.operators.assert_(condition, message)
        return value

    with pytest.raises(RuntimeError, match="condition is false"):
        hg.run_graph(scalar_message, [False], [1])

    assert hg.run_graph(time_series_message, [False, None], [hg.INVALID, "late message"], [1, 2]) == [1, 2]

    with pytest.raises(RuntimeError, match="condition is false"):
        hg.run_graph(time_series_message, [False], ["condition is false"], [1])


def test_null_sink_accepts_updates_and_invalidation():
    @hg.graph
    def sink(value: hg.TS[int]) -> hg.TS[bool]:
        hg.operators.null_sink(value)
        return hg.operators.valid(value)

    assert hg.run_graph(sink, [1, hg.INVALID, 2]) == [True, False, True]


def test_optional_operator_accepts_scalar_forwarded_through_time_series_graph_input():
    @hg.graph
    def inspect(value: hg.TS[int]) -> hg.TS[bool]:
        return hg.operators.valid(hg.opt(value))

    @hg.graph
    def outer() -> hg.TS[bool]:
        return inspect(7)

    assert hg.run_graph(outer) == [True]

    @hg.compute_node
    def receive(value: hg.TS[int]) -> hg.TS[int]:
        return value.value

    @hg.graph
    def python_node_graph(value: hg.TS[int]) -> hg.TS[int]:
        return receive(value)

    @hg.graph
    def python_node_outer() -> hg.TS[int]:
        return python_node_graph(7)

    assert hg.run_graph(python_node_outer) == [7]


def test_stop_engine_stops_after_current_cycle():
    @hg.graph
    def stopping_branch(signal: hg.TS[int]) -> hg.TS[int]:
        hg.operators.stop_engine(signal)
        return signal

    @hg.graph
    def graph(signal: hg.TS[int]) -> hg.TS[int]:
        return stopping_branch(signal)

    assert hg.run_graph(graph, [10, 20, 30]) == [10, None, None]


def test_modified_emits_false_then_pulses_for_updates_and_invalidation():
    @hg.graph
    def modified(value: hg.TS[int]) -> hg.TS[bool]:
        return hg.operators.modified(value)

    assert hg.run_graph(modified, [None, 1]) == [False, True, False]
    assert hg.run_graph(modified, [1, hg.INVALID]) == [True, True, False]


def test_last_modified_wall_clock_time_uses_simulation_time():
    @hg.graph
    def last_modified(value: hg.TS[int]) -> hg.TS[datetime]:
        return hg.operators.last_modified_wall_clock_time(value)

    start = datetime(2024, 5, 6, 7, 8, 9, 123456)
    assert hg.run_graph(last_modified, [1, hg.INVALID, 2], start_time=start) == [
        start,
        start + timedelta(microseconds=1),
        start + timedelta(microseconds=2),
    ]


def test_in_range_applies_each_endpoint_mode():
    @hg.graph
    def classify(value: hg.TS[int], lower: int, upper: int, closed: hg.Symbol) -> hg.TS[bool]:
        return hg.operators.in_range(value, lower, upper, closed)

    values = [0, 1, 2, 3, 4]
    cases = [
        (hg.operators.RangeClosed.BOTH, [False, True, True, True, False]),
        (hg.operators.RangeClosed.LEFT, [False, True, True, False, False]),
        (hg.operators.RangeClosed.RIGHT, [False, False, True, True, False]),
        (hg.operators.RangeClosed.NEITHER, [False, False, True, False, False]),
    ]

    for closed, expected in cases:
        assert hg.run_graph(classify, values, 1, 3, closed) == expected
        assert hg.run_graph(classify, [2], 2, 2, closed) == [closed == hg.operators.RangeClosed.BOTH]

    @hg.graph
    def default(value: hg.TS[int]) -> hg.TS[bool]:
        return hg.operators.in_range(value, 1, 3)

    assert hg.run_graph(default, values) == [False, True, True, True, False]


def test_in_range_handles_equal_reversed_and_changing_bounds():
    @hg.graph
    def scalar(value: int, lower: int, upper: int) -> hg.TS[bool]:
        return hg.operators.in_range(value, lower, upper, hg.operators.RangeClosed.BOTH)

    assert hg.run_graph(scalar, 2, 2, 2) == [True]
    assert hg.run_graph(scalar, 2, 3, 1) == [False]

    @hg.graph
    def changing(value: hg.TS[int], lower: hg.TS[int], upper: hg.TS[int]) -> hg.TS[bool]:
        return hg.operators.in_range(value, lower, upper, hg.operators.RangeClosed.BOTH)

    assert hg.run_graph(changing, [2], [1, 3, hg.INVALID, 0], [4]) == [True, False, None, True]


def test_in_range_orders_strings_symbols_and_time_values():
    @hg.graph
    def strings(value: hg.TS[str]) -> hg.TS[bool]:
        return hg.operators.in_range(value, "a", "z", hg.operators.RangeClosed.BOTH)

    @hg.graph
    def symbols(value: hg.TS[hg.Symbol]) -> hg.TS[bool]:
        return hg.operators.in_range(value, hg.Symbol("a"), hg.Symbol("z"), hg.operators.RangeClosed.BOTH)

    @hg.graph
    def datetimes(value: hg.TS[datetime]) -> hg.TS[bool]:
        return hg.operators.in_range(value, datetime(2024, 1, 1), datetime(2024, 1, 3), hg.operators.RangeClosed.BOTH)

    @hg.graph
    def durations(value: hg.TS[timedelta]) -> hg.TS[bool]:
        return hg.operators.in_range(value, timedelta(seconds=1), timedelta(seconds=3), hg.operators.RangeClosed.BOTH)

    assert hg.run_graph(strings, ["a", "m", "z", "zz"]) == [True, True, True, False]
    assert hg.run_graph(symbols, [hg.Symbol("a"), hg.Symbol("m"), hg.Symbol("z"), hg.Symbol("zz")]) == [
        True,
        True,
        True,
        False,
    ]
    assert hg.run_graph(
        datetimes,
        [datetime(2023, 12, 31), datetime(2024, 1, 1), datetime(2024, 1, 3), datetime(2024, 1, 4)],
    ) == [False, True, True, False]
    assert hg.run_graph(
        durations,
        [timedelta(seconds=0), timedelta(seconds=1), timedelta(seconds=3), timedelta(seconds=4)],
    ) == [False, True, True, False]


def test_in_range_rejects_unknown_and_time_series_closure_modes():
    @hg.graph
    def unknown(value: hg.TS[int]) -> hg.TS[bool]:
        return hg.operators.in_range(value, 1, 3, hg.Symbol("center"))

    @hg.graph
    def time_series_mode(value: hg.TS[int], closed: hg.TS[hg.Symbol]) -> hg.TS[bool]:
        return hg.operators.in_range(value, 1, 3, closed)

    @hg.graph
    def non_symbol_mode(value: hg.TS[int]) -> hg.TS[bool]:
        return hg.operators.in_range(value, 1, 3, True)

    with pytest.raises(ValueError, match="RangeClosed"):
        hg.run_graph(unknown, [2])

    with pytest.raises(ValueError):
        hg.run_graph(time_series_mode, [2], [hg.operators.RangeClosed.BOTH])

    with pytest.raises(ValueError):
        hg.run_graph(non_symbol_mode, [2])
