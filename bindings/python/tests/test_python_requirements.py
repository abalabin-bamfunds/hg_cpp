from typing import TypeVar

import pytest

import hgraph as hg


def test_graph_requirement_reads_resolved_argument_types_and_expires_its_view():
    retained_views = []
    retained_types = []

    def require_integer(arguments):
        retained_views.append(arguments)
        value_type = arguments["value"]
        retained_types.append(value_type)
        return value_type == hg.TS[int]

    @hg.graph(requires=require_integer)
    def identity(value: hg.TS[int]) -> hg.TS[int]:
        return value

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[int]:
        return identity(value)

    assert hg.run_graph(graph, [1, 2]) == [1, 2]
    assert retained_types[-1] == hg.TS[int]
    with pytest.raises(RuntimeError, match="expired after its callback"):
        retained_views[-1]["value"]


def test_node_requirement_reads_native_type_variable_mapping():
    VALUE = TypeVar("VALUE")

    @hg.compute_node(requires=lambda arguments: arguments[VALUE].python_type is int)
    def identity(value: hg.TS[VALUE]) -> hg.TS[VALUE]:
        return value.value

    @hg.graph
    def integers(value: hg.TS[int]) -> hg.TS[int]:
        return identity(value)

    assert hg.run_graph(integers, [1, 2]) == [1, 2]

    @hg.graph
    def floats(value: hg.TS[float]) -> hg.TS[float]:
        return identity(value)

    with pytest.raises(ValueError, match="cannot wire Python node"):
        hg.run_graph(floats, [1.5, 2.5])


def test_node_requirement_reads_schema_typevar_mapping():
    @hg.schema
    class Record:
        value: int

    SCHEMA = TypeVar("SCHEMA")
    expected_schema = hg.TSB[Record].schema_type

    def require_schema(arguments):
        if SCHEMA not in arguments:
            return False
        schema_type = arguments[SCHEMA]
        return (
            schema_type == expected_schema
            and schema_type.fields == expected_schema.fields
            and schema_type.qualified_name == expected_schema.qualified_name
        )

    @hg.compute_node(requires=require_schema)
    def identity(value: hg.TSB[SCHEMA]) -> hg.TS[int]:
        return 0

    @hg.graph
    def records(value: hg.TSB[Record]) -> hg.TS[int]:
        return identity(value)

    assert hg.run_graph(records, [{"value": 3}, {"value": 8}]) == [0, 0]


def test_graph_requirement_rejects_an_incompatible_type():
    VALUE = TypeVar("VALUE")

    @hg.graph(
        requires=lambda arguments: True
        if arguments["value"].scalar_type is int
        else "requires an integer time series"
    )
    def identity(value: hg.TS[VALUE]) -> hg.TS[VALUE]:
        return value

    @hg.graph
    def graph(value: hg.TS[float]) -> hg.TS[float]:
        return identity(value)

    with pytest.raises(ValueError, match="requires an integer time series"):
        hg.run_graph(graph, [1.5])


def test_scalar_requirement_reads_select_operator_overloads_per_value():
    @hg.operator
    def adjust(value: hg.TS[int], mode: hg.Scalar[str]) -> hg.TS[int]: ...

    @adjust.overload
    @hg.graph(requires=lambda arguments: arguments["mode"] == "increment")
    def increment(value: hg.TS[int], mode: hg.Scalar[str]) -> hg.TS[int]:
        return value + 1

    @adjust.overload
    @hg.graph(requires=lambda arguments: arguments["mode"] == "double")
    def double(value: hg.TS[int], mode: hg.Scalar[str]) -> hg.TS[int]:
        return value * 2

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[int]:
        return adjust(value, "increment") + adjust(value, "double")

    assert hg.run_graph(graph, [1, 2]) == [4, 7]


def test_requirement_propagates_the_original_exception_object():
    failure = LookupError("requirement failed")

    def require(_arguments):
        raise failure

    @hg.graph(requires=require)
    def identity(value: hg.TS[int]) -> hg.TS[int]:
        return value

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[int]:
        return identity(value)

    with pytest.raises(LookupError) as error:
        hg.run_graph(graph, [1])

    assert error.value is failure


def test_specialized_generic_graph_requirement_reads_its_native_type_mapping():
    def identity[VALUE](value: hg.TS[VALUE]) -> hg.TS[VALUE]:
        return value

    VALUE = identity.__type_params__[0]
    specialized = hg.graph(identity, requires=lambda arguments: arguments[VALUE].python_type is int)

    @hg.graph
    def integers(value: hg.TS[int]) -> hg.TS[int]:
        return specialized[int](value)

    @hg.graph
    def floats(value: hg.TS[float]) -> hg.TS[float]:
        return specialized[float](value)

    assert hg.run_graph(integers, [1, 2]) == [1, 2]
    with pytest.raises(ValueError):
        hg.run_graph(floats, [1.5])
