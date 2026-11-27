from typing import Annotated, TypeVar

import hgraph as hg
import pytest


def test_cast_preserves_valid_items_annotation():
    @hg.graph
    def keys(values: Annotated[hg.TSD[int, hg.TS[int]], hg.valid_items]) -> hg.TSS[int]:
        casted = hg.operators.cast[hg.TSD[int, hg.TS[int]]](values)
        return hg.operators.keys_(casted)

    updates = [{1: hg.INVALID, 2: 20}, {1: 10}, {2: hg.INVALID}, {1: hg.REMOVE}]

    assert hg.run_graph(keys, updates) == [
        hg.SetDelta(added={2}),
        hg.SetDelta(added={1}),
        hg.SetDelta(removed={2}),
        hg.SetDelta(removed={1}),
    ]


def test_cast_preserves_optional_annotation():
    @hg.compute_node
    def required(value: hg.TS[int]) -> hg.TS[int]:
        return value.value

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[int]:
        return required(hg.operators.cast[hg.TS[int]](hg.opt(value)))

    with pytest.raises(ValueError, match="an opt-qualified argument requires an optional input parameter"):
        hg.run_graph(graph, [1])


def test_cast_rejects_an_unresolved_partial_target():
    SCALAR = TypeVar("SCALAR")

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[int]:
        return hg.operators.cast[hg.TS[SCALAR]](value)

    with pytest.raises(ValueError, match="cast requires a resolved target type"):
        hg.run_graph(graph, [1])


@hg.schema
class DowncastBase:
    name: str


@hg.schema
class DowncastDerived(DowncastBase):
    value: int


@hg.schema
class DowncastOther(DowncastBase):
    value: float


def test_downcast_invalidates_mismatched_values_and_revalidates():
    @hg.graph
    def graph(value: hg.TS[hg.Bundle[DowncastBase]]) -> hg.TS[hg.Bundle[DowncastDerived]]:
        return hg.operators.downcast[hg.TS[hg.Bundle[DowncastDerived]]](value)

    derived = DowncastDerived("DERIVED", 42)
    other = DowncastOther("OTHER", 2.5)
    assert hg.run_graph(graph, [other, hg.INVALID, derived, other, derived]) == [
        None,
        None,
        derived,
        None,
        derived,
    ]


def test_downcast_python_keywords_preserve_optional_annotation():
    @hg.compute_node
    def required(value: hg.TS[hg.Bundle[DowncastDerived]]) -> hg.TS[int]:
        return value.value.value

    @hg.graph
    def graph(value: hg.TS[hg.Bundle[DowncastBase]]) -> hg.TS[int]:
        return required(
            hg.operators.downcast[hg.TS[hg.Bundle[DowncastDerived]]](unchecked=True, value=hg.opt(value))
        )

    with pytest.raises(ValueError, match="an opt-qualified argument requires an optional input parameter"):
        hg.run_graph(graph, [DowncastDerived("DERIVED", 42)])


def test_downcast_unchecked_accepts_a_matching_value():
    @hg.graph
    def graph(value: hg.TS[hg.Bundle[DowncastBase]]) -> hg.TS[hg.Bundle[DowncastDerived]]:
        return hg.operators.downcast[hg.TS[hg.Bundle[DowncastDerived]]](value, unchecked=True)

    derived = DowncastDerived("DERIVED", 42)
    assert hg.run_graph(graph, [derived]) == [derived]
