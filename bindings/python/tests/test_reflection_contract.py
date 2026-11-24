from dataclasses import dataclass
from typing import Annotated, TypeVar

import hgraph as hg
import pytest


def test_scalar_and_bundle_fields_report_python_and_time_series_types():
    from hgraph import reflection

    @dataclass(frozen=True)
    class Quantity:
        amount: float
        unit: str

    assert reflection.fields(Quantity) == {"amount": float, "unit": str}
    assert reflection.fields(hg.TSB[Quantity]) == {
        "amount": hg.TS[float],
        "unit": hg.TS[str],
    }


def test_named_native_schema_fields_preserve_optional_metadata():
    from hgraph import reflection

    @hg.schema(name="tests.reflection.OptionalRecord")
    class Record:
        value: int
        note: int | None

    assert reflection.fields(Record) == {"value": int, "note": int | None}
    assert reflection.fields(hg.TS[Record]) == {"value": hg.TS[int], "note": hg.TS[int]}


def test_explicit_native_schema_takes_precedence_for_dataclass_reflection():
    from dataclasses import dataclass

    from hgraph import reflection

    @hg.schema
    @dataclass(frozen=True)
    class Record:
        value: int
        note: int | None

    assert reflection.fields(Record) == {"value": int, "note": int | None}
    assert reflection.fields(hg.TS[Record]) == {"value": hg.TS[int], "note": hg.TS[int]}


def test_scalar_type_reports_a_python_dataclass_payload():
    from hgraph import reflection

    @dataclass(frozen=True)
    class Quantity:
        amount: float

    assert reflection.scalar_type(hg.TS[Quantity]) is Quantity


def test_dictionary_reflection_preserves_reference_values():
    from hgraph import reflection

    value_type = hg.TS[int]
    reference_type = hg.REF[value_type]
    values = hg.TSD[str, value_type]
    references = hg.TSD[str, reference_type]

    assert reflection.key_type(values) is str
    assert reflection.value_type(values) == value_type
    assert reflection.value_type(references) == reference_type
    assert reflection.dereference(reference_type) == value_type
    assert reflection.dereference(value_type) == value_type


def test_fixed_list_reflection_reports_its_element_type_and_size():
    from hgraph import reflection

    items = hg.TSL[hg.TS[int], 3]

    assert reflection.element_type(items) == hg.TS[int]
    assert reflection.size(items) == 3
    with pytest.raises(TypeError):
        reflection.size(hg.TSL[hg.TS[int]])


def test_schema_type_reflection_preserves_schema_fields():
    from hgraph import reflection

    @hg.schema
    class Record:
        value: hg.TS[int]

    schema = reflection.schema_type(hg.TSB[Record])

    assert schema == Record._native_schema
    assert reflection.fields(schema) == {"value": hg.TS[int]}


def test_resolved_type_returns_a_comparable_time_series_type():
    from hgraph import reflection

    assert reflection.resolved_type(hg.TS[int]) == hg.TS[int]


def test_resolved_type_accepts_a_live_wiring_point():
    from hgraph import reflection

    @hg.graph
    def identity(value: hg.TS[int]) -> hg.TS[int]:
        assert reflection.resolved_type(value) == hg.TS[int]
        return value

    assert hg.run_graph(identity, [1, 2]) == [1, 2]


def test_parsed_signature_exposes_native_generic_types_and_specialization():
    from hgraph import reflection

    VALUE = TypeVar("VALUE")

    @hg.graph
    def identity(value: hg.TS[VALUE]) -> hg.TS[VALUE]:
        return value

    generic = reflection.parsed_signature(identity)
    assert reflection.scalar_type(generic.input_types["value"]) is VALUE
    assert reflection.scalar_type(generic.output_type) is VALUE
    assert not generic.input_types["value"].is_resolved
    with pytest.raises(TypeError):
        reflection.resolved_type(generic.input_types["value"])
    with pytest.raises(TypeError):
        generic.input_types["extra"] = hg.TS[int]

    specialized = reflection.parsed_signature(identity[hg.TS[int]])
    assert specialized.input_types["value"] == hg.TS[int]
    assert specialized.output_type == hg.TS[int]


def test_parsed_signature_keeps_nested_reference_and_type_variables():
    from hgraph import reflection

    VALUE = TypeVar("VALUE")
    KEY = TypeVar("KEY")

    @hg.graph
    def inspect(value: hg.TSD[KEY, hg.REF[hg.TS[VALUE]]]) -> hg.TS[VALUE]:
        return hg.operators.const_(0)

    parsed = reflection.parsed_signature(inspect)
    values = parsed.input_types["value"]
    assert reflection.key_type(values) is KEY
    reference = reflection.value_type(values)
    assert reflection.is_reference(reference)
    assert reflection.scalar_type(reflection.dereference(reference)) is VALUE


def test_parsed_signature_preserves_optional_context_and_valid_item_metadata():
    from hgraph import reflection

    @hg.graph
    def graph(
        optional: int | None,
        values: Annotated[hg.TSD[str, hg.TS[int]], hg.valid_items],
        context: hg.CONTEXT[hg.TS[int]] = None,
    ) -> hg.TS[int]:
        return hg.operators.const_(0)

    parsed = reflection.parsed_signature(graph)

    assert parsed.input_types["optional"].accepts_absent_scalar
    assert parsed.input_types["values"].valid_items
    assert parsed.input_types["context"].context


def test_time_series_predicates_distinguish_values_references_and_collections():
    from hgraph import reflection

    @hg.schema
    class Pair:
        value: hg.TS[int]

    assert reflection.is_ts(hg.TS[int])
    assert not reflection.is_ts(hg.TSS[int])
    assert not reflection.is_ts(hg.TSD[str, hg.TS[int]])
    assert not reflection.is_ts(hg.REF[hg.TS[int]])
    assert reflection.is_tsd(hg.TSD[str, hg.TS[int]])
    assert reflection.is_tsl(hg.TSL[hg.TS[int], 2])
    assert reflection.is_tss(hg.TSS[int])
    assert reflection.is_bundle(hg.TSB[Pair])
    assert reflection.is_reference(hg.REF[hg.TS[int]])
    assert not reflection.is_reference(hg.TS[int])


def test_reflection_rejects_a_type_from_the_wrong_category():
    from hgraph import reflection

    with pytest.raises(TypeError):
        reflection.value_type(hg.TS[int])


def test_operator_overload_reflection_returns_registered_implementations():
    from hgraph import reflection

    VALUE = TypeVar("VALUE")

    @hg.operator(type_params=(VALUE,))
    def classify(value: hg.TS[VALUE]) -> hg.TS[str]: ...

    @classify.overload
    @hg.compute_node
    def integer(value: hg.TS[int]) -> hg.TS[str]:
        return "integer"

    @classify.overload
    @hg.compute_node
    def text(value: hg.TS[str]) -> hg.TS[str]:
        return "text"

    assert reflection.operator_overloads(classify) == (integer, text)
