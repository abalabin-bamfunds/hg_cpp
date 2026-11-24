# Automatic compaction policy

Status: deferred pending representative workload measurements. No automatic
frame maintenance policy or thresholds are selected.

The implemented [manual compaction contract](../design/compaction.md) provides
storage-owned movement, allocation-failure handling, and layout revisions.
HG's invocation-end callback API supplies a possible maintenance boundary.

## Proposed policy

The storage owner would choose maintenance from final occupancy, buffer
boundaries, owned column widths, null storage, and allocation requirements.
Mutation would collect cheap statistics without planning or allocating moves.
Assessment would run after all mutations in an invocation because additions
can refill holes created by removals.

Movement must preserve the current removal lifetime, row order, logical values,
and deltas. Run maintenance when no invocation holds borrowed cells or batches,
before downstream consumers run. Use HG's callback ownership, scratch lifetime,
cancellation, and failure contracts; do not add a frame policy to core HG.

## Open decisions

- Establish a measured benefit for representative pipelines and choose
  reassessment thresholds. A deletion percentage alone does not describe
  movement cost or the batches that maintenance removes.
- Compare left, right, and middle packing within and across buffers. Measure
  maintenance separately from traversal, Arrow export, and ID-based reads.
- Measure the consumer count needed to recover maintenance cost, including
  outputs that are not traversed after each mutation.
- Define reassessment after an unsuccessful assessment and callback allocation
  failure behavior.
- Design capacity trimming separately. Releasing trailing capacity must
  preserve live IDs and removal-cycle information.

Use the maintained [compaction benchmark](../../benchmarks/compaction.md) for
movement, allocation, traversal, and export measurements.
