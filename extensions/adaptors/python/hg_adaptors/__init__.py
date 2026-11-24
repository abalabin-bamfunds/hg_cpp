"""Optional adaptors for the hg graph engine."""

from .stream import (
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
