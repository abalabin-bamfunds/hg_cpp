# Updates and literal forms

To describe test inputs, expected results, or collection deltas, use literals for the
values and changes at each evaluation time. A collection update changes only the
supplied items unless the type's operation explicitly copies a complete value.

| Operation | Python | C++ literal |
| --- | --- | --- |
| No input update | `None` | `SKIP` |
| Invalidate a supported time series | `INVALID` | `INVALID` |
| Remove a dictionary key | `{key: REMOVE}` | `{{key, REMOVE}}` |
| Remove a sparse list index | `{index: REMOVE}` | `{{index, REMOVE}}` |
| Add set members | `{1, 2}` or `SetDelta(added={1, 2})` | `{1, 2}` |
| Remove set member | `{Removed(1)}` or `SetDelta(removed={1})` | `{REMOVED(1)}` |
| Update list position | `{0: 18}` | `{{0, 18}}` |
| Update bundle field | `{"reading": 18}` | `{{"reading", 18}}` |
| Update dictionary item | `{1: 18}` | `{{1, 18}}` |

C++ examples import `using namespace literal;`. The `_n` named-argument suffix
belongs to the separate namespace `hg::literals`; examples using it also import
`using namespace hg::literals;`. For an explicitly constructed scalar message,
use `TimeSeriesLiteral(value)`. Braces select the collection initializer-list form.

Omitted collection items remain unchanged. Empty collection deltas do not clear previous
items. Nested deltas follow the declared child type. A scalar dictionary inside `TS`
remains one scalar; a dictionary delta applies only to `TSD`.

`INVALID` invalidates TS, TSL, TSB, TSS, and TSD roots and their compatible
items. Invalidating a TSS, sparse TSL, or TSD reports its previous members as
removed. Removing a sparse list index or dictionary key removes its item;
invalidating the item preserves membership. Fixed TSL positions cannot be removed.

## Initial values in wiring

To supply one initial collection value to a C++ node, graph, or operator, include
`<hg/literal/value.hpp>` and pass `hg::Literal{...}`. Named arguments also accept
braces directly:

```cpp
const auto read = hg::graph(
    [](hg::wp<hg::TSD<hg::i64, hg::TS<hg::i64>>, "values"_n> values) {
        return values;
    });

auto positional = read(hg::Literal{{1, 10}, {2, 20}});
auto named = read("values"_n = {{1, 10}, {2, 20}});
```

The receiving declaration determines the literal's type. The literal uses the
update forms above, applied once to an initially empty collection. Omitted
contained time series remain invalid. Removal markers follow the usual delta
rules. A wiring literal describes one initial value; use the
[runner input forms](testing.md) to supply a sequence of ticks.
Root `SKIP` and `INVALID` literals infer an ordinary guarantee because they do
not supply a constant value. A declaration with a stronger guarantee rejects
them.

When an operator overload accepts either `List<i64>` or `TS<List<i64>>`, a
collection literal selects the scalar-list form. An explicit `TS<List<i64>>`
parameter requires the time-series form.

`hg::Literal` owns its contents, including nested collections and strings. A
graph parameter fixes the literal's type before forwarding it and constructs
its time series only when consumed. For example, a literal accepted as
`TSD<i64, TS<i64>>` stays a TSD when forwarded; another parameter cannot
reinterpret it as `TS<Dict<i64, i64>>`.

The call fails during wiring when the declaration cannot determine a unique
type. An empty literal requires declared item, key, and value types.

## Recorded results

To check partial changes as well as final values, compare the recorded scalar values
or collection deltas. Python TSS results use `SetDelta`.
Invalidated contained items use `INVALID`; removed dictionary keys use `REMOVE`. Both no
root output update and root invalidation record as `None`. Observe `valid` explicitly
when a test must distinguish those events.

C++ literal-aware `GraphRunResult<>.equals({...})` compares recorded deltas. `SKIP`
requires no update and `INVALID` requires invalidation. Wrap a plain function in
`graph(function)` to request this result form when its inferred scalar result otherwise
selects the typed comparison API. Typed scalar `.equals<T>(...)` comparisons use
optional scalar values instead. See [testing](testing.md) for typed input sequences and
comparison behavior.

For `TSW` output, compare the complete delta using `cleared`, `added`, and `removed`:

```cpp
CHECK(actual.equals({
    {{"added", {10}}},
    {{"added", {20}}, {"removed", {10}}},
    {{"cleared", true}, {"removed", {20}}},
}));
```

The added and removed lists contain scalar values in observation order. Omitted
`cleared` means false; omitted lists mean empty. `{}` expects a published empty
delta, including a readiness-only notification. Use tick inspection to check
observation timestamps and warmup metadata.

Count-window input literals describe commands: a scalar appends one observation,
`CLEAR` clears, and `CLEAR(value)` clears and appends. An empty scalar collection
is an observation. `INVALID` invalidates a count-window root and discards its
history; the next append or clear starts new history. Duration histories are produced
by `to_window()`.
