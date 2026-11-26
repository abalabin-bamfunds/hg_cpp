# HG frame extension

`hg_frame` is a separate HG extension. It adds nullable Boolean, numeric, string,
symbol, date, and datetime columns, frames with HG schemas, and native incremental
column storage through HG's public type, node, and runtime extension points.

- `hg::frame::Column<hg::i64>` is an immutable owning scalar.
- `Frame<Schema>` is an immutable owning scalar with named columns.
- `ColumnView<T>` and `FrameView<Schema>` are borrowed scalar read views,
  selected by `scalar_storage_traits`.
- `hg::frame::TSC<T>` and `TSF<Schema>` are incremental time series. They share
  row identity and report current-cycle row changes. `TSF` exposes fixed-schema
  columns as child `TSC` values. Dictionary and bundle schema fields expose
  nested column groups through ordinary `TSD` and `TSB` inputs.

The current cell types are `bool`, `i64`, `double`, `string`, `symbol`, `date_t`,
and `date_time_t`. `TSC` and `TSF` use ordinary outputs by default. Both support
borrowed views and computed outputs. `TSF` supports borrowed projections and row filters. The
optional Arrow adapter supports scalar and frame imports and exports for
all supported cell types. Boolean values use packed bits in native storage and
Arrow Boolean arrays; validity remains separate. Gather-copy export produces one dense chunk.
Matching `i64` and `double` operands support arithmetic and comparisons through
deferred expressions and block evaluation. Arithmetic includes explicit column
conversion; comparisons return nullable `TSC<bool>` and propagate nulls.
String and symbol operands support equality and inequality with matching cell
types. Text conversion and string-producing expression kernels are not implemented.
Dates and datetimes use HG's scalar types: `date_t` stores whole days and
`date_time_t` stores microsecond-resolution timestamps. Matching temporal operands
support all six comparisons. Date and datetime columns also support keys, grouping,
pivot axes, counts, and minimum and maximum reductions.
Algorithms retain previous contributions in node state; see
[removal lifetime](docs/design/compaction.md#removal-lifetime).

`frame::view` is an output option owned by this extension. Use it with
`Out<TSC<T>, frame::view>` and `Out<TSF<Schema>, frame::view>`. HG does not
interpret the option, and built-in time series outputs do not support it.

Guarantee variables use HG's type matching and resolution. Unsupported
resolved guarantees are rejected explicitly. Provider initialization registers
the default runtime with HG.

## Python Frame values

Build the optional Python bridge with `HG_FRAME_BUILD_PYTHON=ON`; enable
`HG_FRAME_BUILD_ARROW=ON` for Arrow, Pandas, and Polars conversion. See the
[Python Frame guide](../../docs/user/extensions/frame.md#python-frame-values)
for callback formats and conversion behavior.

## Dictionary and bundle column groups

A schema can combine fixed columns with several independent dictionary
hierarchies. A dictionary entry adds a column or a bundle of columns; it does
not add rows. Every leaf column uses the containing frame's row membership.

```cpp
template <template <typename, auto...> typename Field> struct Measures {
    Field<i64> quantity;
    Field<double> price;
};
template <template <typename, auto...> typename Field> struct Accounts {
    Field<i64> account;
    Field<Dict<symbol, Bundle<Measures>>> venues;
    Field<Dict<symbol, Dict<symbol, double>>> scenarios;
};
```

For `In<TSF<Accounts>> input`, `input.field<1>()` is an ordinary TSD input.
`input.field<1>()[symbol{"X"}]->quantity` reads a `TSC<i64>`. Dictionary keys
can change during evaluation; the outer schema remains fixed. Finite nested
hierarchies are supported. Recursive schema declarations are rejected.

Owned outputs modify groups through `field()`:

```cpp
// Inside a node with Out<TSF<Accounts>> output and a live row ID:
auto venue = output.field("venues").insert(symbol{"X"});
venue.field("quantity").set<i64>(row_id, 10);
output.field("venues").erase(symbol{"X"});
```

`insert` returns the existing entry when its key is already present. A new
entry has null cells for all current rows. `erase` removes the column group.
Leaf writers support `set_batch` and cannot add or remove rows. Writers and
borrowed views remain valid only during their node invocation.

Native row mutation, owning scalar snapshots, `copy`, `copy_tick`, and child
selection support these schemas. `FrameView::field()` provides recursive
scalar access through `field`, `at`, and `column<T>`. Programmatic schemas use
the same descriptors and storage as C++ declarations. See the
[schema design](docs/design/schemas.md#column-groups) for lifecycle behavior.

`with_columns`, `select`, `rename`, `drop`, and `filter` preserve whole groups
and apply row selection to every borrowed leaf. `group_by` accepts grouped
sources with supported top-level leaf keys and operands. See
[column-group operator scope](docs/design/schemas.md#column-groups) for assignment
and aggregation limits. Native literals, expectations, formatting, and retained tick
capture support groups. Wire encoding, queues, Arrow adapters, and joins require
flat schemas. [Pivot](../../docs/user/extensions/frame-pivot.md) maintains independent
row and column hierarchies through the registered `pivot` operator.

## Values and rows

Row IDs are internal 32-bit identities within one row domain. They are
independent of user-defined key or index columns. A live row keeps its ID.
Removal reserves that ID through the removal cycle; the first mutation at a
later evaluation time makes it reusable. Consumers discard removed IDs and
rebuild after missed updates.

Native rows use physical slot order. New rows reuse free slots; insertion order
is not guaranteed after removals. A physical slot can be reused during the
removal cycle while the removed row ID remains reserved. Physical slot mappings
retain storage based on peak occupancy. Storage provides explicit compaction
that preserves row order, identity, values, and deltas. Automatic compaction is
deferred pending representative pipeline measurements. Capacity trimming is
not implemented.

Schemas can declare an ordered key with `hg::frame::key_metadata<...>()`.
Key columns must have `i64`, `string`, `symbol`, `date_t`, or `date_time_t` cells.
Floating-point key columns are rejected.
Native TSF storage rejects duplicate live keys and changes to key columns. Key
values may be null, including in composite keys. A removed row's key remains
available through its removal cycle; removing and re-adding the same key in one
cycle creates a new live row while preserving the removed row's key and ID in
the removal delta. Raw `Frame` construction, `make_frame_value`, and Arrow
imports reject duplicate key tuples. Nulls compare as key components, so
duplicate all-null composite keys are rejected.

A null cell is a present row with no value. ID-based cell reads return
`std::optional<scalar_storage_traits<T>::value_type>` and throw for a missing row. Scalar batches contain cells
and validity; native time-series batches additionally contain aligned IDs.
Raw values at null positions must not be read.
Every column allows null cells. `SchemaField::optional` describes an absent
column; frame schemas require all columns and reject that flag.

String and symbol storage uses HG's scalar storage traits. A string cell stores
one 64-bit shared handle and reads as `std::string_view`; a symbol cell stores
and reads an interned `symbol`. Native batches contain stored handles, and
`value_at()` returns the scalar read value. Null validity is separate from an
empty string or a default symbol. A default symbol and an interned empty symbol
remain distinct values. Snapshot copies retain string payloads; replacement
allocates a new payload before releasing the previous one. Compaction relocates
handles without retaining or releasing their payloads.

Native positional cell lookup scans live slots. A filter maintains its selected
row sequence in source order; downstream traversal reads that sequence.
The sequence reuses an initialized prefix of row-ID storage across rebuilds.
Each row-ID storage block records a physical mapping only when all its active
IDs occupy consecutive slots in that mapping. Columns with the same mapping
can read those slots directly; other columns resolve IDs through their own
mapping. Selected batches split at cell and row-ID buffer boundaries.

`RowSet::each_span` supplies ordered ID spans. ID spans and callback batch
objects are valid only during their callback. A copied `ColumnBatch` descriptor
borrows cells, validity, and any reader context from its source; it follows the
scalar-view lifetime below. Kernels should use batches or iterate row IDs and
read cells by ID to avoid repeated positional scans. View nodes use source
deltas to identify changed cells.

Frame column lengths must match. A zero-column frame can carry an explicit row
count. `TSF` rows use one internal row domain across columns; schema names do
not define row identity.

Rebinding to a different row domain publishes even when both values are empty.
The row delta remains empty because no rows were added or removed.

Borrowed scalar values are valid during a node invocation, before a mutation
replaces their storage. Requesting an owning `ScalarValue` from
mutable native storage copies current cells. Ordinary mutations do not take a
snapshot. The snapshot retains values, nulls, row count, and the actual schema;
row IDs and change information remain time-series state. A Base annotation
preserves Derived columns. An explicit projection selects a narrower schema.
Assigning an immutable native snapshot to `TS<Frame>` retains its owner;
assigning a mutable TSF borrow copies its current cells into an independent
snapshot.

## Scalar literals and equality

Include `<hg/frame/literal.hpp>` with the Column or Frame header. A Column
literal is a sequence of nullable cells. A Frame literal supplies every column
by name; column lengths must match. Names can appear in any order. Cell types
must match the schema. `frame::NULL_VALUE` is the extension's exported null
sentinel.

```cpp
using namespace hg;
using namespace hg::frame;

template <template <typename, auto...> typename Field> struct Quotes {
    Field<double> bid;
    Field<double> ask;
};

auto column = ScalarValue<Column<double>>::from_literal({1.0, NULL_VALUE, 3.0});
auto quotes = ScalarValue<Frame<Quotes>>::from_literal({
    {"bid", {1.0, NULL_VALUE}},
    {"ask", {1.5, 2.5}},
});

auto names = ScalarValue<Column<string>>::from_literal({"IBM", "", NULL_VALUE});
auto venues = ScalarValue<Column<symbol>>::from_literal({symbol{"NYSE"}, symbol{}, NULL_VALUE});
```

For a runtime schema, pass its scalar runtime to
`ScalarValue<>::from_literal(runtime, literal)`. Construction uses the requested
native or Arrow layout. Literal registration is automatic.

Scalar equality compares the actual schema, row count, nulls, and ordered
values across layouts and chunk boundaries. A Base annotation preserves
Derived columns for comparison. Numeric cells use ordinary numeric equality.
Row IDs and deltas are time-series state and do not participate.
Ordinary `TS<Column<T>>` and `TS<Frame<Schema>>` support these literals in
`run_graph` inputs and result assertions.

### TSF row updates

`TSF<Schema>` literals describe row changes for one cycle. A keyed row supplies
every key column: it inserts when the key is absent and patches when the key is
present. Omitted non-key fields are null on insert and unchanged on patch. A
`REMOVE` entry names exactly the key columns. Key fields identify rows and are
not modified by a row patch. An unkeyed row always appends, and unkeyed frames
do not accept `REMOVE`.

```cpp
template <template <typename, auto...> typename Field> struct KeyedQuotes {
    Field<i64> id;
    Field<double> price;
    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

auto count_rows = node([](In<TSF<KeyedQuotes>> frame, Out<TS<i64>> count) {
    count.set(static_cast<i64>(frame.size()));
});
auto graph = [&](wp<TSF<KeyedQuotes>> frame) { return count_rows(frame); };
auto result = run_graph(graph, {
    {{{"id", i64{1}}, {"price", 10.0}}},
    {{{"id", i64{1}}, {"price", 11.0}}},
    {literal::REMOVE({{"id", i64{1}}})},
});
```

Entries apply in written order. At the root of a TSF literal,
`literal::SKIP` leaves the frame unchanged and `literal::INVALID` invalidates
it. An empty literal validates an invalid output as an empty frame; on an
already valid output it does nothing. Key cells may be null, including
components of a composite key. Literal cells support the current cell types
and must match the schema types.

Nodes can also call `Out<TSF<Schema>>::apply()` with one
`literal::TimeSeriesLiteral` during evaluation. Literal updates use the actual
runtime schema, including Derived fields when the node input is declared as a
Base schema.

### Keyed TSF result capture

`run_graph` captures keyed TSF deltas from native and frame view outputs and
compares them with the row literal syntax above. Expected rows match by key,
independent of entry order.
An addition compares every non-key field; omitted fields mean null. A patch
must name exactly the modified non-key fields. A removal compares only its key.
One removal and one insertion of the same key may occur in the same delta.

```cpp
auto identity = [](wp<TSF<KeyedQuotes>> frame) { return frame; };
auto actual = run_graph(identity, {
    {{{"id", i64{1}}, {"price", 10.0}}},
    {{{"id", i64{1}}, {"price", 11.0}}},
    {literal::REMOVE({{"id", i64{1}}})},
});
auto matches = actual.equals({
    {{{"id", i64{1}}, {"price", 10.0}}},
    {{{"id", i64{1}}, {"price", 11.0}}},
    {literal::REMOVE({{"id", i64{1}}})},
});
```

Captured deltas own copied cell and key values and remain usable after graph
destruction. A removal record contains the internal row ID only. Keyed
comparison state remembers each added row's key by row ID and uses that key to
match a later removal. Each captured TSF tick stores a pointer to its actual
registered schema. Comparison and discard preserve Derived fields through Base
annotations and references.

### TSC literal updates

A native `TSC<T>` literal is a sequence of nullable cells. Each cell appends a
row; internal row IDs are allocated by the output. For example,
`output.apply({i64{10}, NULL_VALUE})` appends two rows to `TSC<i64>`.
The same syntax supplies `run_graph` inputs. Cells must match the resolved
column type.

An empty literal validates an invalid output as an empty column and leaves a
valid column unchanged. Root `literal::SKIP` leaves the column unchanged;
`literal::INVALID` invalidates it. Literal updates use the native output layout.
Use `set` and `erase` with IDs obtained from node APIs to modify existing rows.

### Named row expectations

Unkeyed `TSF` and `TSC` result expectations assign names to rows.
The first occurrence of a name expects an addition; later occurrences expect
modifications of that row. `{name, literal::REMOVED}` expects removal.
For example, a captured native `TSC<double>` result can be checked with:

```cpp
auto matches = actual.equals({
    {{"a", 10.0}, {"b", 10.0}},
    {{"a", 11.0}},
    {{"b", literal::REMOVED}},
});
```

For an unkeyed `TSF`, replace each cell literal with named row fields, for
example `{"a", {{"price", 10.0}}}`. Omitted addition fields mean null;
modifications name exactly the changed fields. Each tick describes the complete
delta. Use `{}` for a published empty delta, `literal::SKIP` for no publication,
and `literal::INVALID` for invalidation.

Comparison matches complete row histories across cycles, independent of entry
order. Identical additions can be distinguished by later modifications or
removals; identical complete histories are interchangeable. Names belong to one
`equals()` call and one nested time series. A name remains reserved after
removal or invalidation. A later addition requires a new name, including when
storage reuses an internal row ID. These names apply only to expectations;
unkeyed input literals continue to append rows.

## Queued literals

Include `<hg/queue.hpp>`. Native TSC and TSF outputs accept the existing
[row literal syntax](#tsf-row-updates) through `Queue::write()`.

```cpp
const auto updates = hg::queue<TSF<KeyedQuotes>>(
    hg::start = [](Queue queue) {
        queue.write(literal::TimeSeriesLiteral{{{"id", i64{1}}, {"price", 10.0}}});
        queue.write(literal::TimeSeriesLiteral{{{"id", i64{2}}, {"price", 20.0}}});
        queue.write(literal::TimeSeriesLiteral{{{"id", i64{1}}, {"price", 11.0}}});
    });
auto q = updates();
```

In standard mode, the first two messages update independent keys in one cycle.
The third message waits until the next cycle. A supplied non-key field is an
effective change even when its value is equal. Removing an absent key and
upserting an existing key without non-key fields are no-ops. Entries within
one message apply in written order.

A removed key remains recorded for admission through the cycle, including when
an addition and removal cancel the row delta. A later message that reinserts
that key therefore waits until the next cycle. Non-key cell values are released
on removal.

Unkeyed TSF and standalone TSC messages append rows. Eliding mode applies
messages in order without standard admission checks; appends still accumulate.
An effective invalidation and a later revalidation use separate cycles in
standard mode. Empty literals validate invalid empty outputs.

Wiring-time schemas pass
`frame_series_type(schema, TimeSeriesGuarantee::ordinary)` as `hg::output_type`
to `hg::queue()`. Queue registrations retain the fixed schema; messages do not repeat it.
Built-in TSB, fixed TSL, and TSD can contain queued frame and column values.
Borrowed and computed output runtimes and batch mode do not accept these
queued literals. Encoded cell values own their data independently of producer
literal storage.

## TSC input/output surface

Include `<hg/frame/tsc.hpp>` for the typed views.

| View | Operations |
| --- | --- |
| `In<TSC<i64>>` | HG validity/update queries, `size`, `contains`, `cell`, `row_domain` |
| Current value | Zero-copy `value_view()`, `for_each_row`, `for_each_batch` |
| Delta | `for_each_changed` combines additions and modifications; `for_each_removed` supplies IDs |
| `Out<TSC<i64>>` | `add`, `set`, `erase`, `clear`, `invalidate`, `apply`, `copy`, `copy_tick` |
| `Out<TSC<i64>, frame::view>` | `bind(source)`, `invalidate` |
| `Out<TSC<i64>, frame::computed<>>` | `bind(source)`, `for_each_added`, `set(id, value)`, `set_batch(ids, batch)`, `invalidate` |

Delta reads require a valid, modified input with matching change time. An accepted
ordinary set publishes even when the value is equal. An addition followed by
removal in one cycle cancels its row delta while retaining publication.
`clear()` supplies a valid empty value; `invalidate()` clears native rows and
removes the current value. Invalidation sets `became_invalid()` and
`modified()`; a TSC exposes no row delta while invalid. Consumers discard their
row state on invalidation and rebuild from the current value on revalidation.

A `TSC` view output borrows its source cells. Its first binding reports all
visible rows as additions. Later bindings preserve source additions, removals,
and cell modifications. Rebinding to another row domain reports the old rows as
removed and the new rows as added, including overlapping numeric row IDs.
If the source changed but its delta timestamp does not match the input's last
update, the view reconciles the current rows and marks retained rows modified.

A computed `TSC` output uses `bind(source)` with a `TSC` or `TSF` input to follow
source row membership and row identity while owning its result cells. A frame
source supplies membership directly, including when its schema has no fields.
`for_each_added(callback)` supplies the output's added row IDs for the current
cycle, including additions found by reconciling membership. These IDs describe
the output's cumulative cycle delta and are observable during the node invocation.
Source cell changes alone do not publish the computed output; the node writes
results with `set` or `set_batch`. New rows start with null result cells. Removing a source row clears
its result cell. Accepted writes publish even when the value is equal or both
the old and new values are null. The output cell type may differ from the source
cell type. Generic `TSC<SCALAR>` declarations resolve both cell types at wiring.

`ColumnSeriesView::for_each_aligned_batch(other, rows, callback)` aligns the
requested rows by ID and verifies that both views contain every requested row
before the first callback. It requires the same logical row domain; it does not
prove that both views have the same complete row set. Batch IDs and cell buffers
are borrowed for the callback. Each column keeps its own validity bitmap, and a
cell with a false validity bit must not be read. Shared physical mappings use
source blocks; distinct mappings gather only requested rows into bounded
scratch batches. Complete-column arithmetic uses the shared selection contract
described below.

## Copying time series

Native TSC and TSF outputs provide HG's `copy(input)` and `copy_tick(input)`
operations. Both read native, borrowed, and computed inputs through their input
interfaces. The destination owns independent cells.
Row traversal follows the destination's physical storage order.

`copy()` removes the destination's current rows and adds the source's complete
current value with new destination row lifetimes. Use it for sampling, after
skipped updates, or when explicitly switching inputs. Recycled source row IDs
do not identify the rows that existed before a forwarding gap.

Consecutive `copy_tick()` calls preserve destination row lifetimes while
applying current additions, removals, and modified cells. A current input event
initializes an invalid destination or a different source row domain from the
complete current value. An unchanged input does not publish. Invalidation clears
the destination and its source-to-destination row mapping.

The caller must not modify the destination between consecutive `copy_tick()`
calls. Use `copy()` to establish a new copying sequence after editing it.

Frame copies accept the same schema or a schema derived from the destination's
schema. A Derived input supplies only the destination's inherited fields;
copied field types must match exactly.

Copy operations require a native destination. Borrowed and computed outputs use
their binding operations.

Native outputs also support retained-tick replay through HG's tick operations.
Replay and live `copy_tick()` share the destination's row mapping, allowing a
buffering node to switch between them. Retained ticks own their cell values.

## Reference sampling

Dereferencing `REF<TSC<T>>` and `REF<TSF<Schema>>` inputs samples frame values
when the selected target changes. A sample reads values from the current target
and reports the switch at the current evaluation time. It does not modify either
target.

TSC samples compare the previous target's pre-cycle rows with the current
target's rows. A domain change reports prior rows as removed and current rows as
added, even when row IDs collide. Rows common to one domain are reported as
modified. This includes a switch between two frame columns that share row
membership.

TSF samples retain the current target's actual schema, including inherited
fields beyond a base-schema input. Every sampled child uses the requested frame
guarantee. Child columns share the sampled frame's row-change sets and publish
as modified on a target switch. Invalidating a TSF view carries cycle-start row
removals into each child column sample, including source removals earlier in
the cycle. A valid zero-column frame retains its rows.

## Formatting

Include `<hg/scalar/format.hpp>` to format `Scalar<Column<T>>` and
`Scalar<Frame<Schema>>` with fmt. Columns show nullable cells in traversal order;
frames show the row count and named columns. Native and Arrow-backed scalars
use the same formatting operation.

Include `<hg/time_series/tick_format.hpp>` to format a current TSC or TSF tick:

```cpp
auto text = fmt::format("{}", hg::tick(input, context->evaluation_time()));
```

Ticks show internal row IDs, removals, and added or modified cells. Scalar
formatting supplies cell quoting and escaping. Formatting a retained tick uses
`hg::tick(type, reader)` and leaves the reader and its encoded values unchanged.

## Frame and column queries

`hg::operators::len_(value)` returns `TS<i64>` with the number of visible live
rows in a TSF or TSC. Null cells count as rows. `hg::operators::is_empty(value)`
returns `TS<bool>` indicating whether there are no visible live rows.

```cpp
auto row_count = hg::operators::len_(quotes);
auto no_prices = hg::operators::is_empty(quotes["price"]);
```

The queries use the same input interfaces for native, borrowed, filtered, and
computed outputs, including schemas defined during wiring. A valid empty input
produces zero or true. Input invalidation invalidates the result. An ordinary
cell update can publish the same count or Boolean result again.

The existing `valid`, `all_valid`, and `count` operators also accept TSF and TSC.
Null cells do not invalidate a column. For TSF, `all_valid` checks the root and
its immediate column time series. `count` counts root ticks rather than rows.
These operators follow HG's [validity](../../docs/development/design/library.md#validity-and-tick-selection)
and [tick-count](../../docs/development/design/library.md#counting-and-one-event-lag) contracts.

## Column reductions

`hg::operators::sum_` and `mean` accept numeric columns. `min_` and `max_`
also accept date and datetime columns and preserve their cell type.
`hg::frame::count_non_null` accepts every supported column cell type. Link
`hg::frame` and include `<hg/frame/tsc.hpp>` and `<hg/library/operators.hpp>`.

```cpp
const auto total_size = hg::operators::sum_(hg::frame::select_column<"size">(quotes));
```

The [query API](../../docs/user/extensions/frame.md#queries-and-reductions)
defines result types and empty-result behavior. Grouped and standalone forms
share the [aggregate result rules](../../docs/user/extensions/frame-grouping.md#counts-means-and-extrema).

Standalone and grouped reductions use the same aggregation states. Normal
updates process changed and removed rows, including filter membership changes.
Removal uses retained contributions without reading removed cells. A null result
does not discard current state. Source invalidation clears that state;
revalidation rebuilds it.

## Column arithmetic

Include `<hg/library/operators.hpp>` and link `hg::frame`. The extension
registers column implementations on HG's existing arithmetic and conversion
operators. Matching `i64` or `double` operands support add, subtract, multiply,
and divide. Division returns `double`. Column conversions between `i64` and
`double` are explicit; arithmetic does not promote mixed operands. An operand can
be another matching column, a matching constant, or a matching `TS<T>` broadcast
across the rows.

```cpp
// q is a wp<TSF<Quotes>> with double bid and ask columns.
const auto bid = hg::frame::select_column<"bid">(q);
const auto ask = hg::frame::select_column<"ask">(q);
const auto midpoint = (bid + ask) / 2.0;
const auto consume = hg::node([](hg::In<hg::frame::TSC<double>>) {});
consume(midpoint);
```

Use `hg::frame::convert<double>(hg::frame::col("size"))` to describe conversion
inside a scalar expression. For a column wiring point, use HG's conversion
operator:

```cpp
auto converted = hg::operators::convert[hg::type<hg::frame::TSC<double>>](column);
```

Each column operator call returns a deferred `TSC<T>` wiring point. It offers an
expression TSB at cost zero and a computed TSC at cost one. HG materialisation records
concrete demands before compiling the expression. The example uses one HG
compute node and evaluates the shared `midpoint` once per changed row. A
separate concrete consumer makes downstream expressions read that materialised
column. Independently constructed equal expressions are not merged.

The compute node receives an immutable operation sequence and a deduplicated
TSB of concrete columns. It evaluates aligned batches with scratch buffers for
128 rows, reused across blocks. Inputs must share one live row selection and row
domain. Projections and computed columns retain their source selection; each
filter owns a selection. Arithmetic rejects independently filtered columns even
when their current memberships are equal. It checks selection descriptors
without comparing row contents. Physical slot mappings may differ. Added and
modified rows are recomputed; removals update output
membership. Lost delta continuity, source replacement, parameter changes, and
revalidation cause a full recomputation. A null operand produces a null result.

Operand types must match exactly. Mixed integer/double arithmetic fails during
wiring unless one operand is explicitly converted. Integer addition,
subtraction, and multiplication wrap modulo 2^64. Division converts both
operands to `double`; a valid zero divisor throws `std::domain_error`. Null
operands produce null without evaluating the operation. Converting `double` to
`i64` truncates toward zero, throws `std::domain_error` for NaN, and throws
`std::overflow_error` for values outside the `i64` range. Identity conversion
retains the original wiring point.

## Column comparisons

The extension registers all six comparison operators for matching `i64` and
`double` operands. Operands can be columns, constants, or `TS<T>` values
broadcast across rows. Comparison expressions use the same deferred expression
compiler and block evaluation path as arithmetic.

```cpp
const auto predicate = bind_expression(q, col("ask") - col("bid") < tolerance);
```

Bound comparisons produce nullable `TSC<bool>`. A result is null when either
operand is null. Mixed integer and double operands fail during wiring; use an
explicit conversion operator when conversion is required.

Boolean expressions support `&&`, `||`, and `!` for bound columns and unbound
`Expression` values. Binary expressions use nullable three-valued logic: a
known false operand determines `&&`, a known true operand determines `||`, and
otherwise any null operand produces null. Negating null produces null. An
invalid captured `TS<bool>` invalidates the output through HG's normal dependency
rules, even when the other operand determines the Boolean value. Boolean
operators do not short-circuit graph dependencies.

`frame::filter(frame, predicate)` accepts a `TSC<bool>` predicate. A scalar
`TS<bool>` retains HG's tick-selection meaning. False and null predicate
results exclude a row.

```cpp
auto selected = frame::filter(q, col("size") > hg::i64{10});
auto changing_threshold = frame::filter(q, col("ask") - col("bid") < tolerance);

auto named_predicate = col("size") > param("minimum");
auto named_filter = frame::filter(q, named_predicate, "minimum"_n = minimum);
```

Scalar constants are owned by the expression. `TS<T>` operands remain ordinary
HG dependencies.

### Expression construction and binding

Include `<hg/frame/expression.hpp>` to construct scalar expressions before
their input columns or graph are known. `col(name)` identifies a column by
name. `param(name)` identifies a named argument. Scalar operators construct
immutable expression nodes and own scalar constants. A conversion node records
its target scalar type, such as `double`.

Combining an expression with a wiring point calls a registered HG operator
overload. It returns an ordinary TSB containing a constant expression and its
time series bindings. The scalar expression contains no wiring points.

```cpp
using namespace hg::frame;
using namespace hg::literals;

const auto expression = col("bid") + col("ask");
const auto sum = bind_expression(q, expression);
const auto spread = bind_expression(q, col("ask") - col("bid"));

const auto explicit_sum = bind_expression(
    expression, "bid"_n = bid, "ask"_n = ask);

const auto captured_sum = bind_expression(q, col("bid") + ask);
const auto parameter_sum = bind_expression(
    q, col("bid") + param("other"), "other"_n = ask);

// offset is a wp<TS<double>>.
const auto shifted = bind_expression(q, col("bid") + offset);
const auto named_shift = bind_expression(
    q, col("bid") + param("offset"), "offset"_n = offset);
const auto fixed_shift = bind_expression(q, col("bid") + 0.5);
```

`bind_expression` returns the deferred wiring point produced by HG's operators.
It resolves types independently for each binding. Explicit named bindings take
precedence over frame column lookup. A `col` binding must be a TSC. Missing,
duplicate, and unused names fail during binding. Frame lookup uses the actual
schema, including a schema supplied during wiring.

Scalar expression construction requires no wiring context. Binding resolves
column and parameter references and emits ordinary HG operator calls. These
calls select typed block functions and their deferred column expressions.
Shared expression children are emitted once per binding. The resulting graph
uses the column materialisation and block evaluation described above.

Scalar values are copied when the expression is constructed. Time series
bindings remain declared HG inputs. A separate parameter-update node snapshots
each distinct captured time series into a scalar `Bundle<PARAMETERS>`. Its
schema preserves each parameter's scalar type. The block node reads the
snapshot once per invocation and prepares native broadcast values for all
block calls. A parameter update recomputes all current
rows. A column update recomputes added and modified rows. An invalid parameter
invalidates the result; revalidation rebuilds it. Expressions with only column
operands do not create a parameter-update node.

Expression compilation groups column and parameter inputs in HG free TSBs. These collections
reject direct `GraphWiring::borrowed_input` bindings. Ordinary node outputs and
graph arguments supplied by those outputs use the supported path.

### Implementing column operators

These APIs are extension-facing. Graph authors use HG operators and `Expression`.

`ColumnBlockFunction<RESULT, ARGS...>` declares a unary or binary block callback.
Each operand selects a supported cell type. Results support `bool`, `i64`,
`double`, `symbol`, `date_t`, and `date_time_t`; string-producing callbacks are not
implemented. An operand is a `ColumnOperandBatch<T>` containing an aligned column
batch or a scalar read value broadcast. `value(position)` returns the scalar read value
for either representation. The callback receives a row-ID span and writes a
`MutableColumnBatch<RESULT>` supplied by the evaluator. It must set every output
validity bit and write every valid result. The callback defines null behavior.
Before reading a column operand with `value(position)`, the callback must check
`is_valid(position)`. Scalar broadcasts are always valid. All batch storage is
borrowed for that call.

Register each callback signature with
`register_column_block_function<RESULT, ARGS...>()` before concurrent wiring.
Different operations with the same signature share the registered adapter.
The callback remains an ordinary HG scalar whose semantic type records its
result and ordered operand types. Compilation caches its adapter through HG's
`ScalarDispatch`; evaluation uses the cached adapter.

A selected operator graph calls the shared factory:

```cpp
return make_column_expression(
    ColumnBlockFunction<double, double, double>{&add_double_operands}, lhs, rhs);
```

The factory retains the operand declarations in its materialisation recipes.
Graph overloads use Union parameters to preserve upstream expression options.
The factory supplies a resolved expression TSB and a computed TSC option. The
TSB contains the immediate operands followed by a constant `compute` callback;
it does not embed upstream expression schemas.

`materialize_column_expression` compiles the selected callback signatures and
binds typed input adapters. It deduplicates columns, scalar parameters, and
shared expression children. A concrete demand stops expression descent and
reuses that column. Each expression needs a column input to supply its row
domain; scalar-only expressions fail during wiring.

`ColumnExpressionNode<RESULT>` receives `TSB<COLUMNS>` and a
`TS<Bundle<PARAMETERS>>` snapshot. Wiring fixes both schemas, callback adapters,
and temporary buffer layouts. Evaluation reads current inputs, selects changed
rows, executes aligned blocks, and publishes the typed result. The compiler
recognises the TSB/callback contract without an operator list. Conversion
requires an explicit operator.

## TSF input/output surface

Include `<hg/frame/frame.hpp>` for concrete and runtime-schema frames.

| View | Operations |
| --- | --- |
| `In<TSF<Schema>>` | HG validity/update queries, `size`, `contains`, `cell<Index>`, `row_domain` |
| Current value | Zero-copy `value_view()`, `for_each_row` |
| Delta | `for_each_changed`, `for_each_removed`, `for_each_modified<Index>` |
| `Out<TSF<Schema>>` | `schema`, `add`, `set`, `erase`, `clear`, `invalidate`, `copy`, `copy_tick` |
| `Out<TSF<Schema>, frame::view>` | `schema`, `bind_projection(source, ordinals/names/columns<...>())`, `invalidate` |
| Borrowed column assignments | `output.bind_columns(source, assigned_columns)` |
| `Out<TSF<Schema>, frame::computed<"mid">>` | `schema`, `bind(source)`, `set<"mid">`, `set_batch<"mid">`, `invalidate` |
| `Out<TSF<Schema>, frame::computed<>>` | `schema`, `bind(source)`, runtime-selected `set(name/ordinal, ...)`, `set_batch(name/ordinal, ...)`, `invalidate` |
| Column selection | `frame["bid"]`, `operators::getattr(frame, "bid")`, or `select_column<"bid">(frame)` returns a TSC |
| Schema-driven projection | `select(frame, "bid", "ask")`, `rename(frame, {{"bid", "best_bid"}})`, `drop(frame, "venue")` |
| Projection helper | `project<TargetSchema, "bid", "ask">(frame)` |
| Filter helper | `filter(frame, col("size") > threshold)` |

The selected column shares native cell storage with its frame. A row membership
change publishes every child column; a cell patch publishes the changed child
columns and the frame. A child consumer is scheduled only when its column is
published. `TSF::value_view()` exposes the current scalar frame during the node
invocation; an owning `ScalarValue<Frame<Schema>>` snapshots its cells.

A `view` output borrows source column storage and keeps the requested rows in
current source order. A filter stores the selected row sequence and rebuilds it
when selection membership changes or its source binding requires a rebuild.
Downstream traversal and positional access read the stored sequence without
walking the source. `bind_projection` accepts a span of source ordinals, a
span of `util::symbol` names, or `columns<...>()`. Each maps source columns to
target fields in target schema order. Source and target cell types must match.
The first binding reports all
current rows as added. Later bindings forward additions and removals and report
changes only for mapped columns. Rebinding within the same row domain reconciles
membership and reports changed column bindings as modifications to retained rows.
Rebinding to a different row domain reports old rows as removed and new rows as
added, including overlapping numeric IDs.

A valid TSF view output uses either projection, including `bind_columns`, or filtering. Switching between
these operations throws `std::logic_error`; invalidate the output before
changing its operation.

A keyed view output must preserve the source's complete ordered key tuple.
Projection may rename key fields, but its target key fields must map to the
source key fields in key order. Binding from an unkeyed source, dropping or
reordering a key field, or mapping another source field to a key is rejected
before output state changes. An unkeyed view may project a keyed source without
retaining its key. Computed TSF outputs cannot compute key fields.

### Borrowing assigned columns

`Out<TSF<Schema>, frame::view>::bind_columns(source, assigned_columns)` borrows
named TSC inputs from a TSB. Each TSB field supplies the same-named output field.
Other output fields borrow the same-named source fields. Cell types must match
the output schema exactly. Assigned columns must expose the source's exact
`RowSet` descriptor. Key fields cannot be assigned.

The source frame supplies row membership. Each borrowed column supplies its own
cell modifications: replacing a source field suppresses that source field's
modifications, and an assigned-column update can publish without a source-frame
update. The output copies column descriptors and borrows their cell buffers
through the node's retained input connections. Concrete and runtime schemas use
the same binding implementation.

### Adding and replacing columns

`frame::with_columns` calculates its output schema during wiring. Assignments
accept concrete TSC inputs, bound or unbound column expressions, scalar
constants, and scalar time series:

```cpp
auto priced = frame::with_columns(
    quotes,
    "mid"_n = (frame::col("bid") + frame::col("ask")) / 2.0,
    "venue"_n = symbol{"LSE"},
    "limit"_n = limit_ts); // TS<double>
```

The returned wiring point carries a resolved anonymous output schema. Existing fields
retain their order; assignments replace same-named fields or append new fields
in assignment order. A replacement takes the assigned column's exact cell type.
The result preserves source schema metadata and keys. Duplicate assignment names
and assignments to key fields are wiring errors. Expressions read the source
frame; chain calls when an expression needs a previously assigned field.

The registered `operators::with_columns` graph binds expressions against the
source and passes concrete column results to one generic assembly node. That
node uses `bind_columns`, with the binding and change-propagation rules above.
Source, assignment, and result schemas resolve independently; no concrete C++
schema declaration is required.

`with_columns<TargetSchema>(source, assignments...)` uses a declared output
schema. Its fields and exact cell types must match the inferred result. The
target controls field order and non-key metadata; it must preserve the source's
ordered key tuple. Validation occurs during wiring.

A scalar assignment broadcasts over the source's visible rows. A scalar tick
fills all current rows; otherwise, only added rows are filled. Source cell
changes alone do not publish the broadcast column. Invalidating either required
input invalidates the broadcast column; revalidation fills all current rows.
Broadcasting supports every frame cell type without implicit promotion.
Concrete and runtime schemas, including schemas with no fields, use the same nodes.
String batch writes copy text into each result cell; broadcasting currently
uses this write path.

### Mixed computed and borrowed columns

`Out<TSF<Schema>, frame::computed<Names...>>` owns the named computed columns
and borrows the remaining columns. `bind(source)` matches borrowed fields by
name and exact cell type. The source can omit computed fields and use a different
schema order. Both concrete and runtime schemas use the same output implementation.
Computed names must be distinct and present in the resolved output schema;
wiring rejects invalid names.

An output runtime type hook can select computed fields for `frame::computed<>`
from immutable wiring configuration. Without the hook, wiring rejects this
declaration. The hook passes a span of field names to
`frame_computed_time_series_runtime_type`; the runtime cache canonicalizes name
order. Runtime-selected outputs write by `util::symbol` name or resolved schema
ordinal. Named and ordinal writes use the same validation and publication rules
as fixed-name writes.

The output preserves source row IDs, row domain, and current traversal order.
Computed columns share one local physical slot map. New computed cells start
null. Removing a row clears its computed cells before releasing its slot.
Rebinding to a different domain clears computed cells and reports the old rows
removed and the new rows added. See the
[storage decision](docs/decisions/computed-column-storage.md).

Use `set<Name>(id, value)` to write a cell or clear it with `std::nullopt`.
For string cells, specify the semantic type and pass a `std::string_view`, for
example `output.set<"label", string>(id, text)`. Runtime-schema setters use
`output.set<string>(name, id, text)` or `output.set<string>(index, id, text)`.
`set_batch<Name>(ids, batch)` writes a `ColumnBatch<T>` after
validating its cell type, row IDs, length, and value-buffer presence. An all-null
batch can use a null value pointer. Batch publication occurs once. Accepted
writes publish even when the cell value is equal, following ordinary time-series
semantics. Cell writes publish their computed column and the frame. Membership
changes publish every column. A later cell write can publish without another
`bind` when membership is unchanged.

```cpp
output.bind(source);
output.set<"mid">(row, 101.5);
output.set_batch<"mid">(rows, batch);
```

### Projection helpers

The frame extension declares `operators::select`, `operators::rename`, and
`operators::with_columns` and registers their graph implementations. Column
removal overloads the existing `operators::drop`. The `frame::` functions
prepare C++ arguments and call these operators; selected graph implementations
calculate schemas and create nodes.

Direct operator calls pass named selections or assignments in an ordinary free TSB:

```cpp
auto assignments = bundle("mid"_n = (frame::col("bid") + frame::col("ask")) / 2.0);
auto enriched = operators::with_columns(quotes, assignments);
```

`select` retains requested fields in argument order. `rename` applies an
old-name to new-name mapping simultaneously. `drop` preserves the order of the
remaining fields. These operations calculate an anonymous output schema from
the actual source schema during wiring, including derived fields observed
through a base annotation.

```cpp
auto prices = frame::select(quotes, "bid", "ask");
auto labelled = frame::rename(prices, {{"bid", "best_bid"}});
auto trimmed = frame::drop(quotes, "venue");
auto displayed = frame::select(
    quotes, "symbol", "mid"_n = (frame::col("bid") + frame::col("ask")) / 2.0);
auto bid = quotes["bid"];
```

`select` accepts named expressions, scalar values, and scalar time series with
the same assignment rules as `with_columns`. Expressions read the original
source frame. Positional strings select columns; a named string assignment
supplies a scalar value. Use `col(name)` for a named column reference.

Name collections such as `std::vector<std::string>` support selection and
dropping when configuration supplies the names. Names and the output schema
remain fixed during evaluation. Missing names and duplicate output names are
wiring errors. Selecting no fields retains the source rows.

Borrowed projections retain source row IDs, row order, and column buffers.
They publish changes only for selected columns and row membership. Computed
selections use the existing expression nodes and column assembly operation.
When a key column has several borrowed aliases, its first selected alias
identifies the output key. Composite keys retain the source key order.
Inferred projections preserve unrelated source metadata. Omitting any key
column produces an unkeyed frame.

`project<TargetSchema, "bid", "ask">(frame)` creates a projection node that
binds the named source columns to the target schema in order. The projection
shares the source cells. Target field names can differ from source names.

### Filtering helpers

The filter output retains the source schema and has the ordinary TSF
guarantee. `frame::view` selects its borrowed runtime layout, which shares the
source column storage.

The node evaluates added rows and rows whose predicate columns changed.
Changes to other columns are forwarded for selected rows without reevaluating
the predicate. A selected column view covers only the filter's visible rows.
If the source changed but its delta timestamp does not match the input's last
update, the filter reconciles current membership and reevaluates its predicate.
Output invalidation, source rebinding, lost delta continuity, and parameter
updates rebuild predicate membership.

```cpp
template <template <typename, auto...> typename Field> struct BidOnly {
    Field<double> price;
};

struct BidProjection {
    hg::In<hg::frame::TSF<Quotes>> source;
    hg::Out<hg::frame::TSF<BidOnly>, hg::frame::view> output;

    void evaluate() const { output.bind_projection(source, hg::frame::columns<"bid">()); }
};
```

`In<TSC<T>>::extension_descriptor()` and `In<TSF<Schema>>::extension_descriptor()`
are extension implementation APIs. Their descriptor types are in
`hg::frame::details`; node code uses typed `In` and `Out` operations.

```cpp
template <template <typename, auto...> typename Field> struct Quotes {
    Field<hg::i64> size;
    Field<double> bid;
    Field<double> ask;
};

struct QuoteWriterState {
    hg::frame::row_id_t row{hg::frame::no_row};
};

struct QuoteWriter {
    hg::In<hg::TS<hg::i64>> command;
    hg::State<QuoteWriterState> state;
    hg::Out<hg::frame::TSF<Quotes>> output;

    void evaluate() const {
        if (*command == 1) {
            state->row = output.add(hg::frame::Row<Quotes>{
                .size = hg::frame::Cell<hg::i64>{100}, .bid = hg::frame::Cell<double>{101.25},
                .ask = std::nullopt});
        } else if (*command == 2) {
            output.set(state->row, hg::frame::RowPatch<Quotes>{.bid = 101.5});
        } else if (*command == 3) {
            output.set(state->row, hg::frame::RowPatch<Quotes>{});
        }
    }
};

const auto write = hg::node<QuoteWriter>();
const auto quote_stream = write(command);
consume_bid(hg::frame::select_column<"bid">(quote_stream));
```

Column names come from the aggregate members of `Schema<Column>`. The numeric
`select_column<Index>` overload is available when schema order is intended.
`add(Row<Schema>)` supplies every field as a value or null.
`add(RowPatch<Schema>)` inserts a row with nulls for omitted fields; an empty
patch inserts an all-null row. `set(id, RowPatch<Schema>)` leaves omitted
fields unchanged. Setting a field to `std::nullopt` clears that cell.
An empty modification patch does not publish an update.

`NativeColumn`, `NativeFrame`, scalar storage holders, and provider descriptors are
extension-facing implementation APIs. Node code uses `In`, `Out`, and scalar
views.

## Joins

Use `frame::join` to combine matching rows and maintain the result as inputs
change. Declared and wiring-time schemas use the same operator:

```cpp
const auto joined = frame::join(orders, quotes,
                               "on"_n = "instrument", "how"_n = "left");
```

The [join guide](../../docs/user/extensions/frame-joins.md) defines modes,
matching columns, null handling, and output columns. Its
[multi-table interface](../../docs/user/extensions/frame-joins.md#joining-several-tables)
accepts named inner/outer inputs, column mappings, and an explicit output key. The
[join design](docs/design/joins.md) defines row identity and publication.

## Runtime schema values and generic input/output APIs

`make_frame_value(schema, row_count, columns)` returns
`ScalarValue<Frame<SCHEMA>>`. The schema uses HG's registered `hg::Schema`
descriptor. Columns are supplied in schema order as borrowed `ColumnView<>`
arguments. The factory copies their cells into an independent owning snapshot
and validates column count, lengths, and cell types. A zero-column frame retains
the explicit row count. An overload accepts a caller-owned allocator.

```cpp
const auto fields = std::array{
    hg::SchemaField{hg::util::symbol{"size"}, &hg::cpp_scalar_type<hg::i64>()},
    hg::SchemaField{hg::util::symbol{"bid"}, &hg::cpp_scalar_type<double>()}};
const auto &schema = hg::anonymous_schema(fields);
const auto sizes = hg::frame::Column<hg::i64>{{10, 20}};
const auto bids = hg::frame::Column<double>{{12.5, std::nullopt}};
const auto columns = std::array{
    hg::frame::ColumnView<>{sizes.view()}, hg::frame::ColumnView<>{bids.view()}};
const auto value = hg::frame::make_frame_value(schema, 2, columns);
const auto bid = value.view().value().column("bid").view<double>();
```

`In<TSF<SCHEMA>>::schema()` returns the actual resolved schema. Its
`column(name)` and `column(ordinal)` operations return `In<TSC<SCALAR>>`.
`input<T>()` selects a checked typed time-series input; `view<T>()` selects a
checked scalar column view. `value_view()` preserves the declared Frame or
Column family and borrows the actual source representation.
Time-series cells use row IDs; scalar-view cells use positions.

A C++ schema field declared as `Field<SCALAR>` exposes `ColumnView<>` through
`value.columns().field`. Use its checked `view<T>()` operation. The positional
`In<TSF>::cell<Index>` convenience requires a known cell type; generic
fields use `column(name).input<T>().cell(id)`.

`select_column<"bid">(wp<TSF<SCHEMA>>)` resolves the field ordinal from the actual
wiring-point schema and returns `wp<TSC<SCALAR>>` with the resolved child type.

Generic columns use the same storage and batch operations as concrete
declarations. Runtime schemas resolve during wiring and remain fixed
for the graph lifetime.

`Out<TSF<SCHEMA>>::schema()` exposes the resolved output schema. Generic writers
accept borrowed scalar arguments:

```cpp
output.add(std::span<const std::optional<hg::Scalar<>>>{row});
output.set(id, std::span<const std::pair<hg::util::symbol,
                                      std::optional<hg::Scalar<>>>>{patch});
```

Complete scalar rows follow output schema order; empty optionals mean null.
Named patches leave omitted fields unchanged and reject duplicate names.
`Row<Schema>` and `RowPatch<Schema>` arguments also work on generic outputs.
Their names and cell types must match the complete output schema; the adapter
maps fields into output schema order. All argument validation runs before
mutation.

A field declared with `SCALAR` or another `ScalarVariable` accepts a borrowed
`Scalar<>` in Row/RowPatch arguments. Concrete fields retain typed
nullable values. The source schema's variable constraints and repeated-variable
bindings must match the resolved output fields, including omitted patch fields.
Each present handle must have the target cell type. Mutation constructs stored
cells through HG's scalar storage traits.

```cpp
template <template <typename, auto...> typename Field> struct GenericQuote {
    Field<hg::i64> size;
    Field<hg::SCALAR> bid;
};

const auto price = 12.5;
const auto price_view = hg::Scalar<double>::from(price);
const auto id = output.add(hg::frame::Row<GenericQuote>{
    .size = hg::frame::Cell<hg::i64>{10}, .bid = hg::Scalar<>::from(price_view)});
output.set(id, hg::frame::RowPatch<GenericQuote>{.bid = std::nullopt});
```

Borrowed argument values must remain valid until the mutation call returns.

## Arrow values

Include `<hg/frame/arrow.hpp>` and link `hg::frame_arrow`.

| Operation | Result and ownership |
| --- | --- |
| `borrow_arrow(column_view)` | Arrow `ChunkedArray` sharing compatible value spans. |
| `borrow_arrow(frame_view)` | Arrow `Table` with independently chunked columns. |
| `copy_to_arrow(column_view)` | Arrow `ChunkedArray` with one dense owning chunk. |
| `copy_to_arrow(frame_view)` | Arrow `Table` with one dense owning chunk per column. |
| `from_arrow<T>(chunked_array)` | Owning erased `ScalarValue<>` with semantic type `Column<T>`. |
| `from_arrow<Schema>(table)` | Owning erased `ScalarValue<>` with semantic type `Frame<Schema>`. |
| `from_arrow(table)` | Owning erased `ScalarValue<>` with an inferred anonymous Frame schema. |
| `from_arrow(table, schema)` | Owning erased `ScalarValue<>` with the supplied resolved HG Frame schema. |

These functions return `arrow::Result`. Exports preserve current positional
order and nulls. They contain scalar values; internal row IDs and time-series
deltas are not part of the exported schema.

A borrowed Arrow view has the same lifetime as the scalar view: use it during
the node invocation, before source mutation. It may allocate chunk metadata
and packed validity bitmaps. An all-null numeric or Boolean span without
allocated cells needs a synthetic value buffer. Borrowing never switches to
gathering because of fragmentation.

| HG cell type | Borrowed Arrow representation | Copied Arrow representation |
| --- | --- | --- |
| `bool`, `i64`, `double` | `bool`, `int64`, `float64` | Same type, owned buffers |
| `string` | `string_view` | `large_string` |
| `symbol` | `dictionary<int32, string_view>` | `dictionary<int32, large_string>` |
| `date_t` | `date32`, owned count buffers | Same type, owned buffers |
| `date_time_t` | `timestamp[us]`, owned count buffers | Same type, owned buffers |

Temporal imports retain Arrow buffers and construct chrono values when read.
Temporal exports convert chrono values to integer counts, including borrowed
exports. Dates outside the signed 32-bit day range return `CapacityError`.
Datetime arrays must use microseconds and have no timezone; cast other Arrow
timestamp types explicitly before importing.

String borrowing builds Arrow descriptors and payload buffer records. Values
up to 12 bytes are stored inside the descriptors; longer payloads are borrowed.
Arrow `string_view` limits each value to a signed 32-bit length. Borrowing a
larger value returns `CapacityError`; copied strings use 64-bit offsets.

Symbol dictionaries keep these values distinct:

| HG value | Arrow representation |
| --- | --- |
| Null cell | Null dictionary index |
| Valid default `symbol{}` | Valid index pointing to a null dictionary entry |
| Valid empty `symbol{""}` | Valid index pointing to an empty string |

Decoding the dictionary to plain strings merges default symbols with null
cells. Import interns dictionary categories once; cell reads use cached symbols.

`copy_to_arrow` gathers the current rows into fresh value and validity buffers,
including when the source is already Arrow-backed. It initializes value bytes
at numeric and Boolean null positions. The result remains valid after source mutation or
destruction and can be passed outside the graph.

Imports accept CPU Boolean, `int64`, `float64`, `date32`, timezone-free
`timestamp[us]`, `string`, `large_string`, and `string_view` arrays, including
sliced and chunked arrays. Symbols require a dictionary with integer indices and
one of the supported string types as its categories. Inferred Frame schemas map string arrays to `string` and text
dictionaries to `symbol`, `date32` to `date_t`, and `timestamp[us]` to `date_time_t`.
Explicit Frame schemas must match the table's names, order, and types.
Inferred schemas preserve field order and reject duplicate names. Arrow field
nullability describes cells; every HG schema column is present. Concrete-schema
imports use the same runtime storage as programmatic schemas. Frame exports
preserve the actual schema, including Derived fields observed through Base.
Generic `ColumnView<>` values support both export operations.
Each imported scalar retains its Arrow owners; the caller must supply buffers
whose lifetime those owners manage. Importing a borrowed export does not
extend the HG source lifetime. Use `copy_to_arrow` to retain that data.

To serialize a frame snapshot, include `<hg/frame/arrow_ipc.hpp>` and call
`to_arrow_ipc(frame_view, options)`. It returns `arrow::Result<std::string>`
containing one contiguous Arrow IPC stream. The optional
`arrow::ipc::IpcWriteOptions` argument accepts Arrow's LZ4 frame and ZSTD
codecs; the default writes an uncompressed stream.

IPC export borrows numeric and Boolean value buffers while Arrow writes the
stream into the returned string. The source must remain valid and unchanged
until the call returns. Strings and symbol dictionary categories use
`large_utf8` buffers. Validity, dictionary indices, missing value buffers,
slice alignment, and compression can require temporary buffers. The returned
string owns its bytes and remains valid after source mutation or destruction.
The operation exports current rows; TSF updates and removals are not included.

Preserving numeric chunk boundaries creates more record batches. Highly
fragmented columns can produce larger streams and encode more slowly than
`copy_to_arrow` followed by Arrow serialization, especially with compression.

Enable `HG_FRAME_BUILD_BENCHMARKS` with Arrow support to build
`hg_frame_arrow_ipc_benchmark`. Its `--rows`, `--iterations`, and
`--codec raw|lz4|zstd` arguments select the snapshot encoding workload.
`--implementation borrowed|copy` selects the direct writer or the
`copy_to_arrow` and Arrow-buffer-to-string implementation in the same binary.
`--chunk-rows N` prepares packed Arrow columns with chunk lengths starting at
`N` and increasing by column index. Input preparation runs before measurement;
the default `0` uses the native frame directly.

JSONL output reports mean encoding time, output bytes, output string capacity,
and the Arrow pool's process-lifetime peak allocation, including input
preparation and round-trip verification. The pool figure excludes native frame
storage and `std::string` allocations; it is not process memory use.

Arrow-backed scalar reads use the same `ColumnView` and `FrameView` interfaces
as native storage. An erased owning scalar copy preserves the Arrow runtime.
A typed owning scalar copy follows HG's canonical storage traits and copies
the cells into native snapshot storage. Import does not create a mutable TSF
or assign internal row IDs.

## Initialization

The native representation follows HG's position-independent initial storage
contract. Its empty header contains bunches, indexes, counters, and an unbound
scalar descriptor. Mutations and cleanup receive the output allocator.
The scalar descriptor binds to the actual runtime column before a valid
value is exposed. Byte-copy initialization applies only to the empty header.

Immutable snapshots are allocated when an owning value is requested. Their
storage retains its allocator for cleanup and is separate from the graph's
initial output image.

Extension implementations must pass the same allocator to native mutations
and `release()`. The time-series runtime performs that cleanup; native headers
have trivial destruction for HG initialization.

## Provider integration

`hg_frame_provider_integration_test` defines a compact external time-series
provider. It owns its declaration, semantic descriptor, runtime descriptor,
and typed `In` and `Out` views. The test registers its default runtime,
resolves that runtime through the installed package, verifies the exact
`In<TS_T>` and `Out<TS_T>` erased fallbacks, and evaluates callable and
aggregate nodes.

The provider defines distinct default and `provider::view` runtimes. A default
output always selects its default writable runtime after a view input. A view
output selects its provider runtime and invalidates through its configured
output declaration.

The fixture's `provider::view` runtime copies an `i64` into distinct output storage.
The column tests cover borrowed batches, stable scalar snapshots, recycled
IDs, null cells, sparse blocks, and allocation-failure cleanup. TSC graph tests
cover empty publication, row deltas, invalidation, and revalidation. Two runtime
graphs created from one compiled graph verify independent storage and allocator
cleanup.

The keyed native storage tests cover insertion and removal-retention allocation
rollback.

Provider descriptors describe runtime storage and binding. Extension code uses
`TimeSeriesType`, `TimeSeriesRuntimeType`, `TimeSeriesInputData`,
`TimeSeriesState`, `TimeSeriesOutputBinding`, and `ScalarData` for that work.
Inputs expose `valid()`, `became_valid()`, `became_invalid()`, `modified()`,
and `last_updated()` from the bound state. Node definitions use typed `In` and
`Out` views and `hg::node`; they do not access output state or runtime storage
directly.

## Build against an installed HG package

The frame Python module is a separate target, disabled by default. C++-only
frame builds do not discover Python or nanobind. Enable the module with
`-DHG_FRAME_BUILD_PYTHON=ON`; the source superbuild also enables HG's Python
target, while a standalone extension build requires an installed HG package
that provides the `python` component. The build-tree package is written under
`<build-dir>/python`.

Configure the extension with a HG installation prefix. The package config also
finds its `ddvisitor` dependency. Set `HG_INSTALL_PREFIX` to the directory
containing the installed `lib64/cmake/hg/hgConfig.cmake`.
HG and the extension must use matching Debug or Release build configurations.
Tests require Catch2 3.

```sh
HG_INSTALL_PREFIX=/path/to/hg-release-install
cmake -S extensions/frame -B extensions/frame/build-installed \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=OFF \
  -DCMAKE_PREFIX_PATH="$HG_INSTALL_PREFIX" \
  -DCMAKE_INSTALL_PREFIX="$HG_INSTALL_PREFIX"
cmake --build extensions/frame/build-installed -j12
cmake --install extensions/frame/build-installed
PYTHONPATH="$HG_INSTALL_PREFIX" python -c 'import hg_frame; import hgraph'
```

Add `-DHG_FRAME_BUILD_PYTHON=ON` to that configure command to build the Python
module. The installed HG package must have been built with Python support. The
module stays optional when the extension is built without that option. Set
`CMAKE_INSTALL_PREFIX` to the HG prefix to install the frame library, headers,
and enabled Python package beside the HG Python package and shared libraries.

Enable Arrow support with `-DHG_FRAME_BUILD_ARROW=ON` and add the Arrow
installation prefix to `CMAKE_PREFIX_PATH`:

```sh
cmake -S extensions/frame -B extensions/frame/build-arrow \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH="$HG_INSTALL_PREFIX;$ARROW_INSTALL_PREFIX" \
  -DHG_FRAME_BUILD_ARROW=ON -DBUILD_TESTING=ON
cmake --build extensions/frame/build-arrow -j12
ctest --test-dir extensions/frame/build-arrow --output-on-failure
```

The adapter requires the `Arrow::arrow_shared` CMake target. Arrow support is
disabled by default; native frame builds do not require Arrow.

The sanitizer build used for lifetime checks is:

```sh
HG_DEBUG_INSTALL_PREFIX=/path/to/hg-debug-install
cmake -S extensions/frame -B extensions/frame/build-sanitizers \
  -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_PREFIX_PATH="$HG_DEBUG_INSTALL_PREFIX;$ARROW_INSTALL_PREFIX" \
  -DHG_FRAME_BUILD_ARROW=ON -DBUILD_TESTING=ON \
  -DCMAKE_CXX_FLAGS='-fsanitize=address,undefined -fno-omit-frame-pointer' \
  -DCMAKE_SHARED_LINKER_FLAGS='-fsanitize=address,undefined' \
  -DCMAKE_EXE_LINKER_FLAGS='-fsanitize=address,undefined'
cmake --build extensions/frame/build-sanitizers -j12
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
  ctest --test-dir extensions/frame/build-sanitizers --output-on-failure
```

These sanitizer flags instrument the frame extension and test targets;
the linked HG package uses the matching Debug configuration and is not
instrumented by this build. Run LeakSanitizer outside the sandbox because it
cannot operate under sandbox ptrace restrictions. Allocation-failure tests
also verify allocator cleanup.

## Development and benchmarks

The [design index](docs/design/index.md) defines schema, expression, projection,
and storage contracts. The [benchmark catalog](../../docs/development/benchmarks.md)
links maintained harnesses and reproduction instructions.
