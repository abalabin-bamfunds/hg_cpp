# Frame schema foundation

Frame schemas use HG's shared schema descriptors, reflection, and canonical
factories. Concrete C++ schemas, schema variables, and programmatic schemas
use the same frame implementation. The
[HG type system](../../../../docs/development/design/type-system.md#schemas)
defines shared schema identity and matching.

## Schema and storage

The ordered schema owns field names and cell semantic types. A C++ declaration
and a programmatic field list resolve through the same descriptor factories.
A schema is resolved during wiring and remains fixed for the graph lifetime.
Cell nullability belongs to column values, not optional schema fields.

The [frame API](../../README.md) defines supported cell types and their storage.
Runtime schema selection binds typed column operations; it does not store a
scalar handle or timestamp for every cell. Concrete and generic access share
storage and mutation operations. Obtaining a view copies no cells and allocates
no column buffers.

Native outputs own cells. View outputs borrow source columns and own their row
selection and change information. Both use the same resolved schema descriptors.
The native layout records column-group classification during schema resolution.
Evaluation uses that classification for storage dispatch and flat-only operations.

## Column groups

Schema fields describe either leaf columns or column groups. Projection maps
each scalar cell type `T` to `TSC<T>`, `Dict<K, V>` to `TSD<K, projected V>`,
and `Bundle<S>` to `TSB<projected S>`. Bundle projection preserves declaration
identity, ancestry, metadata, and field names. Ordinary TSD and TSB inputs
provide validity, timestamps, membership changes, and reference sampling.
Frame sampling runtimes retain each field's runtime type and column-group classification.
Samples allocate child sample handles only when the schema contains column groups.

Every leaf column borrows the containing frame's row membership and row
identity. Creating a dictionary entry creates columns with null cells for all
current rows. Adding a frame row adds a null cell to every existing leaf unless
the row supplies a value. Removing a frame row removes it from every leaf.
Dictionary entry removal removes columns without changing frame rows.
Row erasure and compaction also maintain cells in removed entries until TSD
releases their storage. This is required to preserve the shared row-to-slot mapping.
Group storage locates the containing rows and row identity through relative offsets.
This is required to preserve ownership when compiled graph storage is copied into a runtime graph.

`Out<TSF<S>>::field()` returns an invocation-scoped writer. Its `field()` and
`insert()` operations select a bundle field or dictionary entry. Leaf `set()`
and `set_batch()` change cells through the owning frame output, which publishes
the affected collection path. Writers cannot change row membership.
Generic leaf writes accept `std::optional<Scalar<>>`; an empty optional sets null.

`clear()` removes all frame rows and preserves dictionary entries. Invalidation
invalidates the contained collections through their ordinary runtime APIs.
Owning snapshots copy dictionary membership, nested values, nulls, and row
count. Tick copying traverses modified collection children and copies changed
cells in batches. Concrete and programmatic schemas use this same implementation.

`with_columns`, `select`, `rename`, `drop`, and `filter` preserve complete groups.
Each borrowed leaf uses the output frame's row selection, row identity, and
membership changes. Dictionary membership and leaf changes propagate through
ordinary TSD and TSB runtimes. Views borrow leaf cell buffers without copying them.

Assignments retain their leaf-column semantics: TSC inputs, scalar values,
TS broadcasts, and expressions produce leaf columns. An assignment can replace
a group-named field with a leaf column. Whole-group assignment and nested
expression paths are not supported. `group_by` accepts grouped source frames
when its keys and operands select supported top-level leaf columns; unrelated
groups do not affect aggregation. It does not aggregate whole groups or infer
grouped output schemas.

The schema must describe a finite hierarchy. Recursive bundle declarations
and optional group fields are rejected. Native literals, formatting, and tick
capture support groups. Wire encoding, queues, Arrow adapters, and joins require
flat schemas. [Pivot](../../../../docs/development/design/frame-pivot.md) owns
computed groups while sharing row identities where required.

## Identity and matching

C++ declarations preserve named identity and declared ancestry. Anonymous schemas
are canonicalized by ordered field names and cell types. Equal layouts alone
do not erase named identity.

`Frame<SCHEMA>` and `TSF<SCHEMA>` capture the same schema descriptor. Reusing a
schema variable requires the same schema. Scalar variables in individual fields
resolve through HG's type map before the runtime representation is selected.

`In<TSF<Base>>` accepts a declared Derived schema. Typed access exposes Base's
fields; runtime inspection and `value_view()` retain the actual Derived schema.
Anonymous schemas match named inputs through required names and compatible
cell types while retaining their actual anonymous schema.

Schema-preserving nodes capture the actual schema, including fields beyond an
input's Base annotation. Explicit projection selects a different schema.

## Scalar ownership

Frame scalars support alternative runtime layouts through their scalar storage
traits. Borrowing retains the actual semantic type and reads through the source
representation. The [scalar API](../../../../docs/development/design/scalar-api.md)
defines runtime selection and allocator lifetimes.

Owning copies preserve the actual schema and all its columns. A native snapshot
owns its schema, runtime, dense column snapshots, row count, and allocation owner.
Copying from mutable storage constructs an independent snapshot; copying an
immutable snapshot can retain its owner. An explicit projection copies or borrows
only the selected fields according to its own output contract.

Typed Arrow copies select native snapshots. Erased Arrow copies retain their
Arrow runtime. Node authors use ordinary scalar and time-series operations;
provider traits implement representation selection.

## Generic input and output

Generic frame inputs expose the resolved schema, row IDs, membership changes,
column changes, and checked column access. A `Field<SCALAR>` declaration exposes
its resolved column through the typed schema's field; `view<T>()` checks the
resolved cell type. Scalar variables select leaf cell types within the declared
column-group structure. A leaf declaration cannot bind to a dictionary or bundle group.

Generic outputs adapt typed `Row<Schema>` and `RowPatch<Schema>` arguments to
the resolved output schema. Validate field identity, required fields, and each
present value's cell type before mutation. Inserting a patch sets omitted
fields to null; modifying a patch leaves omitted fields unchanged.

Fields declared with scalar variables carry borrowed `Scalar<>` arguments.
Concrete fields carry nullable typed values. Those arguments must remain valid
until the mutation call returns. Frame membership belongs to the frame output;
a column cannot add or remove rows independently.

Projection binds source-column ordinals in target-schema order. Expression
filtering evaluates blocks and supplies row-selection changes to a view output.
Arrow imports with declared, supplied, or inferred schemas construct the same
frame semantic types and preserve the ordinary import ownership contract.

Frame semantic types, cell validation, storage, block operations, Arrow adapters,
and output options belong to the extension. Shared schema identity and field
metadata belong to HG core.
