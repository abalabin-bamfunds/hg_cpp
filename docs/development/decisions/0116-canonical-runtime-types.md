# Canonical runtime types

Status: accepted

## Decision

Keyed runtime descriptor factories use `RuntimeTypeRegistry`. Dynamic semantic
registration and runtime registration share one keyed lookup and publication
algorithm backed by `util::hash_dictionary`. Factories define representation
keys and construction; the registry retains descriptors for process lifetime.

Canonical identity depends on the selected implementation and component runtime
types. Factories normalize routed reference components before lookup. Scalar
resolution reuses an existing composed descriptor when its selected components
match, including recursive components. Default and ordinary resolution retain
their selection rules without making the request policy part of representation
identity.

Recursive construction publishes a stable descriptor before initializing its
components. Only the creator initializes it. A descriptor that has escaped to
another descriptor keeps its address. See the
[runtime type contract](../design/type-system.md#runtime-types).

## Context

Runtime identity selects shared-storage copy operations and Python conversion
cache entries. Duplicate descriptors for one representation cause unnecessary
collection reconstruction. Independent factory caches also allow their lookup
keys to differ from the representation constructed on a miss.
