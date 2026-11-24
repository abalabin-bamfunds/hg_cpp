"""Status-prefixed time-series schemas and operators."""

from __future__ import annotations

from datetime import datetime
from functools import lru_cache
from typing import Any, TypeVar, get_origin

import hgraph
from hgraph import TS, TSB
from hgraph.reflection import fields as schema_fields
from hgraph.reflection import schema_type

from ._hg_adaptors import (
    StreamStatus,
    _bind_data_schema,
    _bind_stream_schema,
    combine_status_messages,
    combine_status_messages_ as combine_status_messages_,
    combine_statuses,
    merge_join,
    reduce_status_messages,
    reduce_statuses,
    register_status_message_pattern,
)

__all__ = (
    "Data",
    "Stream",
    "StreamStatus",
    "combine_status_messages",
    "combine_status_messages_",
    "combine_statuses",
    "merge_join",
    "reduce_status_messages",
    "reduce_statuses",
    "register_status_message_pattern",
)


class Data:
    """A scalar payload paired with its source timestamp."""

    def __class_getitem__(cls, payload: Any) -> type:
        return _data_schema(payload)


@lru_cache(maxsize=None)
def _data_schema(payload: Any) -> type:
    parameters = (payload,) if isinstance(payload, TypeVar) else tuple(getattr(payload, "__parameters__", ()))
    native_payload = hgraph._native_type(payload)
    payload_name = (
        repr(payload)
        if get_origin(payload) is not None
        else getattr(payload, "__qualname__", repr(payload))
    )
    name = f"Data[{payload_name}]"
    schema = type(name, (Data,), {
        "__module__": __name__,
        "__qualname__": name,
        "_schema_origin": Data,
        "__annotations__": {"values": payload, "timestamp": datetime},
        "__parameters__": parameters,
    })
    _bind_data_schema(schema, native_payload)
    return schema


class Stream:
    """Build a time-series bundle with status fields followed by payload fields."""

    def __class_getitem__(cls, payload: Any) -> type:
        return _stream_schema(payload)


@lru_cache(maxsize=None)
def _stream_schema(payload: Any) -> type:
    parameters = (payload,) if isinstance(payload, TypeVar) else tuple(getattr(payload, "__parameters__", ()))
    payload_bundle = TSB[payload]
    native_payload_schema = schema_type(payload_bundle)
    name = f"Stream[{getattr(payload, '__qualname__', repr(payload))}]"
    annotations = {"status": TS[StreamStatus], "status_msg": TS[str]}
    annotations.update(schema_fields(payload_bundle))
    schema = type(name, (), {
        "__module__": __name__,
        "__qualname__": name,
        "_schema_origin": Stream,
        "__annotations__": annotations,
        "__parameters__": parameters,
    })
    _bind_stream_schema(schema, native_payload_schema)
    return schema
