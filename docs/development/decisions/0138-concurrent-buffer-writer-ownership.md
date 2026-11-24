# Concurrent buffer writer ownership

Concurrent writer handles share the current block through stable, reusable slots.
Each slot owns a normal `buffer` and has a separate atomic reference count.
An acquisition pins the current slot, copies its buffer, and releases the slot.
The reservation owns that buffer copy until commit completes. Idle writer handles
therefore retain no old blocks.

The current-slot pointer owns one slot reference. A rollover pins the old slot
until its compare-and-exchange completes. This prevents reuse of the expected
slot during publication. An ordinary acquisition validates the current pointer
after pinning the slot and before copying its buffer.

The last slot reference makes the slot unavailable, clears its buffer, and then
publishes it as free. Slot storage remains allocated until the shared writer
state is destroyed. This makes acquisition independent of block reclamation;
normal buffer reference counting continues to govern readers and reservations.

A concurrent writer creates the chain. Additional writers copy that handle and
share its state. Readers obtain normal buffer handles through `current_block()`.
This construction is required to give every writer for a chain one current-slot
pointer.
