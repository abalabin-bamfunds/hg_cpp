# Dictionary and frame conversion

The standard `convert` operator converts a dictionary of row values to a keyed
frame and converts a keyed frame to a dictionary. Both directions use the
resolved schema, including schemas declared during wiring. Operator registration
belongs to the frame extension.

## Schema mapping

Dictionary items are scalar Bundles or TSBs whose fields contain scalar time
series. Payload fields map to non-key frame columns by name. The dictionary key
supplies the frame's ordered key columns. A payload field cannot also supply a
key column. Resolve field indices and scalar operations during wiring.

A scalar dictionary key supplies one frame key column. A scalar Tuple supplies
one component per frame key column, in declared key order. The component types
must match the corresponding column types. Frame keys may contain null cells;
conversion to a non-nullable dictionary key reports a null key during evaluation.

These conversions require flat row schemas. Column groups have shared membership
across frame rows and require a separate mapping from per-row collection values.
Reject unsupported row structures during wiring.

During frame-to-dictionary wiring, resolve the source schema and its
`hg.frame.key` metadata. Bind unresolved output key and payload schema parameters
from the ordered key fields and non-key fields. Preserve an explicitly resolved
payload schema and validate its field mapping by name. See the
[user conversion contract](../../../../docs/user/extensions/frame.md#conversion-and-construction).

## Validity and changes

Dictionary membership determines frame membership. A present invalid item retains
its frame row and supplies null payload cells. An invalid TSB field or absent
optional Bundle field supplies a null cell.

In the reverse direction, a null cell invalidates its destination TSB field or
omits an optional Bundle field. If a required Bundle field is null, retain the
dictionary entry and invalidate its value. Construct the Bundle when all required
fields have values.

Root invalidation propagates through conversion. Removing and reinserting a key
starts a new row or dictionary item lifetime, including within one cycle.

## Retained state

Each conversion retains the association between a source item or row ID and its
destination ID. Payload updates use this association without rereading keys.
Source additions initialize complete destination rows or items; subsequent
updates process changed payload fields. Explicit item-ID or row-ID remapping
updates the association through the source input's remapping API.

Process removals in the previous ID namespace before applying remappings.
Stage surviving associations before changing the map, then apply their new IDs.
This is required to preserve rows when a surviving item reuses a removed item's
ID or two surviving items swap IDs. Additions and payload updates use current IDs.

The destination owns copied values through its normal output API. Conversion
state does not retain borrowed scalar fields or input descriptors between
invocations.
