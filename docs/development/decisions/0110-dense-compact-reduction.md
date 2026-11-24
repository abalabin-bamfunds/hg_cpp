# Dense compact reduction

Status: accepted

Supersedes [compact reduce tree](0040-compact-reduce-tree.md).

## Context

Compact reduction marked every changed item's Patricia path before evaluating
the affected branches. Dense updates repeatedly marked shared ancestors, and
suppressed child outputs still required entering ancestor graph evaluation.
Wiring selects distinct compact and nested node implementations, so their
topology and scheduling can differ.

## Decision

Compact reduction stores valid items in dense leaf slots and reducer pairs by
level. An odd source passes to the next level without a reducer. Item changes
mark their consuming pair. Dirty pairs evaluate bottom-up, and publication marks
only the consuming parent. Changed-input bits deduplicate dirty-pair entries.

Removal fills the removed slot with the final leaf. Physical-ID remapping
preserves leaf slots. A leaf-count change updates carried sources along the
right edge. Pair evaluation retains the normal borrowed graph execution and
profiling contracts.

Nested reduction retains its own topology, reference bindings, runtime graph
ownership, and shared timer scheduling.

## Consequences

Shared ancestors are queued once after their inputs change. Suppressed output
stops propagation. Compact reduction no longer needs explicit tree links or
Patricia branch allocation. Compact and nested reduction can be optimized
independently at their wiring-time boundary.

See [reduce](../design/reduce.md).
