from dataclasses import InitVar, dataclass, field

import pytest

import hgraph as hg


@dataclass(frozen=True)
class Record:
    values: tuple[int, ...]
    count: int


@hg.source_node
def source() -> hg.TS[Record]:
    return Record((1, 2), 3)


@hg.compute_node
def observe(value: hg.TS[Record]) -> hg.TS[tuple[tuple[int, ...], int]]:
    return tuple(value.value.values), value.value.count


def test_copy_with_python_dataclass_snapshots_collection_replacements():
    @hg.graph
    def graph(replacement: hg.TS[tuple[int, ...]]) -> hg.TS[Record]:
        return source().copy_with(values=replacement)

    result = hg.run_graph(graph, [(8, 9)])
    assert result[0] == Record((8, 9), 3)
    assert result[0].values == (8, 9)


def test_copy_with_python_dataclass_infers_tuple_replacement_from_field_type():
    @hg.graph
    def graph() -> hg.TS[tuple[tuple[int, ...], int]]:
        return observe(source().copy_with(values=(8, 9)))

    assert hg.run_graph(graph) == [((8, 9), 3)]


def test_copy_with_const_dataclass_and_scalar_replacement_keeps_const_guarantee():
    @hg.graph
    def graph() -> hg.TS[Record, hg.const_]:
        return hg.operators.const_(Record((1, 2), 3)).copy_with(count=4)

    assert hg.run_graph(graph) == [Record((1, 2), 4)]


def test_copy_with_scalar_bundle_infers_tuple_replacement_from_field_type():
    @hg.schema
    @dataclass(frozen=True)
    class RecordBundle:
        values: tuple[int, ...]
        count: int

    @hg.source_node
    def source_bundle() -> hg.TS[hg.Bundle[RecordBundle]]:
        return RecordBundle((1, 2), 3)

    @hg.compute_node
    def observe_bundle(value: hg.TS[hg.Bundle[RecordBundle]]) -> hg.TS[tuple[tuple[int, ...], int]]:
        return tuple(value.value.values), value.value.count

    @hg.graph
    def graph() -> hg.TS[tuple[tuple[int, ...], int]]:
        return observe_bundle(source_bundle().copy_with(values=(8, 9)))

    assert hg.run_graph(graph) == [((8, 9), 3)]


def test_copy_with_python_dataclass_rejects_init_false_fields_at_wiring():
    @dataclass(frozen=True)
    class WithCachedValue:
        value: int
        cached: int = field(default=0, init=False)

    @hg.graph
    def invalid(value: hg.TS[WithCachedValue], replacement: hg.TS[int]) -> hg.TS[WithCachedValue]:
        return value.copy_with(cached=replacement)

    with pytest.raises(ValueError, match="init=False"):
        hg.run_graph(invalid, [WithCachedValue(1)], [2])


def test_copy_with_python_dataclass_rejects_required_initvar_at_wiring():
    @dataclass(frozen=True)
    class WithToken:
        count: int
        token: InitVar[int]

    @hg.graph
    def invalid(value: hg.TS[WithToken], replacement: hg.TS[int]) -> hg.TS[WithToken]:
        return value.copy_with(count=replacement)

    with pytest.raises(ValueError, match="token"):
        hg.run_graph(invalid, [WithToken(1, 2)], [3])


def test_copy_with_python_dataclass_accepts_value_field_as_method_and_operator_argument():
    @dataclass(frozen=True)
    class HasValue:
        value: int
        other: int

    @hg.graph
    def method(value: hg.TS[HasValue], replacement: hg.TS[int]) -> hg.TS[HasValue]:
        return value.copy_with(value=replacement)

    @hg.graph
    def operator(value: hg.TS[HasValue], replacement: hg.TS[int]) -> hg.TS[HasValue]:
        return hg.operators.copy_with(value, value=replacement)

    assert hg.run_graph(method, [HasValue(1, 2)], [3]) == [HasValue(3, 2)]
    assert hg.run_graph(operator, [HasValue(1, 2)], [3]) == [HasValue(3, 2)]


def test_copy_with_method_dispatches_to_a_registered_graph_overload():
    @dataclass(frozen=True)
    class LocalRecord:
        value: int

    @hg.source_node
    def source() -> hg.TS[LocalRecord]:
        return LocalRecord(1)

    @hg.compute_node
    def replace_value(value: hg.TS[LocalRecord], replacement: hg.TS[int]) -> hg.TS[LocalRecord]:
        return LocalRecord(replacement.value + 1)

    @hg.graph(overloads=hg.operators.copy_with)
    def copy_local_record(
        value: hg.TS[LocalRecord], /, **replacements: hg.TSB[hg.TS_SCHEMA]
    ) -> hg.TS[LocalRecord]:
        return replace_value(value, replacements["value"])

    @hg.graph
    def graph() -> hg.TS[LocalRecord]:
        return source().copy_with(value=9)

    assert hg.run_graph(graph) == [LocalRecord(10)]
