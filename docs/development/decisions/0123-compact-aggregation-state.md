# Compact aggregation state

Status: accepted

## Context

Small groups make unused heap capacity and per-group bookkeeping significant.
The original extrema storage reserves eight entries on first insertion and
can allocate again when an ordinary value modification removes and reinserts
an entry. Integer means also retain floating-point exceptional-value state
that integer contributions cannot require.

## Decision

Extrema retain indexed binary heaps in allocator-backed vectors. Row references
remain heap positions, so buffer relocation requires no row mapping changes.
Ordinary numeric modifications replace entries and restore heap order in place.
Only double extrema retain NaN counts.

Result publication releases empty heap buffers and shrinks heaps with size at
most one quarter of capacity to a buffer reserved for twice their size. This
is required to release excess capacity after a completed mutation batch while
retaining room for growth.

Integer means retain a compensated finite sum and count. They share the
compensation arithmetic with double sums; double sums and means retain their
existing non-finite counts and overflow recovery.

The registered aggregation API and public result semantics remain unchanged.
See [retained aggregation state](../design/frame-group-by.md#retained-aggregation-state)
for the implementation contract.
