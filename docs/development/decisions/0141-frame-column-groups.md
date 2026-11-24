# Frame column groups

Status: accepted

## Decision

Frame schemas describe nested column groups through scalar `Dict` and `Bundle`
declarations. Their time series projection uses ordinary TSD and TSB runtimes.
The containing frame owns row membership; every leaf column borrows that
membership and row identity. Group writers route mutations through the frame
output.

Bundle schema projection supplies reflection and semantic schema construction
through the [TSB provider interface](../design/time-series-providers.md#bundle-schema-projection).
Concrete and programmatic frame schemas share the same recursive descriptors.

## Reason

Dictionary membership represents column names that change during evaluation
while the outer frame schema remains fixed. Recursive composition supports
multiple independent hierarchies and several dictionary levels. Reusing TSD
and TSB runtimes gives these groups the established collection validity,
change tracking, and reference sampling contracts.

Shared row membership lets every leaf identify the same row without retaining
a separate row set per column. The [frame schema design](../../../extensions/frame/docs/design/schemas.md#column-groups)
defines mutation, copying, and lifecycle behavior.
