# Manual compaction

## Purpose

Reduce deletion gaps and Arrow chunk counts when the expected traversal savings
justify moving cells. Keep row IDs, user keys, cells, row domains, deltas, and
last-updated times unchanged. Compaction alone does not publish an update.

Compaction cannot remove gaps caused by filtering out live source rows.
Buffer boundaries also continue to produce multiple batches.

## Policy ownership

The storage owner decides whether, where, and how much to compact. The
operation is explicit; storage does not schedule maintenance after removals.
Native and computed storage coordinate their own columns:

| Output | Storage moved |
| --- | --- |
| Native TSC | Its cells and physical row mapping |
| Native TSF | All columns and their shared physical row mapping |
| Computed TSC | Its result cells and local physical row mapping |
| Computed TSF | Its computed columns and their shared local mapping |

Plain view outputs do not own cells and have no compaction operation. Computed
outputs leave borrowed columns and source traversal order unchanged. Concrete
and runtime schemas use the same storage operations.

Compaction runs at a boundary where no invocation holds borrowed values or
batches. It preserves cycle changes and does not recycle removed IDs. A
consumer read does not trigger movement. Automatic scheduling and thresholds
remain a [working design](../proposals/automatic-compaction.md).

## Removal lifetime

Groupby and pivot nodes retain enough state to reverse each row's previous
contribution after modification or removal. Persistent algorithm state uses row
IDs; it must not retain physical slots or borrowed cell pointers.

Erasure releases cells from every column, including key columns, and frees the
physical slot. The existing removal-key API retains separate copies of key
tuples. Removed IDs and delta information also remain through the removal cycle.
Compaction must not reset those changes, release retained keys, or recycle IDs.

This retention does not pin physical slots. Compaction can complete packing of
live rows in its chosen ranges at the selected maintenance boundary. It needs
no later movement pass to finish removing deleted cells. Returning all unused
capacity remains a separate operation.

## Movement and order

Consider packing within existing buffer ranges before moving rows across buffer
boundaries. Partial maintenance can eliminate expensive gaps without packing
the complete table. Count the resulting chunks using actual column and row-ID
buffer boundaries.

For a chosen range, preserve relative row order and allow the compacted rows to
start anywhere that fits. Packing toward the beginning, end, or middle are all
candidates. With equal movement cost per row, retaining the longest existing
live run minimizes the number of rows moved to form one contiguous range:

```text
before: aaaa....BBBBBBBB....cc
after:  ....aaaaBBBBBBBBcc....
```

Leave `BBBBBBBB` in place; move the four earlier rows right and the two later
rows left. This moves six rows. Packing at either extreme moves ten or twelve
rows. Move earlier runs in descending order and later runs in ascending order.
Within each run, use overlap-safe movement toward its destination.

Keeping relative row order supports the existing rule that filters enumerate
rows in source order without rebuilding membership or selected-ID sequences.
It does not add an insertion-order guarantee: insertions still reuse holes.

Leading or trailing holes need not be filled when they create no extra live
runs. A long-lived internal gap may justify many moves if it repeatedly creates
expensive chunks. Compare that benefit rather than treating movement count
alone as the objective. Null distribution and allocation requirements can also
make the longest run a more expensive anchor than another candidate.

The storage owner coordinates movement across all columns that share a physical
mapping. `NativeRowSlots` owns the mapping transition; `NativeColumnData<T>`
owns preparing and relocating physical cells. Frame field descriptors dispatch those
operations for runtime schemas. Cell relocation does not use logical `set` or
`erase_slot`, because those operations change modification information.

Key indexes already identify rows by ID. Compaction does not rebuild them.
Removed keys retain their existing cycle lifetime.

## Cached physical mappings

`NativeRowSlots` owns a 64-bit layout revision. It increments before the first
committed move in a compaction call. No-op calls leave it unchanged.

A cached `SelectedOrderMapping` records the revision under which its consecutive
slot proof was established. Before emitting that proof, compare revisions:

- An unchanged revision uses the cached slot offset.
- A changed revision recomputes the proof from the block's selected IDs and
  current ID-to-slot mapping, then caches the result and revision.
- A block without a physical proof continues through the existing ID lookup
  path. Membership rebuilds can discover new proofs.

Rechecking a stale block needs no allocation. It scans that block once on its
first traversal after maintenance; subsequent traversals use the revision
check. Nested filters validate upstream proofs when consuming their spans.
Views need no logical tick for this validation. Native spans are generated
from current slots and do not need cached-proof validation.

Revision storage grows per physical mapping and cached span block, not per
cell. Normal cached-span traversal adds one revision comparison per block;
it does not add a lookup or timestamp for every row.

The revision also covers a compaction call that completes some row moves before
an allocation failure. Partial packing can split a previously contiguous run.
Preserving relative order alone is therefore insufficient to trust old proofs.

## Allocation failure

Commit one contiguous live run at a time within a common mapping and column
buffer range:

1. Prepare every owned column's destination validity capacity and packed
   Boolean bytes. Keep logical values and the mapping intact during preparation.
2. If preparation throws, leave the run at its source slots. Prepared capacity
   can remain allocated.
3. Relocate cells and validity, then commit both mapping directions and live
   occupancy. These operations must not allocate or throw.

Numeric columns relocate contiguous valid subruns within existing buffers.
Packed Boolean columns move bits in overlap-safe order after preparation.
Null cells have no numeric value object to relocate. Mapping entries are
already constructed, so mapping updates assign values rather than relocating
object lifetimes.

Previously completed runs remain committed if preparation of a later run fails. Logical
values, row order, and deltas remain unchanged; cached proofs use the revision
check above. The exception follows HG's normal evaluation failure behavior.
This avoids a second full table or a whole-table rollback mechanism.

Choose destinations within the initialized physical mapping range. Mapping
entries and occupancy capacity then already exist whether movement is left or
right. Numeric destination storage shares the allocated source block. Cell
preparation handles allocations for packed Boolean storage and validity. The
current primitive cell types permit nonthrowing movement and mapping commit.

## Capacity trimming

Compaction creates longer contiguous live ranges. Movement within an allocated
block preserves its constructed-cell count. Returning trailing capacity
can favor packing left, while reducing chunks can favor a middle range.
Include that distinction in the cost comparison. Initialized mapping prefixes,
packed Boolean bytes, bitmaps, and selected-ID buffers have separate retention
rules.

Capacity trimming remains a separate working design. It must not renumber
live IDs or discard removal-cycle information. The
[compaction benchmark](../../benchmarks/compaction.md) measures maintenance
separately from traversal and Arrow export.
