# Time series validity

A time series stores its latest change time with its validity state. An
invalidation retains its time. A timestamp alone therefore does not indicate
whether a time series is valid.

## Invalidation and revalidation

`ordinary` and `deduplicated` time series types that support
[invalidation](../../terminology.md#invalidation) can become invalid. `const` and
`final` time series remain valid after their first update.

Revalidation behaves as a first update. It supplies a current value, records
the update time, and schedules subscribers. A `deduplicated` time series always
publishes revalidation because an invalid time series has no current value for
comparison.

Within one node invocation, do not both invalidate and publish the same value
or reference output. Updating distinct collection items can change their
collection's validity more than once. Consumers observe the transition from
validity before the outer cycle to validity after the node completes.

An input view can become invalid while its source time series remains valid.
Source guarantees and input-view validity are therefore separate wiring
properties.

`default_(source, fallback)` makes its receiving input valid while `source` is
invalid. Source validity changes publish updates to that input because its
visible value can change in either direction.

## References

When a reference becomes invalid, each receiving binding:

1. removes its subscription from the old target
2. clears its target pointer and samples the removal for the current cycle
3. makes its input view invalid
4. applies required-input invalidation behavior or schedules an active optional
   input

The old target retains its state.

When a target becomes invalid, references to it remain valid. Each dereferenced
input view becomes invalid but retains its target pointer and subscription. A
target revalidation then behaves as a first update.

Target removal makes every reference to the target invalid. The receiving
bindings follow the reference invalidation sequence. Target storage remains
available until the outer cycle ends.

A `const` or `final` reference can identify a target whose lifetime covers the
remaining lifetime of the reference.

## Collections

`TSS`, sparse `TSL`, and `TSD` start invalid. Their first tick makes them valid, including a
tick that publishes an empty collection. `invalidate()` removes their current
value and reports every previously visible member as removed for that cycle.
Repeated invalidation does nothing. Revalidation reports current members as
added. Sparse TSL and TSD item validity is independent of root validity.

`In<TSD<K, TS_T>, valid_items>` filters current-item enumeration, size,
membership, and keyed access to valid immediate items. Its change queries
report an item becoming valid as an added key and an item becoming invalid as a
removed key. The guarantee does not change the TSD or add per-input item
history. With `all_valid`, only the TSD root must be valid. Item IDs from removal
cursors remain usable until the outer-cycle boundary. `key_set()` returns the
TSD's physical key set. The filter survives `visit()`, `as()`, runtime copy,
and input-aware `all_valid()`. Runtime-type operations given only physical
storage do not apply input-view guarantees.

A TSS or TSD input view can become invalid when its reference is removed or
selects an invalid target. An invalid view has no current collection value. A
dereferenced TSD representation reports changes to its item targets through the
[sampling rules](time-series-references.md#input-sampling).

Removed storage follows the
[outer-cycle lifetime](time-series-references.md#outer-cycle-boundary).

`clear()` publishes a valid empty TSS, sparse TSL, or TSD. Required-input invalidation uses
the node's declared [invalidation behavior](node-api.md#required-input-invalidation),
as it does for other output types.

Invalidating a TSB makes every item view invalid. Each item behaves as a first
update when it becomes valid again.

A fixed TSL is valid when at least one item is valid. Invalidating a fixed TSL invalidates
its items. The last valid item becoming invalid invalidates the fixed TSL. The first
item becoming valid revalidates it. Each item validity change records that item
as updated.

## Nodes

A `required` input view blocks node evaluation while it is invalid. An
`optional` input does not block evaluation; the node reads its invalid state
through the input view.

An `all_valid` input requires a valid root and valid immediate items:

- TSB: every field in the input's declared schema, including optional fields;
  a base-schema input excludes fields added by a derived schema
- fixed TSL: every position
- sparse collections: occupied items; TSD checks live value items, excluding
  its key set, removed items, and retained non-live keys

A valid empty collection passes. The check does not recurse into items that
are themselves collections.

For `TS` and `TSS`, `all_valid` has the same effect as `required`. An explicitly
declared `REF` input checks the reference's own validity, not its target. A
dereferenced collection input checks its visible collection. The `all_valid()`
query applies these rules without changing the input constraint or allocating
representations, subscriptions, or item storage.

The engine checks immediate collection items before each scheduled evaluation
attempt. See [evaluation](evaluation.md#required-input-invalidation) for
scheduling and validity-refresh behavior.

A node with a `const` or `final` output must preserve its output when a required
input can become invalid after the output's first update. Wiring rejects an
incompatible invalidation behavior.
