# Frame pivots

Use `frame::pivot(source, specification)` to maintain totals across row groups and
category columns. The result is a `TSF` whose `Bundle` and `Dict` column groups
represent each requested category hierarchy. Include `<hg/frame/pivot.hpp>` and
link `hg::frame` using the [frame build setup](index.md#frame).

## Choosing rows and columns

A `PivotSpecification` describes the result during wiring:

```cpp
auto result = frame::pivot(trades, PivotSpecification{
    .rows = pivot_rows({"region", "account"}, {0, 1, 2}, "level"),
    .columns = {
        pivot_columns("markets", {"venue", "side"}, {0, 1, 2},
            "quantity"_n = operators::sum_(col("size")),
            "average"_n = operators::mean(col("size"))),
        pivot_columns("sides", {"side"}, {1},
            "rows"_n = operators::len_(col("size")))},
    .measures = pivot_measures("quantity"_n = operators::sum_(col("size")))});
```

`rows` enables grouping. A level selects that many leading axes: level 0 gives
the grand total, level 1 groups by region, and level 2 groups by region and
account. The explicit `i64` level column and all row axes form the result key.
Axes omitted by a rolled-up level have null cells. The level distinguishes those
placeholders from actual null categories. `pivot_rows({}, {0}, "level")` requests
a single grand-total row.

Each named column hierarchy is independent. The example produces `markets`
and `sides` without creating combinations between them. For `markets`, the type
shape is:

```text
Bundle{
  totals: Measures,
  children: Dict<NullableVenue, Bundle{
    totals: Measures,
    children: Dict<NullableSide, Measures>
  }>
}
```

`totals` appears only at selected levels; `children` connects prefixes through
the deepest selected level. With no column axes, the named field is the measure
Bundle itself. Aggregates at every level consume source rows directly, so a mean
uses source contributions rather than averaging child means.

Axes must be top-level `i64`, `string`, `symbol`, `date_t`, or `date_time_t`
columns. Calculate other axes with
[`with_columns`](frame-expressions.md#adding-or-replacing-columns) first.
`fixed_columns` retains named source columns; when grouping, each must be a row
axis. Top-level `measures` adds named aggregate columns outside the hierarchies.
Every measure in grouped mode must be an explicit aggregate. The supported
[aggregate expressions and result rules](frame-grouping.md) also apply to pivots.

## Preserving source rows

Omit `rows` when the result should keep every source row. This mode preserves
the source row domain, row IDs, and key columns. Measures may be raw expressions
or aggregates. A raw expression retains its null cells; an aggregate reduces the
contributors of its result cell. Use this mode to distribute source values into
category columns without assigning new row identities.

This complete example keeps the source rows and places their quantities in a
venue dictionary. The reader selects category X with the same key construction
used for grouped pivots:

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
#include <hg/frame/pivot.hpp>
#include <hg/frame/literal.hpp>
#include <hg/run_graph.hpp>
#include <iostream>

using namespace hg;
using namespace hg::frame;
using namespace hg::literals;

template <template <typename, auto...> typename Field> struct Trades {
    Field<i64> id;
    Field<symbol> venue;
    Field<i64> size;
    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

int main() {
    const auto read = node([](In<TSF<RESULT>> input, Out<TS<i64>> output) {
        const auto key = category_key<symbol>(symbol{"X"});
        const auto values = input.extension_descriptor().field(symbol{"venues"})
            .field("children").at(key.view()).field("quantity").column<i64>();
        output.set(*values.cell(0));
    });
    const auto graph = [&](wp<TSF<Trades>> trades) {
        return read(frame::pivot(trades, PivotSpecification{
            .columns = {pivot_columns("venues", {"venue"}, {1}, "quantity"_n = col("size"))}}));
    };
    std::cout << run_graph(graph, input<TSF<Trades>>({
        {{{"id", i64{1}}, {"venue", symbol{"X"}}, {"size", i64{3}}}},
        {{{"id", i64{1}}, {"size", i64{7}}}},
    })) << '\n';
}
```

Output:

```text
[3, 7]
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

A specification can be copied and retained during wiring. Names, axes, levels,
and measure assignments may come from wiring-time collections. Declared C++
schemas and schemas registered during wiring use the same implementation.

## Reading categories and updates

Read ordinary grouped fields through the [frame field API](frame-nodes.md#dictionary-and-bundle-column-groups).
`category_key<T>` constructs the dictionary key for a category:

```cpp
const auto category = category_key<symbol>(symbol{"X"});
const auto quantity = input.extension_descriptor().field(symbol{"markets"})
    .field("children").at(category.view()).field("totals").field("quantity").column<i64>();
```

A category key is an ordinary Bundle with an optional `value` field.
`category_key<symbol>(std::nullopt)` addresses the null category. The overload
accepting a `ScalarType` and optional `Scalar<>` supports runtime schema access.
These overloads use the active scalar allocation context. Outside that context,
call `category_key(type, value, memory)` with an explicit allocator, as for
ordinary Bundle construction.

Missing row/category combinations have null cells, including count measures.
An existing combination containing only null operands follows the aggregate's
all-null rules. A valid empty input produces a valid output; a requested grand
total remains present with each kernel's empty result.

Rows and categories keep their identities while contributors remain. The node
applies all changes before removing empty groups, so simultaneous contributor
replacement preserves live identities. Reappearance after removal creates a new
lifetime. Source invalidation invalidates the result; revalidation rebuilds it.
Reference switching follows the normal frame row-remapping contract.

Native [grouped literals and expectations](frame.md#grouped-literals-and-expectations)
can capture and check pivot output. Python wrappers, grouped Arrow interchange,
wire encoding, queues, and joins are not available.
