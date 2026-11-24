# Count reset and collection event lag

Status: accepted.

## Context

A reset can occur while the counted input is quiet. Collection items can also
change at different rates, so independent item histories do not describe the
sequence of collection updates.

## Decision

Make the count reset input active. Apply reset before a simultaneous value
event so a reset is observable without waiting for another value.

Count root ticks for event-count lag on every supported time series shape.
Retain collection changes in one queue and replay them through the normal
output operations. Keep the single-value implementation for one-event scalar
lag.

## Consequences

Collection lag preserves the ordering of partial updates, membership changes,
and invalidation without creating a separate lag node for each item.

The [library reference](../../user/reference/library-stateful.md) defines the
public reset and lag behavior.
