# Frame extension design

The [frame API](../../README.md) defines supported operations and observable
behavior. These documents define the extension's implementation contracts.

| Area | Contract |
| --- | --- |
| Schemas | [Schema identity, matching, and runtime storage](schemas.md) |
| Expressions | [Block operations](block-operations.md) and [computation nodes](expression-nodes.md) |
| Pivot | [Incremental hierarchies](../../../../docs/development/design/frame-pivot.md) |
| Frame construction | [Adding and replacing columns](with-columns.md) |
| Collection conversion | [Dictionaries and keyed frames](collection-conversion.md) |
| Selection | [Filtering](filtering.md) and [projection and library integration](projection-and-library.md) |
| Joins | [Binary matching and publication](joins.md), [multi-table matching and publication](multi-table-joins.md) |
| Column transfer | [Prepared batch copies](batch-copy.md) |
| Tick serialization | [Native capture and wire encoding](tick-serialization.md) |
| Storage maintenance | [Manual compaction](compaction.md) |

[Automatic compaction policy](../proposals/automatic-compaction.md) remains a
working design. Current storage does not schedule automatic maintenance.
