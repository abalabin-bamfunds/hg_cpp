# Joining frames

To attach current quotes to trades while retaining trades with no quote, use a
left join. Matching columns are explicit:

```cpp
using namespace hg::literals;

auto enriched = frame::join(
    trades, quotes, "on"_n = "instrument", "how"_n = "left");
```

Here both inputs contain `instrument` columns with the same cell type. The output
contains the trade fields and the quote fields. A missing quote supplies nulls
for its fields. When either input changes, the join updates affected result rows.
Both input frames must be valid; an empty valid frame is a table with no rows.

`frame::join` forwards to the frame overload of `operators::join`. The latter is
also available directly in graph code. Both accept resolved C++ schema
declarations and schemas registered during wiring.

## Choosing rows

The `how` option determines which rows are retained:

| Value | Result |
| --- | --- |
| `"inner"` | Every matching left/right row combination; the default |
| `"left"` | Matches and each unmatched left row |
| `"right"` | Matches and each unmatched right row |
| `"full"` | Matches and unmatched rows from either input |
| `"semi"` | Left rows with at least one match; left fields only |
| `"anti"` | Left rows with no match; left fields only |
| `"cross"` | Every left/right row combination; omit `on`, `left_on`, and `right_on` |

For example, two left rows and three right rows with the same matching values
produce six inner-join rows. Matching columns need not be declared frame keys.

To match different column names, provide `left_on` and `right_on` instead of `on`:

```cpp
auto enriched = frame::join(
    trades, quotes,
    "left_on"_n = "instrument", "right_on"_n = "symbol",
    "how"_n = "left");
```

Matching columns must have equal cell types. Integer, string, symbol, date, and
datetime matching columns are supported. Convert columns before joining if their
types differ.
Output payloads support all frame cell types.

`on`, `left_on`, and `right_on` accept one name or a BG `List<string>` or
`List<symbol>` of names. Composite matching pairs names by list position.

## Nulls and output fields

Null matching cells do not match by default. Set `"nulls_equal"_n = true` to match
corresponding nulls. This setting is independent of frame-key and grouping
equality.

Output fields follow left-field order, then retained right-field order. Colliding
right names receive `"_right"` by default; `suffix` selects another suffix.
Matching columns coalesce into one output column by default except for full
joins. Set `coalesce` explicitly to enable or disable this behavior. Coalescing
uses the left matching-column name and takes the right value when the left row
is absent.

Output row order is unspecified. Identify rows by their values or declared keys,
rather than their position.

## Keys and copying

Declared frame keys let wiring prove uniqueness without scanning input values.
A matching tuple is unique when it contains that input's complete key. For
example, a quote frame keyed by `instrument` has at most one matching quote for
each trade joined on `instrument`.

When the right matching tuple is unique, a left join preserves left row IDs and
borrows left columns. It copies right values into that row domain. Joins that
repeat or remap source rows copy those values. Selected rows can borrow columns
through the existing frame filter view. These choices do not change matching
or output values.

The result retains a source key only when its columns and uniqueness are
preserved. Matching columns do not automatically form a result key. See
[frame node outputs](frame-nodes.md#borrowed-and-computed-outputs) for ownership
and view lifetimes.

## Joining several tables

To combine tables with different key columns, pass an explicit output `keys` list
and named input specifications. Wrap each source in `frame::inner` when every
result must include it, or `frame::outer` when it may be absent.

For example, positions keyed by `account_id` can combine with quotes and orders
keyed by `(account, venue)`. The position contributes to every matching venue:

```cpp
const auto keys = ScalarValue<List<symbol>>{
    std::array{symbol{"account"}, symbol{"venue"}}};
auto joined = frame::join(
    "keys"_n = keys.view(),
    "positions"_n = frame::inner(
        positions,
        "on"_n = bundle("account"_n = "account_id"),
        "columns"_n = bundle("position"_n = "quantity")),
    "quotes"_n = frame::outer(
        quotes, "columns"_n = bundle("bid"_n = "bid")),
    "orders"_n = frame::outer(
        orders, "columns"_n = bundle("order_size"_n = "size")));
```

The input names identify specifications. Each `on` bundle maps a shared matching
name to a source column name. Each `columns` bundle maps an output name to a
source column name. These mappings add no selection or renaming nodes.
`operators::join` accepts the same call directly. Schemas registered during
wiring use this API and the same implementation as C++ schema declarations.

Omitting `on` uses the source's actual declared keys with their original names.
An unkeyed source then imposes no matching constraints. Omitting `columns` selects
all source columns in schema order, emitting same-named matching keys only once.
An explicit empty bundle selects no matching columns or no payload columns,
respectively. Every matching name must occur in `keys`; every output-key
component must have at least one source. Matching cell types must agree and be
integer, string, symbol, date, or datetime. Aliases must make all payload output
names unique.

A missing matching column imposes no constraint. A present null matches a present
null and differs from every concrete value. Each result contains compatible
contributors and includes every inner input. Outer inputs contribute whenever
compatible; incompatible outer contributions produce separate rows. Results do
not depend on input declaration order or update order.

In the example, a position for account 1 produces `(1, null)` while quotes and
orders are empty. A quote at venue X replaces it with `(1, X)`. An order at venue Y
adds `(1, Y)` with null quote values. Removing both restores `(1, null)`. An order
at X instead joins the existing `(1, X)` row. All source frames must be valid,
including outer inputs; an empty valid frame represents no available rows.

The output starts with the key columns in `keys` order, followed by selected
payload columns in input and mapping order. Each payload column reads one source
column and is null when its contributor is absent. A key component uses its first
present supplier, including a present null. Distinct contributor combinations
with the same output key are errors. Include another key component or aggregate
the input when several rows must remain distinguishable.

Owned results preserve output row IDs while an output key remains present.
When declared source keys prove that the output can preserve an inner input's
row IDs, the output borrows that input's key and payload columns and copies
the other payload columns. Its row IDs then follow source row lifetimes. Both
forms publish changes incrementally; output row order remains unspecified.
