from dataclasses import dataclass, make_dataclass
from datetime import datetime
import os
import subprocess
import sys
import textwrap
from typing import Generic, TypeVar

import hgraph as hg
import pytest
from hgraph import TS, TSB, TSD, TSL
from hgraph.operators import combine
from hgraph.reflection import fields

from hg_adaptors.stream import (
    Data,
    Stream,
    StreamStatus,
    combine_status_messages,
    combine_status_messages_,
    combine_statuses,
    merge_join,
    reduce_status_messages,
    reduce_statuses,
    register_status_message_pattern,
)


def test_stream_flattens_a_python_dataclass_payload():
    @dataclass(frozen=True)
    class Quote:
        price: float
        origin: str

    stream_type = TSB[Stream[Quote]]

    @hg.graph
    def make_stream(price: TS[float]) -> stream_type:
        return combine[stream_type](
            status=StreamStatus.OK,
            status_msg="",
            price=price,
            origin="exchange",
        )

    assert hg.run_graph(make_stream, [12.5]) == [{
        "status": StreamStatus.OK,
        "status_msg": "",
        "price": 12.5,
        "origin": "exchange",
    }]


def test_data_and_stream_schemas_keep_payload_fields_in_order():
    assert tuple(fields(TSB[Data[int]]).items()) == (
        ("values", TS[int]),
        ("timestamp", TS[datetime]),
    )
    assert tuple(fields(TSB[Stream[Data[int]]]).items()) == (
        ("status", TS[StreamStatus]),
        ("status_msg", TS[str]),
        ("values", TS[int]),
        ("timestamp", TS[datetime]),
    )


@pytest.mark.parametrize("field_name", ["status", "status_msg"])
def test_stream_rejects_payload_fields_that_conflict_with_status(field_name):
    payload = make_dataclass("Payload", [(field_name, str)])

    with pytest.raises(ValueError, match="cannot use the names"):
        Stream[payload]


def test_stream_flattens_an_engine_schema_with_a_collection_field():
    @hg.schema
    class Payload:
        readings: tuple[int, ...]

    stream_type = TSB[Stream[Payload]]

    @hg.graph
    def identity(value: stream_type) -> stream_type:
        return value

    result = hg.run_graph(identity, [{
        "status": StreamStatus.OK,
        "status_msg": "",
        "readings": (4, 8),
    }])

    assert result == [{
        "status": StreamStatus.OK,
        "status_msg": "",
        "readings": (4, 8),
    }]


def test_stream_keeps_nested_dictionary_and_list_payload_fields():
    @hg.schema
    class Payload:
        by_source: TSD[str, TS[int]]
        levels: TSL[TS[int], 2]

    stream_type = TSB[Stream[Payload]]

    @hg.graph
    def identity(value: stream_type) -> stream_type:
        return value

    assert hg.run_graph(identity, [
        {
            "status": StreamStatus.OK,
            "status_msg": "",
            "by_source": {"a": 1, "b": 2},
            "levels": {0: 10, 1: 20},
        },
        {
            "status": StreamStatus.STALE,
            "status_msg": "delayed",
            "by_source": {"a": hg.REMOVE, "c": 3},
            "levels": {1: 30},
        },
    ]) == [
        {
            "status": StreamStatus.OK,
            "status_msg": "",
            "by_source": {"a": 1, "b": 2},
            "levels": {0: 10, 1: 20},
        },
        {
            "status": StreamStatus.STALE,
            "status_msg": "delayed",
            "by_source": {"a": hg.REMOVE, "c": 3},
            "levels": {1: 30},
        },
    ]


def test_status_message_and_origin_operators():
    @hg.graph
    def statuses(first: TS[StreamStatus], second: TS[StreamStatus]) -> TS[StreamStatus]:
        return combine_statuses(first, second)

    @hg.graph
    def messages(first: TS[str], second: TS[str]) -> TS[str]:
        return combine_status_messages(first, second)

    @hg.graph
    def origins(first: TS[str], second: TS[str]) -> TS[str]:
        return merge_join(first, second, "/")

    assert hg.run_graph(
        statuses,
        [StreamStatus.OK, StreamStatus.ERROR],
        [StreamStatus.STALE, StreamStatus.WAITING],
    ) == [StreamStatus.STALE, StreamStatus.ERROR]
    assert hg.run_graph(messages, ["failed a"], ["failed b"]) == ["failed a; failed b"]
    assert hg.run_graph(origins, ["west/east"], ["east/north"]) == ["east/north/west"]
    assert combine_status_messages_("failed a", "failed a") == "failed a"


def test_merge_join_invalidates_when_both_inputs_are_invalid_and_revalidates():
    @hg.graph
    def origins(first: TS[str], second: TS[str]) -> TS[str]:
        return merge_join(first, second, "/")

    result = hg.run_graph(
        origins,
        ["west/east", None, hg.INVALID, "", "north"],
        ["east/north", hg.INVALID, hg.INVALID, hg.INVALID, "south"],
    )

    assert result.event_count == 5
    assert [value for _, value in result.events] == ["east/north/west", "west/east", None, "", "north/south"]


def test_registered_message_patterns_combine_identifiers():
    register_status_message_pattern(r"Stream source (\w+) failed")

    assert combine_status_messages_("Stream source A failed", "Stream source B failed") == (
        "Stream source A, B failed"
    )


def test_collection_reductions_use_current_valid_items():
    @hg.graph
    def statuses(values: TSD[int, TS[StreamStatus]]) -> TS[StreamStatus]:
        return reduce_statuses(values)

    @hg.graph
    def messages(values: TSD[int, TS[str]]) -> TS[str]:
        return reduce_status_messages(values)

    assert hg.run_graph(statuses, [
        {1: StreamStatus.OK, 2: StreamStatus.ERROR},
        {2: hg.REMOVE},
        {2: StreamStatus.ERROR},
        {1: hg.REMOVE, 2: hg.REMOVE},
        {2: StreamStatus.STALE},
    ]) == [
        StreamStatus.ERROR,
        StreamStatus.OK,
        StreamStatus.ERROR,
        StreamStatus.WAITING,
        StreamStatus.STALE,
    ]
    assert hg.run_graph(messages, [{1: "failed a", 2: "failed b"}, {1: hg.REMOVE}]) == [
        "failed a; failed b",
        "failed b",
    ]


def test_status_reduction_skips_invalid_dictionary_items():
    @hg.graph
    def status(values: TSD[int, TS[StreamStatus]]) -> TS[StreamStatus]:
        return reduce_statuses(values)

    assert hg.run_graph(status, [
        {1: StreamStatus.ERROR, 2: StreamStatus.OK},
        {1: hg.INVALID},
    ]) == [StreamStatus.ERROR, StreamStatus.OK]


def test_status_reduction_handles_empty_and_invalid_fixed_list_items():
    @hg.graph
    def status(values: TSL[TS[StreamStatus], 2]) -> TS[StreamStatus]:
        return reduce_statuses(values)

    @hg.graph
    def messages(values: TSL[TS[str], 2]) -> TS[str]:
        return reduce_status_messages(values)

    @hg.graph
    def make_values(first: TS[StreamStatus], second: TS[StreamStatus]) -> TS[StreamStatus]:
        values = combine[TSL[TS[StreamStatus], 2]](first, second)
        return reduce_statuses(values)

    assert hg.run_graph(status, [
        {0: StreamStatus.OK, 1: StreamStatus.ERROR},
        {1: hg.INVALID},
        {0: hg.INVALID},
    ]) == [StreamStatus.ERROR, StreamStatus.OK, StreamStatus.WAITING]
    assert hg.run_graph(make_values, [StreamStatus.ERROR, hg.INVALID], [StreamStatus.OK, hg.INVALID]) == [
        StreamStatus.ERROR,
        StreamStatus.WAITING,
    ]
    assert hg.run_graph(messages, [
        {0: "failed a", 1: "failed b"},
        {0: hg.INVALID},
        {1: hg.INVALID},
    ]) == ["failed a; failed b", "failed b", ""]


def test_generic_stream_resolves_to_a_concrete_payload_schema():
    VALUE = TypeVar("VALUE")

    @dataclass(frozen=True)
    class Quote(Generic[VALUE]):
        price: VALUE

    @hg.graph
    def generic(value: TSB[Stream[Data[Quote[VALUE]]]]) -> TSB[Stream[Data[Quote[VALUE]]]]:
        return value

    @hg.graph
    def concrete(value: TSB[Stream[Data[Quote[int]]]]) -> TSB[Stream[Data[Quote[int]]]]:
        return generic(value)

    quote = Quote[int](12)
    timestamp = datetime(2026, 1, 1)
    result = hg.run_graph(concrete, [{
        "status": StreamStatus.OK,
        "status_msg": "",
        "values": quote,
        "timestamp": timestamp,
    }])
    assert result == [{
        "status": StreamStatus.OK,
        "status_msg": "",
        "values": quote,
        "timestamp": timestamp,
    }]
    assert result[0]["values"] is quote


def test_generic_stream_forwards_data_with_two_type_variables():
    KEY = TypeVar("KEY")
    VALUE = TypeVar("VALUE")

    @dataclass(frozen=True)
    class Quote(Generic[VALUE]):
        price: VALUE

    @dataclass(frozen=True)
    class Pair(Generic[KEY, VALUE]):
        key: KEY
        value: VALUE

    @hg.graph
    def generic(value: TSB[Stream[Data[Pair[KEY, VALUE]]]]) -> TSB[Stream[Data[Pair[KEY, VALUE]]]]:
        return value

    @hg.graph
    def concrete(value: TSB[Stream[Data[Pair[str, int]]]]) -> TSB[Stream[Data[Pair[str, int]]]]:
        return generic(value)

    timestamp = datetime(2026, 1, 1)
    pair = Pair("id", 12)
    value = {"status": StreamStatus.OK, "status_msg": "", "values": pair, "timestamp": timestamp}
    result = hg.run_graph(concrete, [value])

    assert result == [value]
    assert result[0]["values"] is pair

    quote_schema = Data[Quote[int]]._native_schema
    pair_schema = Data[Pair[str, int]]._native_schema
    assert "Quote" in quote_schema.qualified_name
    assert "Pair" in pair_schema.qualified_name
    assert quote_schema.qualified_name != pair_schema.qualified_name


def test_generic_stream_forwards_data_with_a_scalar_type_variable():
    VALUE = TypeVar("VALUE")

    @hg.graph
    def generic(value: TSB[Stream[Data[VALUE]]]) -> TSB[Stream[Data[VALUE]]]:
        return value

    @hg.graph
    def concrete(value: TSB[Stream[Data[int]]]) -> TSB[Stream[Data[int]]]:
        return generic(value)

    timestamp = datetime(2026, 1, 1)
    value = {"status": StreamStatus.OK, "status_msg": "", "values": 12, "timestamp": timestamp}
    assert hg.run_graph(concrete, [value]) == [value]


def test_schema_use_shuts_down_without_nanobind_leak_warnings():
    script = textwrap.dedent(
        """
        from dataclasses import dataclass
        from hg_adaptors.stream import Data, Stream
        from hgraph import TSB

        @dataclass(frozen=True)
        class Payload:
            value: int

        TSB[Data[int]]
        TSB[Stream[Data[int]]]
        TSB[Stream[Payload]]
        """
    )
    result = subprocess.run(
        [sys.executable, "-c", script],
        capture_output=True,
        text=True,
        env=os.environ.copy(),
        check=False,
    )

    assert result.returncode == 0, result.stderr
    assert "nanobind: leaked" not in result.stderr
