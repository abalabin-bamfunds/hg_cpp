from typing import Annotated, TypeVar

import hgraph as hg
from hg_frame import Frame, TSF


@hg.schema
class Quote:
    size: int


@hg.schema
class Trade:
    price: float


@hg.schema
class Other:
    label: str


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

SCHEMA = TypeVar("SCHEMA", Quote, Trade)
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

INVALID = TypeVar("INVALID", bound=int)
try:
    Frame[INVALID]
except TypeError:
    pass
else:
    raise AssertionError("Frame accepted a TypeVar that is not bounded by schemas")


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
