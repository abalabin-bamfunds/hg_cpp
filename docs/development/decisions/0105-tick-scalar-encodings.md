# Tick scalar encodings

Status: superseded by [stateless tick encoding policies](0106-stateless-tick-encoding-policies.md)

## Decision

Share time-series write and replay traversals between encodings by parameterising
them with concrete native or wire scalar contexts. Compile a provider's generic
write and replay handlers for both contexts at registration. Keep built-in scalar
encodings in concrete functions; dispatch registered handlers at extension boundaries. Runtime-selected scalar
types use visitors to select the same scalar encodings.

Native records retain owning scalar objects and require payload cleanup. Wire
records contain bytes and require no payload cleanup. Preserve native scalar
hooks used by queues; wire scalar hooks receive concrete wire contexts.

## Consequences

Time-series delta behavior stays shared while scalar storage and ownership
follow the selected encoding. Built-in scalar operations do not require a
registered callback or virtual encoding context.

The [time-series types](../design/time-series-types.md#retaining-ticks) and
[scalar API](../design/scalar-api.md#optional-operations) define the contracts.
