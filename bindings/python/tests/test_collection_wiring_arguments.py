from types import MappingProxyType
from typing import TypeVar

import hgraph as hg
import pytest


def test_node_accepts_python_tuple_for_a_declared_scalar_list():
    @hg.compute_node
    def first(values: hg.TS[tuple[int, ...]]) -> hg.TS[int]:
        return values.value[0]

    @hg.graph
    def graph() -> hg.TS[int]:
        return first((12, 13))

    assert hg.run_graph(graph) == [12]


def test_python_sequence_source_metadata_is_bounded_and_reused_across_lengths():
    extension = pytest.importorskip("hgraph._hg_test_extension")

    boundary = extension.python_sequence_source_info(list(range(16)))
    sampled = extension.python_sequence_source_info(list(range(17)))
    large = extension.python_sequence_source_info(list(range(100_000)))
    tuple_sample = extension.python_sequence_source_info(tuple(range(17)))

    assert boundary[1:3] == (False, 16)
    assert boundary[3] == hg._native_type(int)
    assert sampled[1:3] == (True, 1)
    assert sampled[0] == large[0]
    assert sampled[3] == large[3] == hg._native_type(int)
    assert tuple_sample[1:3] == (True, 1)
    assert tuple_sample[0] != sampled[0]


def test_long_heterogeneous_sequence_uses_value_inference():
    extension = pytest.importorskip("hgraph._hg_test_extension")
    values = [*range(15), "fifteen", 16]
    assert extension.python_sequence_source_info(values) is None

    @hg.compute_node
    def identity[ITEM](values: hg.TS[tuple[ITEM, ...]]) -> hg.TS[tuple[ITEM, ...]]:
        return values.value

    @hg.graph
    def graph() -> hg.TS[int]:
        return hg.operators.len_(identity(values))

    with pytest.raises(ValueError):
        hg.run_graph(graph)


def test_long_homogeneous_sequence_converts_all_items():
    ITEM = TypeVar("ITEM")

    @hg.compute_node
    def size(values: hg.TS[tuple[ITEM, ...]]) -> hg.TS[int]:
        return len(values.value)

    @hg.graph
    def graph() -> hg.TS[int]:
        return size(list(range(100_000)))

    assert hg.run_graph(graph) == [100_000]


def test_long_sequence_rejects_an_item_after_the_inference_sample():
    values = [*range(16), "sixteen"]
    ITEM = TypeVar("ITEM")

    @hg.compute_node
    def size(values: hg.TS[tuple[ITEM, ...]]) -> hg.TS[int]:
        return len(values.value)

    @hg.graph
    def graph() -> hg.TS[int]:
        return size(values)

    with pytest.raises(TypeError):
        hg.run_graph(graph)


def test_long_fixed_tuple_uses_declared_types_after_a_heterogeneous_prefix():
    extension = pytest.importorskip("hgraph._hg_test_extension")
    ITEM = TypeVar("ITEM")
    fixed_tuple_type = tuple[tuple([bool, int, float, str] * 4 + [ITEM])]
    values = (True, 1, 2.5, "one", False, 2, 3.5, "two") * 2 + ("tail",)
    assert extension.python_sequence_source_info(values) is None

    @hg.compute_node
    def last(values: hg.TS[fixed_tuple_type]) -> hg.TS[ITEM]:
        return values.value[-1]

    @hg.graph
    def graph() -> hg.TS[str]:
        return last(values)

    assert hg.run_graph(graph) == ["tail"]


def test_long_fixed_tuple_infers_generic_item_from_homogeneous_prefix():
    ITEM = TypeVar("ITEM")
    fixed_tuple_type = tuple[tuple([ITEM] * 16 + [str])]

    @hg.compute_node
    def last(values: hg.TS[fixed_tuple_type]) -> hg.TS[str]:
        return values.value[-1]

    @hg.graph
    def graph() -> hg.TS[str]:
        return last(tuple(range(16)) + ("tail",))

    assert hg.run_graph(graph) == ["tail"]


def test_generic_node_infers_list_item_type_from_python_tuple():
    ITEM = TypeVar("ITEM")

    @hg.compute_node
    def identity(values: hg.TS[tuple[ITEM, ...]]) -> hg.TS[tuple[ITEM, ...]]:
        return values.value

    @hg.graph
    def graph() -> hg.TS[tuple[int, ...]]:
        return identity((12, 13))

    assert hg.run_graph(graph) == [(12, 13)]


def test_generic_node_infers_raw_collection_from_a_typed_sibling():
    VALUE = TypeVar("VALUE")

    @hg.compute_node
    def equal(left: hg.TS[VALUE], right: hg.TS[VALUE]) -> hg.TS[bool]:
        return left.value == right.value

    @hg.graph
    def graph(right: hg.TS[tuple[int, ...]]) -> hg.TS[bool]:
        return equal((12, 13), right)

    assert hg.run_graph(graph, [(12, 13), (1, 2)]) == [True, False]


def test_generic_equality_infers_tuple_constants_from_time_series_in_either_order():
    @hg.graph
    def equal_time_series_first(value: hg.TS[tuple[int, ...]]) -> hg.TS[bool]:
        return hg.operators.eq(value, (1, 2))

    @hg.graph
    def equal_constant_first(value: hg.TS[tuple[int, ...]]) -> hg.TS[bool]:
        return hg.operators.eq((1, 2), value)

    @hg.graph
    def unequal_time_series_first(value: hg.TS[tuple[int, ...]]) -> hg.TS[bool]:
        return hg.operators.ne(value, (1, 2))

    @hg.graph
    def unequal_constant_first(value: hg.TS[tuple[int, ...]]) -> hg.TS[bool]:
        return hg.operators.ne((1, 2), value)

    values = [(1, 2), (3,)]
    assert hg.run_graph(equal_time_series_first, values) == [True, False]
    assert hg.run_graph(equal_constant_first, values) == [True, False]
    assert hg.run_graph(unequal_time_series_first, values) == [False, True]
    assert hg.run_graph(unequal_constant_first, values) == [False, True]

    @hg.graph
    def explicit_scalar_only() -> hg.TS[bool]:
        return hg.operators.eq[tuple[int, ...]]((1, 2), (1, 2))

    assert hg.run_graph(explicit_scalar_only) == [True]


def test_generic_equality_infers_dictionary_constants_from_time_series_in_either_order():
    @hg.graph
    def equal_time_series_first(value: hg.TS[dict[str, int]]) -> hg.TS[bool]:
        return hg.operators.eq(value, {"a": 1})

    @hg.graph
    def equal_constant_first(value: hg.TS[dict[str, int]]) -> hg.TS[bool]:
        return hg.operators.eq({"a": 1}, value)

    @hg.graph
    def unequal_time_series_first(value: hg.TS[dict[str, int]]) -> hg.TS[bool]:
        return hg.operators.ne(value, {"a": 1})

    @hg.graph
    def unequal_constant_first(value: hg.TS[dict[str, int]]) -> hg.TS[bool]:
        return hg.operators.ne({"a": 1}, value)

    values = [{"a": 1}, {"a": 2}]
    assert hg.run_graph(equal_time_series_first, values) == [True, False]
    assert hg.run_graph(equal_constant_first, values) == [True, False]
    assert hg.run_graph(unequal_time_series_first, values) == [False, True]
    assert hg.run_graph(unequal_constant_first, values) == [False, True]


def test_generic_equality_infers_empty_and_nested_tuple_constants():
    @hg.graph
    def empty_right(value: hg.TS[tuple[int, ...]]) -> hg.TS[bool]:
        return hg.operators.eq(value, ())

    @hg.graph
    def empty_left(value: hg.TS[tuple[int, ...]]) -> hg.TS[bool]:
        return hg.operators.eq((), value)

    @hg.graph
    def nested_right(value: hg.TS[tuple[tuple[int, ...], ...]]) -> hg.TS[bool]:
        return hg.operators.eq(value, ((1, 2), ()))

    @hg.graph
    def nested_left(value: hg.TS[tuple[tuple[int, ...], ...]]) -> hg.TS[bool]:
        return hg.operators.eq(((1, 2), ()), value)

    assert hg.run_graph(empty_right, [(), (1,)]) == [True, False]
    assert hg.run_graph(empty_left, [(), (1,)]) == [True, False]
    nested_values = [((1, 2), ()), ((3,),)]
    assert hg.run_graph(nested_right, nested_values) == [True, False]
    assert hg.run_graph(nested_left, nested_values) == [True, False]


@pytest.mark.parametrize("constant_first", [False, True])
def test_generic_tuple_equality_rejects_incompatible_constant_items(constant_first: bool):
    @hg.graph
    def graph(value: hg.TS[tuple[int, ...]]) -> hg.TS[bool]:
        if constant_first:
            return hg.operators.eq((1, "bad"), value)
        return hg.operators.eq(value, (1, "bad"))

    with pytest.raises(ValueError):
        hg.run_graph(graph, [(1, 2)])


@pytest.mark.parametrize("constant_first", [False, True])
def test_generic_dictionary_equality_rejects_incompatible_constant_items(constant_first: bool):
    @hg.graph
    def graph(value: hg.TS[dict[str, int]]) -> hg.TS[bool]:
        if constant_first:
            return hg.operators.eq({"a": "bad"}, value)
        return hg.operators.eq(value, {"a": "bad"})

    with pytest.raises(ValueError):
        hg.run_graph(graph, [{"a": 1}])


@pytest.mark.parametrize("values", [(1.5, 2), (2, 1.5)])
def test_generic_node_rejects_mixed_python_scalar_types(values):
    ITEM = TypeVar("ITEM")

    @hg.compute_node
    def identity(values: hg.TS[tuple[ITEM, ...]]) -> hg.TS[str]:
        return str(values.value)

    @hg.graph
    def graph() -> hg.TS[str]:
        return identity(values)

    with pytest.raises(ValueError):
        hg.run_graph(graph)


def test_generic_node_uses_specialization_for_an_empty_list_argument():
    @hg.compute_node
    def identity[ITEM](values: hg.TS[tuple[ITEM, ...]]) -> hg.TS[tuple[ITEM, ...]]:
        return values.value

    @hg.graph
    def graph() -> hg.TS[tuple[int, ...]]:
        return identity[int](())

    assert hg.run_graph(graph) == [()]


def test_graph_forwards_and_reuses_a_python_collection_argument():
    ITEM = TypeVar("ITEM")

    @hg.compute_node
    def first(values: hg.TS[tuple[ITEM, ...]]) -> hg.TS[ITEM]:
        return values.value[0]

    @hg.compute_node
    def last(values: hg.TS[tuple[ITEM, ...]]) -> hg.TS[ITEM]:
        return values.value[-1]

    @hg.graph
    def inner(values: hg.TS[tuple[ITEM, ...]]) -> hg.TS[ITEM]:
        return first(values) + last(values)

    @hg.graph
    def outer() -> hg.TS[int]:
        return inner((12, 13))

    assert hg.run_graph(outer) == [25]


def test_generic_node_infers_fixed_tuple_items_from_python_tuple():
    ITEM = TypeVar("ITEM")

    @hg.compute_node
    def identity(values: hg.TS[tuple[ITEM, str]]) -> hg.TS[tuple[ITEM, str]]:
        return values.value

    @hg.graph
    def graph() -> hg.TS[tuple[int, str]]:
        return identity((12, "twelve"))

    assert hg.run_graph(graph) == [(12, "twelve")]


def test_fixed_tuple_annotation_accepts_a_python_list():
    @hg.compute_node
    def first(values: hg.TS[tuple[int, str]]) -> hg.TS[int]:
        return values.value[0]

    @hg.graph
    def graph() -> hg.TS[int]:
        return first([12, "twelve"])

    assert hg.run_graph(graph) == [12]


def test_generic_node_infers_set_item_type_from_frozenset_argument():
    ITEM = TypeVar("ITEM")

    @hg.compute_node
    def identity(values: hg.TS[frozenset[ITEM]]) -> hg.TS[frozenset[ITEM]]:
        return values.value

    @hg.graph
    def graph() -> hg.TS[frozenset[int]]:
        return identity(frozenset({12, 13}))

    assert hg.run_graph(graph) == [frozenset({12, 13})]


def test_generic_node_infers_dictionary_key_and_value_types():
    KEY = TypeVar("KEY")
    VALUE = TypeVar("VALUE")

    @hg.compute_node
    def identity(values: hg.TS[dict[KEY, VALUE]]) -> hg.TS[dict[KEY, VALUE]]:
        return values.value.copy()

    @hg.graph
    def graph() -> hg.TS[dict[str, int]]:
        return identity({"twelve": 12})

    assert hg.run_graph(graph) == [{"twelve": 12}]


def test_union_collection_inference_validates_values_before_selecting_shape():
    VALUE = TypeVar("VALUE", tuple[int, ...], tuple[str, ...])

    @hg.compute_node
    def first(values: hg.TS[VALUE]) -> hg.TS[str]:
        return str(values.value[0])

    @hg.graph
    def graph() -> hg.TS[str]:
        return first((12, 13))

    assert hg.run_graph(graph) == ["12"]


def test_collection_item_inference_prefers_an_exact_scalar_union_alternative():
    ITEM = TypeVar("ITEM", int, float)

    @hg.compute_node
    def first(values: hg.TS[tuple[ITEM, ...]]) -> hg.TS[str]:
        return type(values.value[0]).__name__

    @hg.graph
    def graph() -> hg.TS[str]:
        return first((12, 13))

    assert hg.run_graph(graph) == ["int"]


def test_nested_collection_inference_resolves_items_before_selecting_a_union_shape():
    ITEM = TypeVar("ITEM")
    COLLECTION = TypeVar("COLLECTION", tuple[ITEM, ...], frozenset[ITEM])

    @hg.compute_node
    def first(values: hg.TS[tuple[COLLECTION, ...]]) -> hg.TS[int]:
        return values.value[0][0]

    @hg.graph
    def graph() -> hg.TS[int]:
        return first(((12, 13),))

    assert hg.run_graph(graph) == [12]


def test_collection_fallback_preserves_a_direct_object_union_binding():
    VALUE = TypeVar("VALUE", object, tuple[int, ...])
    original = (12, 13)

    @hg.compute_node
    def is_tuple(value: hg.TS[VALUE]) -> hg.TS[bool]:
        return value.value is original

    @hg.graph
    def graph() -> hg.TS[bool]:
        return is_tuple(original)

    assert hg.run_graph(graph) == [True]


def test_collection_item_inference_preserves_a_direct_object_union_binding():
    ITEM = TypeVar("ITEM", object, tuple[int, ...])
    original = (12, 13)

    @hg.compute_node
    def is_same(values: hg.TS[tuple[ITEM, ...]]) -> hg.TS[bool]:
        return values.value[0] is original

    @hg.graph
    def graph() -> hg.TS[bool]:
        return is_same((original,))

    assert hg.run_graph(graph) == [True]


def test_collection_item_inference_preserves_extension_scalar_mapping():
    extension = pytest.importorskip("hgraph._hg_test_extension")
    ITEM = TypeVar("ITEM")

    class Measure:
        def __init__(self, value: float):
            self.value = value

        def __float__(self) -> float:
            return self.value

    assert extension.register_double_type(Measure)

    @hg.compute_node
    def total(values: hg.TS[tuple[ITEM, ...]]) -> hg.TS[float]:
        return sum(values.value)

    @hg.graph
    def graph() -> hg.TS[float]:
        return total((Measure(1.25), Measure(2.5)))

    assert hg.run_graph(graph) == [3.75]


def test_python_tuple_converts_to_an_extension_scalar_through_an_exported_operator():
    extension = pytest.importorskip("hgraph._hg_test_extension")

    @hg.graph
    def graph() -> hg.TS[str]:
        return extension.test_scalar_family_name((7,))

    assert hg.run_graph(graph) == ["test_family_integer"]


def test_extension_scalar_inference_receives_python_collection_metadata():
    extension = pytest.importorskip("hgraph._hg_test_extension")
    extension.test_scalar_family_type_inference_calls()

    @hg.graph
    def graph() -> hg.TS[str]:
        return extension.test_scalar_family_name((7,))

    assert hg.run_graph(graph) == ["test_family_integer"]
    assert extension.test_scalar_family_type_inference_calls() > 0


def test_extension_scalar_inference_rejects_nested_collection_shape():
    extension = pytest.importorskip("hgraph._hg_test_extension")
    extension.test_scalar_family_type_inference_calls()

    @hg.graph
    def graph() -> hg.TS[str]:
        return extension.test_scalar_family_name(((7,),))

    with pytest.raises(ValueError):
        hg.run_graph(graph)

    assert extension.test_scalar_family_type_inference_calls() > 0


@pytest.mark.parametrize("values", [((7,), (1 << 100,)), ((1 << 100,), (7,))])
def test_value_dependent_extension_inference_does_not_cache_conversion_result(values):
    extension = pytest.importorskip("hgraph._hg_test_extension")

    @hg.graph
    def graph() -> hg.TS[str]:
        return extension.test_scalar_family_name(values[0]) + extension.test_scalar_family_name(values[1])

    with pytest.raises(ValueError):
        hg.run_graph(graph)


def test_python_tuple_to_list_and_extension_scalar_conversions_coexist():
    extension = pytest.importorskip("hgraph._hg_test_extension")

    @hg.graph
    def graph() -> hg.TS[int]:
        return extension.test_scalar_family_list_size(((7,), (8,)))

    assert hg.run_graph(graph) == [2]


def test_empty_collection_uses_type_inferred_from_a_sibling_input():
    ITEM = TypeVar("ITEM")

    @hg.compute_node
    def size(values: hg.TS[tuple[ITEM, ...]], marker: hg.TS[ITEM]) -> hg.TS[int]:
        return len(values.value) + marker.value

    @hg.graph
    def graph(marker: hg.TS[int]) -> hg.TS[int]:
        return size((), marker)

    assert hg.run_graph(graph, [4, 7]) == [4, 7]


@pytest.mark.parametrize("empty_first", [True, False])
def test_empty_collection_uses_item_type_inferred_from_another_collection(empty_first: bool):
    ITEM = TypeVar("ITEM")

    if empty_first:

        @hg.compute_node
        def size(values: hg.TS[tuple[ITEM, ...]], items: hg.TS[frozenset[ITEM]]) -> hg.TS[int]:
            return len(values.value) + len(items.value)

        @hg.graph
        def graph() -> hg.TS[int]:
            return size(values, items)

        values = ()
        items = frozenset({12, 13})
        result = hg.run_graph(graph)
    else:

        @hg.compute_node
        def size(items: hg.TS[frozenset[ITEM]], values: hg.TS[tuple[ITEM, ...]]) -> hg.TS[int]:
            return len(values.value) + len(items.value)

        @hg.graph
        def graph() -> hg.TS[int]:
            return size(items, values)

        items = frozenset({12, 13})
        values = ()
        result = hg.run_graph(graph)

    assert result == [2]


def test_mixed_collection_items_do_not_match_either_declared_type():
    VALUE = TypeVar("VALUE", tuple[int, ...], tuple[str, ...])

    @hg.compute_node
    def first(values: hg.TS[VALUE]) -> hg.TS[str]:
        return str(values.value[0])

    @hg.graph
    def graph() -> hg.TS[str]:
        return first((12, "thirteen"))

    with pytest.raises(ValueError):
        hg.run_graph(graph)


def test_unresolved_empty_collection_requires_an_item_type():
    ITEM = TypeVar("ITEM")

    @hg.compute_node
    def size(values: hg.TS[tuple[ITEM, ...]]) -> hg.TS[int]:
        return len(values.value)

    @hg.graph
    def graph() -> hg.TS[int]:
        return size(())

    with pytest.raises(ValueError):
        hg.run_graph(graph)


@pytest.mark.parametrize("collection_kind", ["list", "set", "dict"])
def test_python_collection_kind_must_match_declared_collection(collection_kind: str):
    if collection_kind == "list":
        ITEM = TypeVar("ITEM")

        @hg.compute_node
        def size(values: hg.TS[tuple[ITEM, ...]]) -> hg.TS[int]:
            return len(values.value)

        value = {"one": 1}
    elif collection_kind == "set":
        ITEM = TypeVar("ITEM")

        @hg.compute_node
        def size(values: hg.TS[frozenset[ITEM]]) -> hg.TS[int]:
            return len(values.value)

        value = [1, 2]
    else:
        KEY = TypeVar("KEY")
        VALUE = TypeVar("VALUE")

        @hg.compute_node
        def size(values: hg.TS[dict[KEY, VALUE]]) -> hg.TS[int]:
            return len(values.value)

        value = (("one", 1),)

    @hg.graph
    def graph() -> hg.TS[int]:
        return size(value)

    with pytest.raises(ValueError):
        hg.run_graph(graph)


def test_nested_python_collections_infer_item_types():
    ITEM = TypeVar("ITEM")

    @hg.compute_node
    def identity(values: hg.TS[tuple[tuple[ITEM, ...], ...]]) -> hg.TS[tuple[tuple[ITEM, ...], ...]]:
        return values.value

    @hg.graph
    def graph() -> hg.TS[tuple[tuple[int, ...], ...]]:
        return identity([[12, 13], [14]])

    assert hg.run_graph(graph) == [((12, 13), (14,))]


def test_nested_list_subclass_uses_value_inference():
    class IntegerList(list):
        pass

    @hg.compute_node
    def first(values: hg.TS[tuple[tuple[int, ...], ...]]) -> hg.TS[int]:
        return values.value[0][0]

    @hg.graph
    def graph() -> hg.TS[int]:
        return first((IntegerList([12, 13]),))

    assert hg.run_graph(graph) == [12]


def test_nested_mapping_uses_existing_dictionary_conversion_support():
    @hg.compute_node
    def first(values: hg.TS[tuple[dict[str, int], ...]]) -> hg.TS[int]:
        return values.value[0]["a"]

    @hg.graph
    def graph() -> hg.TS[int]:
        return first((MappingProxyType({"a": 12}),))

    assert hg.run_graph(graph) == [12]


def test_collection_values_are_snapshotted_at_each_wiring_call():
    ITEM = TypeVar("ITEM")

    @hg.compute_node
    def size(values: hg.TS[tuple[ITEM, ...]]) -> hg.TS[int]:
        return len(values.value)

    @hg.graph
    def graph() -> hg.TS[int]:
        values = [12, 13]
        before = size(values)
        values.append(14)
        after = size(values)
        return before * 10 + after

    assert hg.run_graph(graph) == [23]


def test_collection_values_are_snapshotted_when_forwarded_from_a_graph():
    source_values = [12, 13]
    VALUE = TypeVar("VALUE", tuple[int, ...], tuple[str, ...])
    ITEM = TypeVar("ITEM")

    @hg.operator
    def classify(values: hg.TS[VALUE]) -> hg.TS[str]: ...

    @classify.overload
    @hg.compute_node
    def classify_integers(values: hg.TS[tuple[int, ...]]) -> hg.TS[str]:
        return "int"

    @classify.overload
    @hg.compute_node
    def classify_strings(values: hg.TS[tuple[str, ...]]) -> hg.TS[str]:
        return "string"

    @hg.graph
    def forward(values: hg.TS[ITEM]) -> hg.TS[str]:
        before = classify(values)
        source_values[:] = ["twelve", "thirteen"]
        after = classify(values)
        return before + after

    @hg.graph
    def graph() -> hg.TS[str]:
        return forward(source_values)

    assert hg.run_graph(graph) == ["intstring"]


def test_context_source_metadata_refreshes_after_mutation():
    source_values = [12, 13]
    ITEM = TypeVar("ITEM")
    VALUE = TypeVar("VALUE", tuple[int, ...], tuple[str, ...])

    @hg.operator
    def classify(value: hg.TS[bool], config: hg.CONTEXT[hg.TS[VALUE]] = None) -> hg.TS[int]: ...

    @classify.overload
    @hg.compute_node
    def classify_integer_config(
        value: hg.TS[bool], config: hg.CONTEXT[hg.TS[tuple[int, ...]]] = None
    ) -> hg.TS[int]:
        return 1

    @classify.overload
    @hg.compute_node
    def classify_string_config(
        value: hg.TS[bool], config: hg.CONTEXT[hg.TS[tuple[str, ...]]] = None
    ) -> hg.TS[int]:
        return 2

    @hg.graph
    def forward(config: hg.CONTEXT[ITEM] = None) -> hg.TS[int]:
        before = classify(True)
        source_values[:] = ["twelve", "thirteen"]
        after = classify(True)
        return before * 10 + after

    @hg.graph
    def graph() -> hg.TS[int]:
        return forward(config=source_values)

    assert hg.run_graph(graph) == [12]


def test_with_context_source_metadata_refreshes_after_mutation():
    source_values = [12, 13]
    ITEM = TypeVar("ITEM")
    VALUE = TypeVar("VALUE", tuple[int, ...], tuple[str, ...])

    @hg.operator
    def classify(value: hg.TS[bool], config: hg.CONTEXT[hg.TS[VALUE]] = None) -> hg.TS[int]: ...

    @classify.overload
    @hg.compute_node
    def classify_integer_with_context(
        value: hg.TS[bool], config: hg.CONTEXT[hg.TS[tuple[int, ...]]] = None
    ) -> hg.TS[int]:
        return 1

    @classify.overload
    @hg.compute_node
    def classify_string_with_context(
        value: hg.TS[bool], config: hg.CONTEXT[hg.TS[tuple[str, ...]]] = None
    ) -> hg.TS[int]:
        return 2

    @hg.graph
    def forward(values: hg.TS[ITEM]) -> hg.TS[int]:
        with values as config:
            before = classify(True)
            source_values[:] = ["twelve", "thirteen"]
            after = classify(True)
            return before * 10 + after

    @hg.graph
    def graph() -> hg.TS[int]:
        return forward(source_values)

    assert hg.run_graph(graph) == [12]


def test_operator_resolution_cache_reuses_same_collection_shape():
    requirement_calls = []

    def require(_values):
        requirement_calls.append(None)
        return True

    VALUE = TypeVar("VALUE", tuple[int, ...], tuple[str, ...])

    @hg.operator
    def classify(values: hg.TS[VALUE]) -> hg.TS[str]: ...

    @classify.overload
    @hg.graph(requires=require)
    def classify_integers(values: hg.TS[tuple[int, ...]]) -> hg.TS[str]:
        return hg.operators.const_("int")

    @classify.overload
    @hg.graph(requires=require)
    def classify_strings(values: hg.TS[tuple[str, ...]]) -> hg.TS[str]:
        return hg.operators.const_("string")

    @hg.graph
    def graph() -> hg.TS[str]:
        return classify((1, 2)) + classify(("a", "b")) + classify((3, 4))

    assert hg.run_graph(graph) == ["intstringint"]
    assert len(requirement_calls) == 2


@pytest.mark.parametrize("late_invalid_item", [False, True])
def test_operator_resolution_cache_does_not_reuse_sampled_sequence_resolution(late_invalid_item):
    requirement_calls = []

    def require(_values):
        requirement_calls.append(None)
        return True

    VALUE = TypeVar("VALUE", tuple[int, ...], tuple[str, ...])

    @hg.operator
    def classify(values: hg.TS[VALUE]) -> hg.TS[str]: ...

    @classify.overload
    @hg.graph(requires=require)
    def classify_integers(values: hg.TS[tuple[int, ...]]) -> hg.TS[str]:
        return hg.operators.const_("int")

    @classify.overload
    @hg.graph(requires=require)
    def classify_strings(values: hg.TS[tuple[str, ...]]) -> hg.TS[str]:
        return hg.operators.const_("string")

    @hg.graph
    def graph() -> hg.TS[str]:
        first = classify(tuple(range(17)))
        if late_invalid_item:
            with pytest.raises(ValueError):
                classify(tuple(range(16)) + ("invalid",))
        last = classify(tuple(range(100_000)))
        return first + last

    assert hg.run_graph(graph) == ["intint"]
    assert len(requirement_calls) == 2


@pytest.mark.parametrize(
    "large_first",
    [True, False],
)
def test_collection_conversion_failure_does_not_cache_a_broader_overload(large_first):
    VALUE = TypeVar("VALUE", tuple[int, ...], tuple[float, ...])

    @hg.operator
    def classify(values: hg.TS[VALUE]) -> hg.TS[str]: ...

    @classify.overload
    @hg.compute_node
    def classify_integers(values: hg.TS[tuple[int, ...]]) -> hg.TS[str]:
        return "int"

    @classify.overload
    @hg.compute_node
    def classify_floats(values: hg.TS[tuple[float, ...]]) -> hg.TS[str]:
        return "float"

    @hg.graph
    def graph() -> hg.TS[str]:
        if large_first:
            large_value = classify((1 << 70,))
            with pytest.raises(ValueError, match="(?i)ambiguous"):
                classify((1,))
            return large_value

        with pytest.raises(ValueError, match="(?i)ambiguous"):
            classify((1,))
        return classify((1 << 70,))

    assert hg.run_graph(graph) == ["float"]


def test_operator_resolution_cache_distinguishes_collection_values():
    VALUE = TypeVar("VALUE", tuple[int, ...], tuple[str, ...])

    @hg.operator
    def classify(values: hg.TS[VALUE]) -> hg.TS[int]: ...

    @classify.overload
    @hg.compute_node
    def classify_integers(values: hg.TS[tuple[int, ...]]) -> hg.TS[int]:
        return 1

    @classify.overload
    @hg.compute_node
    def classify_strings(values: hg.TS[tuple[str, ...]]) -> hg.TS[int]:
        return 2

    @hg.graph
    def graph() -> hg.TS[int]:
        return classify((12, 13)) * 10 + classify(("twelve", "thirteen"))

    assert hg.run_graph(graph) == [12]


def test_operator_resolution_cache_distinguishes_tuple_arities():
    VALUE = TypeVar("VALUE", tuple[int], tuple[int, int])

    @hg.operator
    def classify(values: hg.TS[VALUE]) -> hg.TS[str]: ...

    @classify.overload
    @hg.compute_node
    def classify_one(values: hg.TS[tuple[int]]) -> hg.TS[str]:
        return "one"

    @classify.overload
    @hg.compute_node
    def classify_two(values: hg.TS[tuple[int, int]]) -> hg.TS[str]:
        return "two"

    @hg.graph
    def graph() -> hg.TS[str]:
        return classify((1,)) + classify((1, 2)) + classify((3,))

    assert hg.run_graph(graph) == ["onetwoone"]


@pytest.mark.xfail(
    raises=TypeError,
    strict=True,
    reason="constant-node hashing rejects an unhashable Python object stored under the hashable object type",
)
def test_cyclic_python_collection_preserves_object_identity_through_operator():
    cyclic = []
    cyclic.append(cyclic)

    @hg.operator
    def is_same(values: hg.TS[tuple[object, ...]]) -> hg.TS[bool]: ...

    @is_same.overload
    @hg.compute_node
    def is_same_list(values: hg.TS[tuple[object, ...]]) -> hg.TS[bool]:
        return values.value[0] is cyclic

    @hg.graph
    def graph() -> hg.TS[bool]:
        return is_same(cyclic)

    assert hg.run_graph(graph) == [True]


def test_cyclic_python_collection_preserves_identity_as_object_scalar():
    cyclic = []
    cyclic.append(cyclic)

    @hg.operator
    def is_same(value: hg.TS[object]) -> hg.TS[bool]: ...

    @is_same.overload
    @hg.compute_node
    def is_same_object(value: hg.TS[object]) -> hg.TS[bool]:
        return value.value is cyclic

    @hg.graph
    def graph() -> hg.TS[bool]:
        return is_same(cyclic)

    assert hg.run_graph(graph) == [True]


def test_collection_overload_prefers_concrete_type_over_generic_type():
    ITEM = TypeVar("ITEM")

    @hg.operator
    def describe(values: hg.TS[ITEM]) -> hg.TS[str]: ...

    @describe.overload
    @hg.compute_node
    def describe_generic(values: hg.TS[tuple[ITEM, ...]]) -> hg.TS[str]:
        return "generic"

    @describe.overload
    @hg.compute_node
    def describe_integers(values: hg.TS[tuple[int, ...]]) -> hg.TS[str]:
        return "integers"

    @hg.graph
    def graph() -> hg.TS[str]:
        return describe((12, 13))

    assert hg.run_graph(graph) == ["integers"]


def test_collection_overloads_keep_ambiguous_numeric_items_ambiguous():
    @hg.operator
    def numeric_kind(values: hg.TS[tuple[float, ...]]) -> hg.TS[str]: ...

    @numeric_kind.overload
    @hg.compute_node
    def numeric_kind_integers(values: hg.TS[tuple[int, ...]]) -> hg.TS[str]:
        return "integers"

    @numeric_kind.overload
    @hg.compute_node
    def numeric_kind_floats(values: hg.TS[tuple[float, ...]]) -> hg.TS[str]:
        return "floats"

    @hg.graph
    def graph() -> hg.TS[str]:
        return numeric_kind((12, 13))

    with pytest.raises(ValueError, match="(?i)ambiguous"):
        hg.run_graph(graph)
