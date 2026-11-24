# Graph exception capture

Status: accepted

## Decision

`try_except` owns a child runtime graph and captures exceptions from its
evaluation. It publishes the graph output by reference. A captured failure
invalidates that reference and stops the child by default. Graph authors can
preserve the child with `keep_running` and preserve a native value output with
`invalidate_output=false`. The owner retains child storage until finalization.

The evaluator cancels unfinished evaluation before propagating an exception.
The catching owner decides whether to stop the child. Nodes that retain pending
evaluation state provide an optional cancellation callback. Nested owners use
it to cancel suspended children without ending their lifecycle.

With `keep_running`, the evaluator captures node callback exceptions before
they unwind through nested owners. It publishes the failed node's output
changes and continues the logical dependency graph. The wrapper reports the
first error in the cycle. An exception outside node callback capture stops the
child even with `keep_running`; ancestor callback capture must not resume a
graph whose evaluator has already unwound.

See the [public contract](../../user/reference/nodes.md#graph-definitions) and
[evaluation design](../design/evaluation.md#captured-graph-exceptions).

## Context

A graph output can identify a large collection or externally owned time series.
Reference publication preserves its representation without copying values.
Retained child storage keeps references to child-owned outputs valid. A stopped
forwarding node cannot maintain its selected reference, so wiring rejects
output-preservation requests for a native forwarded reference.

Exception unwinding does not reach a graph that mesh suspended before running
another branch. Cancellation must therefore follow the retained pending
evaluation state as well as the active C++ call stack. Separating cancellation
from stop preserves node state, subscriptions, and timers when the owner keeps
the graph running.
