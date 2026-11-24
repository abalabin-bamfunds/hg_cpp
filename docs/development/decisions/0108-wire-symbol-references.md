# Wire symbol references

Wire payloads encode sender-local symbol identifiers and publish their referenced
symbols separately. This allows encoded payloads to be reused across connections.
The transport protocol can announce definitions before dependent payloads using
its own connection state.

Replay resolves identifiers through a borrowed callback. This keeps graph input
types and the receiver's mapping representation outside scalar codecs. The
callback is invoked only for non-null symbols.

Concrete derived schema names use the same symbol references, so polymorphic
values reuse the protocol's symbol announcements. Schema lookup indexes scalar
descriptors separately because scalar and time-series projections can share a
qualified schema name.

C++ schemas without external linkage stay outside name lookup and wire
serialization. Their compiler-derived names can coincide across translation
units, while their local type identities remain distinct.

See [wire scalar codecs](../design/scalar-api.md#optional-operations) and
[tick serialization](../design/time-series-types.md#retaining-ticks).
