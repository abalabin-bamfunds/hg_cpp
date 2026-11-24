# Incremental frame extrema

Status: superseded by [compact aggregation state](0123-compact-aggregation-state.md).

## Context

Rows can change value, leave a group, or be removed. An extrema kernel must find
the next minimum or maximum when the current extremum disappears. Per-row
allocation and repeated scans would add costs to ordinary incremental updates.

## Decision

Each numeric extrema kernel stores an indexed binary heap per group, backed by
`util::contiguous_bunch`. A `util::sparse_bunch` maps row IDs to heap positions.
Heap moves update this mapping. This is required to update and remove arbitrary
rows in O(log group size) while allocating entries in blocks.

Standalone and grouped reductions use the same registered aggregation kernels.
Standalone reductions supply one group. Cache initialization remains separate
from result validity because an empty result can be invalid while its source
and retained row state remain valid.

See [frame aggregation](../design/frame-group-by.md) for the state contracts and
[aggregate results](../../user/extensions/frame-grouping.md#counts-means-and-extrema)
for null and NaN behavior.
