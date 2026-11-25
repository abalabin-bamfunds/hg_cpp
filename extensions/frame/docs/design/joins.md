# Binary frame joins

Frame joins maintain equality matches incrementally and publish only affected rows
and columns. They register implementations of `operators::join`; `frame::join`
forwards to that operator. Declared and wiring-time schemas use the same node code.

## Wiring and values

Wiring resolves both schemas, matching columns, output columns, and output runtime
type. Equality joins require `on`, or corresponding `left_on` and `right_on`
columns. Cross joins accept no matching columns. Corresponding matching columns
must have the same scalar type: `i64`, `string`, `symbol`, `date_t`, or `date_time_t`. Conversions are
explicit. Payload columns support every frame cell type.

Matching columns are independent of declared frame keys. Wiring proves matching
values unique when the matching columns include the complete declared key. Current
values do not establish uniqueness.

The output contains left columns followed by retained right columns. Colliding
right names receive `suffix`. Matching columns coalesce by default except for full
joins; `coalesce` overrides that default. Semi and anti joins contain only left
columns. A copied coalesced column chooses the first present contributor. A present
null cell remains null; it does not select another contributor.

Null matching is disabled by default. With `nulls_equal`, corresponding null
matching cells compare equal. This option does not change declared frame-key
equality. Output order is unspecified. Both inputs must be valid; invalidation
clears retained matching state and invalidates the output. Revalidation rebuilds
from current rows.

## Input identity and storage

The node assigns a private cache position to each input row lifetime. Each input
stores a source-row-ID-to-position lookup and the current source row ID at that
position. Matching values occupy typed scalar storage and null-validity bitmaps
indexed by cache position. Scalar storage traits own string and symbol values.
The node retains no payload-column copies.

Matching indexes refer to cached rows. When declared keys prove uniqueness, lookup
returns a row directly. Other inputs link rows with equal matching values. Wiring
selects runtime record layouts and omits unused matching links and result
associations. Cross joins allocate no matching values or matching index.

Explicit source row-ID remappings update the lookup and current IDs simultaneously,
including exchanges. Cached matching values and result contributors remain at the
same positions. Remapping does not rebuild matching or result indexes. Removed
cache positions remain allocated until their result associations are removed;
numeric source-ID reuse starts a new row lifetime.

## Result identity

An owned output domain stores one contributor tuple per result. Its persistent
tuple index refers to result positions and does not duplicate those tuples. Each
result stores its output row ID once. Valid contributor combinations retain that
ID across matching-column changes.

A preserved source domain addresses results by that source's cache positions.
It uses the source's current row IDs and needs no tuple index or separate stored
output IDs. Replacing another contributor updates copied cells while preserving
the domain row's identity.

Reverse associations enumerate the results using an input row. Wiring selects a
direct result position when at most one is possible and intrusive lists when
several are possible. An implicit source-cache position needs no stored result
reference. Semi and anti joins use match existence and selected source membership;
they do not construct matching contributor pairs.

## Evaluation

Matching changes and payload-only changes share publication operations but require
different matching work:

1. Identify removed cache positions from the previous source-ID lookup, then apply
   surviving row-ID remappings simultaneously. A remapping destination can equal
   a removed row's previous ID.
2. Identify additions and actual changes to matching values. Track structurally
   changed rows and opposite-input membership affected by old and new groups.
3. Read matching cells only for additions and matching-column modifications.
   Removals use cached values. Install every input's final matching index.
4. Reconcile existing result pairs attached to structurally changed rows against
   final cached state. Preserve valid tuples; remove invalid tuples. Enumerate new
   candidates once in fixed changed-table order.
5. Bind final preserved membership, then publish additions, contributor
   replacements, and selected payload changes.

Payload-only changes skip matching-cell reads, hash probes, tuple comparisons, and
matching reconciliation. Equal-valued matching-column ticks preserve membership
while retaining the normal column-change publication behavior.

## Publication

An output borrows columns when its domain preserves their source row IDs. A
filtered subset uses the existing frame filter view. Remapped, repeated, or absent
contributors require copied columns. Declared source keys remain output keys only
when their complete columns and uniqueness are preserved.

The node prepares copied columns only when a nonempty batch first needs them,
through the [batch-copy API](batch-copy.md). Owned additions prepare every
writable output column; view refills prepare every computed column. Modified-cell
publication prepares the union of modified eligible columns from both inputs.
The invocation reuses that handle and streams contributor row mappings and exact
column selections in blocks of 256 rows. Logical mappings are shared by table;
physical slot mappings are shared by table and storage owner. Native transfer
writes destination storage directly.

The node walks the union of modified-column bitmaps once. It determines selected
columns once for each changed source row before visiting that row's result
associations. Workspace depends on block capacity and active column count, not
the total number of changed cells or output rows.

Owned additions use `add_batch`, which returns output IDs after completing each
block. Updates use `set_batch`; removals use `erase_batch`. New or completely
refilled results are excluded from later payload-only transfer. The output owner
cleans up incomplete additions and publishes completed update writes according to
the existing batch contract.

## Multi-table joins

The multi-table overload resolves named source specifications and explicit output
keys during wiring. Its [design](multi-table-joins.md) defines configuration
ownership, wildcard matching, result identity, preserved domains, and batch
publication.
