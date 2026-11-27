from dataclasses import dataclass
from datetime import date, datetime
from typing import Annotated, Generic, TypeVar

import hgraph as hg
import hg_frame
from hg_frame import Frame, NativeFrame, TSF


@hg.schema
class Quote:
    size: int


@hg.schema
class Trade:
    price: float


@hg.schema
class Other:
    label: str


@hg.schema
class TemporalQuote:
    day: date
    timestamp: datetime


assert Frame[TemporalQuote].is_resolved
assert TSF[TemporalQuote].is_resolved
assert NativeFrame is hg_frame.NativeFrame
assert hg.reflection.fields(TemporalQuote) == {"day": date, "timestamp": datetime}


@dataclass(frozen=True)
class PlainTemporalQuote:
    day: date
    timestamp: datetime


assert Frame[PlainTemporalQuote].is_resolved
assert TSF[PlainTemporalQuote].is_resolved
assert list(hg.reflection.fields(PlainTemporalQuote).items()) == [("day", date), ("timestamp", datetime)]


assert Frame[Quote].is_resolved
assert not Frame[Quote].is_time_series
assert Frame[Quote] == Frame[Quote]
assert Frame[Quote._native_schema] == Frame[Quote]
assert TSF[Quote].is_resolved
assert TSF[Quote].is_time_series
assert TSF[Quote] == TSF[Quote]
assert TSF[Quote._native_schema] == TSF[Quote]

assert not Frame[hg.TS_SCHEMA].is_resolved
assert not TSF[hg.TS_SCHEMA].is_resolved
schema_marker = hg._schema_projection(hg.TS_SCHEMA, "scalar")
assert schema_marker == hg._schema_projection(hg.TS_SCHEMA, "time_series")
assert hg._type_accepts(Frame[hg.TS_SCHEMA], Frame[Quote])
assert hg._type_accepts(TSF[hg.TS_SCHEMA], TSF[Quote])
assert hg.TSB[hg.TS_SCHEMA].schema_type == schema_marker
assert hg._type_accepts(hg.TSB[hg.TS_SCHEMA], hg.TSB[Quote])

SCHEMA = TypeVar("SCHEMA", Quote, Trade)
hg.resolve_schemas(Other)
scalar_projection = hg._schema_projection(SCHEMA, "scalar")
time_series_projection = hg._schema_projection(SCHEMA, "time_series")
assert scalar_projection.is_schema
assert time_series_projection.is_schema
assert scalar_projection != time_series_projection
assert hg._type_accepts(scalar_projection, Quote._native_schema)
assert hg._type_accepts(scalar_projection, Trade._native_schema)
assert not hg._type_accepts(scalar_projection, Other._native_schema)
assert hg._type_accepts(time_series_projection, Quote._native_time_series_schema)
assert hg._type_accepts(time_series_projection, Trade._native_time_series_schema)
assert not hg._type_accepts(time_series_projection, Other._native_time_series_schema)
assert hg._type_accepts(Frame[SCHEMA], Frame[Quote])
assert hg._type_accepts(Frame[SCHEMA], Frame[Trade])
assert not hg._type_accepts(Frame[SCHEMA], Frame[Other])
assert hg._type_accepts(TSF[SCHEMA], TSF[Quote])
assert hg._type_accepts(TSF[SCHEMA], TSF[Trade])
assert not hg._type_accepts(TSF[SCHEMA], TSF[Other])

TSB_FIRST = TypeVar("TSB_FIRST", Quote, Trade)
tsb_first = hg.TSB[TSB_FIRST]
frame_after_tsb = TSF[TSB_FIRST]
assert tsb_first.schema_type == hg._schema_projection(TSB_FIRST, "time_series")
assert frame_after_tsb.is_time_series

TSF_FIRST = TypeVar("TSF_FIRST", Quote, Trade)
frame_first = TSF[TSF_FIRST]
tsb_after_frame = hg.TSB[TSF_FIRST]
assert frame_first.is_time_series
assert tsb_after_frame.schema_type == hg._schema_projection(TSF_FIRST, "time_series")

BOUNDED = TypeVar("BOUNDED", bound=Quote)
assert Frame[BOUNDED] == Frame[BOUNDED]
assert hg._type_accepts(Frame[BOUNDED], Frame[Quote])
assert not hg._type_accepts(Frame[BOUNDED], Frame[Trade])
assert hg._type_accepts(TSF[BOUNDED], TSF[Quote])
assert not hg._type_accepts(TSF[BOUNDED], TSF[Trade])

UNBOUNDED = TypeVar("UNBOUNDED")
assert hg._native_type(UNBOUNDED).is_type_variable
assert not hg._native_type(UNBOUNDED).is_time_series
assert hg._type_accepts(Frame[UNBOUNDED], Frame[Quote])
assert hg._type_accepts(TSF[UNBOUNDED], TSF[Quote])

INVALID = TypeVar("INVALID", bound=int)
try:
    Frame[INVALID]
except TypeError:
    pass
else:
    raise AssertionError("Frame accepted a TypeVar that is not bounded by schemas")


@dataclass(frozen=True)
class TimedValueBase[ITEM]:
    timestamp: ITEM


@dataclass(frozen=True)
class TimedValue(TimedValueBase[str]):
    value: float


@dataclass(frozen=True)
class OtherValue:
    label: str


@dataclass(frozen=True)
class DerivedTimedValue(TimedValue):
    source: str


assert Frame[TimedValue].is_resolved
assert not Frame[TimedValue].is_time_series
assert list(hg.reflection.fields(TimedValue).items()) == [("timestamp", str), ("value", float)]
assert list(hg.reflection.fields(TimedValueBase[int]).items()) == [("timestamp", int)]
assert list(hg.reflection.fields(DerivedTimedValue).items()) == [
    ("timestamp", str),
    ("value", float),
    ("source", str),
]


@hg.graph
def timed_value_identity(value: hg.TS[TimedValue]) -> hg.TS[TimedValue]:
    return value


timed_value = TimedValue("12:00", 4.5)
timed_value_result = hg.run_graph(timed_value_identity, [timed_value])
assert len(timed_value_result) == 1 and timed_value_result[0] is timed_value

DATA_CLASS_SCHEMA = TypeVar("DATA_CLASS_SCHEMA", bound=TimedValue)
assert not Frame[DATA_CLASS_SCHEMA].is_time_series
assert hg._type_accepts(Frame[DATA_CLASS_SCHEMA], Frame[TimedValue])
assert hg._type_accepts(Frame[DATA_CLASS_SCHEMA], Frame[DerivedTimedValue])
assert not hg._type_accepts(Frame[DATA_CLASS_SCHEMA], Frame[OtherValue])
assert hg._type_accepts(TSF[DATA_CLASS_SCHEMA], TSF[TimedValue])
assert hg._type_accepts(TSF[DATA_CLASS_SCHEMA], TSF[DerivedTimedValue])
assert not hg._type_accepts(TSF[DATA_CLASS_SCHEMA], TSF[OtherValue])
assert hg._type_accepts(hg.TSB[DATA_CLASS_SCHEMA], hg.TSB[TimedValue])
assert not hg._type_accepts(hg.TSB[DATA_CLASS_SCHEMA], hg.TSB[OtherValue])


def dataclass_tsb_then_frame(series: hg.TSB[DATA_CLASS_SCHEMA], frame: Frame[DATA_CLASS_SCHEMA]) -> hg.TS[int]:
    return 0


def dataclass_frame_then_tsb(frame: Frame[DATA_CLASS_SCHEMA], series: hg.TSB[DATA_CLASS_SCHEMA]) -> hg.TS[int]:
    return 0


DATA_CLASS_CHOICE = TypeVar("DATA_CLASS_CHOICE", TimedValue, OtherValue)
assert hg._type_accepts(Frame[DATA_CLASS_CHOICE], Frame[TimedValue])
assert hg._type_accepts(Frame[DATA_CLASS_CHOICE], Frame[OtherValue])
assert not hg._type_accepts(Frame[DATA_CLASS_CHOICE], Frame[Quote])
assert hg._type_accepts(TSF[DATA_CLASS_CHOICE], TSF[TimedValue])
assert hg._type_accepts(hg.TSB[DATA_CLASS_CHOICE], hg.TSB[OtherValue])

# Ordinary scalar annotations keep dataclasses as Python-owned scalar types.
assert not hg._native_type(DATA_CLASS_SCHEMA).is_schema
assert hg._type_accepts(hg.TS[DATA_CLASS_SCHEMA], hg.TS[TimedValue])


def expect_scalar_schema_role_conflict(function):
    try:
        hg.graph(function)
    except ValueError as error:
        assert "both a scalar type and a schema type" in str(error)
    else:
        raise AssertionError(f"{function.__name__} accepted conflicting scalar and schema roles")


def dataclass_value_then_frame(value: hg.TS[DATA_CLASS_SCHEMA], frame: Frame[DATA_CLASS_SCHEMA]) -> hg.TS[int]:
    return 0


def frame_then_dataclass_value(frame: Frame[DATA_CLASS_SCHEMA], value: hg.TS[DATA_CLASS_SCHEMA]) -> hg.TS[int]:
    return 0


expect_scalar_schema_role_conflict(dataclass_value_then_frame)
expect_scalar_schema_role_conflict(frame_then_dataclass_value)


@dataclass(frozen=True)
class DataclassBox[BOX_ITEM]:
    item: BOX_ITEM


assert Frame[DataclassBox[int]] != Frame[DataclassBox[str]]
assert hg.reflection.fields(DataclassBox[int]) == {"item": int}
assert not hg._type_accepts(Frame[DataclassBox[int]], Frame[DataclassBox[str]])

GENERIC_DATA_CLASS = TypeVar("GENERIC_DATA_CLASS", bound=DataclassBox[int])
assert hg._type_accepts(Frame[GENERIC_DATA_CLASS], Frame[DataclassBox[int]])
assert not hg._type_accepts(Frame[GENERIC_DATA_CLASS], Frame[DataclassBox[str]])

BOX_VALUE = TypeVar("BOX_VALUE")


@hg.graph
def generic_box_pair(
    first: hg.TS[Frame[DataclassBox[BOX_VALUE]]],
    second: hg.TS[Frame[DataclassBox[BOX_VALUE]]],
) -> hg.TS[Frame[DataclassBox[BOX_VALUE]]]:
    return first


box_pair_signature = hg.reflection.parsed_signature(generic_box_pair)
generic_box_input = box_pair_signature.input_types["first"]
assert not generic_box_input.is_resolved
assert hg._type_accepts(generic_box_input, hg.TS[Frame[DataclassBox[int]]])
assert hg._type_accepts(generic_box_input, hg.TS[Frame[DataclassBox[str]]])


@hg.graph
def matching_box_pair(
    first: hg.TS[Frame[DataclassBox[int]]],
    second: hg.TS[Frame[DataclassBox[int]]],
) -> hg.TS[Frame[DataclassBox[int]]]:
    return generic_box_pair(first, second)


@hg.graph
def mismatching_box_pair(
    first: hg.TS[Frame[DataclassBox[int]]],
    second: hg.TS[Frame[DataclassBox[str]]],
) -> hg.TS[Frame[DataclassBox[int]]]:
    return generic_box_pair(first, second)


assert hg.run_graph(matching_box_pair, hg.ticks([]), hg.ticks([])) == [None]
try:
    hg.run_graph(mismatching_box_pair, hg.ticks([]), hg.ticks([]))
except (TypeError, ValueError):
    pass
else:
    raise AssertionError("generic Frame dataclass inputs accepted different field type arguments")


@hg.graph
def generic_dataclass_frame_identity(value: hg.TS[Frame[DATA_CLASS_SCHEMA]]) -> hg.TS[Frame[DATA_CLASS_SCHEMA]]:
    return value


specialized_dataclass_frame_identity = generic_dataclass_frame_identity[hg.TS[Frame[TimedValue]]]
dataclass_frame_signature = hg.reflection.parsed_signature(specialized_dataclass_frame_identity)
assert dataclass_frame_signature.input_types["value"] == hg.TS[Frame[TimedValue]]
assert dataclass_frame_signature.output_type == hg.TS[Frame[TimedValue]]
specialized_derived_frame_identity = generic_dataclass_frame_identity[hg.TS[Frame[DerivedTimedValue]]]
derived_frame_signature = hg.reflection.parsed_signature(specialized_derived_frame_identity)
assert derived_frame_signature.input_types["value"] == hg.TS[Frame[DerivedTimedValue]]


@hg.graph
def nested_dataclass_frame_identity(value: hg.TS[Frame[TimedValue]]) -> hg.TS[Frame[TimedValue]]:
    return generic_dataclass_frame_identity(value)


assert hg.run_graph(nested_dataclass_frame_identity, hg.ticks([])) == [None]


def expect_schema_role_conflict(function):
    try:
        hg.graph(function)
    except ValueError as error:
        assert "both a scalar schema and a time-series schema" in str(error)
    else:
        raise AssertionError(f"{function.__name__} accepted conflicting schema roles")


expect_schema_role_conflict(dataclass_tsb_then_frame)
expect_schema_role_conflict(dataclass_frame_then_tsb)


ROLE_SCHEMA = TypeVar("ROLE_SCHEMA", Quote, Trade)


def tsb_then_frame(series: hg.TSB[ROLE_SCHEMA], frame: Frame[ROLE_SCHEMA]) -> hg.TS[int]:
    return 0


def frame_then_tsb(frame: Frame[ROLE_SCHEMA], series: hg.TSB[ROLE_SCHEMA]) -> hg.TS[int]:
    return 0


def tsb_then_tsf(series: hg.TSB[ROLE_SCHEMA], frame_series: TSF[ROLE_SCHEMA]) -> hg.TS[int]:
    return 0


def tsf_then_tsb(frame_series: TSF[ROLE_SCHEMA], series: hg.TSB[ROLE_SCHEMA]) -> hg.TS[int]:
    return 0


expect_schema_role_conflict(tsb_then_frame)
expect_schema_role_conflict(frame_then_tsb)
expect_schema_role_conflict(tsb_then_tsf)
expect_schema_role_conflict(tsf_then_tsb)


def tsb_frame_output_conflict(series: hg.TSB[ROLE_SCHEMA]) -> hg.TS[Frame[ROLE_SCHEMA]]:
    return 0


def frame_tsb_output_conflict(frame: Frame[ROLE_SCHEMA]) -> hg.TSB[ROLE_SCHEMA]:
    return 0


expect_schema_role_conflict(tsb_frame_output_conflict)
expect_schema_role_conflict(frame_tsb_output_conflict)


ITEM = TypeVar("ITEM")


class Box(Generic[ITEM]):
    pass


def nested_frame_then_tsb(value: hg.TS[Box[Frame[ROLE_SCHEMA]]], series: hg.TSB[ROLE_SCHEMA]) -> hg.TS[int]:
    return 0


expect_schema_role_conflict(nested_frame_then_tsb)


def same_scalar_schema_roles(frame: Frame[ROLE_SCHEMA], frame_series: TSF[ROLE_SCHEMA]) -> hg.TS[int]:
    return 0


hg.graph(same_scalar_schema_roles)


def scalar_schema_signature(frame: Frame[ROLE_SCHEMA]) -> hg.TS[Frame[ROLE_SCHEMA]]:
    return 0


def time_series_schema_signature(series: hg.TSB[ROLE_SCHEMA]) -> hg.TSB[ROLE_SCHEMA]:
    return series


hg.graph(scalar_schema_signature)
hg.graph(time_series_schema_signature)


def ts_schema_frame_series(frame_series: TSF[hg.TS_SCHEMA]) -> TSF[hg.TS_SCHEMA]:
    return frame_series


def ts_schema_bundle(series: hg.TSB[hg.TS_SCHEMA]) -> hg.TSB[hg.TS_SCHEMA]:
    return series


hg.graph(ts_schema_frame_series)
hg.graph(ts_schema_bundle)


@hg.graph
def generic_frame_identity(frame: TSF[SCHEMA]) -> TSF[SCHEMA]:
    return frame


specialized_identity = generic_frame_identity[TSF[Quote]]
signature = hg.reflection.parsed_signature(specialized_identity)
assert signature.input_types["frame"] == TSF[Quote]
assert signature.output_type == TSF[Quote]


try:
    generic_frame_identity[TSF[Other]]
except (TypeError, ValueError):
    pass
else:
    raise AssertionError("a generic TSF graph accepted an unrelated schema")

try:
    hg._native_type(Annotated[TSF[Quote], hg.final])
except (TypeError, ValueError):
    pass
else:
    raise AssertionError("TSF accepted a non-ordinary time-series guarantee")
