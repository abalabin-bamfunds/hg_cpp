"""Python graph support for the HG frame extension."""

import os
from typing import Any

import hgraph as hg

from . import _hg_frame


def _frame_conversion_context(representation: str) -> Any:
    return _hg_frame._frame_conversion_context(representation)


hg._register_node_option_parser(
    "frame", _frame_conversion_context, default=os.environ.get("HG_PYTHON_FRAME_TYPE", "native")
)


class Frame:
    """A scalar frame type declared from an hgraph schema."""

    def __class_getitem__(cls, schema: Any) -> hg._Type:
        return _hg_frame._frame_type(hg._schema_projection(schema, "scalar"))


class TSF(hg.TimeSeries):
    """A frame time-series type declared from an hgraph schema."""

    def __class_getitem__(cls, schema: Any) -> hg._Type:
        return _hg_frame._frame_series_type(hg._schema_projection(schema, "scalar"))


NativeFrame = _hg_frame.NativeFrame


__all__ = ["Frame", "TSF", "NativeFrame", "_hg_frame"]
