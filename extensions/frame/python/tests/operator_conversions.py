from dataclasses import dataclass
from typing import TypeVar

import hgraph as hg
import pytest
from hg_frame import Frame, NativeFrame, TSF

SCHEMA = TypeVar("SCHEMA")
INFERRED_KEY = TypeVar("INFERRED_KEY")
INFERRED_BUNDLE_SCHEMA = TypeVar("INFERRED_BUNDLE_SCHEMA")
INFERRED_TSB_SCHEMA = TypeVar("INFERRED_TSB_SCHEMA")


@dataclass
@hg.schema
class Payload:
    price: float


@dataclass
@hg.schema(metadata={"hg.frame.key": ("id",)})
class Quotes:
    id: int
    price: float


BOUNDED_SCHEMA = TypeVar("BOUNDED_SCHEMA", bound=Quotes)


@dataclass
@hg.schema
class QuoteRow:
    id: int
    price: float


@dataclass
@hg.schema
class SeriesPayload:
    price: hg.TS[float]


@hg.compute_node
def dictionary_snapshot(rows: hg.TSD[int, hg.TS[hg.Bundle[Payload]]]) -> hg.TS[object]:
    return dict(rows.value)


@hg.compute_node
def dictionary_tsb_snapshot(rows: hg.TSD[int, hg.TSB[SeriesPayload]]) -> hg.TS[object]:
    return {
        key: rows[key].price.value if rows[key].price.valid else None
        for key in rows.value
    }


@hg.compute_node(frame="native")
def snapshot_size(value: hg.TS[Frame[Quotes]]) -> hg.TS[int]:
    assert isinstance(value.value, NativeFrame)
    return value.value.size


@hg.graph
def dictionary_frame_dictionary(
    source: hg.TSD[int, hg.TS[hg.Bundle[Payload]]],
) -> hg.TS[object]:
    frame = hg.operators.convert[TSF[Quotes]](source)
    rows = hg.operators.convert[hg.TSD[int, hg.TS[hg.Bundle[Payload]]]](frame)
    return dictionary_snapshot(rows)


@hg.graph
def dictionary_tsb_frame_dictionary(
    source: hg.TSD[int, hg.TSB[SeriesPayload]],
) -> hg.TS[object]:
    frame = hg.operators.convert[TSF[Quotes]](source)
    rows = hg.operators.convert[hg.TSD[int, hg.TSB[SeriesPayload]]](frame)
    return dictionary_tsb_snapshot(rows)


@hg.graph
def dictionary_frame_combine_dictionary(
    source: hg.TSD[int, hg.TS[hg.Bundle[Payload]]],
) -> hg.TS[object]:
    frame = hg.operators.convert[TSF[Quotes]](source)
    rebuilt = hg.operators.combine[TSF[Quotes]](id=frame["id"], price=frame["price"])
    rows = hg.operators.convert[hg.TSD[int, hg.TS[hg.Bundle[Payload]]]](rebuilt)
    return dictionary_snapshot(rows)


@hg.graph
def inferred_dictionary_frame_combine_size(
    source: hg.TSD[int, hg.TS[hg.Bundle[Payload]]],
) -> hg.TS[int]:
    frame = hg.operators.convert[TSF[Quotes]](source)
    rebuilt = hg.operators.combine[TSF[SCHEMA]](id=frame["id"], price=frame["price"])
    return hg.operators.len_(rebuilt)


@hg.graph
def collect_snapshot_roundtrip(identifier: hg.TS[int], price: hg.TS[float]) -> hg.TS[int]:
    row = hg.operators.combine[hg.TS[hg.Bundle[QuoteRow]]](id=identifier, price=price)
    frame = hg.operators.collect[TSF[Quotes]](row)
    snapshot = hg.operators.convert[hg.TS[Frame[Quotes]]](frame)
    restored = hg.operators.convert[TSF[BOUNDED_SCHEMA]](snapshot)
    final_snapshot = hg.operators.convert[hg.TS[Frame[Quotes]]](restored)
    return snapshot_size(final_snapshot)


@hg.graph
def collect_inferred_schema(identifier: hg.TS[int], price: hg.TS[float]) -> hg.TS[int]:
    row = hg.operators.combine[hg.TS[hg.Bundle[QuoteRow]]](id=identifier, price=price)
    frame = hg.operators.collect[TSF[SCHEMA]](row)
    return hg.operators.len_(frame)


@hg.compute_node(frame="native")
def generic_snapshot_size(value: hg.TS[Frame[SCHEMA]]) -> hg.TS[int]:
    return value.value.size


@hg.compute_node
def tuple_dictionary_snapshot(
    rows: hg.TSD[tuple[int, str], hg.TS[hg.Bundle[Payload]]],
) -> hg.TS[object]:
    return dict(rows.value)


@hg.graph
def inferred_dictionary_frame_sizes(
    rows: hg.TSD[int, hg.TS[hg.Bundle[Payload]]],
) -> hg.TS[int]:
    left = hg.operators.convert[TSF[SCHEMA]](rows, key_names="left_id")
    right = hg.operators.convert[TSF[SCHEMA]](rows, key_names="right_id")
    return hg.operators.len_(left) + hg.operators.len_(right)


@hg.graph
def inferred_dictionary_snapshot_size(
    rows: hg.TSD[int, hg.TS[hg.Bundle[Payload]]],
) -> hg.TS[int]:
    frame = hg.operators.convert[TSF[SCHEMA]](rows, key_names="instrument_id")
    snapshot = hg.operators.convert[hg.TS[Frame[SCHEMA]]](frame)
    return generic_snapshot_size(snapshot)


@hg.graph
def tuple_dictionary_roundtrip(
    rows: hg.TSD[tuple[int, str], hg.TS[hg.Bundle[Payload]]],
) -> hg.TS[object]:
    frame = hg.operators.convert[TSF[SCHEMA]](rows, key_names=("account", "venue"))
    rebuilt = hg.operators.convert[hg.TSD[tuple[int, str], hg.TS[hg.Bundle[Payload]]]](frame)
    return tuple_dictionary_snapshot(rebuilt)


@hg.graph
def inferred_frame_dictionary_sizes(
    source: hg.TSD[int, hg.TS[hg.Bundle[Payload]]],
) -> hg.TS[int]:
    frame = hg.operators.convert[TSF[Quotes]](source)
    bundle_rows = hg.operators.convert[
        hg.TSD[INFERRED_KEY, hg.TS[hg.Bundle[INFERRED_BUNDLE_SCHEMA]]]
    ](frame)
    tsb_rows = hg.operators.convert[
        hg.TSD[INFERRED_KEY, hg.TSB[INFERRED_TSB_SCHEMA]]
    ](frame)
    return hg.operators.len_(bundle_rows) + hg.operators.len_(tsb_rows)


@hg.graph
def invalid_bounded_dictionary_frame_size(
    rows: hg.TSD[int, hg.TS[hg.Bundle[Payload]]],
) -> hg.TS[int]:
    frame = hg.operators.convert[TSF[BOUNDED_SCHEMA]](rows, key_names="id")
    return hg.operators.len_(frame)


assert hg.run_graph(dictionary_frame_dictionary, [
    {1: Payload(10.0), 2: Payload(20.0)},
    {1: Payload(11.0), 2: hg.REMOVE},
    {3: Payload(30.0)},
]) == [
    {1: Payload(10.0), 2: Payload(20.0)},
    {1: Payload(11.0)},
    {1: Payload(11.0), 3: Payload(30.0)},
]
assert hg.run_graph(dictionary_frame_combine_dictionary, [
    {1: Payload(10.0), 2: Payload(20.0)},
    {1: Payload(11.0), 2: hg.REMOVE},
    {3: Payload(30.0)},
    hg.INVALID,
    {4: Payload(40.0)},
]) == [
    {1: Payload(10.0), 2: Payload(20.0)},
    {1: Payload(11.0)},
    {1: Payload(11.0), 3: Payload(30.0)},
    None,
    {4: Payload(40.0)},
]
assert hg.run_graph(inferred_dictionary_frame_combine_size, [
    {1: Payload(10.0), 2: Payload(20.0)},
    {1: Payload(11.0), 2: hg.REMOVE},
    {3: Payload(30.0)},
    hg.INVALID,
    {4: Payload(40.0)},
]) == [2, 1, 2, None, 1]
assert hg.run_graph(dictionary_tsb_frame_dictionary, [
    {1: {"price": 10.0}, 2: {"price": 20.0}},
    {1: {"price": hg.INVALID}, 2: hg.REMOVE},
    {1: {"price": 11.0}},
]) == [
    {1: 10.0, 2: 20.0},
    {1: None},
    {1: 11.0},
]
assert hg.run_graph(collect_snapshot_roundtrip, [1, 1, 2], [10.0, 11.0, 20.0]) == [1, 1, 2]
assert hg.run_graph(collect_inferred_schema, [1, 1, 2], [10.0, 11.0, 20.0]) == [1, 2, 3]
assert hg.run_graph(inferred_dictionary_frame_sizes, [
    {1: Payload(10.0)},
    {1: Payload(11.0), 2: Payload(20.0)},
]) == [2, 4]
assert hg.run_graph(inferred_dictionary_snapshot_size, [
    {1: Payload(10.0)},
    {1: Payload(11.0), 2: Payload(20.0)},
]) == [1, 2]
assert hg.run_graph(tuple_dictionary_roundtrip, [
    {(1, "X"): Payload(10.0), (2, "Y"): Payload(20.0)},
    {(1, "X"): Payload(11.0)},
]) == [
    {(1, "X"): Payload(10.0), (2, "Y"): Payload(20.0)},
    {(1, "X"): Payload(11.0), (2, "Y"): Payload(20.0)},
]
assert hg.run_graph(inferred_frame_dictionary_sizes, [
    {1: Payload(10.0), 2: Payload(20.0)},
    {1: Payload(11.0), 2: hg.REMOVE},
]) == [4, 2]
with pytest.raises(ValueError) as error:
    hg.run_graph(invalid_bounded_dictionary_frame_size, [{1: Payload(10.0)}])
assert str(error.value).splitlines()[0] == (
    "cannot wire operator 'convert': invalid wiring-template result: the graph result does not satisfy its output declaration"
)
