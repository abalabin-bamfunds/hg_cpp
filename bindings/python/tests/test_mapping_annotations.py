from collections.abc import Mapping, MutableMapping
from types import MappingProxyType
from typing import Mapping as TypingMapping, MutableMapping as TypingMutableMapping

import pytest

import hgraph as hg


def test_mapping_annotations_resolve_to_native_dict_scalars():
    expected = hg._native_type(dict[str, int])

    assert hg._native_type(Mapping[str, int]) == expected
    assert hg._native_type(MutableMapping[str, int]) == expected
    assert hg._native_type(TypingMapping[str, int]) == expected
    assert hg._native_type(TypingMutableMapping[str, int]) == expected

    with pytest.raises(TypeError, match="specify key and value types"):
        hg._native_type(Mapping)


def test_mapping_annotation_accepts_dictionary_values_in_a_graph():
    @hg.compute_node
    def total(value: hg.TS[Mapping[str, int]]) -> hg.TS[int]:
        return sum(value.value.values())

    @hg.graph
    def graph(value: hg.TS[Mapping[str, int]]) -> hg.TS[int]:
        return total(value)

    assert hg.run_graph(graph, [{"a": 2, "b": 3}, MappingProxyType({"a": 4})]) == [5, 4]


def test_frozendict_annotation_resolves_to_native_dict_when_available():
    frozendict = pytest.importorskip("frozendict")

    assert hg._native_type(frozendict.frozendict[str, int]) == hg._native_type(dict[str, int])
