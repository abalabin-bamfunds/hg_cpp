# Frame tick serialization

Frame and column ticks use HG's native and wire tick contexts. Producer and
consumer use the same resolved time series type, as required by the
[tick serialization contract](../../../../docs/development/design/time-series-types.md#retaining-ticks).
The declared type supplies the schema and cell types. Wire ticks carry no schema
identifier or domain pointer.

## Delta records

The frame extension uses one delta grammar in both encodings. After HG's root
tick header, a TSF wire tick contains:

1. A count and pairs of sender row-ID remappings.
2. A count and indices of columns published at this tick.
3. Row records through an `end` record.

Each row record has an operation and sender row ID. A removal has no payload.
An addition has the key cells first, followed by the other cells in schema
order. An update has the key cells followed by a count and indexed nullable
cell updates. Each cell stores a validity byte and, when valid, a scalar
encoded by HG's selected context. The changed-column list distinguishes an
unpublished column from a published column with no changed cells. A nullable
cell update distinguishes a null value from an unchanged cell.

A TSC tick contains the remapping count and pairs, then row records through an
`end` record. Additions and updates carry one nullable cell; removals carry no
cell. Sender row IDs can differ from receiver row IDs. The receiver owns the
mapping between them and applies remappings to that mapping without moving its
local rows.

## Encoding and storage

Native capture retains process-local schema and domain pointers and native
scalar owners. Wire ticks omit those pointer fields and use portable scalar
encodings. Symbols use HG's per-message symbol mapping. Native frame encoding
adds its schema and source-domain pointers before the delta records.

The existing tick registrations select native and wire handlers. Encoded ticks
use HG's serialized buffer list and can span buffer blocks. The frame wire codec
has no Arrow dependency.

`<hg/frame/tick_reader.hpp>` exposes `read_native_tick(reader, type, visitor)`
for valid TSC and flat TSF payloads after the caller reads HG's root header.
The visitor receives remappings, published column indices, and row changes.
`FrameTickCell` uses `std::monostate` for an omitted cell and an empty typed
`std::optional` for a null cell. Callback spans are borrowed for the callback.
String views borrow the retained tick buffer and require its owner to remain
alive. Reading leaves retained scalar owners intact.

## Grouped native capture

Grouped schemas use an owning native diagnostic capture containing recursive
category structure, added and removed categories, row changes, row-ID remappings,
and retained scalar keys and cells. Capture reads only leaf bitmaps published at
the captured evaluation time. Row-domain changes distinguish overlapping old and
new numeric IDs. The native comparator and formatter consume this same capture.

The [GROUPED literal envelope](../../../../docs/user/extensions/frame.md#grouped-literals-and-expectations)
separates structural changes from row changes. Grouped native capture is available
for testing and formatting. Grouped replay, wire encoding, and queues are rejected.
