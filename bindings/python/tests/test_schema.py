import gc
import weakref
from dataclasses import FrozenInstanceError, dataclass
from datetime import datetime, timedelta
from typing import Generic, Optional, TypeVar

import pytest

import hgraph as hg


@hg.schema
class _MutualLeft:
    value: int
    right: Optional["_MutualRight"]


@hg.schema
class _MutualRight:
    label: str
    left: Optional["_MutualLeft"]


def test_schema_constructor_validates_optional_before_required_before_assignment():
    assignments = []

    @hg.schema
    class Entry:
        optional: Optional[int]
        required: str

        def __setattr__(self, name, value):
            assignments.append((name, value))
            object.__setattr__(self, name, value)

    positional = Entry(3, "first")
    assert (positional.optional, positional.required) == (3, "first")
    assert assignments == [("optional", 3), ("required", "first")]

    assignments.clear()
    keyword = Entry(required="second")
    assert (keyword.optional, keyword.required) == (None, "second")
    assert assignments == [("optional", None), ("required", "second")]

    assignments.clear()
    target = object.__new__(Entry)
    with pytest.raises(TypeError, match="missing required schema field 'required'"):
        Entry.__init__(target, optional=4)
    assert assignments == []

    with pytest.raises(TypeError):
        Entry(1, "two", "three")
    with pytest.raises(TypeError):
        Entry(unknown=1)
    with pytest.raises(TypeError):
        Entry(1, optional=2, required="third")


def test_schema_constructor_supports_non_parameter_field_names():
    field_names = ("not-an-identifier", "class", "K", "K", "__debug__")
    annotations = dict.fromkeys(field_names, int)
    Entry = hg.schema(type("Entry", (), {"__annotations__": annotations}))

    entry = Entry(**dict(zip(field_names, range(1, len(field_names) + 1))))

    assert getattr(entry, "not-an-identifier") == 1
    assert getattr(entry, "class") == 2
    assert getattr(entry, "K") == 3
    assert getattr(entry, "K") == 4
    assert getattr(entry, "__debug__") == 5


def test_schema_constructor_handles_empty_schema_and_type_error_field():
    @hg.schema
    class Empty:
        pass

    @hg.schema
    class Entry:
        optional: Optional[int]
        TypeError: int

    assert isinstance(Empty(), Empty)
    with pytest.raises(TypeError, match="missing required schema field 'TypeError'"):
        Entry()
    assert Entry(TypeError=3).TypeError == 3


def test_generic_schema_bundle_and_tsb_use_the_same_cached_specialization():
    @hg.schema
    class Box[VALUE]:
        value: VALUE
        entries: tuple[VALUE, ...]

    box_type = Box[int]
    assert box_type is Box[int]
    assert box_type is Box[hg._native_type(int)]
    assert box_type.__qualname__ == f"{Box.__qualname__}<i64>"
    assert box_type._native_schema.qualified_name == f"{Box.__module__}.{Box.__qualname__}<i64>"

    box = box_type(value=3, entries=(5, 7))

    @hg.source_node
    def scalar_source() -> hg.TS[hg.Bundle[Box[int]]]:
        return box

    @hg.compute_node
    def read_scalar(value: hg.TS[hg.Bundle[Box[int]]]) -> hg.TS[int]:
        observed = value.value
        assert type(observed) is box_type
        return observed.value + sum(observed.entries)

    @hg.graph
    def scalar_graph() -> hg.TS[int]:
        return read_scalar(scalar_source())

    assert hg.run_graph(scalar_graph) == [15]

    @hg.compute_node
    def make_bundle(value: hg.TS[int]) -> hg.TSB[Box[int]]:
        return {"value": value.value, "entries": (value.value + 1,)}

    @hg.compute_node
    def read_bundle(value: hg.TSB[Box[int]]) -> hg.TS[int]:
        return value.value.value + value.entries.value[0]

    @hg.graph
    def bundle_graph(value: hg.TS[int]) -> hg.TS[int]:
        return read_bundle(make_bundle(value))

    assert hg.run_graph(bundle_graph, [4]) == [9]

    VALUE = TypeVar("VALUE")

    @hg.graph
    def generic_identity(value: hg.TSB[Box[VALUE]]) -> hg.TSB[Box[VALUE]]:
        return value

    @hg.graph
    def inferred_graph(value: hg.TS[int]) -> hg.TS[int]:
        return read_bundle(generic_identity(make_bundle(value)))

    assert hg.run_graph(inferred_graph, [6]) == [13]


def test_generic_schema_collection_field_matches_across_type_variables():
    VALUE = TypeVar("VALUE")
    ITEM = TypeVar("ITEM")

    @hg.schema
    class Request[PAYLOAD]:
        items: tuple[PAYLOAD, ...]

    @hg.graph
    def request(value: hg.TS[hg.Bundle[Request[VALUE]]]) -> hg.TS[hg.Bundle[Request[VALUE]]]:
        return value

    @hg.graph
    def caller(value: hg.TS[hg.Bundle[Request[ITEM]]]) -> hg.TS[hg.Bundle[Request[ITEM]]]:
        return request(value)

    @hg.compute_node
    def count(value: hg.TS[hg.Bundle[Request[int]]]) -> hg.TS[int]:
        return len(value.value.items)

    @hg.source_node
    def source() -> hg.TS[hg.Bundle[Request[int]]]:
        return Request[int](items=(2, 5, 8))

    @hg.graph
    def graph() -> hg.TS[int]:
        return count(caller(source()))

    assert hg.run_graph(graph) == [3]


def test_generic_schema_supports_typing_generic_and_nested_parameterized_bases():
    LEGACY_VALUE = TypeVar("VALUE")

    @hg.schema
    class LegacyBox(Generic[LEGACY_VALUE]):
        value: LEGACY_VALUE

    assert LegacyBox[int] is LegacyBox[int]
    assert LegacyBox[int]._native_schema.qualified_name.endswith("LegacyBox<i64>")

    @hg.schema
    class Pair[VALUE]:
        first: VALUE
        second: VALUE

    @hg.schema
    class Base[VALUE]:
        value: VALUE

    @hg.schema
    class Derived[VALUE](Base[VALUE]):
        pair: Pair[VALUE]
        samples: tuple[VALUE, ...]

    derived_type = Derived[int]
    assert derived_type is Derived[int]
    assert derived_type._native_schema.qualified_name.endswith("Derived<i64>")

    value = derived_type(value=4, pair=Pair[int](first=2, second=3), samples=(5, 6))

    @hg.source_node
    def source() -> hg.TS[hg.Bundle[Derived[int]]]:
        return value

    @hg.compute_node
    def read(value: hg.TS[hg.Bundle[Derived[int]]]) -> hg.TS[int]:
        observed = value.value
        assert type(observed) is derived_type
        assert type(observed.pair) is Pair[int]
        return observed.value + observed.pair.first + observed.pair.second + sum(observed.samples)

    @hg.graph
    def graph() -> hg.TS[int]:
        return read(source())

    assert hg.run_graph(graph) == [20]


def test_generic_schema_rejects_missing_or_invalid_arguments():
    @hg.schema
    class Bounded[VALUE: int]:
        value: VALUE

    with pytest.raises(TypeError, match="requires 1 schema type arguments"):
        Bounded[()]

    with pytest.raises(TypeError, match="incompatible with its declared constraints"):
        Bounded[str]

    with pytest.raises(TypeError, match="requires concrete type arguments"):
        hg.TSB[Bounded]

    with pytest.raises(TypeError, match="requires concrete type arguments"):

        @hg.compute_node
        def invalid(value: hg.TS[Bounded]) -> hg.TS[int]:
            return 1


def test_native_generic_tsb_schema_uses_python_generic_specializations_without_scalar_support():
    from hgraph._hg_test_extension import export_native_generic_tsb_schema, native_generic_tsb_consumer

    PAYLOAD = TypeVar("PAYLOAD")

    class NativePayload(Generic[PAYLOAD]):
        pass

    export_native_generic_tsb_schema(NativePayload)

    native_payload_generic_type = NativePayload[PAYLOAD]
    assert native_payload_generic_type is NativePayload[PAYLOAD]

    native_payload_type = NativePayload[int]
    assert native_payload_type is NativePayload[int]
    assert native_payload_type._native_time_series_schema.qualified_name.endswith("<i64>")
    assert "_native_schema" not in native_payload_type.__dict__
    assert "_native_bundle_type" not in native_payload_type.__dict__

    with pytest.raises(TypeError, match="requires 1 schema type arguments"):
        NativePayload[()]
    with pytest.raises(TypeError, match=r"Bundle\[\.\.\.\] requires a schema class"):
        hg.Bundle[native_payload_type]
    with pytest.raises(TypeError, match="TSB-only schema cannot be used as a scalar type"):
        hg._native_type(native_payload_type)

    @hg.compute_node
    def make(value: hg.TS[int]) -> hg.TSB[NativePayload[int]]:
        return {"payload": value.value, "value": value.value}

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[int]:
        return native_generic_tsb_consumer(make(value))

    assert hg.run_graph(graph, [17]) == [17]


def test_generic_python_class_is_lazily_materialized_from_a_resolved_schema():
    from hgraph._hg_test_extension import materialize_python_schema

    @hg.schema
    class Request[PAYLOAD]:
        payload: PAYLOAD

    hg.resolve_schemas(Request)
    inferred = materialize_python_schema(Request._native_schema, [hg._native_type(int)])
    assert inferred.__qualname__ == f"{Request.__qualname__}<i64>"
    assert inferred is Request[int]
    assert inferred._native_schema == Request[int]._native_schema


def test_generic_schema_identity_tracks_unused_and_same_named_type_variables():
    FIRST = TypeVar("VALUE")
    SECOND = TypeVar("VALUE")

    @hg.schema
    class Unused[UNUSED]:
        value: int

    @hg.schema
    class First(Generic[FIRST]):
        value: FIRST

    @hg.schema
    class Second(Generic[SECOND]):
        value: SECOND

    @hg.schema
    class Pair(Generic[FIRST, SECOND]):
        first: FIRST
        second: SECOND

    assert Unused[int] is not Unused[str]
    assert First[int] is not Second[int]
    assert First[int]._native_schema != Second[int]._native_schema

    pair_type = Pair[int, str]
    pair = pair_type(first=3, second="right")

    @hg.source_node
    def source() -> hg.TS[hg.Bundle[Pair[int, str]]]:
        return pair

    @hg.compute_node
    def read(value: hg.TS[hg.Bundle[Pair[int, str]]]) -> hg.TS[str]:
        observed = value.value
        assert type(observed) is pair_type
        return f"{observed.first}:{observed.second}"

    @hg.graph
    def graph() -> hg.TS[str]:
        return read(source())

    assert hg.run_graph(graph) == ["3:right"]


def test_bundle_construction_and_python_class_round_trip():
    @hg.schema
    class Quote:
        bid: float
        ask: Optional[float]

    quote = Quote(2.0, ask=3.0)
    missing_ask = Quote(4.0)

    @hg.source_node
    def source() -> hg.TS[hg.Bundle[Quote]]:
        return quote

    @hg.compute_node
    def read(value: hg.TS[hg.Bundle[Quote]]) -> hg.TS[float]:
        observed = value.value
        assert type(observed) is Quote
        return observed.bid + (observed.ask or 0.0)

    @hg.graph
    def graph() -> hg.TS[float]:
        return read(source())

    assert hg.run_graph(graph) == [5.0]
    assert missing_ask.ask is None


def test_bundle_covariance_retains_the_actual_derived_python_class():
    @hg.schema
    class BaseQuote:
        bid: float

    @hg.schema
    class Quote(BaseQuote):
        ask: int

    @hg.source_node
    def source() -> hg.TS[hg.Bundle[Quote]]:
        return Quote(1.5, ask=2)

    @hg.compute_node
    def read(value: hg.TS[hg.Bundle[BaseQuote]]) -> hg.TS[int]:
        observed = value.value
        assert type(observed) is Quote
        return int(observed.bid) + observed.ask

    @hg.graph
    def graph() -> hg.TS[int]:
        return read(source())

    assert hg.run_graph(graph) == [3]


def test_tsb_projects_scalar_fields_and_preserves_explicit_time_series_fields():
    @hg.schema
    class Pair:
        value: int
        text: hg.TS[str]

    @hg.compute_node
    def make(value: hg.TS[int], text: hg.TS[str]) -> hg.TSB[Pair]:
        return {"value": value.value, "text": text.value}

    @hg.compute_node
    def read(value: hg.TSB[Pair]) -> hg.TS[int]:
        return value.value.value + len(value.text.value)

    @hg.graph
    def graph(value: hg.TS[int], text: hg.TS[str]) -> hg.TS[int]:
        return read(make(value, text))

    assert hg.run_graph(graph, [2], ["abc"]) == [5]


def test_bundle_rejects_time_series_schema_fields():
    @hg.schema
    class Mixed:
        value: int
        text: hg.TS[str]

    with pytest.raises(TypeError, match="scalar Bundle schema"):
        hg._native_type(Mixed)


def test_optional_recursive_schema_field_round_trips():
    @hg.schema
    class Node:
        value: int
        child: Optional["Node"]

    node = Node(1, child=Node(2))
    qualified_name = f"{Node.__module__}.{Node.__qualname__}"
    assert Node._native_schema.qualified_name == qualified_name
    assert Node._native_time_series_schema.qualified_name == qualified_name

    @hg.source_node
    def source() -> hg.TS[hg.Bundle[Node]]:
        return node

    @hg.compute_node
    def read(value: hg.TS[hg.Bundle[Node]]) -> hg.TS[int]:
        observed = value.value
        assert type(observed) is Node
        assert type(observed.child) is Node
        return observed.value + observed.child.value

    @hg.graph
    def graph() -> hg.TS[int]:
        return read(source())

    assert hg.run_graph(graph) == [3]


def test_recursive_schema_projects_and_wires_as_tsb():
    @hg.schema
    class Node:
        value: int
        child: Optional["Node"]

    child = Node(2)

    @hg.compute_node
    def make(trigger: hg.TS[int]) -> hg.TSB[Node]:
        return {"value": trigger.value, "child": child}

    @hg.compute_node
    def read(value: hg.TSB[Node]) -> hg.TS[int]:
        observed = value.child.value
        assert type(observed) is Node
        return value.value.value + observed.value

    @hg.graph
    def graph(trigger: hg.TS[int]) -> hg.TS[int]:
        return read(make(trigger))

    assert hg.run_graph(graph, [1]) == [3]


def test_required_recursive_schema_field_is_rejected():
    @hg.schema
    class Node:
        child: "Node"

    with pytest.raises(ValueError, match="recursive cycle"):
        hg.resolve_schemas(Node)

    @hg.schema
    class Node:
        value: int
        child: Optional["Node"]

    @hg.source_node
    def source() -> hg.TS[hg.Bundle[Node]]:
        return Node(1)

    @hg.compute_node
    def read(value: hg.TS[hg.Bundle[Node]]) -> hg.TS[int]:
        observed = value.value
        assert type(observed) is Node
        assert observed.child is None
        return observed.value

    @hg.graph
    def graph() -> hg.TS[int]:
        return read(source())

    assert hg.run_graph(graph) == [1]


@pytest.mark.parametrize("projection", ("Bundle", "TSB"))
def test_recursive_schema_projection_field_requires_direct_schema_reference(projection):
    schema_class = type(
        "Node",
        (),
        {"__module__": __name__, "__annotations__": {"child": f"hg.{projection}[Node]"}},
    )
    node = hg.schema(schema_class)

    with pytest.raises(TypeError, match="recursive schema fields must reference the schema class directly"):
        hg.resolve_schemas(node, namespace={"Node": node, "hg": hg})


def test_mutually_recursive_optional_schemas_resolve_from_module_names():
    left = _MutualLeft(value=3, right=_MutualRight(label="right", left=None))

    @hg.source_node
    def source() -> hg.TS[hg.Bundle[_MutualLeft]]:
        return left

    @hg.compute_node
    def read(value: hg.TS[hg.Bundle[_MutualLeft]]) -> hg.TS[str]:
        observed = value.value
        assert type(observed.right) is _MutualRight
        assert observed.right.left is None
        return observed.right.label

    @hg.graph
    def graph() -> hg.TS[str]:
        return read(source())

    assert hg.run_graph(graph) == ["right"]
    native_schema = _MutualLeft._native_schema
    assert native_schema.qualified_name == _MutualLeft._native_time_series_schema.qualified_name
    assert hg._native_type(_MutualLeft) is _MutualLeft._native_bundle_type
    assert _MutualLeft._native_schema is native_schema


def test_recursive_tuple_schema_converts_nested_values_and_lifts_to_tsb():
    @hg.schema
    class Tree:
        value: int
        children: tuple["Tree", ...]

    hg.resolve_schemas(Tree, namespace=locals())

    @hg.compute_node
    def make(trigger: hg.TS[int]) -> hg.TSB[Tree]:
        child = Tree(value=trigger.value + 1, children=())
        return {"value": trigger.value, "children": (child,)}

    @hg.compute_node
    def read(value: hg.TSB[Tree]) -> hg.TS[int]:
        child = value.children.value[0]
        assert type(child) is Tree
        return value.value.value + child.value

    @hg.graph
    def graph(trigger: hg.TS[int]) -> hg.TS[int]:
        return read(make(trigger))

    assert hg.run_graph(graph, [2]) == [5]
    assert hg.run_graph(graph, [6]) == [13]


def test_recursive_dict_schema_converts_native_values():
    @hg.schema
    class Directory:
        entries: dict[str, "Directory"]

    hg.resolve_schemas(Directory, namespace=locals())

    @hg.compute_node
    def make(trigger: hg.TS[int]) -> hg.TSB[Directory]:
        return {"entries": {"child": Directory(entries={}), "leaf": Directory(entries={})}}

    @hg.compute_node
    def read(value: hg.TSB[Directory]) -> hg.TS[int]:
        entries = value.entries.value
        assert set(entries) == {"child", "leaf"}
        assert all(type(child) is Directory for child in entries.values())
        return len(entries)

    @hg.graph
    def graph(trigger: hg.TS[int]) -> hg.TS[int]:
        return read(make(trigger))

    assert hg.run_graph(graph, [1]) == [2]


def test_mutually_recursive_schema_accepts_a_mixed_required_optional_cycle():
    @hg.schema
    class Required:
        child: "OptionalChild"

    @hg.schema
    class OptionalChild:
        parent: Optional["Required"]

    hg.resolve_schemas(Required, OptionalChild, namespace=locals())
    value = Required(OptionalChild(None))

    @hg.source_node
    def source() -> hg.TS[hg.Bundle[Required]]:
        return value

    @hg.compute_node
    def read(value: hg.TS[hg.Bundle[Required]]) -> hg.TS[bool]:
        return value.value.child.parent is None

    @hg.graph
    def graph() -> hg.TS[bool]:
        return read(source())

    assert hg.run_graph(graph) == [True]


def test_required_fixed_tuple_recursive_schema_is_rejected():
    @hg.schema
    class Fixed:
        child: tuple["Fixed"]

    with pytest.raises(ValueError, match="recursive cycle"):
        hg.resolve_schemas(Fixed)


def test_schema_resolution_failure_does_not_publish_partial_class_state_and_can_retry():
    @hg.schema
    class Retry:
        value: "MissingType"

    with pytest.raises(TypeError, match="annotations must resolve"):
        hg.resolve_schemas(Retry)

    assert "_native_schema" not in Retry.__dict__
    assert "_native_time_series_schema" not in Retry.__dict__

    hg.resolve_schemas(Retry, namespace={"MissingType": int})

    assert hg._native_type(Retry).is_resolved
    assert Retry._native_schema is not None


def test_failed_native_schema_group_can_retry_while_exception_traceback_is_retained():
    @hg.schema
    class Retry:
        value: "RetryField"

    with pytest.raises(TypeError, match="mutable") as failure:
        hg.resolve_schemas(Retry, namespace={"RetryField": list[int]})

    assert failure.value.__traceback__ is not None
    hg.resolve_schemas(Retry, namespace={"RetryField": int})

    assert hg._native_type(Retry).is_resolved


def test_schema_inherited_optional_fields_keep_constructor_defaults():
    @hg.schema
    class Base:
        value: Optional[int]

    @hg.schema
    class Derived(Base):
        label: str

    value = Derived(label="derived")

    assert value.value is None
    assert value.label == "derived"


def test_schema_reservation_orders_bases_before_field_dependencies():
    @hg.schema
    class Base:
        children: tuple["Derived", ...]

    @hg.schema
    class Derived(Base):
        value: int

    hg.resolve_schemas(Base, Derived, namespace=locals())

    child = Derived(children=(), value=3)
    value = Base(children=(child,))

    assert type(value.children[0]) is Derived
    assert hg._native_type(Derived).is_resolved


def test_tsb_dataclass_annotation_still_uses_dataclass_schema_metadata():
    @dataclass
    class Record:
        value: int

    time_series_type = hg.TSB[Record]

    assert time_series_type.is_time_series


def test_schema_tsb_fields_still_project_and_mark_scalar_projection_unavailable():
    @hg.schema
    class Child:
        value: int

    @hg.schema
    class Parent:
        child: hg.TSB[Child]

    time_series_type = hg.TSB[Parent]

    assert time_series_type.is_time_series
    with pytest.raises(TypeError, match="scalar Bundle schema"):
        hg.Bundle[Parent]


def test_recursive_generic_schema_resolves():
    @hg.schema
    class GenericNode[T]:
        child: Optional["GenericNode[T]"]

    node_type = GenericNode[int]

    assert GenericNode[int] is node_type
    assert node_type._native_schema.is_resolved


def test_native_schema_conversion_skips_custom_construction_and_uses_setattr():
    from hgraph import operators as op

    assignments = []

    @hg.schema
    class Entry:
        value: int

        def __new__(cls, *args, **kwargs):
            raise AssertionError("schema read-back called the custom __new__")

        def __init__(self, value: int):
            raise AssertionError("schema read-back called the custom __init__")

        def __setattr__(self, name, value):
            if name == "value":
                assignments.append(name)
            object.__setattr__(self, name, value)

    @hg.compute_node
    def read(value: hg.TS[hg.Bundle[Entry]]) -> hg.TS[int]:
        return value.value.value

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[int]:
        fields = op.combine[hg.TSB[Entry]](value=value * 10)
        return read(op.convert[hg.TS[hg.Bundle[Entry]]](fields))

    result = hg.run_graph(graph, [3])

    assert result == [30]
    assert assignments == ["value"]


def test_nested_schema_conversion_reuses_the_same_python_instance():
    field_reads = []

    @hg.schema
    class Entry:
        value: int

        def __getattribute__(self, name):
            if name == "value":
                field_reads.append(name)
            return object.__getattribute__(self, name)

    @hg.schema
    class Pair:
        first: Entry
        second: Entry

    entry = Entry(3)
    pair = Pair(entry, entry)

    @hg.compute_node
    def source(value: hg.TS[int]) -> hg.TS[hg.Bundle[Pair]]:
        return pair

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[hg.Bundle[Pair]]:
        return source(value)

    result = hg.run_graph(graph, [1, 2, 3])

    assert len(result) == 3
    assert all(observed is pair for observed in result)
    assert field_reads == ["value"]


def test_schema_identity_cache_keeps_derived_runtime_and_rejects_incompatible_values():
    @hg.schema
    class Base:
        base: int

    @hg.schema
    class Derived(Base):
        extra: int

    @hg.schema
    class Other:
        value: int

    value = Derived(base=3, extra=4)

    @hg.graph
    def identity(value: hg.TS[hg.Bundle[Base]]) -> hg.TS[hg.Bundle[Base]]:
        return value

    with pytest.raises(TypeError, match="not compatible with the annotated bundle type"):
        hg.run_graph(identity, [Other(5)])

    result = hg.run_graph(identity, [value])

    assert type(result[0]) is Derived
    assert result[0] is value


def test_native_schema_conversion_reconstructs_frozen_dataclasses():
    from hgraph import operators as op

    @hg.schema
    @dataclass(frozen=True)
    class Entry:
        value: int

    assert hg.TSB[Entry].is_time_series

    @hg.compute_node
    def read(value: hg.TS[hg.Bundle[Entry]]) -> hg.TS[int]:
        observed = value.value
        assert observed is value.value
        with pytest.raises(FrozenInstanceError):
            observed.value = 4
        return observed.value

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[int]:
        fields = op.combine[hg.TSB[Entry]](value=value)
        return read(op.convert[hg.TS[hg.Bundle[Entry]]](fields))

    result = hg.run_graph(graph, [3])

    assert result == [3]


def test_schema_identity_cache_releases_python_objects_with_native_storage():
    from hgraph._hg_test_extension import copy_release_python_scalar_without_gil

    @hg.schema
    class Entry:
        value: int

    value = Entry(3)
    value_reference = weakref.ref(value)

    assert copy_release_python_scalar_without_gil(value)
    del value
    gc.collect()

    assert value_reference() is None


def test_python_schema_cache_returns_the_original_without_calling_setters():
    writes = []

    @hg.schema
    class Entry:
        value: int

        def __setattr__(self, name, value):
            if name == "value":
                writes.append(name)
            object.__setattr__(self, name, value)

    entry = Entry(3)

    @hg.source_node
    def source() -> hg.TS[hg.Bundle[Entry]]:
        return entry

    @hg.compute_node
    def read(value: hg.TS[hg.Bundle[Entry]]) -> hg.TS[hg.Bundle[Entry]]:
        return value.value

    @hg.graph
    def graph() -> hg.TS[hg.Bundle[Entry]]:
        return read(source())

    result = hg.run_graph(graph)
    assert result[0] is entry
    writes.clear()

    result = hg.run_graph(graph)
    assert result[0] is entry
    assert writes == []


def test_python_schema_conversion_rejects_invalid_fields_on_cache_miss():
    @hg.schema
    class Entry:
        value: int

    def graph_for(entry):
        @hg.source_node
        def source() -> hg.TS[hg.Bundle[Entry]]:
            return entry

        @hg.compute_node
        def read(value: hg.TS[hg.Bundle[Entry]]) -> hg.TS[int]:
            return value.value.value

        @hg.graph
        def graph() -> hg.TS[int]:
            return read(source())

        return graph

    with pytest.raises(TypeError, match="required schema field 'value' cannot be None"):
        hg.run_graph(graph_for(Entry(None)))

    with pytest.raises(TypeError, match="expected an integer for hgraph.i64"):
        hg.run_graph(graph_for(Entry(object())))


def test_python_schema_primitive_fields_are_constructed_in_native_storage():
    from hgraph._hg_test_extension import read_python_schema_fields

    @hg.schema
    class Entry:
        enabled: bool
        count: int
        ratio: float
        instant: datetime
        elapsed: timedelta
        name: hg.symbol
        optional: Optional[int]

    entry = Entry(
        enabled=True,
        count=42,
        ratio=2.5,
        instant=datetime(2026, 11, 12, 8, 30, 15, 123456),
        elapsed=timedelta(days=2, seconds=3, microseconds=4),
        name=hg.symbol("native"),
        optional=None,
    )

    assert read_python_schema_fields(entry) == {
        "enabled": True,
        "count": 42,
        "ratio": 2.5,
        "instant": entry.instant,
        "elapsed": entry.elapsed,
        "name": entry.name,
        "optional": None,
    }


def test_python_schema_conversion_cleans_up_after_field_conversion_failure():
    class Payload:
        pass

    @hg.schema
    class Entry:
        payload: Payload
        count: int

    def graph_for(entry):
        @hg.source_node
        def source() -> hg.TS[hg.Bundle[Entry]]:
            return entry

        @hg.compute_node
        def read(value: hg.TS[hg.Bundle[Entry]]) -> hg.TS[int]:
            return value.value.count

        @hg.graph
        def graph() -> hg.TS[int]:
            return read(source())

        return graph

    payload = Payload()
    payload_reference = weakref.ref(payload)
    invalid_entry = Entry(payload=payload, count="invalid")
    del payload
    invalid_graph = graph_for(invalid_entry)
    with pytest.raises(TypeError):
        hg.run_graph(invalid_graph)
    del invalid_graph, invalid_entry
    gc.collect()
    assert payload_reference() is None

    valid_graph = graph_for(Entry(payload=Payload(), count=5))
    assert hg.run_graph(valid_graph) == [5]


def test_const_schema_with_nested_list_strings_and_bytes_survives_repeated_wiring():
    @hg.schema
    class Detail:
        labels: tuple[str, ...]
        payload: bytes

    @hg.schema
    class Envelope:
        detail: Detail
        count: int

    value = Envelope(detail=Detail(labels=("first", "second"), payload=b"\x00nested\xff"), count=3)

    @hg.graph
    def graph() -> hg.TS[hg.Bundle[Envelope]]:
        return hg.operators.const_(value)

    for _ in range(2):
        observed = hg.run_graph(graph, capture_output=True)[0]
        assert type(observed) is Envelope
        assert observed.detail.labels == ("first", "second")
        assert observed.detail.payload == b"\x00nested\xff"
        assert observed.count == 3


def test_schema_value_converts_inside_scalar_dictionary():
    @hg.schema
    class Quote:
        bid: float

    quotes = {7: Quote(2.5)}

    @hg.source_node
    def source() -> hg.TS[dict[int, Quote]]:
        return quotes

    @hg.compute_node
    def read(value: hg.TS[dict[int, Quote]]) -> hg.TS[float]:
        observed = value.value
        assert type(observed[7]) is Quote
        return observed[7].bid

    @hg.graph
    def graph() -> hg.TS[float]:
        return read(source())

    assert hg.run_graph(graph) == [2.5]


def test_native_schema_export_supports_tsb_and_scalar_projections():
    from hgraph._hg_test_extension import export_native_pair_schema, native_pair_consumer

    class NativePair:
        def __init__(self, value):
            self.value = value

    export_native_pair_schema(NativePair)

    @hg.source_node
    def scalar_source() -> hg.TS[NativePair]:
        return NativePair(4)

    @hg.compute_node
    def scalar_read(value: hg.TS[hg.Bundle[NativePair]]) -> hg.TS[int]:
        return value.value.value

    @hg.graph
    def scalar_graph() -> hg.TS[int]:
        return scalar_read(scalar_source())

    assert hg.run_graph(scalar_graph) == [4]

    @hg.compute_node
    def make(value: hg.TS[int]) -> hg.TSB[NativePair]:
        return {"value": value.value}

    @hg.compute_node
    def read(value: hg.TSB[NativePair]) -> hg.TS[int]:
        return value.value.value

    @hg.graph
    def time_series_graph(value: hg.TS[int]) -> hg.TS[int]:
        return read(make(value))

    assert hg.run_graph(time_series_graph, [7]) == [7]

    @hg.graph
    def native_consumer_graph(value: hg.TS[int]) -> hg.TS[int]:
        return native_pair_consumer(make(value))

    assert hg.run_graph(native_consumer_graph, [9]) == [9]


def test_native_tsb_only_schema_export_does_not_require_scalar_projection():
    from hgraph._hg_test_extension import export_native_tsb_schema, native_pair_consumer

    class NativeBase:
        pass

    export_native_tsb_schema(NativeBase)

    @hg.schema
    class NativeChild(NativeBase):
        text: hg.TS[str]

    @hg.compute_node
    def make(value: hg.TS[int], text: hg.TS[str]) -> hg.TSB[NativeChild]:
        return {"value": value.value, "text": text.value}

    @hg.compute_node
    def read(value: hg.TSB[NativeChild]) -> hg.TS[str]:
        return f"{value.value.value}:{value.text.value}"

    @hg.graph
    def graph(value: hg.TS[int], text: hg.TS[str]) -> hg.TS[str]:
        return read(make(value, text))

    assert hg.run_graph(graph, [3], ["native"]) == ["3:native"]

    @hg.graph
    def native_consumer_graph(value: hg.TS[int], text: hg.TS[str]) -> hg.TS[int]:
        return native_pair_consumer(make(value, text))

    assert hg.run_graph(native_consumer_graph, [3], ["native"]) == [3]
    with pytest.raises(TypeError, match="scalar Bundle schema"):
        hg._native_type(NativeChild)
    with pytest.raises(TypeError, match=r"Bundle\[\.\.\.\]"):
        hg.Bundle[NativeBase]
    with pytest.raises(TypeError, match="scalar Bundle schema"):
        hg.Bundle[NativeChild]


def test_native_schema_export_is_idempotent_and_can_add_scalar_projection():
    from hgraph._hg_test_extension import export_native_pair_schema, export_native_tsb_schema

    class NativePair:
        pass

    export_native_tsb_schema(NativePair)
    export_native_tsb_schema(NativePair)
    qualified_name = NativePair._native_time_series_schema.qualified_name
    assert qualified_name
    export_native_pair_schema(NativePair)
    assert NativePair._native_time_series_schema.qualified_name == qualified_name
    assert NativePair._native_schema.qualified_name == qualified_name
    export_native_pair_schema(NativePair)
    export_native_tsb_schema(NativePair)

    @hg.source_node
    def source() -> hg.TS[hg.Bundle[NativePair]]:
        return NativePair(value=12)

    @hg.compute_node
    def read(value: hg.TS[hg.Bundle[NativePair]]) -> hg.TS[int]:
        return value.value.value

    @hg.graph
    def graph() -> hg.TS[int]:
        return read(source())

    assert hg.run_graph(graph) == [12]


def test_schema_qualified_names_support_defaults_and_override():
    @hg.schema
    class DefaultName:
        value: int

    @hg.schema(name="tests.ExplicitName")
    class ExplicitName:
        value: int

    hg.resolve_schemas(DefaultName, ExplicitName)
    assert DefaultName._native_schema.qualified_name == f"{DefaultName.__module__}.{DefaultName.__qualname__}"
    assert ExplicitName._native_schema.qualified_name == "tests.ExplicitName"
    assert DefaultName._native_time_series_schema.qualified_name == DefaultName._native_schema.qualified_name


def test_native_scalar_export_installs_constructor_with_scalar_optional_fields():
    from hgraph._hg_test_extension import export_native_optional_schema, export_native_optional_tsb_schema

    class NativeOptional:
        pass

    export_native_optional_tsb_schema(NativeOptional)
    assert "__init__" not in NativeOptional.__dict__
    export_native_optional_schema(NativeOptional)

    assert NativeOptional._schema_field_names == ("value",)
    assert NativeOptional._schema_optional_fields == {"value": True}
    assert NativeOptional().value is None

    @hg.source_node
    def source() -> hg.TS[hg.Bundle[NativeOptional]]:
        return NativeOptional()

    @hg.compute_node
    def read(value: hg.TS[hg.Bundle[NativeOptional]]) -> hg.TS[bool]:
        return value.value.value is None

    @hg.graph
    def graph() -> hg.TS[bool]:
        return read(source())

    assert hg.run_graph(graph) == [True]


def test_native_schema_export_rejects_conflicting_rebinding():
    from hgraph._hg_test_extension import export_conflicting_tsb_schema, export_native_pair_schema

    class NativePair:
        pass

    export_native_pair_schema(NativePair)
    with pytest.raises(ValueError, match="different native schema binding"):
        export_conflicting_tsb_schema(NativePair)
