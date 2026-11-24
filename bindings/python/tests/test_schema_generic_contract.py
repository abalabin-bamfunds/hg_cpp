from dataclasses import dataclass
from typing import Generic, TypeVar

import pytest

import hgraph as hg


def test_parameterized_dataclass_schema_resolves_field_types():
    @dataclass(frozen=True)
    class Box[VALUE]:
        value: VALUE

    @hg.graph
    def read(value: hg.TSB[Box[int]]) -> hg.TS[int]:
        return value.value

    assert hg.run_graph(read, [{"value": 3}, {"value": 8}]) == [3, 8]


def test_parameterized_dataclass_scalar_preserves_python_class_and_identity():
    @dataclass(frozen=True)
    class Box[VALUE]:
        value: VALUE

    value = Box[int](3)

    @hg.graph
    def identity(item: hg.TS[Box[int]]) -> hg.TS[Box[int]]:
        return item

    actual = hg.run_graph(identity, [value])[0]

    assert type(actual) is Box
    assert actual is value
    from hgraph import reflection

    assert reflection.fields(Box[int]) == {"value": int}


def test_generic_dataclass_field_type_variable_binds_to_the_input_type():
    VALUE = TypeVar("VALUE")

    @dataclass(frozen=True)
    class Box[ITEM]:
        value: ITEM

    @hg.graph
    def read(value: hg.TS[Box[VALUE]]) -> hg.TS[VALUE]:
        return hg.operators.getattr(value, "value")

    @hg.graph
    def read_int(value: hg.TS[Box[int]]) -> hg.TS[int]:
        return read(value)

    @hg.graph
    def read_str(value: hg.TS[Box[str]]) -> hg.TS[str]:
        return read(value)

    assert hg.run_graph(read_int, [Box[int](3), Box[int](8)]) == [3, 8]
    assert hg.run_graph(read_str, [Box[str]("a"), Box[str]("b")]) == ["a", "b"]


def test_generic_dataclass_type_variable_is_shared_across_inputs():
    VALUE = TypeVar("VALUE")

    @dataclass(frozen=True)
    class Box[ITEM]:
        value: ITEM

    @hg.graph
    def read(value: hg.TS[Box[VALUE]], same_value_type: hg.TS[VALUE]) -> hg.TS[VALUE]:
        return hg.operators.getattr(value, "value")

    @hg.graph
    def matching(value: hg.TS[Box[int]], same_value_type: hg.TS[int]) -> hg.TS[int]:
        return read(value, same_value_type)

    @hg.graph
    def mismatching(value: hg.TS[Box[int]], same_value_type: hg.TS[str]) -> hg.TS[str]:
        return read(value, same_value_type)

    assert hg.run_graph(matching, [Box[int](3)], [8]) == [3]
    with pytest.raises((TypeError, ValueError)):
        hg.run_graph(mismatching, [Box[int](3)], ["wrong type"])


def test_generic_dataclass_aliases_reject_different_type_arguments():
    @dataclass(frozen=True)
    class Box[ITEM]:
        value: ITEM

    @hg.graph
    def mismatch(value: hg.TS[Box[int]]) -> hg.TS[Box[str]]:
        return value

    with pytest.raises((TypeError, ValueError)):
        hg.run_graph(mismatch, [Box[int](3)])


def test_generic_dataclass_bundle_schema_matches_a_concrete_alias():
    VALUE = TypeVar("VALUE")

    @dataclass(frozen=True)
    class Box[ITEM]:
        value: ITEM

    @hg.graph
    def identity(value: hg.TSB[Box[VALUE]]) -> hg.TSB[Box[VALUE]]:
        return value

    @hg.graph
    def concrete(value: hg.TSB[Box[int]]) -> hg.TSB[Box[int]]:
        return identity(value)

    assert hg.run_graph(concrete, [{"value": 3}, {"value": 8}]) == [{"value": 3}, {"value": 8}]


def test_tsb_out_infers_a_generic_schema_from_the_result_context():
    VALUE = TypeVar("VALUE")

    @dataclass(frozen=True)
    class Box[ITEM]:
        value: ITEM

    @hg.compute_node
    def box(value: hg.TS[int], output: hg.TSB_OUT[Box[VALUE]] = None) -> hg.TSB[Box[int]]:
        return {"value": value.value}

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TSB[Box[int]]:
        return box(value)

    assert hg.run_graph(graph, [3, 8]) == [{"value": 3}, {"value": 8}]


def test_generic_dataclass_construction_and_conversion_keep_alias_arguments():
    @dataclass(frozen=True)
    class Box[ITEM]:
        value: ITEM

    @hg.graph
    def construct(value: hg.TS[int]) -> hg.TS[Box[int]]:
        return hg.operators.combine[hg.TS[Box[int]]](value=value)

    @hg.graph
    def convert(value: hg.TSB[Box[int]]) -> hg.TS[Box[int]]:
        return hg.operators.convert[hg.TS[Box[int]]](value)

    assert hg.run_graph(construct, [3, 8]) == [Box[int](3), Box[int](8)]
    assert hg.run_graph(convert, [{"value": 3}, {"value": 8}]) == [Box[int](3), Box[int](8)]


def test_nested_optional_generic_dataclass_field_substitutes_type_variables():
    @dataclass(frozen=True)
    class Box[ITEM]:
        values: dict[str, ITEM] | None

    @hg.graph
    def read(value: hg.TSB[Box[int]]) -> hg.TS[dict[str, int]]:
        return value.values

    from hgraph import reflection

    assert reflection.fields(Box[int]) == {"values": dict[str, int] | None}
    assert hg.run_graph(read, [{"values": {"x": 3}}]) == [{"x": 3}]


def test_same_named_type_variables_have_independent_generic_bindings():
    LEFT = TypeVar("VALUE")
    RIGHT = TypeVar("VALUE")

    @dataclass(frozen=True)
    class Box[ITEM]:
        value: ITEM

    @hg.graph
    def select(left: hg.TS[Box[LEFT]], right: hg.TS[Box[RIGHT]]) -> hg.TS[RIGHT]:
        return hg.operators.getattr(right, "value")

    @hg.graph
    def concrete(left: hg.TS[Box[int]], right: hg.TS[Box[str]]) -> hg.TS[str]:
        return select(left, right)

    assert hg.run_graph(concrete, [Box[int](1)], [Box[str]("selected")]) == ["selected"]


def test_generic_dataclass_parameter_constraints_apply_to_concrete_and_inferred_types():
    VALUE = TypeVar("VALUE")

    @dataclass(frozen=True)
    class Box[ITEM: (int, float)]:
        value: ITEM

    @hg.graph
    def read(value: hg.TS[Box[VALUE]]) -> hg.TS[VALUE]:
        return hg.operators.getattr(value, "value")

    @hg.graph
    def read_float(value: hg.TS[Box[float]]) -> hg.TS[float]:
        return read(value)

    assert hg.run_graph(read_float, [Box[float](2.5)]) == [2.5]
    with pytest.raises((TypeError, ValueError)):
        hg.TS[Box[str]]
    with pytest.raises((TypeError, ValueError)):
        hg.TSB[Box[str]]


def test_bound_generic_dataclass_parameters_match_derived_classes():
    @dataclass(frozen=True)
    class Model:
        value: int

    @dataclass(frozen=True)
    class LeftModel(Model):
        left: str

    @dataclass(frozen=True)
    class RightModel(Model):
        right: float

    @dataclass(frozen=True)
    class Unrelated:
        value: int

    LEFT = TypeVar("LEFT", bound=Model)
    RIGHT = TypeVar("RIGHT", bound=Model)

    @dataclass(frozen=True)
    class Pair(Generic[LEFT, RIGHT]):
        left: LEFT
        right: RIGHT

    @hg.compute_node
    def construct(left: hg.TS[LEFT], right: hg.TS[RIGHT]) -> hg.TS[Pair[LEFT, RIGHT]]:
        return Pair(left.value, right.value)

    @hg.graph
    def concrete(left: hg.TS[LeftModel], right: hg.TS[RightModel]) -> hg.TS[Pair[LeftModel, RightModel]]:
        return construct(left, right)

    assert hg.run_graph(concrete, [LeftModel(1, "left")], [RightModel(2, 3.0)]) == [
        Pair(LeftModel(1, "left"), RightModel(2, 3.0))
    ]
    with pytest.raises((TypeError, ValueError)):
        hg.TS[Pair[Unrelated, RightModel]]


def test_generic_dataclass_alias_preserves_nested_collection_arguments():
    ITEM = TypeVar("ITEM")

    @dataclass(frozen=True)
    class Box[VALUE]:
        value: VALUE

    @hg.graph
    def project(value: hg.TS[Box[ITEM]]) -> hg.TS[ITEM]:
        return hg.operators.getattr(value, "value")

    @hg.graph
    def concrete(value: hg.TS[Box[tuple[int, ...]]]) -> hg.TS[tuple[int, ...]]:
        return project(value)

    assert hg.run_graph(concrete, [Box((1, 2)), Box((3,))]) == [(1, 2), (3,)]


def test_generic_dataclass_type_arguments_reject_annotation_modifiers():
    @dataclass(frozen=True)
    class Box[VALUE]:
        value: VALUE

    with pytest.raises(TypeError, match="generic dataclass type arguments cannot include annotation modifiers"):
        hg.TS[Box[int | None]]


def test_nested_generic_dataclass_alias_composition_keeps_arguments():
    @dataclass(frozen=True)
    class Model:
        value: int

    @dataclass(frozen=True)
    class LeftModel(Model):
        left: str

    @dataclass(frozen=True)
    class RightModel(Model):
        right: float

    LEFT = TypeVar("LEFT", bound=Model)
    RIGHT = TypeVar("RIGHT", bound=Model)

    @dataclass(frozen=True)
    class Pair(Generic[LEFT, RIGHT]):
        left: LEFT
        right: RIGHT

    @dataclass(frozen=True)
    class Box[ITEM]:
        value: ITEM

    from hgraph import reflection

    assert reflection.fields(Box[Pair[LeftModel, RightModel]]) == {
        "value": Pair[LeftModel, RightModel]
    }


def test_schema_type_variable_rejects_types_outside_its_constraints():
    @hg.schema
    class First:
        value: hg.TS[int]

    @hg.schema
    class Second:
        value: hg.TS[str]

    @hg.schema
    class Other:
        value: hg.TS[float]

    SCHEMA = TypeVar("SCHEMA", First, Second)

    @hg.schema
    class Wrapper(Generic[SCHEMA]):
        value: hg.TSB[SCHEMA]

    with pytest.raises((TypeError, ValueError)):
        Wrapper[Other]


def test_bundle_type_variable_can_bind_to_different_schemas():
    @hg.schema
    class Quantity:
        value: hg.TS[float]

    @hg.schema
    class Price:
        value: hg.TS[float]
        currency: hg.TS[str]

    BUNDLE = TypeVar("BUNDLE", bound=hg.TSB[hg.TS_SCHEMA])

    @hg.graph
    def identity(value: BUNDLE) -> BUNDLE:
        return value

    @hg.graph
    def quantity(value: hg.TSB[Quantity]) -> hg.TSB[Quantity]:
        return identity(value)

    @hg.graph
    def price(value: hg.TSB[Price]) -> hg.TSB[Price]:
        return identity(value)

    assert hg.run_graph(quantity, [{"value": 1.5}]) == [{"value": 1.5}]
    assert hg.run_graph(price, [{"value": 2.0, "currency": "USD"}]) == [
        {"value": 2.0, "currency": "USD"}
    ]


def test_constrained_schema_type_variable_resolves_inside_generic_schema():
    @hg.schema
    class SingleLegOrder:
        order_id: hg.TS[str]

    @hg.schema
    class MultiLegOrder:
        order_id: hg.TS[str]
        leg_count: hg.TS[int]

    ORDER = TypeVar("ORDER", SingleLegOrder, MultiLegOrder)

    @hg.schema
    class OrderState(Generic[ORDER]):
        requested: hg.TSB[ORDER]
        confirmed: hg.TSB[ORDER]

    @hg.graph
    def read(value: hg.TSB[OrderState[SingleLegOrder]]) -> hg.TS[str]:
        return value.requested.order_id

    assert hg.run_graph(
        read,
        [{"requested": {"order_id": "A"}, "confirmed": {"order_id": "A"}}],
    ) == ["A"]


def test_bounded_schema_type_variable_fills_a_schema_bounded_schema_parameter():
    @hg.schema
    class Quote:
        value: hg.TS[int]

    SCHEMA = TypeVar("SCHEMA", bound=Quote)

    @hg.schema
    class Wrapper(Generic[SCHEMA]):
        item: hg.TSB[SCHEMA]

    UNBOUNDED = TypeVar("UNBOUNDED")

    @hg.graph
    def identity(value: hg.TSB[Wrapper[SCHEMA]]) -> hg.TSB[Wrapper[SCHEMA]]:
        return value

    @hg.graph
    def concrete(value: hg.TSB[Wrapper[Quote]]) -> hg.TSB[Wrapper[Quote]]:
        return identity(value)

    with pytest.raises((TypeError, ValueError)):
        @hg.graph
        def unbounded(value: hg.TSB[Wrapper[UNBOUNDED]]) -> hg.TSB[Wrapper[UNBOUNDED]]:
            return value

    assert hg.run_graph(concrete, [{"item": {"value": 3}}, {"item": {"value": 8}}]) == [
        {"item": {"value": 3}},
        {"item": {"value": 8}},
    ]


def test_type_variable_bound_to_bundle_does_not_accept_a_scalar_time_series():
    BUNDLE = TypeVar("BUNDLE", bound=hg.TSB[hg.TS_SCHEMA])

    @hg.graph
    def identity(value: BUNDLE) -> BUNDLE:
        return value

    @hg.graph
    def invalid(value: hg.TS[int]) -> hg.TS[int]:
        return identity(value)

    with pytest.raises((TypeError, ValueError)):
        hg.run_graph(invalid, [1])
