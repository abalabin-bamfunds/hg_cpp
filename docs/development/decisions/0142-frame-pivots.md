# Frame pivots

Status: accepted

## Decision

Pivot results use the existing frame column groups. Dictionary membership
represents categories that change during evaluation while the frame schema stays
fixed. Independent named hierarchies share the frame row domain and retain only
their own observed categories.

Each selected row and column prefix level aggregates source contributions through
the existing aggregation kernels. The [pivot execution design](../design/frame-pivot.md)
defines membership, ownership, and publication. The [public pivot contract](../../user/extensions/frame-pivot.md)
defines the result and category access.

## Reason

Shared column-group storage preserves ordinary dictionary lifetimes and frame
row identity. Direct source aggregation gives every subtotal the kernel's normal
result semantics. Independent hierarchy state bounds storage by observed
combinations within each hierarchy.
