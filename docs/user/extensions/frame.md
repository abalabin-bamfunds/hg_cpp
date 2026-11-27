# Columns and frames

If your calculations work across rows of nullable data, use the frame extension for
columns and tables. Scalar columns and frames suit complete snapshots, while their
incremental forms let rows arrive, change, or disappear independently. The extension
provides C++ graph APIs and Python `hg_frame.Frame` values and `hg_frame.TSF`
type annotations; see the [build requirements](index.md#frame).

| Type | Current value | Update |
| --- | --- | --- |
| `TS<Column<T>>` | One nullable column | Complete replacement |
| `TS<Frame<Schema>>` | Named columns with equal lengths | Complete replacement |
| `TSC<T>` | Nullable cells with row identities | Row additions, modifications, and removals |
| `TSF<Schema>` | Columns and column groups sharing rows | Row additions, field patches, and group changes |

In Python graph signatures, `hg_frame.Frame[S]` and `hg_frame.TSF[S]` use the
scalar schema role and can share one `TypeVar`. An unbounded `TypeVar` is
also a schema variable in these annotations; elsewhere it remains a scalar
type variable. `S` may be an `@hgraph.schema` declaration or a dataclass. A
dataclass-bounded or dataclass-constrained `TypeVar` is also supported.
Dataclass values in ordinary scalar annotations such as `hg.TS[Model]` remain
Python objects. `hg.TSB[S]` uses the time-series schema role, so one signature
cannot use that same `TypeVar` with either frame type or as a scalar value
type. See the [schema-role rules](../guide/advanced-graphs/guarantees.md#generic-signatures).

Cell types are `bool`, `i64`, `double`, `string`, `symbol`, `date_t`, and
`date_time_t`. Every column permits null cells. Null means a present cell without
a value; it differs from a removed row and from an invalid time series. An empty
string is a valid value.

For date and timestamp columns, use HG's `date_t` and `date_time_t` scalar types.
Dates have day resolution; datetimes have microsecond resolution. Python schemas
use `datetime.date` and `datetime.datetime`; datetime values must be timezone-naive.
Comparisons require matching cell types. Date and datetime columns support keys,
grouping, counts, and minimum and maximum reductions.

For column names that change during evaluation, a schema can contain `Dict<K, V>`
fields and nested `Bundle<S>` fields. Their leaves remain columns with the same
rows. See [column groups](frame-nodes.md#dictionary-and-bundle-column-groups) for
native node access and the current integration limits.

## Conversion and construction

Use the standard library operators to connect frames to row dictionaries or
complete scalar snapshots. Link `hg::frame` in C++; import `hg_frame` in Python
to register the overloads. `convert` requires an output type parameter, such as
`operators::convert[type<TSF<Quotes>>](source)` in C++ or
`convert[TSF[Quotes]](source)` in Python.

Dictionary-to-frame conversion can infer the output schema when the target contains
a schema variable. The inferred schema places key columns first, then
payload columns. A scalar key defaults to the name `key`; tuple keys default to
`key_0`, `key_1`, and so on. Supply `key_names` to choose the ordered key column
names. Supply one string for a scalar key or an ordered list of strings for a
tuple key; Python also accepts a tuple. The number of names must match the key
width, and names must be unique and non-empty. An explicit target schema keeps
its declared key columns; supplied names must match them. A named schema bound
requires that schema identity or a derived schema; dictionary inference creates
an anonymous schema.

Frame-to-dictionary conversion can infer the output key and payload schemas from
the source schema. The source must declare `hg.frame.key`. Its ordered key
columns determine the dictionary key types; one key column produces a scalar
key unless the requested output uses a one-field Tuple, and multiple key columns
produce a Tuple. The other frame columns become payload fields in frame column
order. Inferred Bundle fields are optional, and inferred TSB fields have type
`TS<T>`. The inferred payload keeps unrelated frame metadata and removes
`hg.frame.key`. An explicit payload schema keeps its field order, optionality,
and metadata; its fields map to all non-key columns by name. Both directions
support flat scalar columns.

Use type variables in the requested dictionary type to infer its key and Bundle
payload schema during wiring:

```python
import hgraph as hg
from typing import TypeVar
from hg_frame import TSF

KEY = TypeVar("KEY")
PAYLOAD = TypeVar("PAYLOAD")

@hg.graph
def count_rows(frame: TSF[Quotes]) -> hg.TS[int]:
    rows = hg.operators.convert[hg.TSD[KEY, hg.TS[hg.Bundle[PAYLOAD]]]](frame)
    return hg.operators.len_(rows)
```

| Operation | Input | Output |
| --- | --- | --- |
| `convert` | `TSD<K, TS<Bundle<Row>>>` or `TSD<K, TSB<Row>>` | Keyed `TSF<Schema>` |
| `convert` | Keyed `TSF<Schema>` | `TSD<K, TS<Bundle<Row>>>` or `TSD<K, TSB<Row>>` |
| `convert` | `TS<Frame<Schema>>` | `TSF<Schema>` |
| `convert` | `TSF<Schema>` | `TS<Frame<Schema>>` |
| `convert` | `TS<Column<T>>` | `TSC<T>` |
| `convert` | `TSC<T>` | `TS<Column<T>>` |
| `combine` | Named `TSC` inputs | `TSF<Schema>` |
| `combine` | Named scalar `Column` inputs | Scalar `Frame<Schema>` time series |
| `collect` | `TS<Bundle<Row>>` or `TSB<Row>` row events | `TSF<Schema>` |

Snapshot conversion infers the same schema from its source when the requested
schema is a type variable. `TS<Frame<Schema>>` and `TSF<Schema>` therefore convert
between a complete snapshot and a changing frame without repeating the schema.

### Dictionaries of rows

Declare the frame key in schema metadata. A scalar dictionary key supplies one
key column; a scalar Tuple supplies the complete ordered key tuple. Payload
fields supply the remaining columns by name. Their declaration order can differ
from the frame column order. A payload field cannot also supply a key column.

```python
@schema
class Payload:
    price: float

@schema(metadata={"hg.frame.key": ("id",)})
class Quotes:
    id: int
    price: float

@graph
def as_frame(rows: TSD[int, TS[Bundle[Payload]]]) -> TSF[Quotes]:
    return convert[TSF[Quotes]](rows)
```

```cpp
template <template <typename, auto...> typename Field> struct Payload {
    Field<double> price;
};

template <template <typename, auto...> typename Field> struct Quotes {
    Field<i64> id;
    Field<double> price;
    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

const auto as_frame = graph([](wp<TSD<i64, TS<Bundle<Payload>>>> rows) {
    return operators::convert[type<TSF<Quotes>>](rows);
});
```

To infer a schema from a dictionary payload, use a schema variable as the target.
`key_names` sets the key column names for scalar and tuple keys:

```python
import hgraph as hg
from typing import TypeVar
from hg_frame import TSF

SCHEMA = TypeVar("SCHEMA")


@hg.graph
def as_inferred_frame(rows: hg.TSD[tuple[int, str], hg.TS[hg.Bundle[Payload]]]) -> TSF[SCHEMA]:
    return hg.operators.convert[TSF[SCHEMA]](rows, key_names=("account", "venue"))
```

```cpp
template <template <typename, auto...> typename Field>
using InferredFrameSchema = SchemaVariableDeclaration<"INFERRED_FRAME_SCHEMA">;

const auto as_inferred_frame = graph([](wp<TSD<Tuple<i64, string>, TS<Bundle<Payload>>>> rows) {
    const auto key_names = std::array<std::string_view, 2>{"account", "venue"};
    return operators::convert[type<TSF<InferredFrameSchema>>](rows, "key_names"_n = key_names);
});
```

These conversions accept flat row schemas with the supported cell types.
A present invalid dictionary item retains its row and produces null payload
cells. Invalid TSB fields and absent optional Bundle fields also produce null
cells. In reverse conversion, null invalidates a TSB field or omits an optional
Bundle field. A null required Bundle field leaves the dictionary item present
and invalid. A null key raises an evaluation error because dictionary keys
cannot represent it. Root invalidation propagates in both directions.

### Snapshots, columns, and row events

Converting an incremental frame or column to a scalar creates an owning snapshot
of its current value. Later source changes do not change that snapshot. This
requires copying mutable column data. Copying an immutable snapshot can retain
its owner. Scalar snapshots contain ordered values and nulls; they do not retain
incremental row IDs. Importing a keyed frame snapshot reconciles rows by key;
it preserves existing row IDs and does not promise to reproduce a later
snapshot's row order. Importing an unkeyed snapshot replaces membership.

`combine` with `TSC` inputs borrows the named columns into a `TSF` view. Every
input must use the same row domain and complete visible row selection. Give a
keyed result its schema explicitly. Its key metadata must name the complete
ordered key tuple from the source frame, and the key columns must be borrowed
from that same source:

```python
import hgraph as hg
from hg_frame import TSF


@hg.graph
def rebuild(source: TSF[Quotes]) -> TSF[Quotes]:
    return hg.operators.combine[TSF[Quotes]](id=source["id"], price=source["price"])
```

```cpp
using namespace hg;
using namespace hg::literals;

const auto rebuild = graph([](wp<TSF<Quotes>> source) {
    return operators::combine[type<TSF<Quotes>>]("id"_n = source["id"], "price"_n = source["price"]);
});
```

The named arguments define column names. To infer an unkeyed schema while
requesting a frame output, use `TSF[SCHEMA]` in Python or `TSF<SCHEMA>` in C++.
The supplied column names and cell types define the output schema. An inferred
schema has no key metadata; specify a concrete keyed schema when the result
must preserve a key tuple.

```python
@hg.graph
def infer_columns(source: TSF[Quotes]) -> TSF[SCHEMA]:
    return hg.operators.combine[TSF[SCHEMA]](price=source["price"])
```

```cpp
const auto infer_columns = graph([](wp<TSF<Quotes>> source) {
    return operators::combine[type<TSF<SCHEMA>>]("price"_n = source["price"]);
});
```

Pass a named bundle of columns as the positional argument when that form fits
the graph. Its field names and cell types define the inferred output schema:

```cpp
const auto rebuilt = operators::combine(bundle("price"_n = source["price"]));
```

Scalar `Column` inputs align by position and must have equal lengths.

`collect` accumulates complete row events. Use `collect[TSF[SCHEMA]]` in Python
or `collect[type<TSF<SCHEMA>>]` in C++ to infer its columns from a `Bundle` or
`TSB` row. It uses the row field names and cell types and preserves the row
schema metadata. Optional Bundle fields become present nullable columns. TSB
fields must be scalar time series and become present columns. Key behavior
comes from the metadata on the actual row schema; a free TSB assembled from
named arguments has no key metadata and therefore produces an unkeyed frame.

Unkeyed collection appends each row. Keyed collection inserts or replaces the
complete row. Source invalidation preserves accumulated rows. An optional reset
clears the frame before applying a simultaneous valid row event; reset alone
produces a valid empty frame.

## Scalar values

For a complete column or table that updates as one value, use `Column<T>` or
`Frame<Schema>`. These immutable owning scalars keep the data together, with the
frame schema declaring each column's name and cell type. Include
`<hg/frame/column.hpp>`, `<hg/frame/frame.hpp>`, and `<hg/frame/literal.hpp>`.

```cpp
using namespace hg;
using namespace hg::frame;

template <template <typename, auto...> typename Field> struct Quotes {
    Field<double> bid;
    Field<double> ask;
};

auto prices = ScalarValue<Column<double>>::from_literal({1.0, NULL_VALUE, 3.0});
auto quotes = ScalarValue<Frame<Quotes>>::from_literal({
    {"bid", {1.0, NULL_VALUE}},
    {"ask", {1.5, 2.5}},
});
```

A frame literal supplies every column by name. Columns must have equal lengths and
cell types must match the schema. Ordinary `TS<Column<T>>` and `TS<Frame<Schema>>`
accept these literals in `run_graph` inputs. Scalar equality compares schema, row
count, nulls, and ordered values.

`ColumnView<T>` and `FrameView<Schema>` borrow scalar data during a node invocation.
An owning `ScalarValue` copied from a mutable frame view retains a snapshot for later use.

## Python frame values

To use Arrow, Polars, or Pandas calculations inside Python nodes, declare the
input as `TS[Frame[S]]` and select its Python representation. Importing
`hg_frame` registers the `frame` node option. Set `HG_PYTHON_FRAME_TYPE` before
importing it to select the process default:

```sh
export HG_PYTHON_FRAME_TYPE=polars
```

Supported values are `native`, `arrow`, `polars`, and `pandas`; the default is
`native`. Set `__hg_node_options__ = {"frame": "polars"}` in a module to select
its node default. An explicit node option overrides the module setting:

```python
from hgraph import TS, compute_node, schema
from hg_frame import Frame


@schema
class Quotes:
    bid: float
    ask: float


@compute_node(frame="pandas")
def row_count(value: TS[Frame[Quotes]]) -> TS[int]:
    return len(value.value)
```

The representation applies to evaluation and lifecycle callbacks, including
frames nested in scalar bundles and collections. `run_graph` captures frame outputs using the process
default. Node settings do not change the captured representation.

| Setting | Python value |
| --- | --- |
| `native` | Owning `hg_frame.NativeFrame`, with `size` and `len()` |
| `arrow` | `pyarrow.Table` |
| `polars` | `polars.DataFrame` |
| `pandas` | `pandas.DataFrame` with nullable Arrow dtypes |

Frame inputs accept `NativeFrame`, Arrow C streams, and DataFrame interchange
providers. Column names and cell types must match the declared schema; input
columns are reordered to declaration order. `NativeFrame` retains its storage
after the callback or graph run and exposes an Arrow C stream when built with
Arrow support. Pass one frame directly to `run_graph` for a constant input, or
pass a list of frames for a tick history.

This conversion requires a flat frame schema. It applies to scalar `Frame[S]`
values and `TS[Frame[S]]` ticks. `TSF[S]` uses incremental frame updates.
Python graphs can use `TSF[S]` with native frame operators, but Python compute-node
callbacks accept `TS[Frame[S]]` snapshots; use the [snapshot conversions](#conversion-and-construction)
to pass a frame value to a callback.
Arrow, Polars, and Pandas conversion requires `HG_FRAME_BUILD_ARROW=ON`;
native representation requires only `HG_FRAME_BUILD_PYTHON=ON`.

## C++ Arrow IPC streams

To send a frame snapshot to an Arrow IPC consumer, call
`to_arrow_ipc(frame_view, options)` from `<hg/frame/arrow_ipc.hpp>`. When adding
the extension source to a CMake project, build with `HG_FRAME_BUILD_ARROW=ON`
and link `hg::frame_arrow`. The function returns
`arrow::Result<std::string>` with an owning contiguous IPC stream. The source
must remain valid and unchanged until serialization returns; the string can
outlive the frame. The optional `arrow::ipc::IpcWriteOptions` selects
compression, including LZ4 frame or ZSTD. The stream contains a frame snapshot,
not incremental `TSF` updates or removals.

## Keyed row updates

If application keys identify records, use a keyed `TSF` so updates can insert or patch
those records. Schema metadata declares the key columns; omitted non-key fields are
null on insertion and unchanged on a patch, while `REMOVE` deletes a row.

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
#include <hg/frame/frame.hpp>
#include <hg/frame/literal.hpp>
#include <hg/library/operators.hpp>
#include <hg/run_graph.hpp>

#include <iostream>

using namespace hg;
using namespace hg::frame;
using namespace hg::operators;
using namespace literal;

template <template <typename, auto...> typename Field> struct Trades {
    Field<i64> id;
    Field<double> price;

    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

int main() {
    const auto total = [](wp<TSF<Trades>> trades) {
        return sum_(select_column<"price">(trades));
    };
    std::cout << run_graph(total, {
        {{{"id", i64{1}}, {"price", 10.0}}, {{"id", i64{2}}, {"price", 20.0}}},
        {{{"id", i64{1}}, {"price", 12.0}}},
        {REMOVE({{"id", i64{2}}})},
    }) << '\n';
}
```

Output:

```text
[30, 32, 12]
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


Keys can contain `i64`, `string`, `symbol`, `date_t`, or `date_time_t` cells,
including nulls. Duplicate live keys are rejected. A patch supplies every key
field and cannot change the key.
Remove the old row and insert the new key to change it.

## Appending rows

For incoming rows that do not have application keys, use an unkeyed `TSF` to append
each literal row. If only one column is needed, a `TSC<T>` literal appends nullable
cells in the same way:

```cpp
auto sizes = [](wp<TSC<i64>> values) { return operators::len_(values); };
auto result = run_graph(sizes, {{i64{10}, NULL_VALUE}, {i64{20}}});
```

This graph publishes row counts of two and three. Null cells count as rows. Existing
unkeyed rows can be modified or removed through the [node API](frame-nodes.md).
Internal row IDs identify rows within one input's row domain; they are separate from
application keys. Consumers must discard removed IDs.

## Empty, skipped, and invalid inputs

To distinguish an empty table from an update gap or a withdrawn value, use the
incremental input markers. An empty literal makes an invalid input valid and empty,
but leaves an already valid input unchanged; `SKIP` leaves the input as it is, and
`INVALID` removes its current value. The markers come from `literal`.

```cpp
using namespace literal;

auto result = run_graph(sizes, {{i64{10}}, SKIP, INVALID, {}});
```

The row counts are `[1, None, None, 0]`. Invalidation clears the input; the final
empty literal starts a new valid empty column.

## Queries and reductions

To summarize current rows or inspect their membership, use the frame overloads of
the existing library operators:

| Operator | Result |
| --- | --- |
| `len_(frame_or_column)` | Number of current rows, including null cells |
| `is_empty(frame_or_column)` | Whether there are no current rows |
| `sum_(numeric_column)` | Sum of non-null cells in `TSC<i64>` or `TSC<double>` |
| `frame::count_non_null(column)` | Number of non-null cells in any supported column type |
| `mean(numeric_column)` | Mean of non-null cells, as `TS<double>` |
| `min_(column)` / `max_(column)` | Minimum or maximum non-null numeric, date, or datetime cell, preserving the cell type |
| `valid(value)` | Whether the root time series is valid |
| `all_valid(value)` | Whether the root and, for a frame, each immediate column are valid |
| `count(value)` | Number of root ticks |

The sum is zero for a valid empty or all-null column. Invalidation invalidates queries
and sums. Column updates can publish an unchanged row count. Floating-point sums use
incremental arithmetic and can differ from a fresh scan through rounding.

Mean, minimum, and maximum invalidate their output when a valid column has no
non-null cells. Counts return zero. Their grouped forms and numeric result rules
are described in [grouped aggregation](frame-grouping.md#counts-means-and-extrema).

## Testing and printing

To check how row updates affect a graph, pass row literals to `run_graph` and compare
its captured deltas. Keyed frame expectations match rows by key and patches by
modified field; unkeyed expectations name rows so later updates can refer to them
without predicting internal IDs:

```cpp
auto matches = actual.equals({
    {{"a", 10.0}, {"b", 20.0}},
    {{"a", 11.0}},
    {{"b", REMOVED}},
});
```

Each expected tick describes the complete delta. Use `SKIP` for no publication and
`INVALID` for invalidation. Printed incremental results include internal row IDs;
printed scalar columns show nullable cell values.

For row calculations and table transformations, see
[column expressions](frame-expressions.md). To maintain totals for each venue or
other key, use [grouped aggregation](frame-grouping.md). To combine matching rows
from two tables, use [frame joins](frame-joins.md). For custom row processing and
aggregate implementations, see [frame nodes and interchange](frame-nodes.md).

## Grouped literals and expectations

To construct a scalar frame containing groups, keep the named-column syntax and
supply ordinary Dict and Bundle literals. Every leaf supplies a column array of
the same length. Required Bundle fields must be present:

```cpp
template <template <typename, auto...> typename Field> struct Measures {
    Field<i64> amount;
    Field<string> text;
};
template <template <typename, auto...> typename Field> struct Accounts {
    Field<i64> id;
    Field<Dict<string, Bundle<Measures>>> groups;
    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

auto value = ScalarValue<Frame<Accounts>>::from_literal({
    {"id", {i64{1}}},
    {"groups", {{"X", {{"amount", {i64{3}}}, {"text", {"owned text"}}}}}}});
```

For live grouped frames, use `GROUPED` to separate row changes from category
membership changes. This permits category insertion or removal even when the
frame has no rows:

```cpp
GROUPED({{"groups", {{"groups", {{"X", {}}}}}},
         {"rows", {{{"id", i64{1}},
                    {"groups", {{"X", {{"amount", i64{3}}, {"text", NULL_VALUE}}}}}}}}})
```

The outer `groups` entry supplies named group fields with recursive Bundle/Dict
structure. Empty leaf payloads change only membership. `{key, literal::REMOVE}`
removes a dictionary entry. The outer `rows` entry uses the existing keyed row
syntax; grouped cells recursively name the categories and leaf patches.
Omitted patch leaves remain unchanged. Row insertion initializes omitted cells
to null. `GROUPED({})` creates a valid empty frame when invalid and otherwise
leaves it unchanged. `literal::INVALID` invalidates the frame.

Native `run_graph` expectations use the same envelope. Structural removals use
`literal::REMOVED`; keyed row removals retain `literal::REMOVE({key fields})`.
Unkeyed expected rows use capture names inside `rows`. Those names are separate
from schema field names. Native retained ticks own category keys and scalar cell
values; live and retained formatting print `GROUPED(rows=..., groups=...)`.
Grouped wire encoding and queue replay are unavailable.
