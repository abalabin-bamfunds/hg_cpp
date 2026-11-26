# Input views

If a calculation needs validity or change information as well as a current value,
request an input view. The view provides that access for the duration of the callback.

## Scalar values

To distinguish a fresh event from a retained reading, inspect the view's modification
and time queries along with its current value:

| Query | Python | C++ |
| --- | --- | --- |
| Current value exists | `input.valid` | `input.valid()` |
| Changed in this evaluation, including invalidation | `input.modified` | `input.modified()` |
| Last change time, including invalidation | `input.last_modified_time` | `input.last_updated()` |
| Current scalar value | `input.value` | `*input` or `input.value()` |
| Current update | `input.delta_value` | Type-specific change access |

In Python, `.value` returns `None` for an invalid input, including an invalid
collection or reference. Check `.valid` when validity determines the calculation.
C++ value access requires a valid input. On an unchanged valid scalar, current
value access still returns its retained value; delta access has no new scalar update.

Views, lazy values, and iterators expire when the callback returns. Materialize an
owning copy before storing data outside it. In Python, collection views provide `copy()`
and standard conversion such as `dict(view)`. C++ ownership uses the declared scalar's
owning representation or `ScalarValue`.

## Collection views

To process partial updates or read individual items, use a collection view.
Collection root validity and item validity are separate. A valid collection can contain
invalid items. Changes expose the current cycle's delta; cumulative access exposes
current membership and values.

| Type | Python access | C++ access |
| --- | --- | --- |
| Fixed TSL | `input[index]`, child iteration, `keys/values/items` | `input[index]`, child access and traversal |
| Sparse TSL | Value and change traversal, indexed access | `for_each_value`, value change traversal, indexed access |
| TSB | `input.field`, `input[name]`, `keys/values/items` | `input->field`, named child access |
| TSD | Mapping access, `key_set`, key/value/item traversal | `input[key]`, `contains`, `key_set`, `for_each_key_value` |
| TSS | Set-like `value`, `added()`, `removed()`, `was_added/was_removed` | Current membership and added/removed traversal |

Python fixed TSL and TSB expose `modified_*()` and `valid_*()` traversals.
C++ TSL inputs expose `is_sparse()` to distinguish fixed and sparse lists.

Sparse TSL traversal visits occupied child time series. C++ provides
`for_each_value`, `for_each_added_value`, `for_each_updated_value`,
`for_each_modified_value`, and `for_each_removed_value`. Added values are new
members; updated values are existing members whose child changed; modified
values combine additions and updates. Removed values remain readable during
the current outer cycle.

Python provides `values()`, `added_values()`, `updated_values()`,
`modified_values()`, and `removed_values()` as child-view traversals.
The corresponding `keys()` and `items()` selections expose slot indices.
Sparse `.value` is an index-to-value mapping; `.delta_value` uses `REMOVE`
for removed slots and `INVALID` for invalid child updates.

Use index traversal and indexed access when a node maintains state for each
item. Indices address slots; they do not imply preceding members or a sequence
length. `size()` counts occupied slots. Output indexing creates a slot and
`erase(index)` removes it without shifting other slots. Literal deltas use
these same indices. An invalid child remains a member; a missing input index
returns an invalid child view without inserting it.

### Dictionary change selections

If a node should process only changed dictionary items, choose the selection that
matches its work. TSD separates new keys, changed existing keys, and removals:

| Selection | Items visited |
| --- | --- |
| `added` | New keys, including keys with invalid child time series |
| `updated` | Existing keys whose child time series changed, including invalidation |
| `modified` | Added and updated keys, each visited once |
| `removed` | Removed keys |

For each selection, Python provides `<selection>_keys()`, `<selection>_values()`, and
`<selection>_items()`. Values are child input views; items are `(key, child)` pairs.
C++ provides `for_each_<selection>_key`, `for_each_<selection>_value`, and
`for_each_<selection>_key_value`. The shorter `for_each_added`, `for_each_updated`,
`for_each_modified`, and `for_each_removed` methods visit keys.

Use `modified` to process additions and updates together. Use separate `added` and
`updated` traversals when they require different handling.
A removed key is separate from an existing key whose child becomes invalid.
TSD delta mappings use `REMOVE` for removals and `INVALID` for invalid child updates.

If unavailable items should be excluded from traversal, request a `valid_items` view.
An accepting Python dictionary parameter uses `Annotated[TSD[K, V], valid_items]`;
C++ accepts `valid_items` on the corresponding `In<>` declaration. Calling
`valid_items(point)` requests that view. It exposes only valid immediate items, with
validity changes appearing as key additions or removals. Its physical `key_set`
remains the underlying membership set.

## References

If a node needs the identity of a selected source, request an explicit `REF` input.
A value input follows the target automatically. The target may update or become
invalid without the reference changing targets, so check the validity of the value
being read rather than inferring it from the presence of a reference object.

## Requiring complete items

If a partial record cannot produce a correct result, use `all_valid` to require
the root and every immediate item to be valid. This constraint does not recursively
check every descendant. The [complete-item guide](../guide/advanced-nodes/inputs.md#requiring-complete-items)
provides a Python and C++ example with partial updates, invalidation, and recovery.
