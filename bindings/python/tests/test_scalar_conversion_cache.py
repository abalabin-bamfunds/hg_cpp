import hgraph as hg
from hgraph._hg_test_extension import (
    copy_release_python_dict_without_gil,
    normalize_nested_dict_snapshot,
    python_dict_reuses_storage,
    python_list_reuses_storage,
    python_set_reuses_storage,
    python_tuple_reuses_storage,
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


def test_cached_python_dictionary_can_be_released_without_gil():
    assert copy_release_python_dict_without_gil({1: 2})


def test_python_dictionary_reuses_storage_for_the_exact_runtime_type():
    assert python_dict_reuses_storage({1: 2})


def test_python_collections_reuse_their_normalized_native_storage():
    assert python_list_reuses_storage((1, 2))
    assert python_set_reuses_storage(frozenset({1, 2}))
    assert python_tuple_reuses_storage((1, 2))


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
