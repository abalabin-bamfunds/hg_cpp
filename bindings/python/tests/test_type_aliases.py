from typing import Annotated, TypeVar

import pytest

import hgraph as hg


type Price = float
type ChainedPrice = Price
type PriceTS = hg.TS[float]
type Pair[T] = tuple[T, T]
type Stream[T] = hg.TS[T]
type MarkedStream[T] = Annotated[hg.TS[T], hg.final]
type MarkedScalar[T] = Annotated[T, hg.final]
type StreamDict[K, V] = hg.TSD[K, hg.TS[V]]


def test_pep695_aliases_resolve_scalars_and_time_series():
    @hg.compute_node
    def multiply(value: hg.TS[ChainedPrice], factor: int) -> PriceTS:
        return value.value * factor

    @hg.graph
    def graph(value: hg.TS[float]) -> PriceTS:
        return multiply(value, 3)

    assert hg.run_graph(graph, [1.5, 2.0]) == [4.5, 6.0]


def test_parameterized_alias_substitutes_native_time_series_descriptors():
    @hg.graph
    def identity(value: Stream[int]) -> Stream[int]:
        return value

    assert hg.run_graph(identity, [1, 2]) == [1, 2]


def test_parameterized_alias_keeps_outer_type_variable_bindings():
    @hg.graph
    def identity[VALUE](value: Stream[VALUE]) -> Stream[VALUE]:
        return value

    assert hg.run_graph(identity[str], ["a", "b"]) == ["a", "b"]


def test_alias_is_accepted_as_a_generic_specialization_and_type_value():
    @hg.graph
    def identity[VALUE](value: hg.TS[VALUE]) -> hg.TS[VALUE]:
        return value

    @hg.compute_node
    def reconstruct[VALUE](value: hg.TS[VALUE], tp: type[VALUE]) -> hg.TS[VALUE]:
        assert tp is float
        return tp(value.value)

    @hg.graph
    def graph(value: hg.TS[float]) -> hg.TS[float]:
        return reconstruct(identity[Price](value), tp=Price)

    assert hg.run_graph(graph, [1.5, 2.0]) == [1.5, 2.0]


def test_alias_to_nested_tsd_preserves_key_and_item_types():
    @hg.compute_node
    def count(value: StreamDict[str, int]) -> hg.TS[int]:
        return len(value.value)

    @hg.graph
    def graph(value: StreamDict[str, int]) -> hg.TS[int]:
        return count(value)

    assert hg.run_graph(graph, [{"a": 1, "b": 2}]) == [2]


def test_parameterized_alias_substitutes_nested_python_annotations():
    @hg.compute_node
    def sum_pair(value: hg.TS[Pair[int]]) -> hg.TS[int]:
        return sum(value.value)

    @hg.graph
    def graph(value: hg.TS[Pair[int]]) -> hg.TS[int]:
        return sum_pair(value)

    assert hg.run_graph(graph, [(2, 3)]) == [5]


def test_parameterized_alias_substitutes_native_descriptors_inside_annotated():
    @hg.graph
    def passthrough(value: MarkedStream[int]) -> MarkedStream[int]:
        return value

    assert hg._native_type(MarkedStream[int]) == hg._native_type(hg.TS[int, hg.final])
    assert hg.reflection.parsed_signature(passthrough).input_types["value"].is_ts


def test_parameterized_alias_preserves_unused_schema_type_arguments():
    @hg.schema
    class Phantom[VALUE]:
        marker: int

    type PhantomAlias[ITEM] = Phantom[ITEM]

    assert hg.TSB[PhantomAlias[int]] != hg.TSB[PhantomAlias[str]]


def test_type_argument_modifiers_cannot_be_hidden_in_an_alias():
    VALUE = TypeVar("VALUE")

    @hg.graph
    def identity(value: hg.TS[VALUE]) -> hg.TS[VALUE]:
        return value

    with pytest.raises(TypeError, match="type arguments cannot include annotation modifiers"):
        identity[MarkedScalar[int]]


def test_aliases_resolve_in_schema_fields_and_tsb_declarations():
    @hg.schema
    class Record:
        price: hg.TS[Price]

    type RecordAlias = Record

    @hg.graph
    def get_price(value: hg.TSB[RecordAlias]) -> hg.TS[float]:
        return value.price

    assert hg.run_graph(get_price, [{"price": 8.5}]) == [8.5]


def test_parameterized_alias_substitutes_generic_native_schema_arguments():
    @hg.schema
    class Record[VALUE]:
        value: hg.TS[VALUE]

    type RecordAlias[ITEM] = Record[ITEM]

    @hg.graph
    def get_value(value: hg.TSB[RecordAlias[int]]) -> hg.TS[int]:
        return value.value

    assert hg.run_graph(get_value, [{"value": 12}]) == [12]


def test_parameterized_alias_substitutes_schema_variables_in_native_tsb_types():
    @hg.schema
    class Record:
        value: hg.TS[int]

    type BundleAlias[SCHEMA] = hg.TSB[SCHEMA]

    @hg.graph
    def get_value(value: BundleAlias[Record]) -> hg.TS[int]:
        return value.value

    assert hg.run_graph(get_value, [{"value": 7}]) == [7]


def test_unresolved_parameterized_alias_is_rejected():
    with pytest.raises(TypeError, match="requires concrete type arguments"):
        hg._native_type(Pair)

    with pytest.raises(TypeError, match="list annotations are mutable"):
        hg._native_type(Stream[list[int]])

    with pytest.raises(TypeError, match="generic type alias arguments must resolve to native types"):
        hg._native_type(Stream[hg.Scalar[int]])


def test_alias_optional_fields_are_normalized_before_schema_discovery():
    type OptionalPrice = float | None

    @hg.schema
    class Record:
        price: OptionalPrice

    hg.resolve_schemas(Record)
    assert Record._schema_optional_fields["price"]


def test_direct_recursive_alias_is_rejected():
    type Recursive = Recursive

    with pytest.raises(TypeError, match="recursive type alias"):
        hg._native_type(Recursive)
