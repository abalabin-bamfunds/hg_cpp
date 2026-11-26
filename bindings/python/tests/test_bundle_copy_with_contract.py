from dataclasses import dataclass

import pytest

import hgraph as hg
from hgraph._hg_test_extension import compiled_wiring_paths


def test_copy_with_replaces_one_field_and_keeps_other_fields_live():
    @hg.schema
    class Pair:
        original: hg.TS[int]
        retained: hg.TS[int]

    @hg.compute_node
    def observe(original: hg.TSB[Pair], updated: hg.TSB[Pair]) -> hg.TS[tuple[int, int, int]]:
        return original.original.value, updated.original.value, updated.retained.value

    @hg.graph
    def graph(original: hg.TS[int], retained: hg.TS[int], replacement: hg.TS[int]) -> hg.TS[tuple[int, int, int]]:
        pair = hg.operators.combine[hg.TSB[Pair]](original=original, retained=retained)
        return observe(pair, pair.copy_with(original=replacement))

    assert hg.run_graph(
        graph,
        [1, None, None, 2],
        [100, 200, None, None],
        [10, None, 30, None],
    ) == [(1, 10, 100), (1, 10, 200), (1, 30, 200), (2, 30, 200)]


def test_copy_with_does_not_subscribe_to_the_replaced_tsb_field():
    @hg.schema
    class Pair:
        original: hg.TS[int]
        retained: hg.TS[int]

    @hg.compute_node
    def observe(updated: hg.TSB[Pair]) -> hg.TS[tuple[int, int]]:
        return updated.original.value, updated.retained.value

    @hg.graph
    def graph(original: hg.TS[int], retained: hg.TS[int], replacement: hg.TS[int]) -> hg.TS[tuple[int, int]]:
        pair = hg.operators.combine[hg.TSB[Pair]](original=original, retained=retained)
        return observe(pair.copy_with(original=replacement))

    assert hg.run_graph(graph, [1, None, 2], [100, None, None], [10, None, None]) == [
        (10, 100),
        None,
        None,
    ]


def test_copy_with_rejects_unknown_bundle_fields():
    @hg.schema
    class Pair:
        left: hg.TS[int]
        right: hg.TS[int]

    @hg.graph
    def invalid(left: hg.TS[int], right: hg.TS[int]) -> hg.TSB[Pair]:
        pair = hg.operators.combine[hg.TSB[Pair]](left=left, right=right)
        return pair.copy_with(missing=left)

    with pytest.raises(ValueError, match="missing"):
        hg.run_graph(invalid, [1], [2])


def test_copy_with_rejects_a_replacement_with_an_incompatible_type():
    @hg.schema
    class Pair:
        left: hg.TS[int]

    @hg.graph
    def invalid(value: hg.TS[int], replacement: hg.TS[str]) -> hg.TSB[Pair]:
        pair = hg.operators.combine[hg.TSB[Pair]](left=value)
        return pair.copy_with(left=replacement)

    with pytest.raises(ValueError):
        hg.run_graph(invalid, [1], ["text"])


def test_copy_with_rejects_a_non_bundle_wiring_point():
    @hg.graph
    def invalid(value: hg.TS[int]) -> hg.TS[int]:
        return value.copy_with(value=value)

    with pytest.raises(ValueError, match="copy_with"):
        hg.run_graph(invalid, [1])


def test_copy_with_accepts_empty_and_multiple_replacements():
    @hg.schema
    class Pair:
        left: hg.TS[int]
        right: hg.TS[int]

    @hg.compute_node
    def observe(original: hg.TSB[Pair], unchanged: hg.TSB[Pair], replaced: hg.TSB[Pair]) -> hg.TS[tuple[int, ...]]:
        return (
            original.left.value,
            original.right.value,
            unchanged.left.value,
            unchanged.right.value,
            replaced.left.value,
            replaced.right.value,
        )

    @hg.graph
    def graph(left: hg.TS[int], right: hg.TS[int]) -> hg.TS[tuple[int, ...]]:
        pair = hg.operators.combine[hg.TSB[Pair]](left=left, right=right)
        return observe(pair, pair.copy_with(), pair.copy_with(left=right, right=left))

    assert hg.run_graph(graph, [1, None, 2], [10, 20, None]) == [
        (1, 10, 1, 10, 10, 1),
        (1, 20, 1, 20, 20, 1),
        (2, 20, 2, 20, 20, 2),
    ]


def test_copy_with_allows_changing_replacement_for_a_constant_bundle():
    @hg.schema
    class Pair:
        left: hg.TS[int]
        right: hg.TS[int]

    @hg.compute_node
    def observe(value: hg.TSB[Pair]) -> hg.TS[tuple[int, int]]:
        return value.left.value, value.right.value

    @hg.graph
    def graph(replacement: hg.TS[int]) -> hg.TS[tuple[int, int]]:
        pair = hg.operators.combine[hg.TSB[Pair]](
            left=hg.operators.const_(1), right=hg.operators.const_(2)
        )
        return observe(pair.copy_with(left=replacement))

    assert hg.run_graph(graph, [10, 20, 30]) == [(10, 2), (20, 2), (30, 2)]


def test_copy_with_accepts_a_literal_replacement_and_keeps_retained_fields_live():
    @hg.schema
    class Pair:
        left: hg.TS[int]
        right: hg.TS[int]

    @hg.compute_node
    def observe(value: hg.TSB[Pair]) -> hg.TS[tuple[int, int]]:
        return value.left.value, value.right.value

    @hg.graph
    def graph(right: hg.TS[int]) -> hg.TS[tuple[int, int]]:
        pair = hg.operators.combine[hg.TSB[Pair]](left=hg.operators.const_(1), right=right)
        return observe(pair.copy_with(left=10))

    assert hg.run_graph(graph, [100, 200]) == [(10, 100), (10, 200)]


def test_copy_with_infers_tuple_replacement_from_tsb_field_type():
    @hg.schema
    class Pair:
        numbers: hg.TS[tuple[int, ...]]
        count: hg.TS[int]

    @hg.compute_node
    def observe(value: hg.TSB[Pair]) -> hg.TS[tuple[tuple[int, ...], int]]:
        return value.numbers.value, value.count.value

    @hg.graph
    def graph(pair: hg.TSB[Pair]) -> hg.TS[tuple[tuple[int, ...], int]]:
        return observe(pair.copy_with(numbers=(8, 9)))

    assert hg.run_graph(graph, [{"numbers": (1, 2), "count": 3}]) == [((8, 9), 3)]


def test_copy_with_dispatches_an_extension_scalar_bundle_to_the_engine_overload():
    from hgraph._hg_test_extension import export_native_pair_schema

    class NativePair:
        def __init__(self, value):
            self.value = value

    export_native_pair_schema(NativePair)

    @hg.source_node
    def source() -> hg.TS[hg.Bundle[NativePair]]:
        return NativePair(4)

    @hg.compute_node
    def observe(value: hg.TS[hg.Bundle[NativePair]]) -> hg.TS[int]:
        return value.value.value

    @hg.graph
    def graph() -> hg.TS[int]:
        return observe(source().copy_with(value=9))

    assert hg.run_graph(graph) == [9]


def test_copy_with_projects_reference_bundle_across_a_graph_boundary():
    @hg.schema
    class Pair:
        left: hg.TS[int]
        right: hg.TS[int]

    @hg.compute_node
    def reference(value: hg.REF[hg.TSB[Pair]]) -> hg.REF[hg.TSB[Pair]]:
        return value.value

    @hg.graph
    def replace_reference(value: hg.REF[hg.TSB[Pair]], replacement: hg.TS[int]) -> hg.TSB[Pair]:
        return value.copy_with(left=replacement)

    @hg.compute_node
    def observe(original: hg.TSB[Pair], updated: hg.TSB[Pair]) -> hg.TS[tuple[int, int, int]]:
        return original.left.value, updated.left.value, updated.right.value

    @hg.graph
    def graph(left: hg.TS[int], right: hg.TS[int], replacement: hg.TS[int]) -> hg.TS[tuple[int, int, int]]:
        pair = hg.operators.combine[hg.TSB[Pair]](left=left, right=right)
        return observe(pair, replace_reference(reference(pair), replacement))

    assert hg.run_graph(graph, [1, None, None], [100, 200, None], [10, None, 30]) == [
        (1, 10, 100),
        (1, 10, 200),
        (1, 30, 200),
    ]


def test_copy_with_preserves_a_generic_dataclass_schema_across_a_graph_boundary():
    @dataclass(frozen=True)
    class Pair[ITEM]:
        selected: ITEM
        retained: ITEM

    @hg.graph
    def replace(value: hg.TSB[Pair[int]], replacement: hg.TS[int]) -> hg.TSB[Pair[int]]:
        return value.copy_with(selected=replacement)

    @hg.compute_node
    def observe(original: hg.TSB[Pair[int]], updated: hg.TSB[Pair[int]]) -> hg.TS[tuple[int, int, int]]:
        return original.selected.value, updated.selected.value, updated.retained.value

    @hg.graph
    def graph(selected: hg.TS[int], retained: hg.TS[int], replacement: hg.TS[int]) -> hg.TS[tuple[int, int, int]]:
        pair = hg.operators.combine[hg.TSB[Pair[int]]](selected=selected, retained=retained)
        return observe(pair, replace(pair, replacement))

    assert hg.run_graph(graph, [1, None, None], [100, 200, None], [10, None, 30]) == [
        (1, 10, 100),
        (1, 10, 200),
        (1, 30, 200),
    ]


def test_copy_with_forwards_inherited_fields_in_schema_order():
    @dataclass(frozen=True)
    class Measurement:
        value: hg.TS[int]

    @dataclass(frozen=True)
    class Quantity(Measurement):
        unit: hg.TS[int]

    @hg.compute_node
    def observe(original: hg.TSB[Quantity], updated: hg.TSB[Quantity], reordered: hg.TSB[Quantity]) -> hg.TS[
        tuple[int, int, int, int, int, int]
    ]:
        return (
            original.value.value,
            original.unit.value,
            updated.value.value,
            updated.unit.value,
            reordered.value.value,
            reordered.unit.value,
        )

    @hg.graph
    def graph(
        value: hg.TS[int], unit: hg.TS[int], replacement_value: hg.TS[int], replacement_unit: hg.TS[int]
    ) -> hg.TS[tuple[int, int, int, int, int, int]]:
        pair = hg.operators.combine[hg.TSB[Quantity]](unit=unit, value=value)
        updated = pair.copy_with(unit=replacement_unit)
        reordered = pair.copy_with(unit=replacement_unit, value=replacement_value)

        assert list(hg.reflection.fields(pair)) == ["value", "unit"]
        assert list(hg.reflection.fields(updated)) == ["value", "unit"]
        assert list(hg.reflection.fields(reordered)) == ["value", "unit"]
        return observe(pair, updated, reordered)

    assert hg.run_graph(graph, [1, None, 2], [10, None, None], [100, None, None], [1000, None, 3000]) == [
        (1, 10, 1, 1000, 100, 1000),
        None,
        (2, 10, 2, 3000, 100, 3000),
    ]


def test_copy_with_free_bundle_does_not_add_a_runtime_node():
    @hg.schema
    class Pair:
        left: hg.TS[int]
        right: hg.TS[int]

    @hg.source_node
    def source() -> hg.TS[int]:
        return 1

    @hg.graph
    def direct() -> hg.TSB[Pair]:
        value = source()
        return hg.operators.combine[hg.TSB[Pair]](left=value, right=value)

    @hg.graph
    def copied() -> hg.TSB[Pair]:
        value = source()
        pair = hg.operators.combine[hg.TSB[Pair]](left=value, right=value)
        return pair.copy_with(left=value)

    direct_paths = compiled_wiring_paths(direct._native_definition)
    copied_paths = compiled_wiring_paths(copied._native_definition)

    assert len(direct_paths) == len(copied_paths) == 1
    assert all(any("/source[" in path for path in paths) for paths in (direct_paths, copied_paths))
