import pytest
from typing import TypeVar

import hgraph as hg


def test_explicit_none_overrides_an_optional_scalar_default():
    @hg.graph
    def add(value: hg.TS[int], offset: int | None = 7) -> hg.TS[int]:
        return value + (offset if offset is not None else 0)

    @hg.graph
    def omitted(value: hg.TS[int]) -> hg.TS[int]:
        return add(value)

    @hg.graph
    def absent(value: hg.TS[int]) -> hg.TS[int]:
        return add(value, offset=None)

    assert hg.run_graph(omitted, [3, 8]) == [10, 15]
    assert hg.run_graph(absent, [3, 8]) == [3, 8]


def test_none_does_not_constrain_a_generic_optional_scalar_inferred_elsewhere():
    @hg.graph
    def add[VALUE](value: hg.TS[VALUE], offset: VALUE | None) -> hg.TS[VALUE]:
        return value if offset is None else value + offset

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[int]:
        return add(value, offset=None)

    assert hg.run_graph(graph, [3, 8]) == [3, 8]


def test_none_is_rejected_for_required_and_unresolved_scalar_types():
    @hg.graph
    def required(value: int) -> hg.TS[int]:
        return hg.operators.const_(value)

    @hg.graph
    def unresolved[VALUE](value: VALUE | None) -> hg.TS[VALUE]:
        return hg.operators.const_(value)

    with pytest.raises((TypeError, ValueError)):
        hg.run_graph(required, value=None)

    with pytest.raises((TypeError, ValueError)):
        hg.run_graph(unresolved, value=None)


def test_none_reaches_optional_python_node_inputs_and_defaults():
    @hg.node
    def optional_value(value: int | None = None) -> int:
        return value if value is not None else 4

    @hg.graph
    def explicit_absence() -> hg.TS[int]:
        return optional_value(value=None)

    @hg.graph
    def omitted_default() -> hg.TS[int]:
        return optional_value()

    assert hg.run_graph(explicit_absence) == [4]
    assert hg.run_graph(omitted_default) == [4]

    @hg.node
    def generic_optional[VALUE](value: VALUE | None, trigger: VALUE) -> VALUE:
        return trigger if value is None else value

    @hg.graph
    def inferred_from_trigger(trigger: hg.TS[int]) -> hg.TS[int]:
        return generic_optional(value=None, trigger=trigger)

    assert hg.run_graph(inferred_from_trigger, [3, 8]) == [3, 8]


def test_untyped_absence_does_not_choose_between_optional_scalar_overloads():
    VALUE = TypeVar("VALUE")

    @hg.operator(type_params=(VALUE,))
    def choose(value: VALUE | None) -> hg.TS[str]: ...

    @choose.overload
    @hg.compute_node
    def integer(value: int | None) -> hg.TS[str]:
        return "integer"

    @choose.overload
    @hg.compute_node
    def floating(value: float | None) -> hg.TS[str]:
        return "floating"

    @hg.graph
    def graph() -> hg.TS[str]:
        return choose(None)

    with pytest.raises(ValueError, match="(?i)ambiguous"):
        hg.run_graph(graph)
