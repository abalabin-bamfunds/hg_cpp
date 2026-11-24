# Prepared TSD output mutation

Status: superseded by [Direct TSD output operations](0119-direct-tsd-output-operations.md)

## Decision

Python TSD result application uses one `Out<TSD>::Mutation` for each mapping
result. The mutation prepares change tracking and retains the key and item
runtime layouts for that node invocation. Item callbacks use borrowed outputs
whose lifetime ends with the callback. Scalar writes use the normal typed output
setter and publication path.

The output must outlive its mutation, and a callback must not retain its item
output. No mutation metadata persists between invocations. The
[node API](../design/node-api.md) defines output modification, and the
[TSD layout](../design/tsd-layout.md) defines dictionary storage and changes.

## Context

Dense mapping results write many items to the same output. Retaining layouts
for the mapping and borrowing stack-backed item state avoids repeated layout
queries and scratch allocations. Item storage still resolves per item, and
`OutputState` still constructs per item. The mutation keeps the existing item
setter and publication semantics.
