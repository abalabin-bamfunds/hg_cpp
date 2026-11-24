# Shared scalar Set and Dict storage

Status: accepted

## Context

Immutable Set and Dict values need constant-time owning copies when nodes retain
or forward scalar collections. Mutable State must preserve independent snapshots.

## Decision

Set and Dict use the ownership and allocator rules established for
[shared List storage](0113-shared-scalar-list-storage.md). Immutable copies with
the same runtime type retain storage with an atomic reference count. Borrowed
views retain no ownership. Mutable State uses unique storage, including mutable
children; conversion to an immutable value constructs an independent snapshot.

Existing hash tables and item columns remain in use. Typed operations retain
native item access and inline scalar storage. Final release skips item visits
when the item runtime type requires no destruction.

## Consequences

Owning copies take constant time and allocate no storage. Each nonempty value
records its reference count and retained allocation pool or borrowed memory
resource. Empty owning values allocate nothing.

See the [scalar API](../design/scalar-api.md#ownership) and
[Set and Dict measurements](../reports/shared-scalar-collections-2026-11-11.md).
