# Shared graph argument execution

Status: accepted

## Decision

An ordinary node definition owns the result handling and stop policy for a
supplied graph. Shared execution objects own the graph's storage and lifecycle.
Wiring selects direct one-node compact execution, scheduled compact execution,
or full nested execution from the compiled graph's capabilities.

All execution paths use the same runtime node invocation. Scheduling, profiling
checkpoints, and output notification remain in the calling evaluator.

See [graph arguments](../design/operators.md#graph-arguments) and
[nested graph execution](../design/nested-graphs.md#node-definitions).

## Context

Higher-order operators need ordinary argument binding and graph lifecycle while
retaining different result and stop policies. Separating execution from those
policies lets `until_true` and `nested()` share execution without a separate
node-definition framework. Sharing node invocation preserves validity,
exception, and invocation-end callback behavior across execution paths.
