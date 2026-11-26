import hgraph as hg
import pytest
from typing import Optional


@hg.schema
class SeriesRecord:
    ratio: hg.TS[float]
    count: hg.TS[int]


@hg.schema
class ScalarRecord:
    count: int
    ratio: float


@hg.schema
class OptionalScalarRecord:
    count: int
    ratio: Optional[float]


@hg.schema
class AllOptionalScalarRecord:
    ratio: Optional[float]


@hg.schema
class NestedScalarRecord:
    head: tuple[int, ...]
    tail: tuple[int, ...]


@hg.schema
class NestedSeriesRecord:
    head: hg.TS[tuple[int, ...]]
    tail: hg.TS[tuple[int, ...]]


def test_combine_captures_mixed_scalars_and_time_series_in_a_tsl():
    @hg.graph
    def combine(first: hg.TS[int], last: hg.TS[int]) -> hg.TSL[hg.TS[int], 3]:
        return hg.operators.combine[hg.TSL[hg.TS[int], 3]](first, 5, last)

    assert hg.run_graph(combine, [1, 2], [10, 20]) == [
        {0: 1, 1: 5, 2: 10},
        {0: 2, 2: 20},
    ]

    @hg.compute_node
    def summarize(value: hg.TSB[SeriesRecord]) -> hg.TS[float]:
        return value.count.value + value.ratio.value

    @hg.graph
    def combine_named(ratio: hg.TS[float]) -> hg.TS[float]:
        return summarize(hg.operators.combine[hg.TSB[SeriesRecord]](ratio=ratio, count=7))

    assert hg.run_graph(combine_named, [2.5, 3.5]) == [9.5, 10.5]


def test_combine_fills_omitted_tsb_fields():
    @hg.graph
    def combine() -> hg.TSB[SeriesRecord]:
        return hg.operators.combine[hg.TSB[SeriesRecord]](count=7)

    assert hg.run_graph(combine) == [{"count": 7}]


def test_combine_builds_scalar_lists_with_required_and_optional_values():
    @hg.graph
    def combine(required: hg.TS[int], optional: hg.TS[int]) -> hg.TS[tuple[int, ...]]:
        return hg.operators.combine[hg.TS[tuple[int, ...]]](required, hg.opt(optional), 7)

    assert hg.run_graph(
        combine,
        [1, 2, hg.INVALID, 4],
        [2, hg.INVALID, 5, None],
    ) == [(1, 2, 7), (2, 7), None, (4, 5, 7)]


def test_combine_omits_invalid_optional_values_and_can_publish_an_empty_list():
    @hg.graph
    def combine(first: hg.TS[int], second: hg.TS[int]) -> hg.TS[tuple[int, ...]]:
        return hg.operators.combine[hg.TS[tuple[int, ...]]](hg.opt(first), hg.opt(second))

    assert hg.run_graph(combine, [hg.INVALID, 1, hg.INVALID], [hg.INVALID, None, 2]) == [
        None,
        (1,),
        (2,),
    ]


def test_combine_snapshots_scalar_only_required_values():
    @hg.graph
    def combine() -> hg.TS[tuple[int, ...]]:
        return hg.operators.combine[hg.TS[tuple[int, ...]]](1, 2)

    assert hg.run_graph(combine) == [(1, 2)]


def test_combine_preserves_string_and_nested_collection_item_types():
    @hg.graph
    def strings(value: hg.TS[str]) -> hg.TS[tuple[str, ...]]:
        return hg.operators.combine[hg.TS[tuple[str, ...]]](value, "tail")

    @hg.graph
    def nested(
        value: hg.TS[tuple[int, ...]], tail: hg.TS[tuple[int, ...]]
    ) -> hg.TS[tuple[tuple[int, ...], ...]]:
        return hg.operators.combine[hg.TS[tuple[tuple[int, ...], ...]]](value, tail)

    assert hg.run_graph(strings, ["a", "hello"]) == [("a", "tail"), ("hello", "tail")]
    assert hg.run_graph(nested, [(1, 2), (5,)], [(3, 4)]) == [((1, 2), (3, 4)), ((5,), (3, 4))]

    @hg.graph
    def nested_with_scalar(value: hg.TS[tuple[int, ...]]) -> hg.TS[tuple[tuple[int, ...], ...]]:
        return hg.operators.combine[hg.TS[tuple[tuple[int, ...], ...]]](value, (3, 4), ())

    assert hg.run_graph(nested_with_scalar, [(1, 2), (5,)]) == [
        ((1, 2), (3, 4), ()),
        ((5,), (3, 4), ()),
    ]

    @hg.graph
    def nested_optional(value: hg.TS[tuple[int, ...]]) -> hg.TS[tuple[tuple[int, ...], ...]]:
        return hg.operators.combine[hg.TS[tuple[tuple[int, ...], ...]]](hg.opt(value), (3, 4))

    @hg.graph
    def nested_inner(
        value: hg.TS[tuple[int, ...]], tail: tuple[int, ...]
    ) -> hg.TS[tuple[tuple[int, ...], ...]]:
        return hg.operators.combine[hg.TS[tuple[tuple[int, ...], ...]]](value, tail)

    @hg.graph
    def nested_forwarded(value: hg.TS[tuple[int, ...]]) -> hg.TS[tuple[tuple[int, ...], ...]]:
        return nested_inner(value, (3, 4))

    assert hg.run_graph(nested_optional, [hg.INVALID, (5,)]) == [((3, 4),), ((5,), (3, 4))]
    assert hg.run_graph(nested_forwarded, [(1, 2)]) == [((1, 2), (3, 4))]


def test_combine_converts_raw_collection_scalars_from_the_destination_type():
    @hg.graph
    def lists(value: hg.TS[tuple[int, ...]]) -> hg.TS[tuple[tuple[int, ...], ...]]:
        return hg.operators.combine[hg.TS[tuple[tuple[int, ...], ...]]](value, [3, 4])

    @hg.graph
    def dictionaries(value: hg.TS[dict[str, int]]) -> hg.TS[tuple[dict[str, int], ...]]:
        return hg.operators.combine[hg.TS[tuple[dict[str, int], ...]]](value, {"tail": 3})

    @hg.graph
    def sets(value: hg.TS[frozenset[int]]) -> hg.TS[tuple[frozenset[int], ...]]:
        return hg.operators.combine[hg.TS[tuple[frozenset[int], ...]]](value, {3, 4})

    assert hg.run_graph(lists, [[1, 2]]) == [((1, 2), (3, 4))]
    assert hg.run_graph(dictionaries, [{"head": 1}]) == [({"head": 1}, {"tail": 3})]
    assert hg.run_graph(sets, [frozenset({1, 2})]) == [(frozenset({1, 2}), frozenset({3, 4}))]


def test_combine_converts_raw_scalars_for_mixed_tsl_tss_and_bundle_outputs():
    @hg.graph
    def mixed_tsl(value: hg.TS[tuple[int, ...]]) -> hg.TSL[hg.TS[tuple[int, ...]], 2]:
        return hg.operators.combine[hg.TSL[hg.TS[tuple[int, ...]], 2]](value, (3, 4))

    @hg.compute_node
    def sum_tss(values: hg.TSS[tuple[int, ...]]) -> hg.TS[int]:
        return sum(sum(item) for item in values.value)

    @hg.graph
    def mixed_tss(value: hg.TS[tuple[int, ...]]) -> hg.TS[int]:
        return sum_tss(hg.operators.combine[hg.TSS[tuple[int, ...]]](value, (3, 4)))

    @hg.compute_node
    def sum_scalar_bundle(source: hg.TS[hg.Bundle[NestedScalarRecord]]) -> hg.TS[int]:
        return sum(source.value.head) + sum(source.value.tail)

    @hg.graph
    def scalar_bundle(value: hg.TS[tuple[int, ...]]) -> hg.TS[int]:
        fields = hg.operators.combine[hg.TS[hg.Bundle[NestedScalarRecord]]](head=value, tail=(3, 4))
        return sum_scalar_bundle(fields)

    @hg.compute_node
    def sum_series_bundle(value: hg.TSB[NestedSeriesRecord]) -> hg.TS[int]:
        return sum(value.head.value) + sum(value.tail.value)

    @hg.graph
    def series_bundle(value: hg.TS[tuple[int, ...]]) -> hg.TS[int]:
        fields = hg.operators.combine[hg.TSB[NestedSeriesRecord]](head=value, tail=(3, 4))
        return sum_series_bundle(fields)

    assert hg.run_graph(mixed_tsl, [(1, 2)]) == [{0: (1, 2), 1: (3, 4)}]
    assert hg.run_graph(mixed_tss, [(1, 2)]) == [10]
    assert hg.run_graph(scalar_bundle, [(1, 2)]) == [10]
    assert hg.run_graph(series_bundle, [(1, 2)]) == [10]


def test_combine_requires_exact_scalar_item_types():
    @hg.graph
    def invalid(value: hg.TS[int]) -> hg.TS[tuple[float, ...]]:
        return hg.operators.combine[hg.TS[tuple[float, ...]]](value, 1)

    with pytest.raises(ValueError):
        hg.run_graph(invalid, [1])

    @hg.graph
    def invalid_scalar_only() -> hg.TS[tuple[float, ...]]:
        return hg.operators.combine[hg.TS[tuple[float, ...]]](1, 2)

    with pytest.raises(ValueError):
        hg.run_graph(invalid_scalar_only)

    @hg.graph
    def invalid_nested_content(value: hg.TS[tuple[int, ...]]) -> hg.TS[tuple[tuple[int, ...], ...]]:
        return hg.operators.combine[hg.TS[tuple[tuple[int, ...], ...]]](value, (3, "bad"))

    with pytest.raises(ValueError):
        hg.run_graph(invalid_nested_content, [(1, 2)])


def test_combine_reconciles_distinct_tss_values_and_supports_an_empty_result():
    @hg.compute_node
    def sum_values(values: hg.TSS[int]) -> hg.TS[int]:
        return sum(values.value)

    @hg.graph
    def combine(first: hg.TS[int], second: hg.TS[int]) -> hg.TS[int]:
        return sum_values(hg.operators.combine[hg.TSS[int]](first, second))

    @hg.graph
    def combine_optional(first: hg.TS[int], second: hg.TS[int]) -> hg.TS[int]:
        return sum_values(hg.operators.combine[hg.TSS[int]](first, hg.opt(second)))

    @hg.graph
    def empty() -> hg.TS[int]:
        return sum_values(hg.operators.combine[hg.TSS[int]]())

    assert hg.run_graph(combine, [1, 1, 2, hg.INVALID, 5], [1, 2, 2, None, 5]) == [1, 3, 2, None, 5]
    assert hg.run_graph(combine_optional, [1, 1, 2, hg.INVALID, 5], [1, 2, hg.INVALID, 3, None]) == [
        1,
        3,
        2,
        None,
        8,
    ]
    assert hg.run_graph(empty) == [0]


def test_combine_builds_scalar_bundles_with_optional_fields():
    @hg.compute_node
    def summarize(value: hg.TS[hg.Bundle[OptionalScalarRecord]]) -> hg.TS[float]:
        return value.value.count + (value.value.ratio or 0.0)

    @hg.graph
    def combine(count: hg.TS[int], ratio: hg.TS[float]) -> hg.TS[float]:
        bundle = hg.operators.combine[hg.TS[hg.Bundle[OptionalScalarRecord]]](
            count=count, ratio=hg.opt(ratio)
        )
        return summarize(bundle)

    @hg.compute_node
    def has_ratio(value: hg.TS[hg.Bundle[AllOptionalScalarRecord]]) -> hg.TS[bool]:
        return value.value.ratio is not None

    @hg.graph
    def empty_bundle() -> hg.TS[bool]:
        return has_ratio(hg.operators.combine[hg.TS[hg.Bundle[AllOptionalScalarRecord]]]())

    assert hg.run_graph(combine, [1, 2, 3, 4], [2.5, None, hg.INVALID, 4.5]) == [3.5, 4.5, 3.0, 8.5]
    assert hg.run_graph(empty_bundle) == [False]


def test_combine_samples_and_follows_a_retargeted_reference_field():
    @hg.compute_node
    def read_count(value: hg.TS[hg.Bundle[OptionalScalarRecord]]) -> hg.TS[int]:
        return value.value.count

    @hg.graph
    def combine(condition: hg.TS[bool], left: hg.TS[int], right: hg.TS[int]) -> hg.TS[int]:
        selected = hg.operators.if_then_else(condition, left, right)
        value = hg.operators.combine[hg.TS[hg.Bundle[OptionalScalarRecord]]](count=selected)
        return read_count(value)

    assert hg.run_graph(combine, [True, True, False, False], [1, 2, 3, 4], [10, 20, 30, 40]) == [
        1,
        2,
        30,
        40,
    ]


def test_combine_rejects_missing_incompatible_and_optional_required_bundle_fields():
    @hg.graph
    def missing(count: hg.TS[int]) -> hg.TS[hg.Bundle[ScalarRecord]]:
        return hg.operators.combine[hg.TS[hg.Bundle[ScalarRecord]]](count=count)

    @hg.graph
    def incompatible(count: hg.TS[int], ratio: hg.TS[int]) -> hg.TS[hg.Bundle[ScalarRecord]]:
        return hg.operators.combine[hg.TS[hg.Bundle[ScalarRecord]]](count=count, ratio=ratio)

    @hg.graph
    def optional_required(count: hg.TS[int], ratio: hg.TS[float]) -> hg.TS[hg.Bundle[ScalarRecord]]:
        return hg.operators.combine[hg.TS[hg.Bundle[ScalarRecord]]](count=hg.opt(count), ratio=ratio)

    with pytest.raises(ValueError):
        hg.run_graph(missing, [1])
    with pytest.raises(ValueError):
        hg.run_graph(incompatible, [1], [2])
    with pytest.raises(ValueError):
        hg.run_graph(optional_required, [1], [2.0])
