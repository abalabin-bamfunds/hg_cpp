"""Python graph support for the HG frame extension."""

from typing import Any

import hgraph as hg

from . import _hg_frame


class Frame:
    """A scalar frame type declared from an hgraph schema."""

    def __class_getitem__(cls, schema: Any) -> hg._Type:
        return _hg_frame._frame_type(hg._schema_projection(schema, "scalar"))


class TSF(hg.TimeSeries):
    """A frame time-series type declared from an hgraph schema."""

    def __class_getitem__(cls, schema: Any) -> hg._Type:
        return _hg_frame._frame_series_type(hg._schema_projection(schema, "scalar"))


__all__ = ["Frame", "TSF", "_hg_frame"]
