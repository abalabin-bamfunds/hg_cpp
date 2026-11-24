# TSW support

Status: implementation in an isolated lane, updated 2026-11-11.

The [TSW design](../design/time-series-window.md) defines the selected behavior.
This proposal retains the hgraph 0.8 survey used during design.

## hgraph reference

The reference is the local hgraph 0.8 checkout at
[`d36be500ec8b`](https://github.com/hhenson/hgraph/tree/d36be500ec8b6fda77ff077566f891ffcf5c84a8).
The following distinguishes implemented behavior from proposed changes upstream.

| Area | Implemented hgraph behavior | Source |
| --- | --- | --- |
| Declaration | Python `TSW[T, WindowSize[period], WindowSize[minimum]]`; minimum defaults to period. C++ has `TSW<T, N, M>`, `TSWDuration<T, micros, min_micros>`, and `TSWAny<T>`. | [Python reference](https://github.com/hhenson/hgraph/blob/d36be500ec8b6fda77ff077566f891ffcf5c84a8/docs/source/reference/types.rst), [C++ declarations](https://github.com/hhenson/hgraph/blob/d36be500ec8b6fda77ff077566f891ffcf5c84a8/include/hgraph/types/static_schema.h#L137) |
| Reading | Oldest-to-newest values and timestamps; indexed access; occupancy separate from configured period. Python exposes NumPy arrays. | [Window view](https://github.com/hhenson/hgraph/blob/d36be500ec8b6fda77ff077566f891ffcf5c84a8/include/hgraph/types/time_series/ts_input/window_view.h) |
| Count eviction | A full window removes its oldest observation when another arrives. | [Storage](https://github.com/hhenson/hgraph/blob/d36be500ec8b6fda77ff077566f891ffcf5c84a8/src/hgraph/types/metadata/ts_data_window_ops.cpp#L510) |
| Duration eviction | On arrival at t, remove timestamps strictly less than `t - period`. Silence does not evict anything. Only the last removed observation is exposed, even when several expire. | [Storage](https://github.com/hhenson/hgraph/blob/d36be500ec8b6fda77ff077566f891ffcf5c84a8/src/hgraph/types/metadata/ts_data_window_ops.cpp#L567) |
| Validity and readiness | Root validity starts before the minimum is reached. `all_valid` tests the minimum count or the span between oldest and newest timestamps. | [Storage operations](https://github.com/hhenson/hgraph/blob/d36be500ec8b6fda77ff077566f891ffcf5c84a8/src/hgraph/types/metadata/ts_data_window_ops.cpp#L1415) |
| Mutation | At most one push per evaluation timestamp. Clear followed by push is allowed within the same mutation scope. Clear publishes an empty window, including when already empty. | [Mutation checks](https://github.com/hhenson/hgraph/blob/d36be500ec8b6fda77ff077566f891ffcf5c84a8/src/hgraph/types/time_series/ts_data/window_view.cpp#L353) |
| Reset and capture | Reset clears before accepting a simultaneous source tick. Scalar-only delta capture supports append, but rejects clear-only and clear-plus-append ticks. | [Reset RFC and implemented limitations](https://github.com/hhenson/hgraph/blob/d36be500ec8b6fda77ff077566f891ffcf5c84a8/docs/source/rfc/rfc_0006_tsw_reset_and_clear.rst), [tests](https://github.com/hhenson/hgraph/blob/d36be500ec8b6fda77ff077566f891ffcf5c84a8/python/tests/test_tsw_reset.py) |
| Operators | `to_window` constructs count or duration windows, optionally with reset. Sum starts immediately; mean/min/max use minimum readiness. | [Operator implementation](https://github.com/hhenson/hgraph/blob/d36be500ec8b6fda77ff077566f891ffcf5c84a8/include/hgraph/lib/std/operators/impl/stream_impl.h#L69) |

hgraph's [scheduled-duration RFC](https://github.com/hhenson/hgraph/blob/d36be500ec8b6fda77ff077566f891ffcf5c84a8/docs/source/rfc/rfc_0007_scheduled_duration_tsw_eviction.rst)
proposes eviction during silence, complete removal traversal, and structured
deltas. It explicitly states that scheduled eviction is not implemented. Its
root-owned expiry source is an upstream proposal, not a BG design requirement.
