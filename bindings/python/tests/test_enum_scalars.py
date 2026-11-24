from enum import Enum, Flag, IntEnum, IntFlag, auto
from typing import TypeVar

import pytest

import hgraph as hg
from hgraph._hg_test_extension import export_native_enum


class Side(Enum):
    BUY = -2
    SELL = 7


class SideCode(IntEnum):
    BUY = -2
    SELL = 7


class AliasedSide(Enum):
    BUY = 1
    BID = 1
    SELL = 2


class SignedBoundaryCode(IntEnum):
    MIN = -(1 << 63)
    MAX = (1 << 63) - 1


class WideSide(Enum):
    MAX = (1 << 64) - 1


class TextCode(Enum):
    BUY = "buy"


class Permission(Flag):
    READ = auto()
    WRITE = auto()


class IntPermission(IntFlag):
    READ = auto()
    WRITE = auto()


def test_integer_enum_and_int_enum_values_are_nominal_scalars():
    @hg.graph
    def side_identity(value: hg.TS[Side]) -> hg.TS[Side]:
        return value

    @hg.graph
    def int_enum_identity(value: hg.TS[SideCode]) -> hg.TS[SideCode]:
        return value

    @hg.graph
    def wide_identity(value: hg.TS[WideSide]) -> hg.TS[WideSide]:
        return value

    @hg.graph
    def signed_boundary_identity(value: hg.TS[SignedBoundaryCode]) -> hg.TS[SignedBoundaryCode]:
        return value

    assert hg.run_graph(side_identity, [Side.BUY, Side.SELL]) == [Side.BUY, Side.SELL]
    assert hg.run_graph(int_enum_identity, [SideCode.BUY, SideCode.SELL]) == [SideCode.BUY, SideCode.SELL]
    assert hg.run_graph(wide_identity, [WideSide.MAX]) == [WideSide.MAX]
    assert hg.run_graph(signed_boundary_identity, [SignedBoundaryCode.MIN, SignedBoundaryCode.MAX]) == [
        SignedBoundaryCode.MIN,
        SignedBoundaryCode.MAX,
    ]


def test_integer_enum_aliases_roundtrip_as_the_canonical_member():
    @hg.graph
    def identity(value: hg.TS[AliasedSide]) -> hg.TS[AliasedSide]:
        return value

    result = hg.run_graph(identity, [AliasedSide.BID])
    assert result == [AliasedSide.BUY]
    assert result[0] is AliasedSide.BUY


def test_same_named_python_enum_classes_keep_distinct_scalar_identity():
    first = Enum("Direction", {"UP": -3, "DOWN": 8}, module=__name__)
    second = Enum("Direction", {"UP": -3, "DOWN": 8}, module=__name__)

    @hg.graph
    def first_identity(value: hg.TS[first]) -> hg.TS[first]:
        return value

    @hg.graph
    def second_identity(value: hg.TS[second]) -> hg.TS[second]:
        return value

    first_value = first.UP
    second_value = second.UP
    assert hg.run_graph(first_identity, [first_value]) == [first_value]
    assert hg.run_graph(second_identity, [second_value]) == [second_value]
    assert type(hg.run_graph(second_identity, [second_value])[0]) is second


def test_enum_bound_typevars_are_independent_and_match_different_enum_classes():
    LEFT = TypeVar("LEFT", bound=Enum)
    RIGHT = TypeVar("RIGHT", bound=Enum)

    @hg.graph
    def select_left(left: hg.TS[LEFT], right: hg.TS[RIGHT]) -> hg.TS[LEFT]:
        return left

    @hg.graph
    def graph(left: hg.TS[Side], right: hg.TS[SideCode]) -> hg.TS[Side]:
        return select_left(left, right)

    assert hg.run_graph(graph, [Side.BUY], [SideCode.SELL]) == [Side.BUY]

    SAME = TypeVar("SAME", bound=Enum)

    @hg.graph
    def select_same(left: hg.TS[SAME], right: hg.TS[SAME]) -> hg.TS[SAME]:
        return left

    @hg.graph
    def mismatched_same_typevar(left: hg.TS[Side], right: hg.TS[SideCode]) -> hg.TS[Side]:
        return select_same(left, right)

    with pytest.raises(ValueError):
        hg.run_graph(mismatched_same_typevar, [Side.BUY], [SideCode.SELL])


def test_enum_values_roundtrip_in_collections_and_schema_fields():
    @hg.graph
    def list_identity(value: hg.TS[tuple[Side, ...]]) -> hg.TS[tuple[Side, ...]]:
        return value

    @hg.graph
    def dict_identity(value: hg.TS[dict[Side, int]]) -> hg.TS[dict[Side, int]]:
        return value

    @hg.compute_node
    def set_size(values: hg.TSS[Side]) -> hg.TS[int]:
        return len(values.value)

    @hg.graph
    def set_graph(values: hg.TSS[Side]) -> hg.TS[int]:
        return set_size(values)

    @hg.schema
    class Trade:
        side: Side
        quantity: int

    @hg.graph
    def bundle_identity(value: hg.TS[hg.Bundle[Trade]]) -> hg.TS[hg.Bundle[Trade]]:
        return value

    assert hg.run_graph(list_identity, [(Side.BUY, Side.SELL)]) == [(Side.BUY, Side.SELL)]
    assert hg.run_graph(dict_identity, [{Side.BUY: 12, Side.SELL: 4}]) == [{Side.BUY: 12, Side.SELL: 4}]
    assert hg.run_graph(set_graph, [{Side.BUY, Side.SELL}]) == [2]
    trade = Trade(Side.SELL, 15)
    result = hg.run_graph(bundle_identity, [trade])
    assert type(result[0]) is Trade
    assert result == [trade]


def test_integer_enum_mapping_is_strict_and_native_export_uses_cpp_enum_runtime():
    class NativeSide(Enum):
        UP = -3
        DOWN = 8
        BUY = UP
        SELL = DOWN

    export_native_enum(NativeSide)

    @hg.graph
    def identity(value: hg.TS[NativeSide]) -> hg.TS[NativeSide]:
        return value

    assert hg.run_graph(identity, [NativeSide.BUY, NativeSide.SELL]) == [NativeSide.BUY, NativeSide.SELL]

    with pytest.raises(TypeError, match="enum value is not compatible"):
        hg.run_graph(identity, [1])

    class OtherSide(Enum):
        BUY = -3
        SELL = 8

    with pytest.raises(TypeError, match="enum value is not compatible"):
        hg.run_graph(identity, [OtherSide.BUY])

    @hg.compute_node
    def dictionary_total(value: hg.TSD[NativeSide, hg.TS[int]]) -> hg.TS[int]:
        return sum(value.value.values())

    @hg.graph
    def dictionary_graph(value: hg.TSD[NativeSide, hg.TS[int]]) -> hg.TS[int]:
        return dictionary_total(value)

    @hg.compute_node
    def set_count(value: hg.TSS[NativeSide]) -> hg.TS[int]:
        return len(value.value)

    @hg.graph
    def set_graph(value: hg.TSS[NativeSide]) -> hg.TS[int]:
        return set_count(value)

    assert hg.run_graph(dictionary_graph, [{NativeSide.BUY: 3}]) == [3]
    assert hg.run_graph(set_graph, [{NativeSide.BUY}]) == [1]
    with pytest.raises(TypeError, match="enum value is not compatible"):
        hg.run_graph(dictionary_graph, [{OtherSide.BUY: 3}])
    with pytest.raises(TypeError, match="enum value is not compatible"):
        hg.run_graph(set_graph, [{OtherSide.BUY}])

    class IncompatibleSide(Enum):
        UP = -3
        DOWN = 9

    with pytest.raises(ValueError, match="members do not match"):
        export_native_enum(IncompatibleSide)


def test_string_enums_and_flags_keep_python_object_fallback():
    @hg.graph
    def text_identity(value: hg.TS[TextCode]) -> hg.TS[TextCode]:
        return value

    @hg.graph
    def permission_identity(value: hg.TS[Permission]) -> hg.TS[Permission]:
        return value

    @hg.graph
    def int_permission_identity(value: hg.TS[IntPermission]) -> hg.TS[IntPermission]:
        return value

    assert hg.run_graph(text_identity, [TextCode.BUY])[0] is TextCode.BUY
    assert hg.run_graph(permission_identity, [Permission.READ | Permission.WRITE]) == [
        Permission.READ | Permission.WRITE
    ]
    assert hg.run_graph(int_permission_identity, [IntPermission.READ | IntPermission.WRITE]) == [
        IntPermission.READ | IntPermission.WRITE
    ]


def test_int_enum_missing_member_roundtrips_through_native_conversion():
    class OpenCode(IntEnum):
        ONE = 1

        @classmethod
        def _missing_(cls, value):
            if value != 0:
                return None
            member = int.__new__(cls, value)
            member._name_ = "ZERO"
            member._value_ = value
            return member

    @hg.graph
    def to_enum(value: hg.TS[int]) -> hg.TS[OpenCode]:
        return hg.operators.convert[hg.TS[OpenCode]](value)

    @hg.graph
    def identity(value: hg.TS[OpenCode]) -> hg.TS[OpenCode]:
        return value

    converted = hg.run_graph(to_enum, [0])
    assert converted[0].value == 0
    assert converted[0].name == "ZERO"
    assert hg.run_graph(identity, converted) == converted


def test_integer_enum_values_outside_native_width_raise_during_discovery():
    Huge = Enum("Huge", {"VALUE": 1 << 80}, module=__name__)

    with pytest.raises(OverflowError, match="fit a 64-bit"):
        hg._scalar_type(Huge)

    Mixed = Enum("Mixed", {"NUMBER": 1, "TEXT": "text"}, module=__name__)
    with pytest.raises(ValueError, match="all have integer values"):
        hg._scalar_type(Mixed)

    MixedWidth = Enum("MixedWidth", {"NEGATIVE": -1, "UNSIGNED": 1 << 63}, module=__name__)
    with pytest.raises(OverflowError, match="one signed or unsigned 64-bit"):
        hg._scalar_type(MixedWidth)
