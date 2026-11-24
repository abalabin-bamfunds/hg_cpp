# Python scalar cache hook associations

Status: accepted

## Decision

The Python scalar conversion cache uses each native storage's installed
final-release hook to locate its association record. One hash index maps Python
object identity and actual native runtime type to that record. The binding owns
an allocation pool for association records, separate from index membership.

This separation is required to keep a pending final-release callback valid when
Python lookup observes a zero strong reference count and removes the index
entry. A replacement association can use the same Python/runtime key before
the old callback completes. The old callback removes the index entry only when
it still points to the old record.

Native lookup reads the hook while its source storage is live. Index mutation
and record allocation use the cache mutex. Final release returns the record to
the pool under that mutex, then releases the saved Python reference outside it.
This is required to allow Python finalizers to reenter scalar conversion.

See the [conversion contract](../design/python.md) and
[shared storage lifetime](../design/scalar-api.md#shared-scalar-storage-lifetime).

## Context

Native lookup and final release already have the native lifetime record. Using
its hook removes a second hash index and its lookup, insertion, and erasure work.
The hook continues to mark weak observation for copy on write without retaining
native storage or adding fields to its lifetime record.
