# Grouped aggregation

## Public API

Grouping describes a frame and its grouping columns. Aggregation materialises
that description as an incremental frame:

```cpp
auto grouped = frame::group_by(quotes, "symbol");
auto totals = grouped.agg(
    "quantity"_n = operators::sum_(col("size")),
    "notional"_n = operators::sum_(col("price") * frame::convert<double>(col("size"))));
```

Grouping uses existing column names and supports row counts, non-null counts,
numeric sums, means, and extrema. Callers can calculate a grouping column with
`with_columns` first. Names and aggregation assignments can also be supplied as
wiring-time collections.
Source and result schemas use the same implementation whether their fields
come from C++ declarations or wiring-time registration.

## Wiring

`group_by` returns a typed wiring point over an ordinary free TSB. Its fields
retain the source frame and grouping names. `wiring_point_methods` supplies
`.agg` by forwarding to the registered `agg` operator. A Python frame binding can
register the same operator through `hg::python::register_wiring_method`; this
change does not add a Python frame module.

An aggregate's expression overload returns a free TSB that retains the operation
and its operand. This preserves scalar expressions and captured time series for
inspection during wiring. Its TSC overload produces a scalar time series.

`agg` resolves operands against the source schema through the existing column
expression operators. It infers an anonymous output schema containing the
grouping columns followed by the named aggregate columns. The grouping columns
form the output's ordered key tuple. Existing frame key rules apply: null cells
compare equal and key tuples are unique.

`agg` infers the output schema immediately. Its materialisation builder compiles
bound operands after BG records materialisation requirements. It uses the same
compiler as column arithmetic and filtering. A materialised intermediate becomes
a leaf column; other expression operations execute inside the aggregation node.
Each aggregation retains its leaf-column and scalar-parameter dependencies.

Reused operands share expression compilation, batch evaluation, and retained input.
Each aggregate owns independent group state. The [expression-node design](../../../extensions/frame/docs/design/expression-nodes.md#aggregation-execution)
defines operand identity and batch publication.

The node consumes the source frame and bundles of leaf columns and parameter
values. It evaluates operand blocks and applies the selected aggregation kernels
in one node. No computed operand column is required.

## Aggregation kernels

The extension-facing API is in `hg/frame/aggregation.hpp`. An
`AggregationExpression` retains an operand and an `AggregationOperation` scalar.
The operation identifies a `ScalarDispatch<AggregationFunctionAdapter>` registry.
Wiring looks up the resolved operand cell type. The selected adapter supplies the
result scalar type, input-retention requirement, and typed factories for retained
input and aggregation state. Registries must remain
alive until wiring finishes.

Registration follows the column block function interface: implementations use
typed batches, registration generates an erased adapter, and wiring selects the
adapter before evaluation. Register a typed implementation with
`register_aggregation_function<RESULT, ARG, STATE>(registry)`. The state constructor
receives an `allocator` and an `AggregationInput<ARG>` view. The state declares
`input_retention` as `none`, `validity`, or `values`. Registration returns `false`
when the registry already has a handler for `ARG`; it preserves that handler.
Its block operations receive row IDs and aligned group positions:

- `update(rows, groups, const ColumnBatch<ARG>&)` replaces the contributions of
  the supplied rows.
- `remove` removes cached contributions without reading source cells.
- `move` transfers cached contributions between groups.
- `add_group` and `erase_group` manage group state.
- `result` returns `cell_value_t<RESULT>` or `std::optional<cell_value_t<RESULT>>`.
  The adapter owns the returned scalar storage until its next result call.
  `AggregationRows` provides node-owned membership and a group-size callback.
  Grouped kernels obtain maintained row counts without scanning membership.

Implementations own group state and operation-specific data; the node owns shared
retained input. Implementations do not derive from the erased interface. Input
batches and membership views are borrowed for their calls. Column block functions
write a result batch into caller storage;
aggregation implementations retain state across blocks and publish one scalar
per group. Both interfaces use `ColumnBatch<T>` and BG's scalar storage traits.

Grouping contains no operation-specific reduction dispatch. Each expression
overload contributes its operation's registry.

## Standalone reductions

Standalone column reductions use the same aggregation adapters with one group.
They pass batches and changes through the existing block operations. Kernel
selection happens during wiring; evaluation dispatches once per block.

Cache initialization is independent of output validity. Mean and extrema can
invalidate their result while the source remains valid and the cache remains
initialized. Source invalidation clears the cache; revalidation rebuilds it.

## Retained aggregation state

Wiring combines input-retention requirements once per compiled operand using
`none < validity < values`. Each node owns one cache per retained operand and
constructs all receiving states with typed read-only views. The adapter's `ARG`
defines cache cell storage independently of its result type. Value caches use
`ColumnValueStorage<ARG>` and a validity index; validity-only caches own only an
index. Cache mutation dispatches once per batch. Kernels read validity and values
directly through `AggregationInput<ARG>`.

Sum and mean kernels request values and retain group accumulators. Non-null count
kernels request validity and retain one count per group. Row counts request no
retained input and use the membership owner's maintained group size. Extrema
request no shared input because their heaps retain operation-specific values.
Custom kernels declare their required shared input and may own operation-specific
state. Nodes destroy receiving kernels before their caches.

A failed evaluation discards private membership, kernels, and caches while
preserving any output changes already made. This is required to keep
[private state usable after a captured exception](../../user/reference/nodes.md#node-definitions).
The next invocation rebuilds from current source rows. Grouped outputs clear
before rebuilding; a preserved-row horizontal output invalidates its old view
before rebinding, which clears computed fields. This also covers initialization,
cache update, result, and publication failures.

Integer means convert contributions to `double` and retain a compensated finite
sum and count. Double means use the double sum accumulator, including its
non-finite counts and overflow recovery. Both share the compensation arithmetic.

Each extrema kernel retains a binary heap per group in `std::pmr::vector`
and a row-ID-to-heap-position table in `util::sparse_bunch`. Heap entry moves
update that table. Insertion, modification, removal, and movement between groups
take O(log group size) without searching for a row or rescanning its group.
Each heap entry contains its value and row ID. An ordinary numeric modification
replaces its entry and restores heap order in place. Double groups count NaNs
separately and exclude them from the heap; integer groups have no NaN state.

Result publication releases an empty heap's allocation. When heap size is at
most one quarter of capacity, publication copies entries in heap order into a
buffer reserved for twice the current size. Heap positions remain unchanged.
This decision runs after all mutations in the batch, so removals followed by
additions do not trigger intermediate shrinking.

See the [aggregate result rules](../../user/extensions/frame-grouping.md#counts-means-and-extrema).

## Row changes

The node retains each source row's group and each requested operand cache.
`In<TSF>::changes()` and `In<TSC>::changes()` expose the input's current change
bitmaps. Framework input state determines whether those bitmaps are observable.
Nodes do not compare storage binding addresses or update timestamps.

Additions and grouping-column changes read the grouping columns. Removals use
cached membership. A changed key moves cached contributions only if its group
changes. Operand-only changes use the cached group position and update only the
affected aggregation. A scalar parameter update evaluates all current rows for
its aggregation. Ordinary column updates process the word-wise union of their
added and modified bitmaps; each row is emitted once, without sorting.

Physical compaction preserves row IDs. Same-domain column rebinding reports
modified cells. Keyed reference sampling matches complete user keys and exposes
surviving-row ID mappings through the input API. Group-by removes cached
contributions for removed and remapped old IDs before processing current IDs.
Sampling marks all surviving cells modified, so this also reconstructs membership
for remapped rows without adding a remapping operation to aggregation kernels.
Unkeyed source replacement uses removals and additions. Removed source cells are
not read.

IDs are unique within each kernel call. All receiving kernels remove previous
contributions before the node clears removed cache IDs. Moves read previous
contributions. Each changed operand batch reaches all receiving kernels before
the node replaces that cache batch once. Results and overflow recovery observe
fully current caches. This order also applies to standalone reductions and
independent pivot levels and hierarchies.

Each nonempty group has one output row. Its row ID remains stable while the
group exists. Groups that are empty after applying the invocation's changes
are removed. Output order is unspecified. Source replacement preserves output
rows for groups that remain nonempty. Invalidation discards retained membership
and contributions.

Grouped and column sums share the
[numeric sum rules](../../user/extensions/frame-grouping.md#numeric-sum-rules).
Finite double contributions use Neumaier compensation, including negative
contributions on removal. Finite overflow recovery rebuilds all affected groups
in one traversal of the current rows. Publication reuses those results until
another mutation requires recovery.

## Verification

Catch2 graph tests cover additions, numeric updates, removals, changes to
grouping columns, composite and nullable keys, strings and symbols, group row
lifetimes, row-ID reuse, and invalidation followed by revalidation. Tests also
cover wiring-time schemas, multiple sums, captured scalar time series,
expression operands, and wiring errors. Both column and grouped reductions use
the same numeric sum implementation. Tests cover floating-point overflow,
infinities, NaN, and recovery after updates.
