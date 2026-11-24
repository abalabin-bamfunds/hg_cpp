# Frame pivot execution

`frame::pivot` builds an incremental `TSF` with independent category hierarchies.
The [public pivot contract](../../user/extensions/frame-pivot.md) defines levels,
keys, nullable categories, validity, and result rules.

## Wiring and ownership

The registered `pivot` operator accepts the source frame, scalar configuration,
and an ordinary expression dependency bundle. The convenience specification owns
its wiring arguments; runtime definitions retain resolved schemas, axis readers,
compiled expressions, aggregate adapters, and publication layouts.
Declared and wiring-time schemas use this resolution and materialisation path.

Operands use the [shared aggregation compiler](frame-group-by.md#wiring) and
kernel registries. Repeated operands compile once and evaluate once per changed
batch. One node-owned operand cache serves every receiving kernel across levels
and hierarchies, following the [shared aggregation ownership and update order](frame-group-by.md#retained-aggregation-state).
Horizontal value kernels retain group-to-row mappings and read cells from that
cache. Scalar-only operands use the source frame's row selection for broadcast.
No nested graph or operation-specific aggregate dispatch is created per group.

## Membership

Each source row caches the values of every used axis and its row-group and
category-prefix memberships in one fixed-layout record. Resolved axis, row-level,
and category-prefix counts determine the record layout. Sparse row storage owns
the records and destroys owned axis cells on removal and clear. Only added rows
and changed axis cells read axes. Value-only updates use cached membership. Axes
beyond the deepest selected prefix have no source dependency.

Each selected row level and hierarchy column level owns aggregation state indexed
by observed row-group/category pairs. Each hierarchy owns its category prefixes
and immutable item-ID paths. Invocation-local field writers bind those paths;
retained state never owns a writer or borrowed field view. Category Bundle keys
use the normal graph scalar allocation context. Horizontal output borrows source
row membership and owns only its computed groups and cells.

Changes remove old and remapped contributions before adding current memberships.
Kernel moves and updates operate on batches. Contributor counts determine pruning
after the complete invocation, preserving identities across simultaneous moves.
Empty requested grand totals are seeded independently of source membership.

## Publication and bounds

The node batches row insertion, removal, kernel moves, and leaf publication.
Publication buffers contain at most 256 cells. Each leaf writer binds its selected
path; insertion binds the inserted subtree. Cell publication never traverses and
rebinds the complete root hierarchy.

Retained state scales with source rows, live category prefixes, observed
row-group/category combinations at each selected level pair, retained operands,
and operation-specific kernel state. Independent hierarchies do not allocate a cross-product.
Missing combinations use null cells in the shared output row domain. Each live
output leaf column spans that row domain, so output storage scales with live leaf
count times output row capacity, including null combinations. This storage is
separate from the node's retained aggregation state.
