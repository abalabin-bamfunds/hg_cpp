# Direct TSD output operations

Status: accepted

## Decision

Python TSD result application uses `Out<TSD>::apply` to process mapping entries
in one runtime operation. The callback receives a borrowed item output that
remains valid only for the callback. Scalar values use the normal typed setter
and publication path.

`Out<TSD>` uses `TimeSeriesDictionaryRuntimeType` for dictionary storage
operations that depend on runtime layouts. The runtime type owns the key and
item layouts and item value offset. It owns insertion, restoration, removal,
and their publication through the output state. It resets change tracking once
before iterating each batch.

## Context

Dense mapping results write many items to one dictionary output. The runtime
type already owns the immutable layout metadata required by dictionary storage.
`apply` reuses callback-scoped item state and the normal output path while
avoiding repeated dictionary setup for each entry.
