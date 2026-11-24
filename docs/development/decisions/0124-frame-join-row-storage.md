# Frame join row storage

Status: accepted

## Decision

Join state uses private input cache positions as contributor identities. Source
row-ID remapping updates the source lookup and current IDs while contributor
identities remain stable. The output domain determines whether results use a tuple
index or source-position associations. Wiring selects stored links and counts
from declared key uniqueness and the join mode.

Column transfer uses the frame output owner's prepared batch-copy API. A table's
logical row mapping is shared by all copied columns; physical slot mappings are
shared by storage owner.

## Reason

Source IDs can change simultaneously without changing logical input rows.
Separate cache positions preserve result identity without rebuilding matches or
results. Selecting record members avoids paying fanout and owned-domain storage
costs when wiring proves they are unnecessary. Shared bounded transfers keep
temporary storage independent of changed-cell count and result fanout.

The [join design](../../../extensions/frame/docs/design/joins.md) and
[batch-copy contract](../../../extensions/frame/docs/design/batch-copy.md) define
the implementation and lifetime requirements.
