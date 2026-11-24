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

Matching columns must have equal cell types. Integer, string, and symbol matching
columns are supported. Convert columns before joining if their types differ.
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
