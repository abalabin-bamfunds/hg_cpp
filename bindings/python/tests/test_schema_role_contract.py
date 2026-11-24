from typing import Generic, TypeVar

import pytest

import hgraph as hg


@hg.schema
class Record:
    value: int


@hg.schema
class OtherRecord:
    value: int


@hg.schema
class DerivedRecord(Record):
    label: hg.TS[str]


def test_schema_typevar_cannot_use_both_roles_in_inputs_in_either_projection_order():
    SCALAR_FIRST = TypeVar("SCALAR_FIRST", bound=Record)
    with pytest.raises(ValueError, match="both a scalar schema and a time-series schema"):

        @hg.graph
        def invalid_scalar_first(scalar: hg.Bundle[SCALAR_FIRST], series: hg.TSB[SCALAR_FIRST]) -> hg.TS[int]:
            return 0

    SERIES_FIRST = TypeVar("SERIES_FIRST", bound=Record)
    with pytest.raises(ValueError, match="both a scalar schema and a time-series schema"):

        @hg.graph
        def invalid_series_first(series: hg.TSB[SERIES_FIRST], scalar: hg.Bundle[SERIES_FIRST]) -> hg.TS[int]:
            return 0


def test_unbounded_schema_typevar_projections_share_identity_in_either_order():
    SCALAR_FIRST = TypeVar("SCALAR_FIRST")
    with pytest.raises(ValueError, match="both a scalar schema and a time-series schema"):
        @hg.graph
        def scalar_first(scalar: hg.Bundle[SCALAR_FIRST], series: hg.TSB[SCALAR_FIRST]) -> hg.TS[int]:
            return 0

    SERIES_FIRST = TypeVar("SERIES_FIRST")
    with pytest.raises(ValueError, match="both a scalar schema and a time-series schema"):
        @hg.graph
        def series_first(series: hg.TSB[SERIES_FIRST], scalar: hg.Bundle[SERIES_FIRST]) -> hg.TS[int]:
            return 0


@pytest.mark.parametrize("type_first", [False, True])
@pytest.mark.parametrize("schema_variable", ["unbounded", "constrained", "bounded"])
def test_type_argument_and_time_series_schema_input_share_one_signature_binding(type_first, schema_variable):
    if schema_variable == "unbounded":
        SCHEMA = TypeVar("SCHEMA")
    elif schema_variable == "constrained":
        SCHEMA = TypeVar("SCHEMA", Record, DerivedRecord)
    else:
        SCHEMA = TypeVar("SCHEMA", bound=Record)
    if type_first:

        @hg.graph
        def graph(tp: type[SCHEMA], value: hg.TSB[SCHEMA]) -> hg.TS[int]:
            return hg.operators.const_(0)

    else:

        @hg.graph
        def graph(value: hg.TSB[SCHEMA], tp: type[SCHEMA]) -> hg.TS[int]:
            return hg.operators.const_(0)

    @hg.graph
    def matching(value: hg.TSB[Record]) -> hg.TS[int]:
        return graph(tp=Record, value=value)

    assert hg.run_graph(matching, [{"value": 3}]) == [0]

    if schema_variable == "bounded":

        @hg.graph
        def derived_matching(value: hg.TSB[DerivedRecord]) -> hg.TS[int]:
            return graph(tp=DerivedRecord, value=value)

        assert hg.run_graph(derived_matching, [{"value": 3, "label": "derived"}]) == [0]

    TYPE_SCHEMA = TypeVar("TYPE_SCHEMA", Record, DerivedRecord)

    @hg.graph
    def type_only(tp: type[TYPE_SCHEMA]) -> hg.TS[int]:
        return hg.operators.const_(0)

    @hg.graph
    def type_matches_bound() -> hg.TS[int]:
        return type_only(DerivedRecord)

    VALUE_SCHEMA = TypeVar("VALUE_SCHEMA", Record, DerivedRecord)

    @hg.graph
    def value_only(value: hg.TSB[VALUE_SCHEMA]) -> hg.TS[int]:
        return hg.operators.const_(0)

    @hg.graph
    def value_matches_bound(value: hg.TSB[Record]) -> hg.TS[int]:
        return value_only(value)

    assert hg.run_graph(type_matches_bound) == [0]
    assert hg.run_graph(value_matches_bound, [{"value": 3}]) == [0]

    @hg.compute_node
    def source(value: hg.TS[int]) -> hg.TSB[Record]:
        return {"value": value.value}

    @hg.graph
    def conflicting(value: hg.TS[int]) -> hg.TS[int]:
        return graph(tp=DerivedRecord, value=source(value))

    with pytest.raises((TypeError, ValueError)):
        hg.run_graph(conflicting, [3])


def test_explicit_schema_specialization_uses_the_signature_role():
    def identity[SCHEMA](tp: type[SCHEMA], value: hg.TSB[SCHEMA]) -> hg.TSB[SCHEMA]:
        return value

    specialized = hg.graph(identity)[Record]

    @hg.graph
    def concrete(value: hg.TSB[Record]) -> hg.TSB[Record]:
        return specialized(Record, value)

    assert hg.run_graph(concrete, [{"value": 3}, {"value": 8}]) == [{"value": 3}, {"value": 8}]


def test_schema_typevar_cannot_mix_roles_between_input_and_output():
    SCHEMA = TypeVar("SCHEMA", bound=Record)
    with pytest.raises(ValueError, match="both a scalar schema and a time-series schema"):

        @hg.graph
        def scalar_input_time_series_output(value: hg.Bundle[SCHEMA]) -> hg.TSB[SCHEMA]:
            return value

    with pytest.raises(ValueError, match="both a scalar schema and a time-series schema"):

        @hg.graph
        def time_series_input_scalar_output(value: hg.TSB[SCHEMA]) -> hg.TS[hg.Bundle[SCHEMA]]:
            return value


def test_nested_python_generic_scalar_schema_type_is_checked():
    SCHEMA = TypeVar("SCHEMA", bound=Record)
    ITEM = TypeVar("ITEM")

    class Box(Generic[ITEM]):
        pass

    with pytest.raises(ValueError, match="both a scalar schema and a time-series schema"):

        @hg.graph
        def invalid(value: hg.TS[Box[hg.Bundle[SCHEMA]]], series: hg.TSB[SCHEMA]) -> hg.TS[int]:
            return 0


def test_unselected_generic_scalar_typevar_constraints_do_not_create_schema_roles():
    SCHEMA = TypeVar("SCHEMA", bound=Record)
    OTHER_SCHEMA = TypeVar("SCHEMA", bound=Record)
    ITEM = TypeVar("ITEM", hg.Bundle[SCHEMA], hg.Bundle[OTHER_SCHEMA])

    class Box(Generic[ITEM]):
        pass

    @hg.graph
    def independent(value: hg.TS[Box[hg.Bundle[OTHER_SCHEMA]]], series: hg.TSB[SCHEMA]) -> hg.TS[int]:
        return 0

    assert independent is not None


def test_unbounded_typevar_is_a_schema_variable_only_in_schema_positions():
    SCHEMA = TypeVar("SCHEMA")

    @hg.graph
    def scalar_value(value: hg.TS[SCHEMA]) -> hg.TS[SCHEMA]:
        return value

    @hg.graph
    def scalar_schema(value: hg.Bundle[SCHEMA]) -> hg.TS[int]:
        return 0

    @hg.graph
    def time_series_schema(value: hg.TSB[SCHEMA]) -> hg.TSB[SCHEMA]:
        return value

    assert scalar_value is not None
    assert scalar_schema is not None
    assert time_series_schema is not None


def test_unbounded_typevar_cannot_mix_scalar_and_schema_roles_in_either_order():
    SCALAR_FIRST = TypeVar("SCALAR_FIRST")
    with pytest.raises(ValueError, match="both a scalar type and a schema type"):
        @hg.graph
        def scalar_first(value: hg.TS[SCALAR_FIRST], series: hg.TSB[SCALAR_FIRST]) -> hg.TS[int]:
            return 0

    SCHEMA_FIRST = TypeVar("SCHEMA_FIRST")
    with pytest.raises(ValueError, match="both a scalar type and a schema type"):
        @hg.graph
        def schema_first(series: hg.TSB[SCHEMA_FIRST], value: hg.TS[SCHEMA_FIRST]) -> hg.TS[int]:
            return 0


def test_unbounded_typevar_cannot_mix_scalar_and_scalar_schema_roles():
    SCALAR_FIRST = TypeVar("SCALAR_FIRST")
    with pytest.raises(ValueError, match="both a scalar type and a schema type"):
        @hg.graph
        def invalid(value: hg.TS[SCALAR_FIRST], bundle: hg.Bundle[SCALAR_FIRST]) -> hg.TS[int]:
            return 0


def test_unbounded_typevar_cannot_mix_scalar_and_schema_roles_between_input_and_output():
    SCHEMA_INPUT = TypeVar("SCHEMA_INPUT")
    with pytest.raises(ValueError, match="both a scalar type and a schema type"):
        @hg.graph
        def schema_input_scalar_output(series: hg.TSB[SCHEMA_INPUT]) -> hg.TS[SCHEMA_INPUT]:
            return 0

    SCALAR_INPUT = TypeVar("SCALAR_INPUT")
    with pytest.raises(ValueError, match="both a scalar type and a schema type"):
        @hg.graph
        def scalar_input_schema_output(value: hg.TS[SCALAR_INPUT]) -> hg.TSB[SCALAR_INPUT]:
            return value

    SCHEMA_FIRST = TypeVar("SCHEMA_FIRST")
    with pytest.raises(ValueError, match="both a scalar type and a schema type"):
        @hg.graph
        def scalar_schema_then_scalar(value: hg.Bundle[SCHEMA_FIRST], scalar: hg.TS[SCHEMA_FIRST]) -> hg.TS[int]:
            return 0


def test_unbounded_typevar_can_be_reused_with_separate_roles_in_other_signatures():
    SCHEMA = TypeVar("SCHEMA")

    @hg.graph
    def scalar_identity(value: hg.TS[SCHEMA]) -> hg.TS[SCHEMA]:
        return value

    @hg.graph
    def schema_identity(value: hg.TSB[SCHEMA]) -> hg.TSB[SCHEMA]:
        return value

    assert scalar_identity is not None
    assert schema_identity is not None


def test_unbounded_typevars_with_same_name_have_independent_identity():
    SCALAR = TypeVar("VALUE")
    SCHEMA = TypeVar("VALUE")

    @hg.graph
    def independent(value: hg.TS[SCALAR], series: hg.TSB[SCHEMA]) -> hg.TS[int]:
        return 0

    assert independent is not None


def test_ts_schema_is_one_shared_schema_variable_for_bundle_and_tsb():
    @hg.graph
    def bundle_input(value: hg.Bundle[hg.TS_SCHEMA]) -> hg.TS[int]:
        return 0

    @hg.graph
    def bundle_series(value: hg.TSB[hg.TS_SCHEMA]) -> hg.TSB[hg.TS_SCHEMA]:
        return value

    assert bundle_input is not None
    assert bundle_series is not None

    with pytest.raises(ValueError, match="both a scalar schema and a time-series schema"):
        @hg.graph
        def invalid(value: hg.Bundle[hg.TS_SCHEMA], series: hg.TSB[hg.TS_SCHEMA]) -> hg.TS[int]:
            return 0


def test_ts_schema_input_and_output_share_one_mapping():
    @hg.graph
    def identity(value: hg.TSB[hg.TS_SCHEMA]) -> hg.TSB[hg.TS_SCHEMA]:
        return value

    @hg.graph
    def concrete(value: hg.TSB[Record]) -> hg.TSB[Record]:
        return identity(value)

    assert hg.run_graph(concrete, [{"value": 3}, {"value": 8}]) == [{"value": 3}, {"value": 8}]


def test_repeated_ts_schema_inputs_require_the_same_schema():
    @hg.graph
    def select_first(first: hg.TSB[hg.TS_SCHEMA], second: hg.TSB[hg.TS_SCHEMA]) -> hg.TSB[hg.TS_SCHEMA]:
        return first

    @hg.graph
    def concrete(first: hg.TSB[Record], second: hg.TSB[OtherRecord]) -> hg.TSB[Record]:
        return select_first(first, second)

    with pytest.raises((TypeError, ValueError)):
        hg.run_graph(concrete, [{"value": 3}], [{"value": 8}])


def test_same_schema_typevar_can_be_used_in_separate_signatures_and_maps_both_descriptors():
    SCHEMA = TypeVar("SCHEMA", bound=Record)

    @hg.graph
    def scalar_identity(value: hg.TS[hg.Bundle[SCHEMA]]) -> hg.TS[hg.Bundle[SCHEMA]]:
        return value

    @hg.graph
    def time_series_identity(value: hg.TSB[SCHEMA]) -> hg.TSB[SCHEMA]:
        return value

    @hg.graph
    def concrete_scalar(value: hg.TS[hg.Bundle[Record]]) -> hg.TS[hg.Bundle[Record]]:
        return scalar_identity(value)

    @hg.graph
    def concrete_time_series(value: hg.TSB[Record]) -> hg.TSB[Record]:
        return time_series_identity(value)

    records = [Record(3), Record(8)]
    assert hg.run_graph(concrete_scalar, records) == records
    assert hg.run_graph(concrete_time_series, [{"value": 3}, {"value": 8}]) == [
        {"value": 3},
        {"value": 8},
    ]


def test_distinct_same_named_schema_typevars_have_independent_roles():
    LEFT = TypeVar("SCHEMA", bound=Record)
    RIGHT = TypeVar("SCHEMA", bound=Record)

    @hg.graph
    def independent(scalar: hg.Bundle[LEFT], series: hg.TSB[RIGHT]) -> hg.TS[int]:
        return 0

    assert independent is not None
