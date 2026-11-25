# Frame nodes and interchange

If your table calculation needs logic beyond the [column operations](frame-expressions.md),
write a custom node to read current rows, process changed rows, or publish row updates.
These interfaces also support copying snapshots and exchanging scalar data with Arrow.

## Reading current values and changes

To read rows in a custom node, accept `In<TSC<T>>` or `In<TSF<Schema>>`. These views
combine ordinary validity and modification queries with row access; a null cell
returns `std::optional`, while a missing row throws. Check optional cells before
reading their values.

| Read | Purpose |
| --- | --- |
| `size()`, `contains(id)` | Inspect current row membership |
| `value_view()` | Borrow a scalar view during this invocation |
| `for_each_row(callback)` | Visit current rows |
| `for_each_changed(callback)` | Visit added or modified rows in this cycle |
| `for_each_removed(callback)` | Visit removed row IDs |
| `has_row_id_remapping()` | Test whether surviving rows changed internal IDs |
| `for_each_row_id_remapping(callback)` | Visit `(old_id, new_id)` pairs |
| `row_id_remappings()` | Borrow the same pairs as a contiguous span |
| `cell(id)` on a column | Read one nullable cell |
| `cell<Index>(id)` on a frame | Read one nullable field |

<!-- example-libraries: hg::frame -->
<!-- example-source: extensions/frame -->
<!-- runnable-example: cpp -->
::::::{tab-set}
:sync-group: language

:::::{tab-item} C++
:sync: cpp

::::{tab-set}

:::{tab-item} Code

```cpp
#include <hg/frame/tsc.hpp>
#include <hg/frame/literal.hpp>
#include <hg/node.hpp>
#include <hg/run_graph.hpp>

#include <iostream>

using namespace hg;
using namespace hg::frame;
using namespace literal;

int main() {
    const auto sum_values = node([](In<TSC<double>> values, Out<TS<double>> total) {
        auto sum = 0.0;
        values.for_each_row([&](row_id_t id, std::size_t) {
            if (const auto value = values.cell(id)) {
                sum += *value;
            }
        });
        total.set(sum);
    });
    const auto graph = [&](wp<TSC<double>> values) { return sum_values(values); };

    std::cout << run_graph(graph, {{10.0, NULL_VALUE}, {12.0}}) << '\n';
}
```

Output:

```text
[10, 22]
```
:::

:::{tab-item} Build and run

The [C++ example project](index.md#frame) builds this code as `main.cpp`.

```sh
cmake -S . -B build -DCMAKE_PREFIX_PATH="/path/to/site-packages" -DHG_SOURCE_DIR=/path/to/hg
cmake --build build --config Release
```

Run `./build/example` on Linux or macOS, or `build/Release/example.exe` on Windows.
:::
::::
:::::
::::::


Row IDs belong to a row domain and may be reused after removal. A node retaining values
by ID must discard removed entries. Removed IDs identify previous rows; use retained
contributions when reversing a previous calculation. A node that misses updates or sees
a new source must rebuild from current rows rather than assume that the latest delta
contains every missed change.

When a reference switches between keyed frames with the same ordered key names
and cell types, matching key tuples identify surviving rows. The sampled input
reports those rows as modified in every column. It reports an ID remapping only
when a surviving row's numeric ID changes. The frame and its column inputs share
these mappings. Unkeyed sources and sources with different key definitions report
replacement through removals and additions.

Nodes must process removed IDs in the previous ID domain, apply remappings
simultaneously, and then process additions and modifications in the current domain.
Mappings can swap IDs or target an ID occupied by a removed row. A node can also
discard the cached contributions of remapped rows and recompute them from the
reported modifications.

Borrowed views, row spans, and batch descriptors are valid during the invocation and
before mutation replaces their storage. Copy an owning scalar snapshot to retain values
beyond that lifetime.

## Publishing rows

To maintain a table from a custom node, publish through its native output, which
owns the cells. Column outputs add or update nullable cells by row ID; frame outputs
add rows and patch fields:

```cpp
auto id = output.add(10.0);  // Out<TSC<double>>
output.set(id, 11.0);
output.erase(id);
```

To reset a table to an available empty result, use `clear()`; to withdraw its current
value, use `invalidate()`. For updates already expressed as row literals, `apply(literal)`
accepts the same syntax as `run_graph` inputs. Frame keys enforce uniqueness and cannot
be changed by a patch.

Owned frame outputs also accept `output.add_batch(columns, row_ids)`. Pass one
`ColumnBatch<>` per schema field, in schema order and with the field's stored
cell layout. Every batch must have `row_ids.size()` cells. Boolean values are
bit-packed; batches may use nonzero value and validity offsets. The operation copies the
cells, fills the mutable `row_ids` span, and publishes the completed batch once.
It enforces the usual key rules and rolls back the batch if insertion fails.
An empty batch does not publish.

To update several columns, use `output.set_batch(columns, row_ids)`. Each
`FrameColumnBatch` contains a field index, a typed `ColumnBatch<T>` with
`row_ids.size()` cells, and an optional `positions` span. An omitted selection
writes every position; a present empty selection writes nothing. Each selected
position indexes both `row_ids` and the column's value and validity buffers.
Null validity requests a null write; unselected cells remain unchanged.
Descriptors and selected positions apply in their supplied order. Later writes to
the same cell replace earlier writes.
The call validates descriptors, row IDs and key restrictions before writing,
shares destination slot lookup across columns, and records exact column changes.
If allocation fails, completed writes and their change information remain.
Batch values, selections and source readers remain borrowed for the call.

Use `output.erase_batch(row_ids)` to remove several rows and publish their
membership changes together. It returns whether any row was removed and retains
removed keys for the same lifetime as `erase()`.

For a wiring-time frame schema, `output.set(column_index, row_id, value)` updates
one cell. Pass a `std::optional<Scalar<>>` with the column's scalar type, or
`std::nullopt` to set a null cell. The operation preserves row membership and
enforces the same key immutability rule as a row patch.

## Dictionary and bundle column groups

Use dictionary fields when column names must change during evaluation. A schema
field `Dict<K, V>` exposes an ordinary `TSD` input; `Bundle<S>` exposes an ordinary
`TSB` input. Scalar leaves expose `TSC<T>`. Dictionary and bundle fields can nest,
and every leaf shares the containing frame's row membership and row identity.
The outer schema remains fixed.

For a schema field named `values` with type `Dict<symbol, i64>`,
`input.field<Index>()` reads its TSD.
`output.field("values").insert(symbol{"X"}).set<i64>(row_id, 10)` creates or
selects entry `X` and writes one cell. New entries contain null cells for current
rows. `output.field("values").erase(symbol{"X"})` removes the entry without
removing rows. Select bundle children with the writer's `field(name)` and write
blocks with `set_batch`. Writers borrow the output for the current invocation.

Native mutation, owning snapshots, copying, and child selection support these
groups with C++ and wiring-time schemas. `with_columns`, `select`, `rename`,
`drop`, and `filter` preserve complete groups and apply row selection to every
borrowed leaf. `group_by` accepts supported top-level leaf keys and operands
from grouped sources. Assignments produce leaf columns and can replace a
group-named field. Whole-group assignment and nested expression paths are not
supported. `group_by` does not aggregate whole groups or infer grouped output schemas.
Recursive schemas are rejected.
[Grouped literals](frame.md#grouped-literals-and-expectations), formatting, and native
tick capture support groups. Wire encoding, queues, Arrow adapters, and joins
require flat schemas. [Pivot](frame-pivot.md) produces grouped output.

## Copying and sampling

If a consumer needs a snapshot after a gap or must rebuild its state, use
`output.copy(input)` to copy the complete current value. Use `copy_tick(input)` for
a consecutive update when the consumer already has the preceding state. The standard
`sample(signal, value)` operator handles complete-value sampling for frames and
columns, and references follow the ordinary [routing rules](../guide/advanced-graphs/references.md).

```cpp
auto snapshot = operators::sample(signal, quotes);
```

Queues accept native frame and column literals through `Queue::write`, so external
producers can submit the same updates as `run_graph`. Queue retention and elision follow
the [source and queue contracts](../reference/sources.md).

## Borrowed and computed outputs

If an output can reuse source storage, a view output avoids copying those cells
and keeps the input connections it borrows from. Native outputs remain the usual
choice when a custom node owns and updates its result:

`Out<TSC<double>, frame::view>` declares a column view;
`Out<TSF<Quotes>, frame::view>` declares a frame view.

Column views bind to a source column. Frame views use `bind_projection` to select
source fields or `bind_columns` to combine source fields with assigned columns.
Assigned columns must expose the source's exact row selection. A keyed view must retain
the source's complete key. Rebinding to a different row domain removes old rows and
adds new rows.

Computed outputs borrow source membership and own selected calculated cells. Use
`Out<TSC<T>, frame::computed<>>` for a column or
`Out<TSF<Schema>, frame::computed<"field">>` for selected frame fields. The
[expression API](frame-expressions.md) manages these outputs for ordinary graph code.

After binding a computed output, `for_each_added(callback)` visits its newly added
row IDs. Fill their computed cells even when the input supplying those values has
not changed. This also initializes cells when binding changes the row domain.

Computed frame outputs support the same `set_batch(columns, ids)` operation
described under [publishing rows](#publishing-rows). Every selected field must be
computed; borrowed fields cannot be written.

```cpp
const auto columns = std::array{
    frame::FrameColumnBatch{mid_index,
        frame::ColumnBatch<double>{0, ids.size(), mids.data(),
                                   frame::ColumnBatchValidity::all_valid()}},
    frame::FrameColumnBatch{label_index,
        frame::ColumnBatch<string>{0, ids.size(), label_source,
                                   frame::ColumnBatchValidity::from_bitmap(label_validity.data(), 0)}}};
output.set_batch(columns, ids);
```

## Custom grouped aggregates

If a grouped calculation needs an application-specific operation, register an
aggregation implementation with `register_aggregation_function<RESULT, ARG, STATE>`
from `<hg/frame/aggregation.hpp>`. The frame extension manages grouping and row
membership and retains each shared operand once. Your state declares whether it
needs previous validity, previous values, or only its own operation-specific state.
This example implements non-null text counts to demonstrate the registration API.
Graph code can use `frame::count_non_null` for the built-in implementation:

::::::{tab-set}
:sync-group: language

:::::{tab-item} C++
:sync: cpp

::::{tab-set}

:::{tab-item} Code

```cpp
#include <hg/frame/aggregation.hpp>
#include <hg/frame/frame.hpp>
#include <hg/frame/literal.hpp>
#include <hg/library.hpp>
#include <hg/run_graph.hpp>
#include <iostream>
#include <span>
#include <unordered_map>

using namespace hg;
using namespace hg::frame;
using namespace hg::literals;
using namespace literal;

struct NonNullCount {
    static constexpr auto input_retention = AggregationInputRetention::validity;
    AggregationInput<string> input;
    std::unordered_map<std::uint32_t, i64> counts;

    NonNullCount(allocator, AggregationInput<string> input) : input{input} {}

    void add_group(std::uint32_t group) { counts.emplace(group, 0); }
    void erase_group(std::uint32_t group) { counts.erase(group); }

    void remove(std::span<const row_id_t> rows, std::span<const std::uint32_t> groups) {
        for (auto i = std::size_t{}; i != rows.size(); ++i) {
            if (input.is_valid(rows[i])) {
                --counts.at(groups[i]);
            }
        }
    }

    void move(std::span<const row_id_t> rows, std::span<const std::uint32_t> previous,
              std::span<const std::uint32_t> groups) {
        for (auto i = std::size_t{}; i != rows.size(); ++i) {
            if (!input.is_valid(rows[i])) {
                continue;
            }
            --counts.at(previous[i]);
            ++counts.at(groups[i]);
        }
    }

    void update(std::span<const row_id_t> rows, std::span<const std::uint32_t> groups,
                const ColumnBatch<string> &values) {
        for (auto i = std::size_t{}; i != rows.size(); ++i) {
            const auto previous = input.is_valid(rows[i]);
            const auto next = values.is_valid(i);
            if (previous == next) {
                continue;
            }
            if (next) {
                ++counts.at(groups[i]);
            } else {
                --counts.at(groups[i]);
            }
        }
    }

    i64 result(std::uint32_t group, const AggregationRows &) { return counts.at(group); }
};

template <template <typename, auto...> typename Field>
struct Notes {
    Field<i64> id;
    Field<symbol> venue;
    Field<string> note;

    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

int main() {
    auto functions = ScalarDispatch<AggregationFunctionAdapter>{};
    if (!register_aggregation_function<i64, string, NonNullCount>(functions)) {
        return 1;
    }
    const auto counts = [&](wp<TSF<Notes>> notes) {
        const auto expression = bundle<AggregationExpression>(
            "operation"_n = ScalarValue<AggregationOperation>{&functions},
            "operand"_n = col("note"));
        return frame::group_by(notes, "venue").agg("notes"_n = expression);
    };
    std::cout << run_graph(counts, {
        {{{"id", i64{1}}, {"venue", symbol{"X"}}, {"note", "one"}},
         {{"id", i64{2}}, {"venue", symbol{"X"}}, {"note", NULL_VALUE}}},
        {{{"id", i64{2}}, {"note", "two"}}},
        {REMOVE({{"id", i64{1}}})},
    }) << '\n';
}
```

Output:

```text
[{0: {"venue": "X", "notes": 1}}, {0: {"venue": "X", "notes": 2}}, {0: {"venue": "X", "notes": 1}}]
```
:::

:::{tab-item} Build and run

The [C++ example project](index.md#frame) builds this code as `main.cpp`.

```sh
cmake -S . -B build -DCMAKE_PREFIX_PATH="/path/to/site-packages" -DHG_SOURCE_DIR=/path/to/hg
cmake --build build --config Release
```

Run `./build/example` on Linux or macOS, or `build/Release/example.exe` on Windows.
:::
::::
:::::
::::::

The state declares `static constexpr input_retention` as
`AggregationInputRetention::none`, `validity`, or `values`. The node combines these
requirements for each shared operand. It constructs each state with an `allocator`
and an `AggregationInput<ARG>`. Validity retention permits `input.is_valid(id)`;
value retention also permits `input.value(id)` for valid IDs. Use `none` when the
state needs no shared input, including when it retains operation-specific data.
The input cell type is `ARG`, even when the result cell type differs.

The state receives typed batches through these operations:

| Operation | Responsibility |
| --- | --- |
| `add_group(group)` / `erase_group(group)` | Create or discard group state |
| `update(rows, groups, values)` | Apply an aligned `ColumnBatch<ARG>` using previous retained input |
| `remove(rows, groups)` | Remove previous contributions without reading deleted source cells |
| `move(rows, previous_groups, groups)` | Transfer previous contributions between groups |
| `result(group, membership)` | Return `cell_value_t<RESULT>` or its optional form |

Row IDs and group positions are independent. Row and group spans have equal lengths,
IDs are unique within each call, and batch positions align with them. The node keeps
retained input unchanged until every receiving state has completed a removal or
update batch. Moves read previous contributions. Results see current retained input.
The retained input outlives the receiving states. `AggregationRows` supplies current rows and
`group(id)` for operations that need a rescan while producing a result. Input batches
and membership views are borrowed for their calls. The returned scalar storage is
owned by the adapter until its next result call or destruction.

Registration selects an implementation by operand cell type during wiring. The registry
must remain alive until wiring finishes. A duplicate `ARG` registration returns false
and preserves the existing handler. An `AggregationExpression` pairs that registry
with a column expression; it can be used alongside `sum_` assignments in the same
[`agg` call](frame-grouping.md).

## Arrow interchange

To exchange scalar columns or frames with Arrow, build with `HG_FRAME_BUILD_ARROW=ON`,
provide an Arrow package exporting `Arrow::arrow_shared`, and link `hg::frame_arrow`.
Include `<hg/frame/arrow.hpp>` for the adapter, which converts scalar values rather
than row IDs or time series deltas.

| Operation | Result |
| --- | --- |
| `borrow_arrow(column_view)` | Arrow chunked array borrowing compatible cell storage |
| `borrow_arrow(frame_view)` | Arrow table borrowing compatible column storage |
| `copy_to_arrow(view)` | Owning Arrow values, gathered into one dense chunk per column |
| `from_arrow<T>(array)` | Owning HG column scalar |
| `from_arrow<Schema>(table)` | Owning HG frame scalar with a declared schema |
| `from_arrow(table)` | Owning HG frame scalar with an inferred schema |

These functions return `arrow::Result`. Handle its error before using the result.
An imported value retains its Arrow owners. A borrowed export has the lifetime of the
HG view; use `copy_to_arrow` when the result must survive source mutation or leave the
node invocation.

```cpp
auto view = input.value_view();
auto exported = copy_to_arrow(view.value());
if (!exported.ok()) {
    throw std::runtime_error(exported.status().ToString());
}
auto table = *exported;
```

The adapter supports Boolean, int64, float64, `date32`, timezone-free `timestamp[us]`,
text, and dictionary-encoded symbol columns with nulls. Explicit frame schemas
must match Arrow field names, order, and types. Inferred schemas map text to
`string`, text dictionaries to `symbol`,
`date32` to `date_t`, and `timestamp[us]` to `date_time_t`. Temporal imports retain
the Arrow buffers and construct chrono values when read. Temporal exports allocate
integer count buffers, including through `borrow_arrow`. Dates outside the
signed 32-bit day range fail export. Cast timestamps with other units or a
timezone before importing them.
