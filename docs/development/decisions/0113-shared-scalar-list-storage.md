# Shared scalar List storage

Status: accepted

## Context

Copying an immutable scalar List previously copied every item. Plain node
parameters and retained time-series values need owning copies whose cost does
not depend on the item count. Mutable child views must preserve independent
snapshots when state is copied into an owning scalar.

## Decision

Immutable List copies with the same runtime type retain shared storage with an
atomic reference count. Borrowed views retain no ownership. Mutable state uses
unique storage recursively where its API exposes mutable child views; copying
that state into an immutable value constructs an independent snapshot.

List construction retains a matching active scalar allocation pool. Outside
that context it allocates directly through its supplied allocator, using the
default allocator when none is supplied. Storage records the retained pool or
borrowed memory resource in one tagged pointer. The resource must outlive its
allocations under the existing allocator lifetime contract.

Typed construction inlines item construction. Final release skips item visits
when the item runtime type requires no destruction.

## Consequences

Owning copies of immutable Lists take constant time. Mutating shared storage
constructs a replacement; uniquely owned storage can be mutated directly.
Standalone Lists require no private allocation pool, and graph Lists retain
shared pool storage independently of the graph's lifetime.

See the [scalar API](../design/scalar-api.md#lists) and the maintained
[List benchmark](../../../benchmarks/scalar_list_benchmark.cpp).
