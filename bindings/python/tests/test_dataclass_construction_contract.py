from dataclasses import InitVar, dataclass, field
from itertools import count
from typing import Generic, TypeVar

import pytest

import hgraph as hg


def test_dataclass_scalar_construction_from_fields():
    @dataclass(frozen=True)
    class Event:
        value: int
        label: str

    @hg.graph
    def construct(value: hg.TS[int], label: hg.TS[str]) -> hg.TS[Event]:
        return hg.operators.combine[hg.TS[Event]](value=value, label=label)

    assert hg.run_graph(construct, [10, 20], ["open", "close"]) == [
        Event(10, "open"),
        Event(20, "close"),
    ]


def test_dataclass_scalar_construction_resolves_fields_from_multiple_generic_bases():
    ITEM = TypeVar("ITEM")

    @dataclass(frozen=True)
    class Left(Generic[ITEM]):
        left: ITEM

    @dataclass(frozen=True)
    class Right(Generic[ITEM]):
        right: ITEM

    @dataclass(frozen=True)
    class Combined(Left[int], Right[str]):
        label: bool

    @hg.graph
    def construct(left: hg.TS[int], right: hg.TS[str], label: hg.TS[bool]) -> hg.TS[Combined]:
        return hg.operators.combine[hg.TS[Combined]](left=left, right=right, label=label)

    assert hg.run_graph(construct, [3], ["r"], [True]) == [Combined(left=3, right="r", label=True)]

    @hg.graph
    def invalid(left: hg.TS[str], right: hg.TS[str], label: hg.TS[bool]) -> hg.TS[Combined]:
        return hg.operators.combine[hg.TS[Combined]](left=left, right=right, label=label)

    with pytest.raises((TypeError, ValueError)):
        hg.run_graph(invalid, ["wrong"], ["r"], [True])


def test_dataclass_scalar_construction_resolves_parameters_from_a_specialized_generic_base():
    @dataclass(frozen=True)
    class Root[ITEM]:
        values: tuple[ITEM, ...]

    @dataclass(frozen=True)
    class Middle[ITEM](Root[tuple[ITEM, ...]]):
        item: ITEM

    @dataclass(frozen=True)
    class Leaf(Middle[int]):
        label: str

    @hg.graph
    def construct(values: hg.TS[tuple[tuple[int, ...], ...]], item: hg.TS[int], label: hg.TS[str]) -> hg.TS[Leaf]:
        return hg.operators.combine[hg.TS[Leaf]](values=values, item=item, label=label)

    expected = Leaf(values=((1, 2), (3,)), item=4, label="x")
    assert hg.run_graph(construct, [((1, 2), (3,))], [4], ["x"]) == [expected]

    @hg.graph
    def invalid(values: hg.TS[tuple[tuple[str, ...], ...]], item: hg.TS[int], label: hg.TS[str]) -> hg.TS[Leaf]:
        return hg.operators.combine[hg.TS[Leaf]](values=values, item=item, label=label)

    with pytest.raises((TypeError, ValueError)):
        hg.run_graph(invalid, [(("wrong",),)], [4], ["x"])


def test_dataclass_scalar_construction_preserves_a_custom_constructor_input_type():
    @dataclass(init=False)
    class Event:
        value: int

        def __init__(self, value: str):
            self.value = int(value)

    @hg.graph
    def construct(value: hg.TS[str]) -> hg.TS[Event]:
        return hg.operators.combine[hg.TS[Event]](value=value)

    assert hg.run_graph(construct, ["7", "11"]) == [Event("7"), Event("11")]

    @hg.graph
    def invalid(value: hg.TS[int]) -> hg.TS[Event]:
        return hg.operators.combine[hg.TS[Event]](value=value)

    with pytest.raises((TypeError, ValueError)):
        hg.run_graph(invalid, [7])


def test_dataclass_scalar_construction_preserves_a_mixin_constructor_input_type():
    class Mixin:
        def __init__(self, value: str):
            self.value = value

    @dataclass(init=False)
    class Event(Mixin):
        value: int

    @hg.graph
    def construct(value: hg.TS[str]) -> hg.TS[Event]:
        return hg.operators.combine[hg.TS[Event]](value=value)

    assert hg.run_graph(construct, ["7", "11"]) == [Event("7"), Event("11")]

    @hg.graph
    def invalid(value: hg.TS[int]) -> hg.TS[Event]:
        return hg.operators.combine[hg.TS[Event]](value=value)

    with pytest.raises((TypeError, ValueError)):
        hg.run_graph(invalid, [7])


def test_dataclass_scalar_construction_resolves_inherited_generic_initvars_and_descriptors():
    class Derived:
        def __get__(self, instance, owner=None):
            return self if instance is None else instance.__dict__.get("derived", 0)

        def __set__(self, instance, value):
            instance.__dict__["derived"] = value

    @dataclass
    class Root[ITEM]:
        raw: InitVar[ITEM]
        derived: InitVar[ITEM] = Derived()
        total: int = field(init=False)

        def __post_init__(self, raw, derived):
            self.total = raw + derived

    @dataclass
    class Event(Root[int]):
        label: str = "event"

    @hg.graph
    def construct(raw: hg.TS[int], derived: hg.TS[int]) -> hg.TS[Event]:
        return hg.operators.combine[hg.TS[Event]](raw=raw, derived=derived)

    assert hg.run_graph(construct, [2, 5], [3, 7]) == [
        Event(2, 3),
        Event(5, 7),
    ]

    @hg.graph
    def invalid(raw: hg.TS[str], derived: hg.TS[int]) -> hg.TS[Event]:
        return hg.operators.combine[hg.TS[Event]](raw=raw, derived=derived)

    with pytest.raises((TypeError, ValueError)):
        hg.run_graph(invalid, ["wrong"], [3])


def test_dataclass_scalar_construction_resolves_an_inherited_generic_custom_constructor():
    ITEM = TypeVar("ITEM")

    @dataclass(init=False)
    class Root(Generic[ITEM]):
        value: ITEM

        def __init__(self, raw: ITEM):
            self.value = raw

    @dataclass(init=False)
    class Leaf(Root[int]):
        pass

    @hg.graph
    def construct(raw: hg.TS[int]) -> hg.TS[Leaf]:
        return hg.operators.combine[hg.TS[Leaf]](raw=raw)

    assert hg.run_graph(construct, [3, 7]) == [Leaf(3), Leaf(7)]

    @hg.graph
    def invalid(raw: hg.TS[str]) -> hg.TS[Leaf]:
        return hg.operators.combine[hg.TS[Leaf]](raw=raw)

    with pytest.raises((TypeError, ValueError)):
        hg.run_graph(invalid, ["wrong"])

    @dataclass(init=False)
    class WrappedRoot(Generic[ITEM]):
        value: tuple[ITEM, ...]

        def __init__(self, value: ITEM):
            self.value = (value,)

    @dataclass(init=False)
    class WrappedLeaf(WrappedRoot[int]):
        pass

    @hg.graph
    def construct_wrapped(value: hg.TS[int]) -> hg.TS[WrappedLeaf]:
        return hg.operators.combine[hg.TS[WrappedLeaf]](value=value)

    assert hg.run_graph(construct_wrapped, [3, 7]) == [WrappedLeaf(3), WrappedLeaf(7)]

    @hg.graph
    def invalid_wrapped(value: hg.TS[str]) -> hg.TS[WrappedLeaf]:
        return hg.operators.combine[hg.TS[WrappedLeaf]](value=value)

    with pytest.raises((TypeError, ValueError)):
        hg.run_graph(invalid_wrapped, ["wrong"])


def test_dataclass_scalar_construction_combines_scalar_and_time_series_arguments():
    @dataclass(frozen=True)
    class Event:
        value: int
        category: str

    @hg.graph
    def construct(value: hg.TS[int]) -> hg.TS[Event]:
        return hg.operators.combine[hg.TS[Event]](value, category="open")

    assert hg.run_graph(construct, [10, 20]) == [Event(10, "open"), Event(20, "open")]


def test_dataclass_scalar_construction_schedules_scalar_only_node_on_graph_start():
    @dataclass(frozen=True)
    class Event:
        value: int
        label: str

    @hg.graph
    def construct() -> hg.TS[Event]:
        return hg.operators.combine[hg.TS[Event]](value=10, label="open")

    assert hg.run_graph(construct) == [Event(10, "open")]


def test_dataclass_scalar_construction_with_defaults_schedules_on_graph_start():
    @dataclass(frozen=True)
    class Event:
        value: int = 10
        label: str = "open"

    @hg.graph
    def construct() -> hg.TS[Event]:
        return hg.operators.combine[hg.TS[Event]]()

    assert hg.run_graph(construct) == [Event()]


def test_dataclass_constructor_uses_optional_field_default_and_accepts_explicit_none():
    @dataclass(frozen=True)
    class Event:
        value: int | None = 7

    @hg.graph
    def defaulted() -> hg.TS[Event]:
        return hg.operators.combine[hg.TS[Event]]()

    @hg.graph
    def absent() -> hg.TS[Event]:
        return hg.operators.combine[hg.TS[Event]](value=None)

    assert hg.run_graph(defaulted) == [Event(7)]
    assert hg.run_graph(absent) == [Event(None)]


def test_dataclass_scalar_construction_accepts_heterogeneous_positional_fields():
    @dataclass(frozen=True)
    class Event:
        value: int
        label: str

    @hg.graph
    def construct(value: hg.TS[int], label: hg.TS[str]) -> hg.TS[Event]:
        return hg.operators.combine[hg.TS[Event]](value, label)

    assert hg.run_graph(construct, [10, 20], ["open", "close"]) == [
        Event(10, "open"),
        Event(20, "close"),
    ]


def test_dataclass_scalar_construction_uses_custom_init_signature_for_init_false_field():
    @dataclass
    class Event:
        value: int = field(init=False)

        def __init__(self, value: int):
            self.value = value

    @hg.graph
    def construct(value: hg.TS[int]) -> hg.TS[Event]:
        return hg.operators.combine[hg.TS[Event]](value=value)

    assert hg.run_graph(construct, [10, 20]) == [Event(10), Event(20)]


def test_dataclass_scalar_construction_uses_declared_defaults():
    @dataclass(frozen=True)
    class Event:
        value: int
        category: str = "unknown"

    @hg.graph
    def construct(value: hg.TS[int]) -> hg.TS[Event]:
        return hg.operators.combine[hg.TS[Event]](value=value)

    assert hg.run_graph(construct, [10, 20]) == [Event(10), Event(20)]


def test_dataclass_scalar_construction_calls_default_factory_per_tick():
    ids = count(1)

    @dataclass(frozen=True)
    class Event:
        value: int
        unique_id: int = field(default_factory=ids.__next__)

    @hg.graph
    def construct(value: hg.TS[int]) -> hg.TS[Event]:
        return hg.operators.combine[hg.TS[Event]](value=value)

    assert hg.run_graph(construct, [10, 20]) == [Event(10, 1), Event(20, 2)]


def test_dataclass_scalar_construction_uses_initvar_and_post_init():
    @dataclass(frozen=True)
    class Amount:
        raw: InitVar[int]
        value: int = field(init=False)

        def __post_init__(self, raw):
            object.__setattr__(self, "value", raw * 2)

    @hg.graph
    def construct(raw: hg.TS[int]) -> hg.TS[Amount]:
        return hg.operators.combine[hg.TS[Amount]](raw=raw)

    actual = hg.run_graph(construct, [2, 5])

    assert actual == [Amount(2), Amount(5)]
    assert [value.value for value in actual] == [4, 10]


def test_dataclass_scalar_construction_keeps_an_omitted_descriptor_initvar_computed():
    default = object()

    class Derived:
        def __set_name__(self, owner, name):
            self.name = name

        def __get__(self, instance, owner=None):
            if instance is None:
                return default
            return instance.__dict__.get(self.name, instance.value * 2)

        def __set__(self, instance, value):
            if value is not default:
                instance.__dict__[self.name] = value

    @dataclass
    class Event:
        value: int
        derived: InitVar[int] = Derived()

        def __post_init__(self, derived):
            self.derived = derived

    assert Event(2).derived == 4

    @hg.graph
    def construct(value: hg.TS[int]) -> hg.TS[int]:
        event = hg.operators.combine[hg.TS[Event]](value=value)
        return hg.operators.getattr(event, "derived")

    assert hg.run_graph(construct, [2, 5]) == [4, 10]


def test_dataclass_scalar_construction_forwards_explicit_descriptor_initvar_override():
    default = object()

    class Derived:
        def __set_name__(self, owner, name):
            self.name = name

        def __get__(self, instance, owner=None):
            if instance is None:
                return default
            return instance.__dict__.get(self.name, instance.value * 2)

        def __set__(self, instance, value):
            if value is not default:
                instance.__dict__[self.name] = value

    @dataclass
    class Event:
        value: int
        derived: InitVar[int] = Derived()

        def __post_init__(self, derived):
            self.derived = derived

    assert Event(2, 20).derived == 20

    @hg.graph
    def construct(value: hg.TS[int], derived: hg.TS[int]) -> hg.TS[Event]:
        return hg.operators.combine[hg.TS[Event]](value=value, derived=derived)

    actual = hg.run_graph(construct, [2, 5], [20, 50])

    assert [event.derived for event in actual] == [20, 50]


def test_dataclass_scalar_construction_uses_custom_init_post_init_behavior():
    @dataclass
    class Event:
        value: int
        scaled: int = field(init=False)

        def __init__(self, value: int):
            self.value = value
            self.scaled = value * 3

        def __post_init__(self):
            self.scaled = self.value * 2

    @hg.graph
    def construct(value: hg.TS[int]) -> hg.TS[Event]:
        return hg.operators.combine[hg.TS[Event]](value=value)

    actual = hg.run_graph(construct, [2, 5])

    assert actual == [Event(2), Event(5)]
    assert [event.scaled for event in actual] == [6, 15]


def test_dataclass_scalar_construction_binds_positional_only_and_keyword_only_parameters():
    @dataclass(init=False)
    class Event:
        value: int
        label: str

        def __init__(self, value: int, /, *, label: str):
            self.value = value
            self.label = label

    @hg.graph
    def construct(value: hg.TS[int], label: hg.TS[str]) -> hg.TS[Event]:
        return hg.operators.combine[hg.TS[Event]](value, label=label)

    assert hg.run_graph(construct, [10, 20], ["open", "close"]) == [
        Event(10, label="open"),
        Event(20, label="close"),
    ]


def test_dataclass_scalar_construction_reports_missing_constructor_arguments():
    @dataclass(frozen=True)
    class Event:
        value: int
        label: str

    @hg.graph
    def invalid(value: hg.TS[int]) -> hg.TS[Event]:
        return hg.operators.combine[hg.TS[Event]](value=value)

    with pytest.raises((TypeError, ValueError), match="label"):
        hg.run_graph(invalid, [10])


def test_dataclass_scalar_construction_rejects_init_false_fields():
    @dataclass(frozen=True)
    class Amount:
        value: int
        doubled: int = field(init=False, default=0)

    @hg.graph
    def invalid(value: hg.TS[int]) -> hg.TS[Amount]:
        return hg.operators.combine[hg.TS[Amount]](value=value, doubled=value)

    with pytest.raises((TypeError, ValueError), match="doubled"):
        hg.run_graph(invalid, [2])


def test_invalid_supplied_time_series_does_not_use_a_constructor_default():
    @dataclass(frozen=True)
    class Event:
        value: int
        scale: int = 99

    @hg.graph
    def construct(value: hg.TS[int], scale: hg.TS[int]) -> hg.TS[Event]:
        return hg.operators.combine[hg.TS[Event]](value=value, scale=scale)

    assert hg.run_graph(construct, [1, 2, 3], [None, 10, None]) == [
        None,
        Event(2, 10),
        Event(3, 10),
    ]


def test_dataclass_scalar_construction_rejects_incompatible_constructor_argument_types():
    @dataclass(frozen=True)
    class Event:
        value: int

    @hg.graph
    def invalid(value: hg.TS[str]) -> hg.TS[Event]:
        return hg.operators.combine[hg.TS[Event]](value=value)

    with pytest.raises((TypeError, ValueError)):
        hg.run_graph(invalid, ["wrong"])


def test_dataclass_scalar_construction_resolves_quoted_constructor_annotation():
    @dataclass(init=False)
    class Event:
        value: int

        def __init__(self, value: "int"):
            self.value = value

    @hg.graph
    def construct(value: hg.TS[int]) -> hg.TS[Event]:
        return hg.operators.combine[hg.TS[Event]](value=value)

    assert hg.run_graph(construct, [2, 5]) == [Event(2), Event(5)]


def test_dataclass_conversion_rejects_missing_required_initvar():
    @dataclass(frozen=True)
    class Amount:
        raw: InitVar[int]
        value: int

    @hg.graph
    def invalid(value: hg.TSB[Amount]) -> hg.TS[Amount]:
        return hg.operators.convert[hg.TS[Amount]](value)

    with pytest.raises((TypeError, ValueError), match="raw"):
        hg.run_graph(invalid, [{"value": 5}])
