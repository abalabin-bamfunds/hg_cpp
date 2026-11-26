from dataclasses import FrozenInstanceError, InitVar, dataclass, field, fields
from typing import ClassVar, Generic, TypeVar

import pytest

import hgraph as hg


def test_dataclass_scalar_keeps_python_identity_through_a_graph():
    @dataclass(frozen=True)
    class Quantity:
        amount: float
        unit: str

    first = Quantity(1.5, "kg")
    second = Quantity(2.0, "lb")

    @hg.graph
    def identity(value: hg.TS[Quantity]) -> hg.TS[Quantity]:
        return value

    actual = hg.run_graph(identity, [first, second])

    assert actual[0] is first
    assert actual[1] is second


def test_dataclass_schema_lifts_to_bundle_fields():
    @dataclass(frozen=True)
    class Quantity:
        amount: float
        unit: str

    @hg.graph
    def amount(value: hg.TSB[Quantity]) -> hg.TS[float]:
        return value.amount

    assert hg.run_graph(amount, [{"amount": 1.5, "unit": "kg"}, {"amount": 2.0, "unit": "lb"}]) == [
        1.5,
        2.0,
    ]


def test_dataclass_bundle_schema_preserves_dataclass_ancestry_with_a_behavior_mixin():
    @dataclass(frozen=True)
    class BaseRecord:
        value: int

    class BehaviorMixin:
        ignored: str

        def label(self) -> str:
            return "record"

    @dataclass(frozen=True)
    class Record(BaseRecord, BehaviorMixin):
        name: str

    from hgraph import reflection

    assert reflection.fields(Record) == {"value": int, "name": str}

    @hg.graph
    def read_base(value: hg.TSB[BaseRecord]) -> hg.TS[int]:
        return value.value

    @hg.graph
    def read_derived(value: hg.TSB[Record]) -> hg.TS[int]:
        return read_base(value)

    assert hg.run_graph(read_derived, [{"value": 17, "name": "ES"}]) == [17]


def test_dataclass_schema_flattens_incompatible_and_multiple_bases():
    @dataclass(frozen=True)
    class BaseRecord:
        value: int

    @dataclass(frozen=True)
    class IncompatibleRecord(BaseRecord):
        value: str

    @dataclass(frozen=True)
    class LeftRecord:
        left: int

    @dataclass(frozen=True)
    class RightRecord:
        right: str

    @dataclass(frozen=True)
    class CombinedRecord(LeftRecord, RightRecord):
        name: str

    from hgraph import reflection

    assert reflection.fields(IncompatibleRecord) == {"value": str}
    assert reflection.fields(CombinedRecord) == {"right": str, "left": int, "name": str}

    @hg.graph
    def read(value: hg.TSB[IncompatibleRecord]) -> hg.TS[str]:
        return value.value

    assert hg.run_graph(read, [{"value": "text"}]) == ["text"]


def test_dataclass_schema_uses_the_selected_field_annotation_in_a_diamond():
    @dataclass(frozen=True)
    class Root:
        shared: int

    @dataclass(frozen=True)
    class Left(Root):
        left: int

    @dataclass(frozen=True)
    class Right(Root):
        shared: str
        right: str

    @dataclass(frozen=True)
    class Combined(Left, Right):
        own: float

    from hgraph import reflection

    assert {field.name: field.type for field in fields(Combined)} == {
        "shared": int,
        "right": str,
        "left": int,
        "own": float,
    }
    assert reflection.fields(Combined) == {
        "shared": int,
        "right": str,
        "left": int,
        "own": float,
    }

    @hg.graph
    def read(value: hg.TSB[Combined]) -> hg.TS[int]:
        return value.shared

    assert hg.run_graph(read, [{"shared": 11, "right": "r", "left": 2, "own": 1.0}]) == [11]

    @hg.graph
    def construct(shared: hg.TS[int], left: hg.TS[int], right: hg.TS[str], own: hg.TS[float]) -> hg.TS[Combined]:
        return hg.operators.combine[hg.TS[Combined]](shared=shared, left=left, right=right, own=own)

    expected = Combined(shared=11, right="r", left=2, own=1.0)
    assert hg.run_graph(construct, [11], [2], ["r"], [1.0]) == [expected]

    @hg.graph
    def invalid(shared: hg.TS[str], left: hg.TS[int], right: hg.TS[str], own: hg.TS[float]) -> hg.TS[Combined]:
        return hg.operators.combine[hg.TS[Combined]](shared=shared, left=left, right=right, own=own)

    with pytest.raises((TypeError, ValueError)):
        hg.run_graph(invalid, ["wrong"], [2], ["r"], [1.0])


def test_dataclass_schema_uses_the_field_annotation_from_an_undecorated_base():
    @dataclass(frozen=True)
    class Root:
        value: int

    class Intermediate(Root):
        value: "UnresolvableIntermediateAnnotation"

    @dataclass(frozen=True)
    class Leaf(Intermediate):
        label: str

    from hgraph import reflection

    assert fields(Leaf)[0].type is int
    assert reflection.fields(Leaf) == {"value": int, "label": str}


@pytest.mark.parametrize(
    "base_annotation",
    [list[int], "UnresolvableBaseAnnotation"],
    ids=["unsupported", "unresolved"],
)
def test_dataclass_schema_does_not_resolve_overridden_away_multiple_base_fields(base_annotation):
    @dataclass(frozen=True)
    class UnsupportedBase:
        value: base_annotation

    @dataclass(frozen=True)
    class MarkerBase:
        marker: str

    @dataclass(frozen=True)
    class Combined(UnsupportedBase, MarkerBase):
        value: int

    from hgraph import reflection

    assert reflection.fields(Combined) == {"marker": str, "value": int}

    @hg.graph
    def read(value: hg.TSB[Combined]) -> hg.TS[int]:
        return value.value

    assert hg.run_graph(read, [{"value": 3, "marker": "x"}]) == [3]


def test_dataclass_generic_bases_resolve_each_base_type_variable_independently():
    ITEM = TypeVar("ITEM")

    @dataclass(frozen=True)
    class Left(Generic[ITEM]):
        left: ITEM

    @dataclass(frozen=True)
    class Right(Generic[ITEM]):
        right: ITEM

    @dataclass(frozen=True)
    class Combined(Left[int], Right[str]):
        label: bool

    from hgraph import reflection

    assert reflection.fields(Combined) == {"right": str, "left": int, "label": bool}
    assert reflection.fields(hg.TSB[Combined]) == {
        "right": hg.TS[str],
        "left": hg.TS[int],
        "label": hg.TS[bool],
    }

    @hg.compute_node
    def read(value: hg.TSB[Combined]) -> hg.TS[tuple[str, int]]:
        return value.right.value, value.left.value

    @hg.graph
    def graph(value: hg.TSB[Combined]) -> hg.TS[tuple[str, int]]:
        return read(value)

    assert hg.run_graph(graph, [{"left": 3, "right": "r", "label": True}]) == [("r", 3)]


def test_dataclass_schema_rejects_conflicting_specializations_of_one_generic_ancestor():
    ITEM = TypeVar("ITEM")

    @dataclass(frozen=True)
    class Root(Generic[ITEM]):
        pass

    @dataclass(frozen=True)
    class Left(Root[int]):
        value: int

    @dataclass(frozen=True)
    class Right(Root[str]):
        value: str

    @dataclass(frozen=True)
    class Combined(Left, Right):
        label: bool

    with pytest.raises(TypeError, match="conflicting type arguments"):
        hg.TSB[Combined]


def test_dataclass_reflection_ignores_annotations_on_undecorated_intermediate_classes():
    @dataclass(frozen=True)
    class BaseRecord:
        value: int

    class IntermediateRecord(BaseRecord):
        ignored: str

    @dataclass(frozen=True)
    class Record(IntermediateRecord):
        name: str

    from hgraph import reflection

    assert reflection.fields(IntermediateRecord) == {"value": int}
    assert reflection.fields(Record) == {"value": int, "name": str}


def test_dataclass_schema_flattens_a_required_to_optional_field_override():
    @dataclass(frozen=True)
    class BaseRecord:
        value: int

    @dataclass(frozen=True)
    class OptionalRecord(BaseRecord):
        value: int | None

    from hgraph import reflection

    assert reflection.fields(OptionalRecord) == {"value": int | None}
    assert hg.TSB[OptionalRecord].is_tsb


def test_bundle_projection_reconstructs_the_python_dataclass():
    @dataclass(frozen=True)
    class Quantity:
        amount: float
        unit: str

    @hg.graph
    def reconstruct(amount: hg.TS[float], unit: hg.TS[str]) -> hg.TS[Quantity]:
        bundle = hg.operators.combine[hg.TSB[Quantity]](amount=amount, unit=unit)
        return hg.operators.convert[hg.TS[Quantity]](bundle)

    actual = hg.run_graph(reconstruct, [1.5, 2.0], ["kg", "lb"])

    assert actual == [Quantity(1.5, "kg"), Quantity(2.0, "lb")]
    assert all(type(value) is Quantity for value in actual)


def test_dataclass_python_scalar_owns_native_schema_and_optional_field_metadata():
    from hgraph._hg_test_extension import python_dataclass_schema_info

    @dataclass(frozen=True)
    class Record:
        value: int
        note: str | None

    uses_python_object_storage, uses_hierarchical_storage, fields = python_dataclass_schema_info(
        hg._native_type(Record)
    )

    assert uses_python_object_storage
    assert not uses_hierarchical_storage
    assert fields == [("value", False), ("note", True)]


def test_explicit_schema_does_not_use_python_dataclass_schema_storage():
    from hgraph._hg_test_extension import python_dataclass_schema_info

    @hg.schema
    class Record:
        value: int

    assert python_dataclass_schema_info(hg._native_type(Record)) is None


@pytest.mark.parametrize(
    "field_annotation",
    [list[int], "UnresolvedFieldType"],
    ids=["unsupported-field", "unresolved-field"],
)
def test_dataclass_forwarding_does_not_discover_field_schema(field_annotation):
    @dataclass(frozen=True)
    class Record:
        value: field_annotation

    record = Record(object())

    @hg.graph
    def identity(value: hg.TS[Record]) -> hg.TS[Record]:
        return value

    assert hg.run_graph(identity, [record])[0] is record


def test_dataclass_getattr_uses_inherited_and_descriptor_field_schemas():
    class Computed:
        def __get__(self, instance, owner=None):
            return self if instance is None else 42.0

        def __set__(self, instance, value):
            pass

    computed = Computed()

    @dataclass(frozen=True)
    class BaseRecord:
        inherited: int

    @dataclass(frozen=True, kw_only=True)
    class Record(BaseRecord):
        derived: InitVar[float] = computed

        @property
        def label(self) -> str:
            return "record"

    record = Record(7)

    @hg.graph
    def inherited(value: hg.TS[Record]) -> hg.TS[int]:
        return hg.operators.getattr(value, "inherited")

    @hg.graph
    def derived(value: hg.TS[Record]) -> hg.TS[float]:
        return hg.operators.getattr(value, "derived")

    @hg.graph
    def label(value: hg.TS[Record]) -> hg.TS[str]:
        return hg.operators.getattr(value, "label")

    assert hg.run_graph(inherited, [record]) == [7]
    assert hg.run_graph(derived, [record]) == [42.0]
    assert hg.run_graph(label, [record]) == ["record"]


def test_optional_dataclass_getattr_invalidates_and_revalidates_with_the_field():
    @dataclass(frozen=True)
    class Record:
        value: int | None

    @hg.compute_node(valid=("record",))
    def observe(record: hg.TS[Record], field: hg.TS[int]) -> hg.TS[tuple[bool, bool, int]]:
        return record.valid, field.valid, field.value if field.valid else -1

    @hg.graph
    def inferred_output(value: hg.TS[Record]) -> hg.TS[tuple[bool, bool, int]]:
        field = hg.operators.getattr(value, "value")
        return observe(value, hg.opt(field))

    @hg.graph
    def explicit_output(value: hg.TS[Record]) -> hg.TS[tuple[bool, bool, int]]:
        field = hg.operators.getattr[int](value, "value")
        return observe(value, hg.opt(field))

    records = [Record(None), Record(3), Record(None), Record(8)]

    expected = [
        (True, False, -1),
        (True, True, 3),
        (True, False, -1),
        (True, True, 8),
    ]

    assert hg.run_graph(inferred_output, records) == expected
    assert hg.run_graph(explicit_output, records) == expected


def test_explicit_getattr_output_type_does_not_treat_non_dataclass_none_as_absence():
    class Record:
        @property
        def value(self):
            return None

    @hg.graph
    def graph(value: hg.TS[Record]) -> hg.TS[int]:
        return hg.operators.getattr[int](value, "value")

    with pytest.raises((TypeError, ValueError)):
        hg.run_graph(graph, [Record()])


def test_dataclass_required_field_returning_none_is_a_conversion_error():
    @dataclass(frozen=True)
    class Record:
        value: int

    @hg.graph
    def graph(value: hg.TS[Record]) -> hg.TS[int]:
        return hg.operators.getattr(value, "value")

    with pytest.raises((TypeError, ValueError)):
        hg.run_graph(graph, [Record(None)])


def test_bundle_field_types_must_match_the_dataclass_schema():
    @dataclass(frozen=True)
    class Quantity:
        amount: float
        unit: str

    @hg.graph
    def invalid(value: hg.TS[str]) -> hg.TSB[Quantity]:
        return hg.operators.combine[hg.TSB[Quantity]](amount=value, unit=value)

    with pytest.raises((TypeError, ValueError)):
        hg.run_graph(invalid, ["wrong field type"])


def test_inherited_dataclass_fields_are_available_in_the_bundle_projection():
    @dataclass(frozen=True)
    class Measurement:
        value: float

    @dataclass(frozen=True)
    class Quantity(Measurement):
        unit: str

    @hg.compute_node
    def read(value: hg.TSB[Quantity]) -> hg.TS[tuple[float, str]]:
        return value.value.value, value.unit.value

    @hg.graph
    def graph(value: hg.TSB[Quantity]) -> hg.TS[tuple[float, str]]:
        return read(value)

    assert hg.run_graph(graph, [{"value": 3.5, "unit": "m"}]) == [(3.5, "m")]


def test_frozen_slotted_dataclass_remains_a_python_scalar():
    @dataclass(frozen=True, slots=True)
    class Quote:
        bid: float
        ask: float

    quote = Quote(10.0, 11.0)

    @hg.graph
    def identity(value: hg.TS[Quote]) -> hg.TS[Quote]:
        return value

    actual = hg.run_graph(identity, [quote])[0]

    assert actual is quote
    with pytest.raises(FrozenInstanceError):
        actual.bid = 12.0


def test_dataclass_schema_discovery_preserves_the_dataclass_definition():
    from hgraph import reflection

    @dataclass(frozen=True)
    class Quantity:
        amount: float
        unit: str
        category: ClassVar[str] = "mass"

    original_init = Quantity.__init__
    original_fields = fields(Quantity)

    @hg.graph
    def read(value: hg.TSB[Quantity]) -> hg.TS[str]:
        return value.unit

    assert hg.run_graph(read, [{"amount": 1.0, "unit": "kg"}]) == ["kg"]
    assert Quantity.__init__ is original_init
    assert fields(Quantity) == original_fields
    assert [field.name for field in fields(Quantity)] == ["amount", "unit"]
    assert reflection.fields(Quantity) == {"amount": float, "unit": str}
    assert reflection.fields(hg.TSB[Quantity]) == {"amount": hg.TS[float], "unit": hg.TS[str]}


def test_dataclass_reflection_excludes_classvars_and_ordinary_initvars():
    from hgraph import reflection

    @dataclass
    class Model:
        value: int
        initialization_only: InitVar[str]
        category: ClassVar[str] = "example"

    assert reflection.fields(Model) == {"value": int}
    assert reflection.fields(hg.TSB[Model]) == {"value": hg.TS[int]}


def test_dataclass_reflection_includes_descriptor_initvars_without_reading_them():
    from hgraph import reflection

    class Computed:
        reads = 0

        def __get__(self, instance, owner=None):
            self.reads += 1
            if instance is None:
                return self
            return 42.0

        def __set__(self, instance, value):
            pass

    computed = Computed()

    @dataclass(kw_only=True)
    class Model:
        value: int
        ordinary: InitVar[str]
        derived: InitVar[float] = computed
        note: str

    computed.reads = 0

    assert reflection.fields(Model) == {"value": int, "derived": float, "note": str}
    assert reflection.fields(hg.TSB[Model]) == {
        "value": hg.TS[int],
        "derived": hg.TS[float],
        "note": hg.TS[str],
    }
    assert computed.reads == 0


def test_dataclass_reflection_includes_stored_fields_with_init_false():
    from hgraph import reflection

    @dataclass
    class Model:
        value: int = field(init=False, default=3)

    assert reflection.fields(Model) == {"value": int}
    assert reflection.fields(hg.TSB[Model]) == {"value": hg.TS[int]}
