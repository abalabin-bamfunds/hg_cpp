# Time series types

## Purpose

The engine provides time series types for values and common collection shapes.
The [terminology dictionary](../../terminology.md) defines each type. This document
records its notation and change queries.

Collection notation accepts another collection type as `TS_T`.

Every time series type has the recursive guarantee defined by the
[type system](type-system.md#time-series-guarantees).

A guarantee is an optional template property:

```cpp
hg::TS<float, hg::TimeSeriesGuarantee::final>
```

The [validity design](time-series-validity.md) defines invalidation and
revalidation for these types.

TSS, sparse TSL, and TSD validity starts with their first tick. Invalidation
removes their current collection value and reports member removals. Child
validity remains independent of membership. Sampling an invalid reference
target reports the same removals.

## Type summary

| Type | Notation | Change queries |
| --- | --- | --- |
| Time series value | `TS<T>` | None |
| Time series reference | `REF<TS_T>` | None |
| Time series set | `TSS<T>` | Added and removed items |
| Time series list (fixed size) | `TSL<TS_T, Size>` | Updated items |
| Time series list (sparse) | `TSL<TS_T>` | Added, updated, modified, and removed items |
| Time series bundle | `TSB<Schema>` | Updated items |
| Time series dictionary | `TSD<K, TS_T>` | Added, updated, modified, and removed items |
| TSW | `TSW<T, period, minimum>` | Added and removed observations, clear, readiness |

[TSW](time-series-window.md) retains scalar observations and timestamps in a
count or duration window. Its observations have no independently mutable
child time series.

`TSL<TS_T>` has a variable set of occupied indices. `size()` counts occupied
indices, not the highest index plus one. A fixed list and a sparse list have
distinct semantic types; a generic size parameter can match either form.
Reading a missing sparse index returns an invalid item view without inserting
it. Output indexing creates the item; `erase(index)` removes it. Invalidating
a child preserves its occupied index. Sparse lists use the same nested item
types as fixed lists.

Sparse-list input traversal exposes child values and their added, updated,
modified, and removed selections. Index and index-value traversal supports
nodes that maintain state by storage item ID. Indices address output mutations
and literal deltas; they do not imply ordering or a sequence length. Removed
items follow the [outer-cycle lifetime](time-series-references.md#outer-cycle-boundary).

## Layout

A time series value stores its latest change state and value independently. Its
runtime type describes the value storage. A never-valid view has `MIN_DT` as
its change time. An invalidated view retains its invalidation time. The packed
state is defined by [time series validity](time-series-validity.md).

`TimeSeriesRuntimeType` is the runtime type used by `In<>` and `Out<>`. It
provides the semantic type, physical layout, contained-item access, and runtime
operations. One semantic time series type can have multiple runtime types,
including normal and free collection layouts.

`In<>` contains a runtime type pointer, a copied change state, and a data pointer.
It is valid only for the node callback; its change state describes that invocation.
`Out<>` is a one-word view of an internal mutation record. Reference resolution
supplies the current target runtime type because the target layout can change.

Owned TSL and TSB storage counts valid immediate children. Item mutations update
this count, making full-schema `all_valid()` checks constant-time. Fixed TSL and
TSB also use the count to derive collection validity. A narrowed TSB input checks
only its declared fields.

`In<>` and `Out<>` visitors select value, reference, list, bundle, set,
dictionary, or erased extension access. The selected view is valid for the
visitor callback. Fully specified views use their typed operations directly.

The [provider API](time-series-providers.md) defines how a separate library
adds declarations, runtime representations, and input/output views.

Collection storage uses the resolved runtime type of each contained time
series. Runtime-defined collection types therefore support the same contained
time series as C++-defined collection types.

Collection runtime types identify items with 32-bit item IDs. Fixed TSL and TSB
use the item position. Sparse TSL uses the occupied slot index and reserves
`UINT32_MAX`. TSD uses its stable sparse-storage position and reserves
`key_set_item_id` for its key set. Item enumeration returns current collection
items. `try_item_layout(id)` returns a child's layout when the parent stores it
in packed output storage. It returns no value for child storage that is indirect
or dynamically allocated. `item_layout(id)` requires packed storage and throws
when the item has no packed layout.

TSD input can enumerate keys, item IDs, values, key-value pairs, or ID-value
pairs. Its [change selections](../../user/reference/input-views.md#dictionary-change-selections)
apply to keys, values, and key-value pairs. `for_each_removed_physical_id` enumerates untagged storage IDs for
removed entries. For a sampled TSD, these identify entries in the previous
dictionary; `for_each_removed` provides their keys. A sampled TSS or TSD input
can also report whether a logical item present in both the previous and current
collections changed physical item ID, then enumerate those `(old_id, new_id)`
pairs. These IDs are unflagged physical IDs; the key for a TSD remapping is
available with `key_at(new_id)`. Ordinary collection inputs report no
remappings.

The [TSD layout](tsd-layout.md) defines dictionary storage and reference
representations.

## Retaining ticks

`TimeSeriesTickWriter::write(input, now)` stores one value update, invalidation,
or collection delta in a buffer record. The caller supplies the current
evaluation time; the writer records a change only when its `last_updated()`
matches that time. This prevents an older invalidation from being recorded
again when another input causes evaluation. Records contain deltas only, not
snapshots. Replay applies each delta to the existing output and does not clear
a valid collection. Reconstructing a value therefore requires replaying from a
matching baseline, not from an arbitrary later record. Scalar payloads are
owned by the record until replay or discard.

Each record begins with a one-byte header that identifies the update and its
validity. Invalidation has no payload. A valid collection record contains
entries followed by a standalone `end` header. The first valid tick of an empty
TSS, sparse TSL, or TSD has a valid root header and an empty collection body.
Replay marks an invalid output valid for this event; it leaves an already-valid
output unchanged.

The built-in writer supports value, list, bundle, set, and dictionary time
series, including invalidation. It does not serialize reference bindings.
Provider-defined time series register `TimeSeriesTickOperations` with
`TimeSeriesDispatch<TimeSeriesTickOperations>::instance()`, declared in
`<hg/time_series/tick_operations.hpp>`. This registry is
shared by tick writers, readers, and feedback nodes in the process. Complete
registration before concurrent writes, replay, or graph evaluation;
registration is not synchronized. A dynamically loaded provider module must
remain loaded until process exit because the registry retains its handlers.

Each operations record can supply writing, replay, and discard independently.
Register once for a semantic or runtime descriptor class through the
[optional operation registry](scalar-api.md#optional-operations).
Writing and replay select their actions using the actual runtime type.
Discard uses the declared semantic type because it determines the record grammar.
Write handlers receive the provider's `In<Series>` view, a concrete write
context, and an allocator. Replay handlers receive a concrete read context and
a typed output view. Register generic write and replay handlers once;
registration instantiates them for native and wire contexts. Discard handlers
receive the declared `const TimeSeriesType&` and `NativeTickReadContext`;
wire records need no payload destruction. A semantic replay handler must support
every runtime representation without a selected runtime replay handler.

`<hg/time_series/native_tick_encoding.hpp>` and
`<hg/time_series/wire_tick_encoding.hpp>` define their encoding policies and
provider contexts. Include `<hg/time_series/tick_codec.hpp>` to use both.

```cpp
auto operations = TimeSeriesTickOperations::for_type<MySeries>(
    [](const In<MySeries>& input, auto& writer, allocator&) {
        writer.template write_scalar<i64>(input.value());
    },
    [](auto& reader, const Out<MySeries>& output) {
        output.set(reader.template read_scalar<i64>());
    },
    [](const TimeSeriesType&, NativeTickReadContext& reader) {
        reader.discard_scalar<i64>();
    });
static_cast<void>(TimeSeriesDispatch<TimeSeriesTickOperations>::instance()
                     .add<MySeriesType>(std::move(operations)));
```

Contexts provide scalar, integer, and byte operations. `read_scalar<T>()`
returns a self-contained value. `visit_scalar<T>(callback)` supplies a typed
scalar view and an optional owner whose lifetime covers the callback. Native
reads borrow retained values or consume their existing owners; wire reads own
decoded values. A callback that accepts ownership uses an `auto*` owner parameter
because the native and wire owner types can differ.
`NativeTickReadContext::discard_scalar<T>()` consumes and destroys an encoded
scalar directly, including during failed-write cleanup.

Discard handlers must destroy provider-owned objects. Failed writes discard
the complete prefix through that same record grammar, so handlers must write
records whose completed prefix can be discarded. All runtime representations
of one semantic time series type must use the same write and discard grammar.

Tick serialization uses the shared `ScalarBufferOperations` for provider
scalars; its registration API is documented in the [scalar API](scalar-api.md#optional-operations).
Built-in scalar types keep their compact encodings. An extension scalar type
without registered write operations uses the owning `ScalarValue<>` fallback.
Each retained record is read and discarded according to its declared semantic
scalar type.

Discard handlers must consume valid native records without throwing. The native
reader discards unread records during destruction and terminates if that cleanup
fails.

Each writer buffer contains records for one semantic time-series type. Construct
its reader with that same type; individual records do not repeat the type header.

Native and wire tick traversal use the same time-series grammar, parameterised
by a stateless encoding policy. The policy selects scalar operations, provider
hooks, and payload cleanup. Traversal borrows a concrete encoding context and calls
the policy without testing its identity. Provider hooks receive concrete bound
contexts. Statically typed scalar calls retain their type; runtime-typed scalars
select a concrete implementation through a visitor.

Native records can retain owning C++ scalar objects. Wire records contain bytes
only and require a wire codec for extension scalars. Wire payload cleanup does
nothing; wire replay errors propagate immediately. Replay applies changes as it
reads; an error does not roll back changes already applied to the output.

`operators::serialise(value)` uses wire encoding and publishes each encoded delta as
`TSB<SerialisedMessage>`. Its `buffers` field is `TS<List<buffer>>` containing
one payload; its `symbols` field is `TS<Set<symbol>>` containing the symbols
referenced by that payload. Both fields publish after encoding succeeds. A
payload without symbols publishes an empty set.

`operators::serialise(value, "encoding"_n = operators::native_tick)` selects native
encoding during graph wiring. Its `symbols` field is a constant empty set because
native records use the process's symbols directly. Native payloads use
`std::pmr::new_delete_resource()` for storage that can outlive the sending graph.

Wire buffer blocks use the default memory resource independently of graph
storage, so retained buffers can outlive the graph. The resource must outlive
every retained buffer allocated from it.

`operators::deserialise[type<TS_TYPE>](message)` accepts
`TSB<ReceivedMessage>`. Its `buffers` field has the same type; its `symbols`
field is `TSD<i64, TS<symbol, TimeSeriesGuarantee::final>>`, mapping sender
identifiers to local symbols. Buffer ticks drive replay. Dictionary updates
alone do not schedule decoding. The graph node provides dictionary access
through the wire context's [borrowed callback](scalar-api.md#optional-operations).

`operators::deserialise[type<TS_TYPE>](message, "encoding"_n = operators::native_tick)`
reads native ticks from the same message schema and ignores its `symbols` field.
The `buffers` list must contain exactly one buffer chain. Native replay consumes
owning scalar values from that chain, so each payload can be decoded only once.
Successful replay moves those values into the output; replay errors can leave
the output partially updated, as with other tick replay.

Each buffer-list entry contains complete scalars or structural fields. Wire
replay advances entries between those operations; scalar codecs read from one
entry. An entry can itself be a buffer chain. The producer and consumer must
agree on the output type and initial state; graph sampling supplies an initial
value when required.

The buffer does not destroy native owning tick payloads when its final handle
is released. Create a `TimeSeriesTickReader` for a buffer containing native
records. It discards unread records on destruction, releasing their scalar
payloads. Wire records need no payload destruction.

## Tick formatting

`<hg/time_series/tick_format.hpp>` provides fmt formatters for live inputs and
retained records. `fmt::format("{}", tick(input, now))` formats the root input
only when it changed at `now`; otherwise it writes `SKIP`. Formatting a retained
record with `tick(type, reader)` reads one complete record from a fork and leaves
the supplied reader and encoded scalar payloads unchanged. The overload
`tick(type, valid, reader)` formats a payload whose root header was already
consumed, as in `GraphRunResult::visit_tick`.
The fmt wrappers borrow live inputs or retained readers and accept no format
specifiers.

Scalar values use the scalar formatter in `<hg/scalar/format.hpp>`. Collection
ticks show changed entries only; invalid children print `INVALID`, dictionary
removals print `REMOVE`, and set removals print `REMOVED(value)`. Live and
retained reference ticks are unsupported. The formatter writes directly to
fmt's format context.

Provider-defined time-series types register `TimeSeriesTickFormatOperations`
with `TimeSeriesDispatch<TimeSeriesTickFormatOperations>::instance()`. A live
callback receives a borrowed input. A retained callback receives a reader at
the start of that type's payload and must advance past exactly one payload
without destroying its encoded values. Keep a `TimeSeriesTickReader` alive for
each buffer that contains owned tick payloads. Its destructor discards unread
records.

Live formatting selects the `live` action by runtime type. Retained formatting
selects `serialized` by semantic type. Both use the
[shared selection rules](scalar-api.md#optional-operations). Complete
time-series operation registration before concurrent formatting begins.
Callback arguments are borrowed for the call duration; do not retain them. A
provider module must remain loaded while its registered callbacks can run.
Scalar registrations and representations are documented in the [scalar
API](scalar-api.md#scalar-formatting).

## Queue messages

`hg::Queue::write(literal)` returns whether it committed a message. Root `SKIP`
and writes after closure return `false`. Closed writes do not project or serialize
the literal. Serialization errors propagate while the queue is open.

Copying a `Queue` creates another handle to the same destination and shares its
concurrent buffer writer state. Use distinct copies on distinct threads. Do not
copy a handle during a write or write through the same handle from multiple
threads.
Default-constructed and moved-from handles reject writes.

The engine owns `hg::details::QueueControl`. Its `close()` rejects new writes and
waits for accepted writes to finish. Destroying the controller closes it. After
closure, the reader discards unread messages before their runtime types are
destroyed. Retained handles remain safe to copy, move, destroy, or write through.
The controller does not destroy encoded payloads.

`RuntimeGraph::make_queue(target)` creates a handle for an outer graph node.
The node template declares `uses_queue` and `uses_output_runtime_type` so the
compiled graph reserves queue storage and retains the target's runtime type.
`CompiledNode::queue_mode()` supplies the target node's configured mode.
Queue outputs and every contained time series must use the `ordinary` guarantee.
The graph creates one shared stream on first use. Handle creation requires a
started graph that has not finalized. After stop, it returns a closed handle.
Inner graphs reject it.
[Graph shutdown](evaluation.md#stop) defines closure and unread-message cleanup.

Queue handles allocate scalar payloads through `std::pmr::new_delete_resource()`.
The concurrent buffer allocator must support concurrent allocation and
deallocation and outlive every writer, reader, reservation, and buffer handle
created from the chain. The shared writer state retains its current block while
queue handles exist; the controller does not retain a root buffer handle.

`hg::details::QueueMessageWriter` is an engine-only writer. It serializes a
`TimeSeriesLiteral` for a destination node into a concurrent buffer. Each frame
starts with a typed `QueueMessageHeader` containing a 32-bit destination node
ID and a 32-bit total frame size, followed by one tick record using the grammar
above. The header uses `alignof(std::max_align_t)`, and the frame size is rounded
to that alignment. The size includes header padding and trailing padding; it
excludes alignment before the header.
Destination node IDs must be smaller than `UINT32_MAX`. Root `SKIP` writes no frame.

If serialization fails after reserving a frame, the writer destroys completed
typed payloads, commits the frame with destination `UINT32_MAX`, and
rethrows the error. Consumers skip a sentinel frame using its size without
parsing a tick payload.

Frame consumers align to the header, use its size to bound the message, and
read or discard the tick payload with the semantic time-series type. They must
not construct a `TimeSeriesTickReader` over the framed buffer.

`hg::details::QueueMessageReader` returns the next non-sentinel target without
consuming that frame. Standard and batch apply leave a conflicting frame
pending, and inspection exceptions leave it pending. Successful apply and typed discard
consume the entire frame, including trailing padding. Replay exceptions consume
the frame. Call `discard(type, mode)` for frames that will not be applied;
the mode selects the scalar payload type. Releasing the reader does
not destroy unread payloads.

Queue message serialization supports `TS`, `TSL`, `TSB`, `TSS`,
`TSD`, and registered provider time series literals. It rejects references.
Providers register runtime-class queue operations and semantic-class
discard operations through the [provider queue contract](time-series-providers.md#queue-messages).
Custom scalar encodings require a projection handler on the
selected write registration and semantic read and discard handlers. Projection
uses the [scalar buffer operation contract](scalar-api.md#optional-operations).
Missing handlers fail before reservation.

`hg::details::QueueTickApply::apply(output)` reads one tick payload from the
current reader position. In standard mode, it returns `false` when an effective
change targets a time series already changed at the current evaluation time.
Inspection stops at the first conflict. The entire payload remains pending:
the reader position, output, and encoded objects stay unchanged. Fixed-list and
bundle items are checked independently.
Eliding mode applies successive changes in order.

Batch mode requires `TS<List<T>>` leaves, directly or inside `TSL`,
`TSB`, and `TSD` outputs. Each written leaf contains one `T`, using the existing
tick grammar with the list's element encoding. The first value for a leaf in
an outer cycle replaces its previous list with a one-element list. Later values
append in queue order. Leaves accumulate independently, and an unchanged leaf
retains its previous list. Subscribers observe the completed lists through
[ordinary queue publication](evaluation.md#queue-input).

An effective invalidation and accumulated values for the same time series use
separate cycles. Sparse TSL and TSD item updates and removals use the same
per-item separation as standard mode below. A conflicting message remains pending in its entirety
and stops queue reading.

```cpp
const auto events = hg::queue<hg::TS<hg::List<hg::i64>>>(
    hg::start = [](hg::Queue queue) {
        queue.write(literal::TimeSeriesLiteral(hg::i64{1}));
        queue.write(literal::TimeSeriesLiteral(hg::i64{2}));
    },
    hg::mode = hg::QueueMode::batch);
```

The first outer cycle publishes the list `[1, 2]`.

Sparse TSL slots and TSD keys are independent in standard mode. Across messages,
an effective item update and removal of the same item use separate cycles. A
removed item cannot be recreated by a later message in the same cycle. Removing
an absent item is a no-op when the collection is already valid. Updates to
distinct time series within one item remain independent.

In standard and batch modes, admission checks the complete message against
changes already applied in the cycle. Accepted messages replay all entries in
order, including repeated TSD keys. Replay consumes the payload and moves owning
scalar values into outputs.
No-op values are destroyed locally. Custom scalar encodings use their registered
read and discard handlers for each scalar.

If application fails, replay destroys unread values, consumes the rest
of the message, and rethrows the first error. Earlier output mutations remain
applied; replay provides no rollback.

Successful application returns `true`, including no-op payloads. A no-op leaves
the output and its last updated time unchanged; it does not use a standard-mode
cycle slot. An ordinary equal-value assignment publishes a change. A
deduplicated equal-value assignment is a no-op.
