# Shared aggregation input storage

Status: accepted

## Decision

Each aggregation node owns one retained input cache per compiled operand
identity. Wiring combines the receiving kernels' retention requirements.
Kernels borrow typed input views and own their group state. Pivot levels and
independent hierarchies share the node's operand caches.

All receiving kernels consume previous input before the node clears removed
cache entries or commits a changed batch. Moves read previous input; result
publication reads current input.

The [grouped aggregation design](../design/frame-group-by.md#retained-aggregation-state)
defines cache ownership, lifetime, update order, and recovery after captured
exceptions. The [pivot design](../design/frame-pivot.md#wiring-and-ownership)
applies that contract across selected levels and hierarchies.

## Reason

Receiving kernels need the same previous contribution for a source row.
Shared input bounds retained values by unique compiled operands instead of the
number of receiving aggregation states. Node ownership gives every receiver the
same previous contribution and gives each cache mutation one owner.
