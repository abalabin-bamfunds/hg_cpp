# Reduce

`reduce(graph, values, "default"_n = ...)` combines the valid values in a TSD.
The reducer graph has two inputs that accept the TSD item time-series type and
returns a time series compatible with that type. For scalar-valued items, reduce
returns that scalar-valued time series. For other item types, reduce returns a
reference to the reduced time series. Context inputs and defaulted scalar
parameters are allowed. Normal wiring resolves omitted scalar defaults, including
`AUTO_RESOLVE`. A generic C++ lambda can
be used when the TSD argument has a statically known item type.

Reducer inputs and the reduce output use the ordinary guarantee recursively
through contained time series. A tree position can receive a different item
after the TSD changes, regardless of the guarantee on an individual item.

The reducer operation must be associative and commutative. TSD item order is
not part of the reduce contract.

A single valid item is forwarded directly without creating a reducer graph
instance.

Invalid items are omitted. A scalar-valued reduction accepts a scalar default.
A reduction of other time series types accepts a time-series default of the item
type and returns a reference to it when the TSD has no valid items. The default
is used when the TSD is valid but has no valid items, including when keys exist
but all their items are invalid. An invalid TSD produces an invalid result.
Without a default, a valid TSD with no valid items also produces an invalid
result.

When a TSD stores references, target updates, invalidations, and revalidations
update the reduction even when the TSD membership and stored references do not
change.

Reduce selects its execution path during wiring. It uses compact evaluation
when the reducer supports borrowed evaluation and both compiled reducer input
runtime-type pointers and its output runtime-type pointer exactly match the
source TSD item's runtime-type pointer. Compact evaluation is available only
for scalar-valued items. Final-guarantee items therefore use nested evaluation
with the ordinary-guarantee reducer graph. A reference-wrapped TSD also uses
nested evaluation when sampled items can have different runtime types.
The selected implementation owns its input layout, storage, topology, and
scheduling.

Compact evaluation stores valid items in dense leaf slots and reducer pairs by
level. Each pair combines two sources from the preceding level. An odd source
passes to the next level without a reducer. Removing a leaf fills its slot with
the final leaf. Physical-ID remapping updates the ID-to-slot records while
preserving slots. A changed leaf count updates carried sources along the right
edge and activates or removes pairs.

A compact item change marks its consuming pair. Dirty pairs evaluate bottom-up
by level. A pair marks its consuming parent only when its output changes in the
current cycle. Each reducer instance passes two `RuntimeGraphInput` records to
its graph evaluation. Its pair state retains input validity and timestamps,
but no input value pointers. The source values remain owned by the TSD or
another reducer instance for the duration of that evaluation.

Nested evaluation stores valid items in a compressed binary Patricia tree keyed
by their physical TSD item IDs. Each branch owns a nested runtime graph.

Nested evaluation receives an active `TSS<K>` of valid-item keys and an active
`TSD<K, REF<TS_T>>` of item references. Wiring derives the key set from the
source TSD's `valid_items` view and binds the source TSD directly as the item
input. Normal binding creates or reuses the required reference roots and
representations. Keys determine membership; item-reference deltas identify
the physical IDs whose reducer paths need evaluation. Physical-ID remapping
rebuilds the tree even when the valid keys are unchanged.

Nested evaluation uses one nested runtime graph for each branch. A leaf passes
its current item reference to its parent graph. The active TSD reports item
reference replacements, which mark the affected path to the root. A branch
passes the output reference of its child graph and starts its graph when first
evaluated. Each reducer graph subscribes to its reference inputs; target value
updates schedule that graph, which marks its path to the root. The outer reduce
node does not enumerate ordinary item-value updates.

The internal nested node returns a reference to the single item, the root
reducer output, or the default when the valid key set is empty. A scalar default
is represented by a constant time series. A scalar output uses an ordinary
forwarding node that dereferences this result and publishes `TS<V>`. This is
required to follow singleton updates when no reducer graph exists.

Stopped nested graphs remain allocated until the next outer cycle so reference
removal completes before their storage is released.

The compact-storage check may call the reducer graph function a second time
during wiring, using an independent graph wiring. If that call produces a
different graph body, reduce uses nested runtime graphs. Wiring-time side
effects in the function run on both calls.
