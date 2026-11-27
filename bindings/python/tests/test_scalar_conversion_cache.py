import pytest

import hgraph as hg
from hgraph._hg_test_extension import (
    copy_release_python_dict_without_gil,
    normalize_nested_dict_snapshot,
    python_dict_reuses_storage,
    python_list_cache_preserves_copy_on_write,
    python_list_reuses_storage,
    python_set_reuses_storage,
    python_tuple_reuses_storage,
    race_python_string_cache_release,
    release_cached_python_scalar,
    scalar_identity_cache_conversions,
)


def test_scalar_collection_reads_reuse_python_materialization_for_live_storage():
    @hg.compute_node
    def sequence_size(value: hg.TS[tuple[int, ...]]) -> hg.TS[int]:
        first = value.value
        assert first is value.value
        return len(first)

    @hg.compute_node
    def set_size(value: hg.TS[frozenset[int]]) -> hg.TS[int]:
        first = value.value
        assert first is value.value
        return len(first)

    @hg.compute_node
    def dictionary_size(value: hg.TS[dict[int, int]]) -> hg.TS[int]:
        first = value.value
        assert first is value.value
        return len(first)

    @hg.compute_node
    def tuple_size(value: hg.TS[tuple[int, int]]) -> hg.TS[int]:
        first = value.value
        assert first is value.value
        return len(first)

    @hg.graph
    def list_graph(value: hg.TS[tuple[int, ...]]) -> hg.TS[int]:
        return sequence_size(value)

    @hg.graph
    def set_graph(value: hg.TS[frozenset[int]]) -> hg.TS[int]:
        return set_size(value)

    @hg.graph
    def dictionary_graph(value: hg.TS[dict[int, int]]) -> hg.TS[int]:
        return dictionary_size(value)

    @hg.graph
    def tuple_graph(value: hg.TS[tuple[int, int]]) -> hg.TS[int]:
        return tuple_size(value)

    assert hg.run_graph(list_graph, [(1, 2)]) == [2]
    assert hg.run_graph(set_graph, [frozenset({1, 2})]) == [2]
    assert hg.run_graph(dictionary_graph, [{1: 2}]) == [1]
    assert hg.run_graph(tuple_graph, [(1, 2)]) == [2]


@pytest.mark.parametrize(
    "annotation,value",
    [
        (str, "scalar cache policy text"),
        (tuple[str, ...], ("nested cache policy text",)),
        (frozenset[str], frozenset({"set cache policy text"})),
        (tuple[tuple[bytes, ...], ...], ((b"nested list",),)),
        (tuple[tuple[bytes, ...], str], ((b"nested tuple",), "tuple cache policy text")),
        (dict[int, tuple[bytes, ...]], {1: (b"nested dictionary",)}),
    ],
)
def test_uncached_scalar_conversion_bypasses_existing_cache_and_does_not_populate_it(annotation, value):
    descriptor = hg.TS[annotation].scalar_type_descriptor
    cached, repeated, first, second, normalized = scalar_identity_cache_conversions(descriptor, value)

    assert cached == first == second == normalized
    assert cached is repeated
    assert first is not cached
    assert first is not second
    assert normalized is not cached

    if isinstance(cached, tuple):
        assert first[0] is not cached[0]
        assert first[0] is not second[0]
        assert normalized[0] is not cached[0]
    elif isinstance(cached, dict):
        assert first[1] is not cached[1]
        assert first[1] is not second[1]
        assert normalized[1] is not cached[1]


def test_uncached_schema_conversion_preserves_default_identity_and_copies_nested_fields():
    @hg.schema
    class Record:
        values: tuple[bytes, ...]

    value = Record((b"schema cache policy",))
    descriptor = hg.TS[Record].scalar_type_descriptor
    cached, repeated, first, second, normalized = scalar_identity_cache_conversions(descriptor, value)

    assert cached is value
    assert repeated is value
    assert first is not value
    assert second is not first
    assert normalized is not value
    assert first.values == second.values == normalized.values == value.values
    assert first.values is not second.values
    assert normalized.values is not cached.values


def test_python_scalar_list_converts_primitive_items_during_construction():
    values = []

    class Number:
        def __init__(self, value: float, replace_self: bool = False):
            self.value = value
            self.replace_self = replace_self

        def __float__(self):
            if self.replace_self:
                values[0] = None
            return self.value

    values.extend([Number(3.5, replace_self=True), Number(4.5)])

    @hg.node
    def total(items: tuple[float, ...]) -> float:
        return sum(items)

    @hg.graph
    def graph() -> hg.TS[float]:
        return total(values)

    assert hg.run_graph(graph) == [8.0]
    assert values[0] is None


def test_python_scalar_list_primitive_conversion_preserves_errors():
    @hg.node
    def item_count(items: tuple[float, ...]) -> int:
        return len(items)

    @hg.graph
    def graph() -> hg.TS[int]:
        return item_count([1.0, object()])

    with pytest.raises(ValueError, match=r"cannot convert Python value to scalar type List<double>"):
        hg.run_graph(graph)


def test_python_scalar_list_preserves_sequence_errors_after_reentrant_mutation():
    values = []

    class Number:
        def __float__(self):
            values.pop()
            return 1.0

    values.extend([Number(), 2.0])

    @hg.node
    def item_count(items: tuple[float, ...]) -> int:
        return len(items)

    @hg.graph
    def graph() -> hg.TS[int]:
        return item_count(values)

    with pytest.raises(IndexError):
        hg.run_graph(graph)


def test_cached_python_dictionary_can_be_released_without_gil():
    assert copy_release_python_dict_without_gil({1: 2})


def test_python_dictionary_reuses_storage_for_the_exact_runtime_type():
    assert python_dict_reuses_storage({1: 2})


def test_python_collections_reuse_their_normalized_native_storage():
    assert python_list_reuses_storage((1, 2))
    assert python_set_reuses_storage(frozenset({1, 2}))
    assert python_tuple_reuses_storage((1, 2))


def test_python_collection_cache_preserves_copy_on_write():
    assert python_list_cache_preserves_copy_on_write([1, 2])


def test_cached_schema_finalizer_can_reenter_scalar_conversion():
    events = []

    @hg.schema
    class Values:
        value: int

        def __del__(self):
            events.append(python_dict_reuses_storage({1: 2}))

    def checkpoint():
        assert events == []

    release_cached_python_scalar(lambda: Values(1), checkpoint)

    assert events == [True]


def test_python_scalar_cache_remains_consistent_during_final_release():
    assert race_python_string_cache_release("cache race " + str(object()))


def test_nested_mutable_collection_input_is_snapshotted_and_normalized():
    original = {1: [2, 3]}
    normalized = normalize_nested_dict_snapshot(original)

    original[1].append(4)

    assert normalized == {1: (2, 3)}
    assert original == {1: [2, 3, 4]}


def test_dictionary_materialization_tracks_each_published_value():
    observed = []

    @hg.compute_node
    def read_value(value: hg.TS[dict[int, int]]) -> hg.TS[int]:
        materialized = value.value
        observed.append(materialized)
        return materialized[1]

    @hg.graph
    def graph(value: hg.TS[dict[int, int]]) -> hg.TS[int]:
        return read_value(value)

    assert hg.run_graph(graph, [{1: 2}, {1: 3}]) == [2, 3]
    assert observed == [{1: 2}, {1: 3}]
    assert observed[0] is not observed[1]
