# Copying frame columns in batches

Frame library nodes use `Out<TSF<...>>::prepare_copy` to bind source columns once
per invocation and transfer cells directly into writable output storage. Both
declared and wiring-time schemas use this API. Graph code selects the operator;
its implementation supplies the column mapping.

`copy` and `copy_tick` use the same plan and batch operations. A tick prepares
the source's changed fields. A complete-schema copy uses the frame's changed
rows; a prefix copy combines the modified rows for its copied fields.

```cpp
const auto inputs = std::array{source.extension_descriptor()};
const auto sources = std::array{FrameColumnSource{0, source_column}};
const auto columns = std::array{FrameColumnCopy{output_column, sources}};
auto copy = output.prepare_copy(inputs, columns);

// Repeat with another row block without preparing the columns again.
const auto rows = std::array{std::span<const row_id_t>{source_ids}};
output.set_batch(copy, FrameCopyBlock{rows, {}}, output_ids);
```

## Column mapping and lifetime

`FrameReadStorage` is the existing read-only descriptor returned by an input's
`extension_descriptor()`. It borrows the schema, visible row mapping, and column
storage. Copying it does not copy cells.

TSF column bindings expose native column data and its physical row mapping.
Owned, borrowed, and computed columns use these binding fields. Scalar frame
views and Arrow tables are separate read sources; they do not provide a TSF
series-view binding.

Native frame default storage supports byte-copy initialization. It binds its
columns when it first becomes valid, after the storage reaches its final
address. The bindings point to stable native column and row objects; row growth
and compaction update those objects in place. Cycle reset visits only columns
changed in the prior cycle. Runtime views refresh a column when its source
column changes or its mapping, source, or row membership changes. If
changed-column metadata is incomplete, the view checks every column.

Each `FrameColumnCopy` selects one destination column and an ordered list of
`FrameColumnSource{input, column}` choices. The operator validates this mapping
during wiring: indexes are in range, scalar types agree, destinations are unique,
and destination columns are writable. Insertion requires every output column.
Preparation binds current storage without repeating these semantic checks.

Preparation copies the mapping descriptors into invocation scratch and borrows
the source storage. `FrameCopy` is noncopyable and supports move construction. A
move transfers the borrowed handle without extending its lifetime.
Keep it within the invocation and use it only with the output that prepared it.
Scratch and source bindings must remain valid until the last transfer completes.

## Row mappings and selection

`FrameCopyBlock::rows` has one row-ID span per input table. Each used span has
the destination-ID count. `no_row` denotes an absent contributor. Each copied
column uses the first present contributor; a present null remains null. If no
contributor is present, the destination cell becomes null.

An empty `FrameCopyBlock::selections` selects every prepared column at every
position. Otherwise it has one `BatchSelection` per prepared column. A null
`words` pointer selects every position; a bitmap must cover
`bit_offset + destination-ID count` bits. A selected null clears a cell.
Unselected cells retain their current values. Insertion requires full selection.

The output consumes the spans synchronously. It shares physical slot mapping
among columns with the same `(input table, storage owner)`. Different logical
inputs can use one storage owner with different row mappings. Source IDs and
physical slots remain local to the transfer; the node retains neither.

## Mutation and failure

Owned outputs provide `add_batch(copy, block, output_ids)` and
`set_batch(copy, block, output_ids)`. Addition fills the caller's row-ID span
after initializing the batch. Computed outputs provide preparation and updates
for their writable columns. Pure view outputs borrow their columns instead.

The output owner allocates rows, checks frame keys, writes cells, and publishes
the completed mutation. Failed additions destroy their incomplete rows. Failed
updates retain and publish completed writes. The existing `ColumnBatch` overloads
use the same storage mutation operations.

Bindings and reusable workspace are allocated once per preparation. Transfers
reuse blocks of at most 256 rows. Workspace depends on the active columns and
storage owners, rather than the number of result rows or changed cells.

## Value storage blocks

Native column values use allocation blocks capped at 32 KiB, including packed
Boolean storage. Row-ID mappings use the utility default block limit. The value
allocation limit is independent of the 256-row transfer capacity.

Owned `Out<TSF<...>>::find_key` reads the output's native keyed index for extension
nodes that reconcile results by key. It returns the current row ID or no result.
The key cells follow the output schema's declared key order.
