import subprocess
import sys
from typing import Optional, TypeVar

import pytest

import hgraph as hg


def test_scalar_type_variable_in_time_series_input_and_output():
    VALUE = TypeVar("VALUE")

    @hg.graph
    def identity(value: hg.TS[VALUE]) -> hg.TS[VALUE]:
        return value

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[int]:
        return identity(value)

    assert hg.run_graph(graph, [2, 5]) == [2, 5]


def test_scalar_type_variable_in_count_time_series_window_input_and_output():
    VALUE = TypeVar("VALUE")

    @hg.graph
    def identity(
        value: hg.TSW[VALUE, hg.WindowSize[2], hg.WindowSize[1]],
    ) -> hg.TSW[VALUE, hg.WindowSize[2], hg.WindowSize[1]]:
        return value

    @hg.graph
    def graph(
        value: hg.TSW[int, hg.WindowSize[2], hg.WindowSize[1]],
    ) -> hg.TSW[int, hg.WindowSize[2], hg.WindowSize[1]]:
        return identity(value)

    assert hg.run_graph(graph, [10, 20]) == [{"added": (10,)}, {"added": (20,)}]


def test_scalar_type_variable_in_plain_graph_input_and_output():
    VALUE = TypeVar("VALUE")

    @hg.graph
    def identity(value: VALUE) -> VALUE:
        return value

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[int]:
        return identity(value)

    assert hg.run_graph(graph, [3, 7]) == [3, 7]


def test_scalar_type_variable_in_compute_node_input_and_output():
    VALUE = TypeVar("VALUE")

    @hg.compute_node
    def increment(value: hg.TS[VALUE]) -> hg.TS[VALUE]:
        return value.value + 1

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[int]:
        return increment(value)

    assert hg.run_graph(graph, [1, 4]) == [2, 5]


def test_time_series_type_variable_forwarding():
    SERIES = TypeVar("SERIES", bound=hg.TimeSeries)

    @hg.graph
    def identity(value: SERIES) -> SERIES:
        return value

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[int]:
        return identity(value)

    assert hg.run_graph(graph, [4, 8]) == [4, 8]


def test_signal_type_variable_accepts_scalar_and_collection_inputs():
    @hg.compute_node
    def modified(value: hg.SIGNAL) -> hg.TS[bool]:
        return value.modified

    @hg.graph
    def scalar_input(value: hg.TS[int]) -> hg.TS[bool]:
        return modified(value)

    @hg.graph
    def collection_input(value: hg.TSD[int, hg.TS[int]]) -> hg.TS[bool]:
        return modified(value)

    assert hg.SIGNAL.__bound__ is hg.TimeSeries
    assert "SIGNAL" in hg.__all__
    assert hg.run_graph(scalar_input, [1, None, 2]) == [True, None, True]
    assert hg.run_graph(collection_input, [{1: 1}, {1: 2}]) == [True, True]


def test_time_series_type_variable_preserves_final_guarantee():
    SERIES = TypeVar("SERIES", bound=hg.TimeSeries)

    @hg.graph
    def identity(value: SERIES) -> SERIES:
        return value

    @hg.source_node
    def source() -> hg.TS[int, hg.final]:
        return 11

    @hg.graph
    def graph() -> hg.TS[int, hg.final]:
        return identity(source())

    assert hg.run_graph(graph) == [11]


def test_distinct_typevars_with_the_same_name_do_not_share_a_mapping():
    LEFT = TypeVar("VALUE")
    RIGHT = TypeVar("VALUE")

    @hg.graph
    def select_left(left: hg.TS[LEFT], right: hg.TS[RIGHT]) -> hg.TS[LEFT]:
        return left

    @hg.graph
    def graph(left: hg.TS[int], right: hg.TS[float]) -> hg.TS[int]:
        return select_left(left, right)

    assert hg.run_graph(graph, [9, 12], [0.5, 1.5]) == [9, 12]


def test_constrained_scalar_type_variable():
    NUMBER = TypeVar("NUMBER", int, float)

    @hg.graph
    def identity(value: hg.TS[NUMBER]) -> hg.TS[NUMBER]:
        return value

    @hg.graph
    def graph(value: hg.TS[float]) -> hg.TS[float]:
        return identity(value)

    assert hg.run_graph(graph, [1.5, 2.25]) == [1.5, 2.25]


def test_scalar_type_variable_preserves_final_guarantee_inside_time_series():
    VALUE = TypeVar("VALUE")

    @hg.graph
    def identity(value: hg.TS[VALUE, hg.final]) -> hg.TS[VALUE, hg.final]:
        return value

    @hg.source_node
    def source() -> hg.TS[int, hg.final]:
        return 14

    @hg.graph
    def graph() -> hg.TS[int, hg.final]:
        return identity(source())

    assert hg.run_graph(graph) == [14]


def test_scalar_type_variable_inside_time_series_set():
    VALUE = TypeVar("VALUE")

    @hg.compute_node
    def count(values: hg.TSS[VALUE]) -> hg.TS[int]:
        return len(values.value)

    @hg.source_node
    def source() -> hg.TSS[int]:
        return {2, 5, 8}

    @hg.graph
    def graph() -> hg.TS[int]:
        return count(source())

    assert hg.run_graph(graph) == [3]


def test_scalar_type_variable_inside_tuple_list_scalar_resolves_in_time_series_output():
    VALUE = TypeVar("VALUE")

    @hg.compute_node
    def as_list(value: hg.TS[VALUE]) -> hg.TS[tuple[VALUE, ...]]:
        return [value.value]

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[tuple[int, ...]]:
        return as_list(value)

    assert hg.run_graph(graph, [7]) == [(7,)]


def test_nested_scalar_collection_variables_match_by_descriptor_identity():
    VALUE = TypeVar("VALUE")
    ITEM = TypeVar("ITEM")

    @hg.graph
    def request(value: hg.TS[tuple[VALUE, ...]]) -> hg.TS[tuple[VALUE, ...]]:
        return value

    @hg.graph
    def caller(value: hg.TS[tuple[ITEM, ...]]) -> hg.TS[tuple[ITEM, ...]]:
        return request(value)

    @hg.graph
    def concrete(value: hg.TS[tuple[int, ...]]) -> hg.TS[tuple[int, ...]]:
        return caller(value)

    assert hg.run_graph(concrete, [(1,), (2, 3)]) == [(1,), (2, 3)]


def test_optional_scalar_cannot_be_a_homogeneous_tuple_item_type():
    with pytest.raises(TypeError, match=r"Optional\[\.\.\.\] cannot be used as a list item type"):

        @hg.source_node
        def invalid() -> hg.TS[tuple[Optional[int], ...]]:
            return [None]


def test_whole_time_series_type_variable_inside_dictionary():
    ITEM = TypeVar("ITEM", bound=hg.TimeSeries)

    @hg.graph
    def identity(values: hg.TSD[int, ITEM]) -> hg.TSD[int, ITEM]:
        return values

    @hg.source_node
    def source() -> hg.TSD[int, hg.TS[int]]:
        return {1: 17}

    @hg.graph
    def graph() -> hg.TS[int]:
        return hg.operators.getitem(identity(source()), 1)

    assert hg.run_graph(graph) == [17]


def test_time_series_typevar_cannot_be_used_as_scalar_payload():
    SERIES = TypeVar("SERIES", bound=hg.TimeSeries)

    with pytest.raises(ValueError, match="TS.*scalar annotation"):

        @hg.graph
        def invalid(value: hg.TS[SERIES]) -> hg.TS[int]:
            return hg.operators.const_(value=1)


def test_time_series_marker_is_only_valid_as_a_typevar_bound():
    with pytest.raises(TypeError, match="only valid as a TypeVar bound"):

        @hg.graph
        def invalid(value: hg.TimeSeries) -> hg.TS[int]:
            return hg.operators.const_(value=1)


def test_type_variable_descriptors_are_released_at_shutdown():
    result = subprocess.run(
        [
            sys.executable,
            "-c",
            "from typing import TypeVar; import hgraph as hg; VALUE = TypeVar('VALUE'); hg.TS[VALUE]",
        ],
        capture_output=True,
        text=True,
        check=False,
    )

    assert result.returncode == 0, result.stderr
    assert "nanobind: leaked" not in result.stderr
