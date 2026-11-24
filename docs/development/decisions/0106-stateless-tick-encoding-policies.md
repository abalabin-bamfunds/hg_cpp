# Stateless tick encoding policies

Status: accepted

Supersedes [tick scalar encodings](0105-tick-scalar-encodings.md).

## Decision

Parameterise shared tick traversal with a stateless encoding policy. The policy
owns scalar operations, provider hook selection, and payload cleanup. Traversal
owns its reader or writer and calls policy operations without identifying the
encoding. Extension hooks receive concrete bound contexts.

Preserve concrete scalar types through typed calls. Runtime-typed values select
their scalar implementation once before calling the same concrete operations.
This is required to keep built-in scalar encoding outside registered callbacks.

Native cleanup destroys retained payloads. Wire cleanup does nothing because
wire records contain only bytes; wire replay propagates errors immediately.

## Consequences

Encoding-specific behavior stays outside the shared time-series grammar.
Native replay requires no allocator lookup. Bound extension contexts do not
add encoding state to traversal.

The [time-series types](../design/time-series-types.md#retaining-ticks) define
the current serialization contract.
