# Collection operators

Use collection operators to query or summarize current items. They do not accumulate
successive input events. The code fragments use existing collection connections and
direct Python imports or C++ namespace imports.

## Scalar extrema

Use `min_(first, second, ...)` or `max_(first, second, ...)` to compare scalar
time series. Arguments can mix scalars and time series of one type: `i64`,
`double`, `string`, `date_t`, `time_of_day_t`, `date_time_t`, or `timedelta_t`. Numeric types do not convert
to one another. A single argument returns that time series unchanged; use
[`mins` or `maxs`](library-stateful.md#sums-mins-maxs-means) for running extrema.

Required arguments gate evaluation. `opt(value)` allows an invalid candidate
to be skipped. With no valid candidates, the result is invalid unless an
explicit `default_value` supplies a valid fallback. Optional and fallback
overloads produce ordinary outputs. A fallback change alone does not publish
while candidates contribute.

## Collection reductions

To summarize the current items, use `sum_(values)`, `min_(values)`, `max_(values)`,
or `mean(values)` on a numeric fixed-size TSL, TSD, TSS, or scalar list, set, or
dictionary time series. They accept `i64` and `double` items. Sums and extrema retain
the item scalar type. `mean` returns `double` and accumulates in `double`; integer sums use the
[wrapping policy](library-numeric.md#arithmetic).

Fixed-size TSL extrema also accept string, date, time-of-day, timestamp, and duration items.
To select the earliest timestamp in a `TSS<date_time_t>`, use `min_(values)`.

These reductions also accept numeric `TSW` inputs produced by
[`to_window`](library-stateful.md#to_window). They calculate over current observations.
Window extrema and mean require readiness; sum accepts a valid window before readiness.
An empty valid window sums to zero and has no extrema or mean.

Scalar collection inputs are `TS<List<T>>`, `TS<Set<T>>`, or `TS<Dict<K, T>>`.
Python uses `TS[tuple[T, ...]]`, `TS[frozenset[T]]`, or `TS[dict[K, T]]`.
Dictionary reductions use values and ignore keys. Required overloads check root
validity for these inputs.

An ordinary call requires a valid collection and valid immediate items. `opt(values)`
selects an optional overload that skips invalid items:

::::{tab-set}
:sync-group: language

:::{tab-item} Python
:sync: python

```python
from hgraph import opt
from hgraph.operators import sum_

complete_total = sum_(values)
available_total = sum_(opt(values))
```
:::

:::{tab-item} C++
:sync: cpp

```cpp
auto complete_total = sum_(values);
auto available_total = sum_(opt(values));
```
:::
::::

With no contributing items, sum publishes zero and the other reductions invalidate their
output. An invalid optional collection has no contributing items. These nodes do not
schedule on start; an input change schedules the calculation. Skipped cycles preserve
the previous result.

Numeric collection extrema and fixed-size TSL extrema accept
`min_(values, default_value=fallback)` or `max_(values, default_value=fallback)`
to publish a fallback when no valid items contribute. C++ uses
`min_(values, "default_value"_n = fallback)`. The fallback accepts a scalar or
time series of the item type. An invalid fallback leaves the empty result invalid.
Fallback changes alone do not publish while items contribute. Required collection
and item validity, and window readiness, still gate evaluation. For non-window
collections, use `opt(values)` to allow invalid inputs. These fallback overloads
produce ordinary outputs.

Each evaluation reads the complete current collection. Item updates, invalidations,
additions, removals, and reference changes therefore contribute to the next result
without retaining previous item values. Ordinary outputs publish on each permitted
evaluation, including equal results. Extrema use ordinary floating-point comparisons in
enumeration order. TSD and TSS enumeration order is unspecified.

The `all_valid` sum propagates the observed collection guarantee. Optional sum always
has an ordinary output and publishes on each evaluation, including equal results. For
example, binding an invalid set and then observing `{0}` publishes `0` twice.

The other reductions retain ordinary, deduplicated, and final guarantees, and limit
const to final because an empty collection has no result. This applies to both overload
versions. Each evaluation takes O(N) work and O(1) auxiliary storage.

## Boolean reductions

To check a condition across a collection, use `all_(values)` or `any_(values)` on
a Boolean fixed-size TSL, TSD, TSS, or scalar list, set, or dictionary time series.
`all_` tests whether every contributing value is true; `any_` tests whether at least one is true.
They accept one collection argument. A required overload needs a valid root and valid
immediate items. `opt(values)` selects an overload that skips invalid items and treats
an invalid root as empty:

::::{tab-set}
:sync-group: language

:::{tab-item} Python
:sync: python

```python
from hgraph import opt
from hgraph.operators import all_, any_

complete = all_(values)
available = any_(opt(values))
```
:::

:::{tab-item} C++
:sync: cpp

```cpp
auto complete = all_(values);
auto available = any_(opt(values));
```
:::
::::

Use `valid_items(values)` to exclude invalid TSD items while still requiring root
validity, following the [valid-item rules](input-views.md#collection-views). It can also
be combined with `opt()`.

With no contributing items, `all_` publishes true and `any_` publishes false. Input
changes recalculate the result, including item validity changes and removals. Neither
operator schedules on start. Ordinary outputs publish equal results on separate
evaluations. Required overloads propagate the observed collection guarantee; optional
overloads produce ordinary outputs.

Each calculation retains no state. TSL, TSD, and scalar dictionary evaluation takes
O(N) work in the worst case; scalar lists take O(N) work with early termination. TSS
and scalar sets use one Boolean membership lookup.


## Collection queries

If a calculation depends on which keys exist, use `keys_(dictionary)` to obtain
a TSS of the dictionary's current keys. For a TSD,
it projects the existing key-set series, so value updates do not update the result.
It follows dictionary reference changes and preserves the dictionary guarantee.
For `TS<Dict<K, V>>`, it reconciles the current scalar dictionary's keys with the
output set. An unchanged key set does not publish another membership tick.

To track the keys of available items, use `keys_(valid_items(dictionary))`. The set
updates when an immediate item becomes valid or invalid. An invalid dictionary root produces
an invalid result; revalidation rebuilds the key set. `len_` and `is_empty` accept the
same valid-item view and query its current keys. These filtered queries produce
ordinary outputs.

To select keys that meet a changing Boolean condition, use `keys_where_true(mask)`.
It returns the keys whose TSD Boolean items are valid and true.
It updates when an item becomes false or invalid, or when a key is added or removed.

`values(dictionary)` exposes a dictionary's values. For `TSD<K, TS_T>`, it returns
a sparse TSL whose indices are the dictionary's stable item IDs. It shares the
dictionary's values and includes occupied items whose values are invalid. A direct
dictionary adds no evaluation node. A dictionary reference uses one node to select a reference
to the whole list.

Use `convert[type<TS<List<V>>>](values(dictionary))` in C++ to copy the current
values into a scalar list. Python uses `convert[TS[tuple[V, ...]]](values(dictionary))`.
For a scalar dictionary, `values(dictionary)` returns a scalar list directly.
That list retains duplicate values; its order is unspecified.

If only distinct current values matter, request `values[TSS[V]](dictionary)` in
Python or `values[type<TSS<V>>](dictionary)` in C++ for a TSD. The result contains
valid immediate item values, which must support equality comparison and hashing.
Removing or invalidating one item removes its value only when no other valid item
holds that value. Changes that
preserve the distinct set, including simultaneous value swaps, do not publish a
membership tick.

The TSS implementation retains a previous value per valid key and an occurrence
count per distinct value. Initialization reads all items; subsequent evaluations
process changed items without rescanning the dictionary. Root invalidation clears
this state and invalidates the result; revalidation rebuilds it.

To locate an item by value, use `index_of(values, item)` to search a scalar list or
fixed TSL. It returns the first matching index as `i64`, or `-1` if no item matches.
The item can be a scalar or a time series. TSL searches skip invalid immediate items without changing their
indices. The collection root and a time series search item must be valid.
Each search takes O(N) work and retains no state.

To count current items, use `len_(value)`, which returns an `i64` length. It counts
current TSS membership, physical TSD keys, or the items in `TS<List<T>>`, `TS<Set<T>>`,
and `TS<Dict<K, V>>`. Use
`len_(valid_items(dictionary))` to count only valid immediate TSD items. For fixed TSL
and TSB, it returns the declared item count as a wiring-time constant, independent of
item validity. These fixed-size queries add no runtime query node. Sparse TSL length
counts occupied slots, including invalid children. `is_empty(dictionary)` tests whether the dictionary has any physical keys;
`is_empty(valid_items(dictionary))` tests whether it has any valid immediate items.

To check whether an item or key is present, use `contains_(collection, key)` on a TSS,
TSD, or scalar list, set, or dictionary time series. Dictionaries test keys.
The key can be a scalar or a time series. List membership requires equality; set and dictionary lookup also requires
hashing.

TSS and TSD queries subscribe to the selected key. Unrelated key changes do not schedule
the query. Ordinary TSD membership ignores item validity and value updates. Use
`contains_(valid_items(collection), key)` to require a valid immediate item, following
the [valid-item rules](input-views.md#collection-views). A valid collection with no
matching key produces `false`; an invalid collection has no membership result. A time
series key tick recomputes membership, including an equal-valued ordinary tick.

To test subset inclusion, use `contains_(superset, subset)` with two TSS inputs
of the same item type. An empty subset is included in every valid superset.
Both roots must be valid. Initialization and reference rebinding enumerate the
subset; later updates process changed keys and retain only a missing-key count.

String and symbol overloads count Unicode code points with `len_` and test substrings with
`contains_`, including embedded NUL bytes. Both substring operands have the same scalar
type. These overloads accept scalars and time series.

Runtime queries require valid time series inputs and propagate their weakest observed
guarantee. An initially invalid collection does not produce a result. Ordinary inputs
can publish equal query results on successive changes; deduplicated outputs suppress
equal results.

Use named calls in Python. Its `len()` and `in` syntax cannot return wiring points.
See the [scalar annotation mappings](scalars.md#built-in-mappings) for scalar lists and sets.

Find the first matching position without changing list indices:

<!-- runnable-example -->
::::::{tab-set}
:sync-group: language

:::::{tab-item} Python
:sync: python

```python
from hgraph import graph, run_graph
from hgraph.operators import index_of

@graph
def position(values: tuple[int, ...], item: int) -> int:
    return index_of(values, item)

print(run_graph(position, [(10, 20, 10), None, (30, 20)], [10, 20, 10]))
```

Output:

```text
[0, 1, -1]
```
:::::

:::::{tab-item} C++
:sync: cpp

::::{tab-set}

:::{tab-item} Code

```cpp
#include <hg/library.hpp>
#include <hg/run_graph.hpp>
#include <iostream>

using namespace hg;
using namespace hg::operators;
using namespace literal;

auto position(wp<TS<List<i64>>> values, wp<TS<i64>> item) {
    return index_of(values, item);
}

int main() {
    std::cout << run_graph(position, {{10, 20, 10}, SKIP, {30, 20}}, {10, 20, 10}) << '\n';
}
```

Output:

```text
[0, 1, -1]
```
:::

:::{tab-item} Build and run

The [C++ example project](../guide/installation.md#c-example-project) builds this code as `main.cpp`.

```sh
cmake -S . -B build -DCMAKE_PREFIX_PATH="/path/to/site-packages"
cmake --build build --config Release
```

Run `./build/example` on Linux or macOS, or `build/Release/example.exe` on Windows.
:::
::::
:::::
::::::

Count distinct current values, retaining a value until its last contributing key disappears:

<!-- runnable-example -->
::::::{tab-set}
:sync-group: language

:::::{tab-item} Python
:sync: python

```python
from hgraph import INVALID, REMOVE, TS, TSD, TSS, graph, run_graph
from hgraph.operators import len_, values

@graph
def distinct_count(items: TSD[str, TS[int]]) -> int:
    return len_(values[TSS[int]](items))

print(run_graph(distinct_count, [
    {"a": 10, "b": 10},
    {"b": 20},
    {"a": 20},
    {"b": INVALID},
    {"a": REMOVE},
]))
```

Output:

```text
[1, 2, 1, None, 0]
```
:::::

:::::{tab-item} C++
:sync: cpp

::::{tab-set}

:::{tab-item} Code

```cpp
#include <hg/library.hpp>
#include <hg/run_graph.hpp>
#include <iostream>

using namespace hg;
using namespace hg::operators;
using namespace literal;
using namespace hg::literals;

auto distinct_count(wp<TSD<string, TS<i64>>> items) {
    return len_(values[type<TSS<i64>>](items));
}

int main() {
    std::cout << run_graph(distinct_count, {
        {{"a", 10}, {"b", 10}},
        {{"b", 20}},
        {{"a", 20}},
        {{"b", INVALID}},
        {{"a", REMOVE}},
    }) << '\n';
}
```

Output:

```text
[1, 2, 1, None, 0]
```
:::

:::{tab-item} Build and run

The [C++ example project](../guide/installation.md#c-example-project) builds this code as `main.cpp`.

```sh
cmake -S . -B build -DCMAKE_PREFIX_PATH="/path/to/site-packages"
cmake --build build --config Release
```

Run `./build/example` on Linux or macOS, or `build/Release/example.exe` on Windows.
:::
::::
:::::
::::::

## Scalar set operations

Two `TS<Set<K>>` inputs support union (`bit_or`, `|`), intersection (`bit_and`, `&`),
difference (`sub`, `-`), and symmetric difference (`bit_xor`, `^`). Both inputs must
have the same hashable item type. Python spells the scalar type `frozenset[K]`.
The result is a complete scalar set on each permitted evaluation.

Inputs are required by default. An invalid required input invalidates the result.
`opt()` selects overloads that treat invalid inputs as empty sets; marking either
operand selects that behavior for both operands. These overloads evaluate on input
changes without startup scheduling. Required overloads propagate the weakest observed
input guarantee; optional overloads produce ordinary outputs.

Ordinary outputs publish equal results on separate evaluations. Deduplicated outputs
suppress equal sets. Set operations retain no state between evaluations and construct
the result from the current input values.

For left and right input sizes N and M, with constant-time hash lookups, union and
symmetric difference take O(N + M) work, intersection takes O(min(N, M)), and
difference takes O(N). Temporary borrowed item views use storage bounded by the same
input counts, in addition to the result storage.

## Scalar list operators

For `TS<List<T>>` values, use `+` to concatenate two lists or append one item,
`*` with an `i64` count to repeat a list, and `-` with an item to remove every
equal item. Python uses `TS[tuple[T, ...]]` for the list value. List items may
be nested collections; subtraction requires equality-comparable items. The
list is the left operand. Item and count operands may be scalars or time
series. C++ also accepts a scalar `List<T>` on the right of concatenation.
Python scalar tuples do not currently resolve as `List<T>` operator operands;
pass both concatenated lists as `TS[tuple[T, ...]]` values.

Required inputs invalidate the result when any input is invalid. Revalidation
calculates from the current values. `opt()` on either operand selects an
optional overload and makes both operands optional. An invalid list contributes
no items to concatenation or repetition. An invalid appended or removed item
leaves the list unchanged. An invalid optional repeat count produces no tick and
preserves the current output. Before the first result, the output remains
invalid. A valid nonpositive count produces an empty list.

Required overloads propagate the weakest observed input guarantee. Optional
overloads produce ordinary outputs. Ordinary outputs publish equal results on
separate evaluations; deduplicated outputs suppress equal lists. These
implementations keep no auxiliary state. Concatenation takes O(N + M) work for
input lengths N and M. Append and removal take O(N). Repetition takes O(N × R)
work for N items and a positive repeat count R. The output requires O(N + M)
storage for concatenation, O(N) for append and removal, and O(N × R) for
repetition. An empty source list returns immediately for any count.

::::{tab-set}
:sync-group: language

:::{tab-item} Python
:sync: python

```python
combined = lhs + rhs
with_item = values + item
repeated = values * count
without_item = values - item
```
:::

:::{tab-item} C++
:sync: cpp

```cpp
auto combined = lhs + rhs;
auto with_item = values + item;
auto repeated = values * count;
auto without_item = values - item;
```
:::
::::

## Scalar dictionary subtraction

`TS<Dict<K, L>> - TS<Dict<K, R>>` keeps each left key-value entry whose key is absent
from the right dictionary. The key types must match and be hashable. The value types
may differ; right values are ignored. Python uses `TS[dict[K, L]]` and
`TS[dict[K, R]]`.

Inputs are required by default. An invalid required input invalidates the result.
`opt()` on either operand selects the optional overload: an invalid left dictionary
produces an empty result, and an invalid right dictionary leaves the left dictionary
unchanged. Optional outputs are ordinary. Required outputs propagate the weakest
observed input guarantee. Ordinary outputs publish equal results on separate
evaluations; deduplicated outputs suppress equal dictionaries.

The operator retains no state. For N left entries, it takes expected O(N) work and
O(N) temporary storage for borrowed entries, in addition to the result storage.

## Time series set operations

To combine changing memberships, use union (`bit_or`, `|`), intersection (`bit_and`, `&`),
difference (`sub`, `-`), or symmetric difference (`bit_xor`, `^`) on two `TSS<K>` inputs. Both inputs must
have the same key type. `eq` and `ne` compare membership; `is_empty` tests whether a set
has no members.

Two `TSD<K, TS_T>` inputs support the same set operators. `&` selects keys present in
both dictionaries, and `-` selects keys present only in the left dictionary. `|` selects
keys present in either dictionary, and `^` selects keys present in exactly one. The
result contains references to the selected items. When both inputs contain a selected
key, `|` uses the left item, even if that physical item is invalid. Use
`valid_items(lhs) | rhs` to exclude invalid left items so a valid right item can supply
that key. These operators accept `valid_items` on either or both inputs; that view
excludes invalid immediate items from membership. Both TSD roots must be valid. If
either root is invalid, the result is invalid until both roots are valid again.

TSS inputs are required by default. An invalid required input invalidates the
result. Revalidation computes the result from the current sets.

For TSS set operators, `opt()` selects overloads that treat invalid inputs as empty sets.
Marking either binary operand selects that behavior for both operands. Optional
overloads evaluate on input changes, without startup scheduling. TSD set operators do
not have optional-root overloads.

::::{tab-set}
:sync-group: language

:::{tab-item} Python
:sync: python

```python
from hgraph import opt
from hgraph.operators import is_empty

shared = lhs & rhs
available = opt(lhs) | opt(rhs)
empty = is_empty(available)
```
:::

:::{tab-item} C++
:sync: cpp

```cpp
auto shared = lhs & rhs;
auto available = opt(lhs) | opt(rhs);
auto empty = is_empty(available);
```
:::
::::

TSS set results publish only actual membership changes, including a first valid empty
result. Updating one operand without changing the result membership does not publish
another set tick.

Required TSS overloads propagate the weakest observed input guarantee. Optional TSS
overloads produce ordinary outputs. Boolean outputs publish on each evaluation unless their
resolved guarantee suppresses an equal result.

TSD set results expose ordinary dictionary and item-reference guarantees. Selected
reference targets retain their guarantees. Target updates reach consumers without
reevaluating the routing node.

For a set-operation fold, use `union`, `intersection`, `difference`, or
`symmetric_difference` with compatible TSS, `TS<Set<K>>`, or TSD inputs. Pass inputs directly, or
bind a fixed TSL to the named `values` pack (`union(values=items)` in Python or
`union_("values"_n = items)` in C++). Each operator folds from left to right; `difference` accepts
one or two inputs. At least one input is required. Python calls `union`; C++ calls `union_`.

With one input, the fold returns that input unchanged, including its validity. For multiple inputs,
each TSS fold step follows the corresponding binary operator's validity and guarantee rules. Mark
each operand with `opt()` when invalid roots should count as empty sets; an optional binary step
produces an ordinary result. Without `opt()`, an invalid required operand invalidates that step's
result. The named operators use the same membership-change publication rules as the binary
operators.

## Dictionary transforms

If a consumer needs a different key or grouping, use key-routing transforms to
reorganize a dictionary without copying its item values.
Their reference outputs identify source items. Target updates reach downstream
consumers without evaluating the transform again.

Choose the transform according to how the consumer identifies items. In this table,
`V` denotes a time series type:

| Need | Operator | Input | Output |
| --- | --- | --- | --- |
| Address items by another key | `rekey(ts, new_keys)` | `TSD<K, V>`, `TSD<K, TS<K1>>` | `TSD<K1, REF<V>>` |
| Group items by a changing category | `partition(ts, partitions)` | `TSD<K, V>`, `TSD<K, TS<P>>` | `TSD<P, TSD<K, REF<V>>>` |
| Combine groups into one dictionary | `unpartition(ts)` | `TSD<P, TSD<K, V>>` | `TSD<K, REF<V>>` |
| Exchange outer and inner key levels | `flip_keys(ts)` | `TSD<K, TSD<K1, V>>` | `TSD<K1, TSD<K, REF<V>>>` |
| Address nested items by key pairs | `collapse_keys(ts)` | `TSD<K, TSD<K1, V>>` | `TSD<Tuple<K, K1>, REF<V>>` |
| Split key pairs into nested groups | `uncollapse_keys(ts)` | `TSD<Tuple<K, K1>, V>` | `TSD<K, TSD<K1, REF<V>>>` |

Existing reference items retain their targets without adding another reference
layer. Invalid item targets retain their keys. An absent or invalid mapping item
in `rekey` or `partition` removes that source item's route. Source and mapping
changes both update routes. An input becoming invalid through reference rebinding
removes its routes. A valid empty source establishes a valid empty result.

`partition`, `flip_keys`, and `uncollapse_keys` remove empty output groups by
default. Pass `remove_empty=false` to retain groups after their last item is
removed. Python spells the value `False`.

To look up a source key by its value, use `flip(ts, unique=true)` to reverse a
`TSD<K, TS<V>>` into `TSD<V, TS<K>>`.
Keys and values must support hashing. An invalid source item has no reverse entry.
With `unique=false`, the result is `TSD<V, TSS<K>>`: each value groups all source
keys that hold it. Removing the last key removes the group. The `unique` argument
is a wiring-time scalar; Python uses `True` and `False`.

`rekey` requires distinct destination keys. Unique `flip` requires distinct valid
values. `unpartition` requires distinct item keys across its input groups. These
requirements are not checked during evaluation. Removals run before assignments.
Each removal erases its destination, including a destination overwritten by another
source. Later assignments win in update iteration order. No replacement source is
selected automatically; a later assignment can restore the destination.

Key collapse and expansion support exactly two key levels. Python represents
`Tuple<K, K1>` with `tuple[K, K1]`.

## getitem and getattr

Use `collection[key]` or `getitem(collection, key)` to select a collection item.
For `TS<List<T>>`, `key` can be an `i64` scalar or `TS<i64>`. Negative indices
count from the end. An out-of-range runtime index invalidates the result.
For `TS<Tuple<T...>>`, `key` is an `i64` scalar known during wiring. Negative
indices count from the end; an out-of-range index is a wiring error. The selected
tuple item determines the result type.

For `TS<Dict<K, V>>`, `key` can be a `K` scalar or `TS<K>`. A missing key
invalidates the result. Collection roots and time-series keys are required.
When a list index or dictionary key can miss, the result guarantee is the
weakest input guarantee capped at `final`. Tuple selection retains the tuple's
guarantee because its item is fixed during wiring.

For TSL and TSD values, selection follows the selected item's updates and
validity. A scalar key fixes the selection during construction; supported time
series keys can retarget it. For a TSB, `getattr(bundle, field)` selects a named
field, and `field` is a symbol. C++ also supports `bundle["field"_sym]`; Python
graph code uses `getattr(bundle, symbol("field"))`. A missing dynamic dictionary
key has no current item value. Python object scalar overloads use their annotated
result types; see [scalar values](scalars.md#python-object-scalars). For date
components or duration units, use the
[temporal field overloads](library-temporal.md#calendar-and-duration-fields).

## Construction and conversion

If two graph components use different collection shapes, use `convert[OUT](value)`
in Python or `convert[type<OUT>](value)` in C++ to copy the current value into the
required shape. Numeric conversion is specified in
[convert](library-numeric.md#convert).

| Source | Result |
| --- | --- |
| Scalar value | Singleton scalar List, scalar Set, or TSS |
| Scalar List | Fixed TSL or TSS |
| Scalar List | Scalar Set |
| Scalar Set | Scalar List or TSS |
| TSS | Scalar List or scalar Set |
| TSL | Scalar List |
| Scalar Dict | TSD |
| TSD | Scalar Dict |
| Scalar Bundle | Matching named TSB |
| Named TSB | Matching scalar Bundle |

Scalar collection conversion retains exact item types. List-to-Set conversion
removes duplicate items; Set-to-List and TSS-to-List do not define item order.
The explicit result type also selects singleton wrapping. For example,
`convert[TS[tuple[tuple[int, ...], ...]]](values)` wraps an integer List as one
item in another List.

Key and item scalar types must be compatible. Keys and set members require hashing.
List-to-TSL conversion requires exactly the declared size. Bundle fields match by
name. Conversion to a scalar collection requires a valid root and valid immediate
items. Sparse TSL-to-List conversion packs occupied items into the List and ignores
unoccupied indices. Every occupied item must be valid; an empty sparse TSL produces
an empty List. The [shape-conversion example](../guide/advanced-graphs/types.md#converting-collection-shapes)
shows both languages.

For scalar Dict to TSD conversion, request `deduplicated` on the TSD or its
items to suppress unchanged output updates without deduplicating the input Dict.
An omitted output guarantee retains the input guarantee.

To present several existing connections as one collection, use `combine[OUT](...)`.
It constructs a fixed TSL from positional time series or a TSB from named time series.
Items alias the supplied sources and retain their validity and change information.
For these forms, supply the result type explicitly; C++ uses `combine[type<OUT>]`.

For a TSB, the result schema defines the fields and their declaration order,
including inherited fields. Omitted fields use typed [`nothing()`](sources.md#nothing).
For example, construct a bundle with only its `bid` field supplied using
`combine[TSB[Quote]](bid=bid)` or `combine[type<TSB<Quote>>]("bid"_n = bid)` in C++.
Supplied scalar fields become constants. Unknown field names and incompatible
field types fail during wiring.
An omitted field must accept an always-invalid series with the final guarantee.
For example, an omitted const REF field fails because its reference guarantee is
stronger than final.

To group fields stored in separate dictionaries by key, pass their TSB to
`combine(columns)`. Every field must be a TSD with the same key type, and the
bundle must contain at least one field. The inferred result is a TSD of bundles
with the same field names. Its keys are the union of the input keys. A missing
key or invalid value in one dictionary gives an invalid field in that key's
bundle. Removing the key from every dictionary removes the output key.
Output fields reference the original time series, so values propagate without
copying or a graph per key.

Use a scalar List result to publish a snapshot of positional values, a TSS
result to maintain their distinct current values, or a scalar Bundle result to
construct named fields. Scalar arguments are accepted alongside time series.
For these forms, unmarked arguments require validity. Invalid `opt()` arguments
are omitted; scalar List items retain argument order. Bundle omission is
limited to optional schema fields. Missing required fields are wiring errors.
An optional Bundle field supplied without `opt()` still requires a valid input.

For example, `combine[TS[tuple[int, ...]]](x, opt(y), 7)` publishes `(x, 7)`
while `y` is invalid and `(x, y, 7)` while it is valid. It remains invalid while
the required `x` input is invalid. The C++ spelling is
`combine[type<TS<List<i64>>>](x, opt(y), i64{7})`.

For nested List items in Python, use inputs annotated with `TS[tuple[T, ...]]`.
Raw tuple arguments do not currently infer homogeneous List types through
generic operator calls.

<!-- runnable-example -->
::::::{tab-set}
:sync-group: language

:::::{tab-item} Python
:sync: python

```python
from hgraph import TS, TSL, graph, run_graph
from hgraph.operators import combine, sum_

@graph
def pair_total(left: int, right: int) -> int:
    return sum_(combine[TSL[TS[int], 2]](left, right))

print(run_graph(pair_total, [1, 2], [2, 3]))
```

Output:

```text
[3, 5]
```
:::::

:::::{tab-item} C++
:sync: cpp

::::{tab-set}

:::{tab-item} Code

```cpp
#include <hg/library.hpp>
#include <hg/node.hpp>
#include <hg/run_graph.hpp>
#include <iostream>

using namespace hg;
using namespace hg::operators;
using namespace literal;

auto pair_total(wp<TS<i64>> left, wp<TS<i64>> right) {
    return sum_(combine[type<TSL<TS<i64>, 2>>](left, right));
}

int main() {
    const auto result = run_graph(pair_total, {1, 2}, {2, 3});
    std::cout << result << '\n';
}
```

Output:

```text
[3, 5]
```
:::

:::{tab-item} Build and run

The [C++ example project](../guide/installation.md#c-example-project) builds this code as `main.cpp`.

```sh
cmake -S . -B build -DCMAKE_PREFIX_PATH="/path/to/site-packages"
cmake --build build --config Release
```

Run `./build/example` on Linux or macOS, or `build/Release/example.exe` on Windows.
:::
::::
:::::
::::::

## copy_with

To replace named fields without changing the original value, use
`copy_with(value, field=replacement)`. Python also accepts
`value.copy_with(field=replacement)`. Replacements can be scalars or compatible
time series. C++ supplies named replacements with `_n`:

```cpp
auto updated = copy_with(value, "price"_n = new_price);
```

Supply the source positionally; every named argument selects a replacement
field. For example, `copy_with(source, value=replacement)` replaces its `value`
field.

For a TSB, the result is a free TSB with the same schema, including inherited
fields resolved during wiring. Unchanged fields retain their wiring points.
Replacement constructs no runtime copying node; consumers select the validity
requirements for the resulting collection.
With replacements, the result has an ordinary root guarantee because its fields
can tick independently.

For a scalar Bundle, compound value, or Python dataclass, the result is a scalar time series
containing the replaced value. The source and every replacement require
validity. A permitted input update constructs a new value; invalidation of a
required input invalidates the output. Field names and declared replacement
types are checked during wiring. Scalar results propagate the weakest observed
input guarantee. A scalar Bundle keeps its actual schema,
including derived fields and absent optional fields; replacements must fit
the actual field types. Python dataclasses use `dataclasses.replace`.
Dataclass replacements select stored `init=True` fields. The constructor must
accept all stored `init=True` fields as keywords without additional required arguments.
Replacing a nested field replaces that complete field;
apply `copy_with` to the nested value to change one of its fields.

With no replacements, `copy_with(value)` returns the original wiring point.
The operator supports additional overloads through normal operator registration.

## Accumulation and emission

To build a collection from successive events, use `collect[OUT](value, reset=...)`. It accumulates
valid ticks into a scalar List, scalar Set, or TSS. Dictionary results use `collect[OUT](key=key,
value=value, reset=...)` and support scalar Dict and TSD. C++ supplies `type<OUT>` and `_n` named
arguments.

Dictionary key and value ticks both trigger updates when both inputs are valid.
Use `key=passive(key)` in Python or `"key"_n = passive(key)` in C++ to collect
without scheduling on key-only updates. Import `passive` from `hgraph` in Python.
Invalidation preserves collected history. A valid reset tick clears history,
and simultaneous data contributes after the reset. Reset alone publishes a valid
empty collection. Supported output guarantees are ordinary and deduplicated.

TSD entries can contain scalar or composite time series, including TSB, TSL,
TSS, and nested TSD values. A composite value tick contributes its current-cycle
changes to the selected entry, including when the key also ticks. Unchanged fields
and items retain their values; other keys retain their independently accumulated
values. Nested removals apply to the selected entry. A key-only tick copies the
value's current snapshot into the selected entry.

If a downstream calculation processes one item at a time, use `emit(value)` to publish
collection items as successive ordinary ticks. Scalar lists and sets contribute all
items of each new value. TSS contributes additions; fixed TSL
contributes modified valid items. Dictionaries contribute key/value entries, using
`KeyValue` in Python and `operators::key_value` in C++ as the result TSB schema.
TSD contributes added or modified valid entries.

The first pending event publishes immediately. Further events publish one microsecond
apart. New events append to the pending queue. Lists preserve index order; set and
dictionary order is unspecified. Empty inputs, invalidations, and removals add no
events. Invalidation preserves pending events. Supply `reset` to discard pending
events on a valid reset tick. New items from the same cycle append after the reset;
reset alone publishes no event. Stopping the owning graph releases pending events.

<!-- runnable-example -->
::::::{tab-set}
:sync-group: language

:::::{tab-item} Python
:sync: python

```python
from hgraph import TS, graph, run_graph
from hgraph.operators import collect, emit

@graph
def collected(values: tuple[int, ...]) -> tuple[int, ...]:
    return collect[TS[tuple[int, ...]]](emit(values))

print(run_graph(collected, [(2, 4, 6)]))
```

Output:

```text
[(2,), (2, 4), (2, 4, 6)]
```
:::::

:::::{tab-item} C++
:sync: cpp

::::{tab-set}

:::{tab-item} Code

```cpp
#include <hg/library.hpp>
#include <hg/node.hpp>
#include <hg/run_graph.hpp>
#include <iostream>

using namespace hg;
using namespace hg::operators;
using namespace literal;

auto collected(wp<TS<List<i64>>> values) {
    return collect[type<TS<List<i64>>>](emit(values));
}

int main() {
    const auto result = run_graph(collected, {{2, 4, 6}});
    std::cout << result << '\n';
}
```

Output:

```text
[[2], [2, 4], [2, 4, 6]]
```
:::

:::{tab-item} Build and run

The [C++ example project](../guide/installation.md#c-example-project) builds this code as `main.cpp`.

```sh
cmake -S . -B build -DCMAKE_PREFIX_PATH="/path/to/site-packages"
cmake --build build --config Release
```

Run `./build/example` on Linux or macOS, or `build/Release/example.exe` on Windows.
:::
::::
:::::
::::::
