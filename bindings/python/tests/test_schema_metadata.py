from datetime import date, datetime, timedelta
from enum import Enum
from typing import Generic, TypeVar
from weakref import ref

import pytest

import hgraph as hg


def test_schema_metadata_preserves_scalar_values_and_sequences_in_both_projections():
    @hg.schema(metadata={"extension.owner": "quotes", "extension.version": 3, "extension.columns": ("id", "venue")})
    class Record:
        id: int

    hg.resolve_schemas(Record)
    for schema in (Record._native_schema, Record._native_time_series_schema, hg.TSB[Record].schema_type):
        assert schema.metadata("extension.owner") == "quotes"
        assert schema.metadata("extension.version") == 3
        assert schema.metadata("extension.columns") == ("id", "venue")
        with pytest.raises(KeyError, match="missing"):
            schema.metadata("missing")


@pytest.mark.parametrize("metadata", [None, {}])
def test_omitted_or_empty_schema_metadata_preserves_declaration_and_constructor(metadata):
    class Record:
        value: int
        optional: str | None

    if metadata is None:
        declared = hg.schema(Record)
    else:
        declared = hg.schema(Record, name="tests.schema_metadata.EmptyMetadata", metadata=metadata)

    assert declared is Record
    assert Record(5).value == 5
    assert Record(5).optional is None
    assert hg.reflection.fields(Record) == {"value": int, "optional": str | None}
    with pytest.raises(KeyError):
        Record._native_schema.metadata("extension.owner")


def test_schema_metadata_owns_values_independently_of_source_dictionary_and_list():
    columns = ["id", "venue"]
    source_bytes = bytearray(b"abc")
    metadata = {"extension.columns": columns, "extension.version": 1, "extension.bytes": memoryview(source_bytes)}

    @hg.schema(metadata=metadata)
    class Record:
        id: int

    columns[:] = ["changed"]
    source_bytes[:] = b"xyz"
    metadata.clear()

    hg.resolve_schemas(Record)
    assert Record._native_schema.metadata("extension.columns") == ("id", "venue")
    assert Record._native_time_series_schema.metadata("extension.columns") == ("id", "venue")
    assert Record._native_schema.metadata("extension.version") == 1
    assert bytes(Record._native_schema.metadata("extension.bytes")) == b"abc"


def test_schema_metadata_lookup_releases_python_bytes_views():
    @hg.schema(metadata={"extension.values": [b"first", b"second"]})
    class Record:
        id: int

    hg.resolve_schemas(Record)
    values = Record._native_schema.metadata("extension.values")
    first_view = ref(values[0])
    del values

    assert first_view() is None


def test_schema_metadata_does_not_retain_a_previously_cached_python_sequence():
    from hgraph._hg_test_extension import with_cached_python_scalar

    observed = []
    declarations = []

    def declare_metadata(values):
        observed.append(ref(values[0]))

        @hg.schema(metadata={"extension.values": values})
        class Record:
            id: int

        declarations.append(Record)

    descriptor = hg.TS[tuple[bytes, ...]].scalar_type_descriptor
    with_cached_python_scalar(descriptor, (b"cached source",), declare_metadata)

    assert observed[0]() is None
    hg.resolve_schemas(declarations[0])
    assert declarations[0]._native_schema.metadata("extension.values") == (b"cached source",)


def test_schema_metadata_does_not_cache_its_source_python_string():
    class WeakString(str):
        pass

    value = WeakString("metadata scalar cache policy text")
    observed = ref(value)

    @hg.schema(metadata={"extension.value": value})
    class Record:
        id: int

    del value

    assert observed() is None
    hg.resolve_schemas(Record)
    assert Record._native_schema.metadata("extension.value") == "metadata scalar cache policy text"


def test_schema_metadata_inheritance_replaces_each_entry_and_preserves_unrelated_entries():
    @hg.schema(metadata={"extension.owner": "base", "extension.version": 1, "extension.columns": ("id",)})
    class Base:
        id: int

    @hg.schema(metadata={"extension.version": 2, "extension.columns": ("venue",)})
    class Derived(Base):
        venue: str

    @hg.schema
    class Inherited(Derived):
        value: int

    hg.resolve_schemas(Derived, Inherited)
    for declaration in (Derived, Inherited):
        for schema in (declaration._native_schema, declaration._native_time_series_schema):
            assert schema.metadata("extension.owner") == "base"
            assert schema.metadata("extension.version") == 2
            assert schema.metadata("extension.columns") == ("venue",)

    assert Base._native_schema.metadata("extension.version") == 1
    assert Base._native_schema.metadata("extension.columns") == ("id",)


ITEM = TypeVar("ITEM")


def test_generic_schema_specialization_preserves_inherited_metadata_and_projections():
    @hg.schema(metadata={"extension.owner": "base", "extension.version": 1})
    class Base(Generic[ITEM]):
        value: ITEM

    @hg.schema(metadata={"extension.version": 2, "extension.columns": ("id",)})
    class Record(Base[ITEM], Generic[ITEM]):
        id: int

    specialized = Record[str]
    hg.resolve_schemas(Record, specialized)
    assert specialized is Record[str]
    for declaration in (Record, specialized):
        for schema in (declaration._native_schema, declaration._native_time_series_schema):
            assert schema.metadata("extension.owner") == "base"
            assert schema.metadata("extension.version") == 2
            assert schema.metadata("extension.columns") == ("id",)

    @hg.graph
    def identity(value: hg.TSB[Record[ITEM]]) -> hg.TSB[Record[ITEM]]:
        return value

    @hg.graph
    def concrete(value: hg.TSB[specialized]) -> hg.TSB[specialized]:
        return identity(value)

    assert hg.run_graph(concrete, [{"value": "a", "id": 1}]) == [{"value": "a", "id": 1}]
    output_schema = hg.reflection.parsed_signature(identity[hg.TSB[specialized]]).output_type.schema_type
    assert output_schema.metadata("extension.version") == 2


def test_recursive_schema_registration_preserves_metadata():
    @hg.schema(metadata={"extension.owner": "recursive", "extension.columns": ["value"]})
    class Record:
        value: int
        child: "Record | None"

    hg.resolve_schemas(Record)
    for schema in (Record._native_schema, Record._native_time_series_schema):
        assert schema.metadata("extension.owner") == "recursive"
        assert schema.metadata("extension.columns") == ("value",)
    assert Record(1).child is None


class Status(Enum):
    READY = 1
    DONE = 2


@pytest.mark.parametrize(
    "value",
    [True, 3, 2.5, "text", b"bytes", date(2026, 1, 2), datetime(2026, 1, 2, 3, 4), timedelta(seconds=3), Status.READY],
)
def test_schema_metadata_supports_existing_primitive_and_enum_scalar_conversions(value):
    @hg.schema(
        name=f"tests.schema_metadata.PrimitiveMetadata.{type(value).__name__}",
        metadata={"extension.value": value, "extension.values": [value, value]},
    )
    class Record:
        id: int

    hg.resolve_schemas(Record)
    assert Record._native_schema.metadata("extension.value") == value
    assert Record._native_schema.metadata("extension.values") == (value, value)


@pytest.mark.parametrize("metadata", [[], "metadata", {1: "value"}])
def test_schema_metadata_rejects_invalid_dictionary_or_name(metadata):
    with pytest.raises(TypeError, match="schema metadata"):

        @hg.schema(metadata=metadata)
        class Record:
            id: int


@pytest.mark.parametrize("value", [None, {}, set(), object(), ((),), [[1]], (1, "two"), (1, True), [1] * 20 + ["x"]])
def test_schema_metadata_rejects_unsupported_or_heterogeneous_values(value):
    with pytest.raises(TypeError, match="schema metadata"):

        @hg.schema(metadata={"extension.value": value})
        class Record:
            id: int


@pytest.mark.parametrize("value", [(), []])
def test_schema_metadata_rejects_empty_sequences_without_an_item_type(value):
    with pytest.raises(TypeError, match="nonempty"):

        @hg.schema(metadata={"extension.value": value})
        class Record:
            id: int


@pytest.mark.parametrize("value", [float("nan"), [float("nan")]])
def test_schema_metadata_rejects_values_without_reflexive_equality(value):
    with pytest.raises(ValueError, match="compare equal to themselves"):

        @hg.schema(metadata={"extension.value": value})
        class Record:
            id: int
