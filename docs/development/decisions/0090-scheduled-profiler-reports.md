# Scheduled profiler reports

Status: accepted

## Context

Node reports need names, full wiring paths, and runtime branch labels. Compiled
graphs own that metadata and remain alive until overall graph shutdown.
Reporting must support both individual branches and aggregation by wiring
location without adding per-node recording events.

## Decision

Register interval callbacks before the profiler records a run. The profiler
accumulates flat counters and graph relationships and passes borrowed views
over its compact storage to callbacks. It uses compiled metadata directly.
It completes pending callbacks before compiled graphs are released.

Node checkpoint counters retain their existing exclusive values. Reports
construct their own hierarchy, choose grouping, and add directly owned nested
graph totals when calculating total costs. Tick conversion supplies time units
without extra per-node clock reads. Runtime branch labels can be included or
combined; static wiring labels remain part of the wiring location.

Each interval keeps one row per compiled graph, owner node, parent row, and
label for a runtime graph ID. Child rows refer to their parent by index in that
interval's graph range. The active graph ID index points to current rows;
interval history reuses a row when the same ID starts again with the same
identity and label. Reusing an ID with a different label or parent creates a
distinct row. Reports combine rows that produce the same path.

## Consequences

Callback views are valid only for the callback's duration. Reports can retain
owning results without retaining engine metadata. Independent schedules require
independent interval accumulation. Compact reduce continues to reuse graph IDs
for slots.

See [profiling](../../user/how-to/profiling.md#scheduled-node-reports) and
[evaluation profiling](../design/evaluation.md#evaluation-profiling).
