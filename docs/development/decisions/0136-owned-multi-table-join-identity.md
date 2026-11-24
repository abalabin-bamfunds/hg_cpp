# Owned multi-table join identity

Status: accepted

## Decision

Private owned multi-table results use the output frame's native keyed index to
find existing output rows. A result record's storage position equals its output
row ID. Each record stores one contributor cache position per input and only the
intrusive links required by partial-key contributors.

A contributor replacement under an existing output key preserves its output row
ID and updates affected payload cells. A changed output key publishes removal
and insertion. Payload-only updates use reverse associations without matching
work.

## Reason

Output-key identity keeps downstream row references stable when matching selects
a different source row for the same key. Reusing the output's index avoids
retaining duplicate key values and a second key index in join state. Fixed
records bound per-result storage by input count without per-result allocations.

The [multi-table join design](../../../extensions/frame/docs/design/multi-table-joins.md) describes the
reconciliation contract. The private
[result state](../../../extensions/frame/src/join_results.hpp) implements owned
publication. [Binary join row storage](0124-frame-join-row-storage.md) continues
to describe the existing binary runtime.
