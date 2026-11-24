# Multi-table frame joins

The multi-table `operators::join` overload accepts named frame inputs, one
inner/outer mode per input, and an explicit output key. The
[join guide](../../../../docs/user/extensions/frame-joins.md#joining-several-tables)
defines the public call. The [binary join](joins.md) retains its implementation.

## Matching rules

Each input declares its matching columns. A missing matching column imposes no
constraint on that output-key component. A present null matches another present
null and does not match a concrete value. These states remain distinct during
matching. The existing binary join's `nulls_equal` option is unchanged.

Every result includes a row from every inner input. Outer inputs can be absent.
Present contributors must agree on their shared matching columns. Incompatible
outer contributions produce separate results. An input with fewer matching
columns can contribute to several output keys.

For an inner Positions input matching `account` and outer Quotes and Orders
inputs matching `account, venue`:

| Available rows for account 1 | Output keys |
| --- | --- |
| Position only | `(1, null)` |
| Position and quote at X | `(1, X)` |
| Position, quote at X, and order at Y | `(1, X)`, `(1, Y)` |
| Position, quote at X, and order at X | `(1, X)` |

Concrete matches replace the fallback result. Removing the last concrete match
restores the fallback. Unresolved output-key components are published as null.
Results must be independent of input declaration order and update order.

Disjoint matching-column sets combine as a Cartesian product. An account-only
input and a venue-only input can therefore supply `(account, venue)` results.
When every input table is empty, the output has no rows.

Distinct contributor tuples must not produce the same published output key.
Report duplicate output keys as errors. For example, to publish two orders at
one account and venue, include `order_id` in the output key or aggregate the
orders first. Repeated discovery of the same contributor tuple is deduplicated.

## Input selection and output mapping

Each input specification requires its source frame and inner/outer mode.
Matching columns constrain results. Output-column mappings determine which source
cells are published and their output names. A matching column need not be selected
for publication. Unselected payload columns do not participate in publication.

Omitted `on` maps the actual resolved source schema's declared key columns to
matching components with the same names. An unkeyed source has no default matching
constraints. Every matching component must occur in the explicit output-key list.
Omitted `columns` selects all source columns in schema order. A default selection
emits a matching key once when its output name and source column name are the same.
An explicit `on` or `columns` bundle replaces its default, including an empty bundle.

Each published payload column maps to one input column. If that input is
absent from a result, the payload cell is null. Output key columns come from
the joined key tuple: different input tables can supply a component in
different results. A component constrained by no present input is null.

Output names must be unique; the graph author supplies aliases for collisions.
Source names, types, and output-name collisions are checked during wiring.

Declared frame keys also provide uniqueness information. Wiring-time schemas use
the same graph and node implementation.
Selection and aliases are wiring metadata in each input specification. Wiring
resolves them to column indexes in the original source schema. The join node
reads the original frames directly; configuring a join introduces no projection
or rename nodes. Each payload route contains one input index and one source
column index. Output-key routes are configured separately.

C++ and Python expose the same input selection, matching, and output mapping.

Each input specification uses ordinary wiring bundles. A bundle field
name is the shared matching name or output name; its scalar string value names
the source column:

```cpp
auto p = frame::inner(
    positions,
    "on"_n = bundle("account"_n = "account_id"),
    "columns"_n = bundle("position"_n = "quantity"));
```

The specification retains the original source wiring point and immutable
mapping data. The join consumes the specification during wiring. It adds no
evaluation node for the specification itself. C++ provides the `frame::inner`
and `frame::outer` helpers. A shared column resolver validates source mappings,
matching types, output columns, and requested schemas. Existing binary joins use
the resolver to build their existing runtime configuration. The private named
input decoder applies mapping defaults and builds the explicit result key
metadata. The private matcher caches matching cells, maintains deduplicated full
and shared-column indexes, and streams maximal contributor tuples. The private
result state stores fixed contributor records for owned and preserved source
domains. Owned records use output row IDs and the output's native keyed index.
Copied columns publish through `FrameCopy`.
The private [runtime](../../src/join_runtime.hpp) collects
normal input changes and supplies affected results, final structural anchors,
source-ID lookup descriptors, and current payload positions to the result state.
Lookup descriptors and current input handles are borrowed for one reconciliation;
each input owner keeps its row mapping.

The operator overload decodes specifications during wiring and builds an owning
scalar configuration containing the resolved definition and matching plan. The
aggregate node receives that configuration and one bundle of the original source
frames. The bundle declares dereferenced source types so normal input adaptation
handles frame references. Specifications and mapping bundles do not enter the evaluation graph.
The node declares `all_valid` on the source bundle, clears its runtime and
invalidates its output on input invalidation, and rebuilds from current rows on
revalidation. Its start and stop functions allocate and destroy `JoinRuntime`
through the graph allocator. Owned and preserved-domain outputs share this node
definition; the output runtime type hook selects computed columns for the latter.

## Runtime requirements

- Cache source matching values on insertion and matching-column changes.
  Removals use the cached values.
- Apply all input changes before reconciling affected results.
- Preserve the existing path that publishes payload-only changes without
  matching work.
- Keep row mappings per input table. Use the existing 256-row frame-copy API.
- Retain no payload-column copies in node state. Configure record storage from
  the number of inputs and required associations, without per-result vectors.
- Owned results preserve output row IDs while an output key remains present.
  Contributor replacement under that key updates only the affected payload cells.
  Changed keys publish removal and insertion; key columns are never set.
- Preserved-domain results follow the source row lifetime. Removing and reinserting
  a source key may therefore remove and add output row IDs. This permits a source
  domain to back the result without imposing owned-result identity on that domain.

## Preserved domains

Wiring selects the first eligible inner input as the preserved source domain.
Its declared key must supply the exact complete output key tuple in the same
order, with aliases permitted. The input must bind every matching component.
Every other input must have a declared key contained in its matching columns.
Together these conditions prove at most one contributor tuple per domain row.
An all-outer join or a join without this proof uses owned results.

The output borrows every key column and every payload route from the selected
domain. Payload routes from other inputs use computed columns. Other inner inputs
filter domain rows; outer inputs can supply null payloads. The existing frame view
contract requires complete ordered source keys and borrowed key columns.

Preserved result records use domain cache positions, and publication translates
those positions to current source row IDs. Contributor replacement preserves that
domain row identity. Final associations determine membership before the node binds
the projection or filter view. Added view rows and remapped domain positions
refill computed columns after binding; source-domain rebinds can require refills
even when contributor tuples did not change.

## Evaluation

Wiring resolves names, key types, payload routes, and record layouts. Each
input has an index over its complete matching tuple and each distinct nonempty
intersection with another input's matching columns. A query selects a fully bound
projection, preferring a declared-unique projection and then more columns. It
compares remaining bound constraints against cached matching cells. Indexes are
configured once from column mappings and shared across evaluations.

Candidate enumeration visits inner inputs first and probes compatible rows one
input at a time. An outer input with compatible rows can remain absent only while
a later input can bind a shared unresolved component. Once no such binding
remains, a compatible row prunes that absence. Withdrawn rows provide old
constraints for probes; enumeration starts from live rows so old constraints do
not bind fallback components.

```text
collect row changes and selected column changes
identify removed cache positions before applying row-ID remappings
apply surviving row-ID remappings simultaneously
if no rows were added/removed and no matching columns changed:
    preserved: bind the domain and collect newly bound or remapped rows for refill
    publish selected payload changes through existing result associations
    finish

before withdrawing any old matching rows:
    collect each changed row's existing result associations
    probe old constraints against old indexes and collect compatible rows' associations
    mark those results dirty and anchor every contributor
install all inputs' final cached matching values and indexes
probe each added or key-updated row against final indexes:
    collect compatible rows' result associations and mark those results dirty
    anchor every contributor of those results and the added or updated row itself
finish collection and discard anchors whose rows are no longer live

detach dirty result associations while retaining their contributor records
for each input's anchors in input order:
    enumerate maximal final tuples from that anchor
    skip tuples containing an anchor from an earlier input
    owned: find the output key in the output frame's keyed index
    preserved: use the domain contributor's cache position as result identity
    claim each result once; owned results reject distinct tuples claiming the same key
    owned: preserve same-key output IDs
    preserved: preserve source row lifetimes and current source IDs
    replace contributor associations
    select replaced contributors' payload columns and all current modified payload cells
    owned: publish additions or selected payload updates in blocks of at most 256 tuples
    preserved: record which contributors changed for each result
erase dirty unclaimed results
preserved: bind final membership, then publish structural claims and refill newly bound or remapped rows
for each input supplying a prepared payload column:
    visit current modified positions through reverse associations
    skip structural claims, refilled rows, and results already visited through an earlier active payload input
    select all current modified payload cells for the result and publish in blocks of at most 256 tuples
```

The candidate enumerator must preserve alternatives when outer inputs disagree;
it cannot choose the first matching input and discard the remaining alternatives.
The private matcher prunes nonmaximal absences and emits borrowed contributor
positions without allocating or staging results.

Publish insertions, removals, and updates through the existing batch operations.
Keep source row mappings per table and bound transfer buffers to 256 results.
Initial construction streams results through the same operations. It does not
build a complete temporary vector of contributor tuples or copied payloads.

## Retained state

| Multiplicity | State |
| --- | --- |
| Per input row per input table | Current source row ID, stable cache position, cached matching cells, and result associations |
| Per input row per distinct indexed matching projection | Index membership needed to locate compatible rows |
| Per owned output row | One contributor cache position per input, using an absent marker where needed; record position equals output row ID |
| Per preserved output row | The same contributor record at its domain cache position; domain membership is the implicit reverse association |
| Per input and selected output column | Wiring configuration for types, matching, and copying |
| Per invocation | Changed-row sets, dirty and claimed result bitmaps, structural anchors, candidate enumeration state, and bounded copy buffers |

Payload values remain in the input and output frames. Result associations and
matching-index memberships are omitted or stored directly when uniqueness
proves that lists are unnecessary. Existing binary joins retain their current
specialized record layouts and payload-only behavior.

A contributor that binds the complete published key uses one direct reverse
association. Other contributors use intrusive links in the fixed result record.
Dirty associations detach after collection so a contributor can move between
output keys before obsolete outputs are erased. Empty association heads remain
available through reconciliation and are released at invocation exit if no result
reuses them. The state retains no payload copies, separate result IDs, or second
output-key index. Structural preserved-domain publication stages per-input changed-contributor
result bitmaps in invocation scratch, then selects exact copied cells after view
binding. Copy preparation binds only needed columns and maps only their source
inputs. Owned additions also stage contributor tuples for association installation.
Cached string key lookup shares immutable scalar storage.

Payload-only publication reads retained contributor records through reverse
associations. It publishes each result from its first active changed input and
selects all current modified payload cells in that visit. It prepares only
potentially modified selected columns and bounds source-row buffers to the inputs
those columns use. Current payload-position bitmaps guard native column change
bitmaps, which may describe an earlier source update.
