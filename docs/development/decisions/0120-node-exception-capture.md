# Node exception capture

Status: accepted

## Decision

`try_except` retains the original node's resolved signature and callbacks. Its
published output is an ordinary TSB containing the original output and a
diagnostic. When evaluation requires capture, compilation places the original
output directly in the TSB field; the original node's output binding identifies
that field. A sink publishes only the diagnostic.

Compilation selects the capturing callback and retains a separate original
compiled-node record for its invocation. The graph evaluates and publishes the
wrapper through its ordinary node paths. Only captured nodes require the extra
compiled record. This is required to preserve the original invocation contract
without adding a capture-policy check to every scheduled node.

Captured evaluation and invocation-end callback failures preserve node state
and publish completed output mutations. Optional output invalidation requires
an output type whose guarantees permit it. See the
[public contract](../../user/reference/nodes.md#captured-node-exceptions) and
[evaluation design](../design/evaluation.md#captured-node-exceptions).

## Context

Node code owns its private state and can update its output before throwing.
Continuing evaluation requires subscribers to observe those output changes,
including collection removals. Preserving the original output binding also
preserves the node's output access, runtime representation, and reference
identity without copying values.
