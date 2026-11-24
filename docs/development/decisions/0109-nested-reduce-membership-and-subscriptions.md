# Nested reduce membership and subscriptions

Status: accepted

Supersedes [nested reduce tree](0103-nested-reduce-tree.md).

## Decision

Nested reduce retains the compressed Patricia tree keyed by physical TSD item
IDs. Its active inputs are the set of valid-item keys and the TSD of item
references. Wiring derives keys from the source TSD's `valid_items` view and
binds the source TSD directly as the item input. Normal binding creates or
reuses the required reference roots and representations. Keys determine
membership; item-reference deltas identify existing leaves whose paths need
evaluation. Physical-ID remapping rebuilds the tree even when valid keys are
unchanged.

Replacing an item reference marks its tree path to the root. Reducer graphs
subscribe to their reference inputs, so target value updates schedule those
graphs through ordinary reference bindings. Nested reduce does not walk
item-value deltas. Compact reduce retains its value-delta traversal.

The nested node publishes a reference to the selected item, root reducer
output, or empty-tree default. Scalar results pass through an ordinary
forwarding node. This is required to observe singleton updates without a
reducer graph. A scalar default becomes a constant time series selected only
when the source dictionary is valid and has no valid items.

Removed branches retain their graphs until the outer cycle completes.

## Consequences

Membership and value propagation use separate inputs and subscriptions.
Scalar nested reduction adds a forwarding node. The public reduce output type
and default contract remain unchanged.

See [reduce](../design/reduce.md).
