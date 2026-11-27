# Protocol framing

Protocol framing carries serialised ticks over an ordered binary message transport.
The framing API is declared in `<hg/protocol/framing.hpp>` and linked through
`hg::library`.

Each transport message contains one record. Integers use the existing wire codec's
little-endian encoding.

| Tag (`u8`) | Fields |
| --- | --- |
| `0` | Symbol identifier (`u32`), followed by symbol text |
| `1` | Client identifier (`i64`), followed by the serialised payload |
| `2` | Client identifier (`i64`) |

Text and payload extend to the transport message boundary. A client-removal record
contains exactly nine bytes. The symbol identifier `UINT32_MAX` is reserved for the
null symbol and cannot have a definition.

`encode_symbol_definition`, `encode_data`, and `encode_removal` return an owning
`ScalarValue<List<buffer>>` representing one gathered transport message.
`encode_data` prepends a header buffer and retains the supplied payload buffers.
It preserves buffer chains and copies no payload bytes. The transport retains this
list until its asynchronous write completes.

`decode` accepts one complete message as `Scalar<List<buffer>>` and returns a symbol
definition, client data, or client removal. Its `buffer` overload accepts a message
stored in one buffer. Framing headers can cross buffer boundaries. Client data
retains the unread suffix of the header buffer and the remaining payload buffers,
including sliced buffer boundaries. The payload remains available after the caller
releases the message. Sender buffer-list boundaries are not encoded.

Unknown tags, incomplete headers, reserved symbol definitions, and trailing bytes
in removal records throw `std::invalid_argument`. Framing does not interpret tick
payloads or maintain symbol dictionaries. Tick replay uses the
[wire symbol resolver](time-series-types.md#retaining-ticks).

## Connection processing

Transport implementations use the [graph templates](graph-wiring.md#graph-templates) in
`<hg/protocol/connection.hpp>` for one connection and one direction at a time.

`protocol_sender(outgoing, reset)` accepts
`TSD<i64, TSB<operators::SerialisedMessage>>`. A new buffers tick produces symbol
definitions for previously unannounced symbols, followed by the client's data
record. Removing a client produces a removal record. Its `messages` output is
`TS<List<List<buffer>>>`; each outer list item represents one transport message.
Use `emit(messages, reset=reset)` to deliver these messages in order.

`protocol_sender(outgoing, reset, initial)` also accepts an initial-message
dictionary with the same type as `outgoing`. The `initial` argument defaults to
invalid. The sender samples each client's initial value when that client first
appears in either dictionary. A valid value produces symbol definitions and a
data record before request data. An invalid value opens the client without an
initial record. Later initial updates do not produce frames on that connection.
Removing a client from both dictionaries produces one removal record.

A valid reset clears sent-symbol and opened-client state. The sender then samples
the current initial values for active clients and emits them before request data
from that cycle. It does not replay unchanged request data. A client whose initial
value was invalid when it opened can send its current initial value after reset.

`protocol_receiver(incoming, reset)` accepts one complete `TS<List<buffer>>` message.
Its `clients` output is `TSD<i64, TS<List<buffer>>>`; its `symbols` output maps
sender identifiers to local final symbol time series. A repeated definition with
the same text leaves the mapping unchanged. A conflicting definition is an error.
`protocol_received_messages(clients, symbols)` composes the per-client
`ReceivedMessage` bundles while sharing the connection's symbol dictionary.
`ReceivedMessage.symbols` exposes ordinary symbol time series so the bundle can
pass through service references. The receiver retains final entries internally.

A valid reset tick clears connection state before processing new input from that
cycle. Reset does not replay unchanged input. A sender or receiver error publishes
its `error` field and stops that direction until reset. The transport implementation
must handle this error and reset any downstream emission queues when discarding
the connection.

Sender and receiver have separate node dependencies. A received reply can therefore
contribute to an outgoing request through the normal split
[service wiring](services.md#service-declarations).

## Service declarations

For a fixed scalar endpoint, `<hg/protocol.hpp>` declares the graph-facing services
in namespace `hg::protocol`.
`protocol_client` accepts a request `SerialisedMessage`, a scalar symbol endpoint,
and an optional initial `SerialisedMessage`; it returns a `ReceivedMessage`. The
initial argument defaults to invalid. Its transport implementation owns the shared
connection for that endpoint.

`connection_ready(endpoint)` is a reference service exposing that connection's
readiness. Connection-dependent graphs use it to scope their runtime state.

## Transport registration

`<hg/remote_transports.hpp>` provides the wiring-time `RemoteTransports`
configuration. `register_transport(scheme, transport_graph, encoder, decoder)`
retains ordinary wiring templates for a URI scheme. Call
`register_services(catalogue)` once to register implementations of that
configuration's `connection` and `protocol_client` services.

`connection(address)` accepts `TS<string>` and returns `TSB<ConnectionSession>`.
Its `address` field identifies the connected address. Its `id` field is valid
while connected and changes after every reconnect. Consumers use `id` validity
to test connection state; the address can remain valid during a disconnect.
`protocol_client(request, address, initial)` accepts the same runtime address
and encoded messages. The initial message defaults to invalid.

Only `connection(address)` requests open connections. The shared implementation
passes connection address requests through [feedback](evaluation.md#feedback)
before selecting wanted addresses and returning sessions. This is required to
let a remote directory reply supply another connection's address through the
same manager. Equal address strings share one connection. `protocol_client`
submits messages on an acquired connection without that feedback delay.

Each registered transport graph wires at the outer graph and accepts wanted
addresses as `TSS<string>`, followed by request and initial-message dictionaries
of type `TSD<string, TSD<service_client_id_t, TSB<SerialisedMessage>>>`.
It returns `TSB<RemoteTransportOutput>` with two fields:

- `connected: TSD<string, TS<bool>>`
- `replies: TSD<string, TSD<service_client_id_t, TSB<ReceivedMessage>>>`

The returned dictionaries have no node dependency on outgoing requests or initial
messages. Separate maps manage connection setup, receive messages, and send
messages. The outer graph owns transport sources; per-address graphs can stop
without stopping those sources.

Protocol client IDs are process-wide unique. The manager combines received replies
by client ID independently of outgoing requests. Clients allocate fresh protocol
client IDs for each connection session. Client-removal records and connection
teardown remove the corresponding reply entries.

The proxy selects its encoder and decoder from the connected session's address.
A change to the session ID creates fresh codec graphs, including when the address
changes between connections that are already ready. An unregistered URI scheme
does not create a connection.

## In-process transport

`<hg/protocol/in_process_transport.hpp>` provides
`register_in_process_remote_transport(transports)` and
`in_process_handler(address, process_requests)`. The `inproc` scheme uses native tick
encoding; its symbol set is empty because the graphs share the process symbol
registry. The decoder receives the single buffer chain produced by the matching
encoder.

Each transport graph owns one outer queue source of type
`TSD<i64, TS<List<buffer>>>`. Each endpoint allocates its own connection IDs.
Connecting stores the peer's queue and peer-local ID. Sends write complete framed
messages to that queue using a cached destination. An empty buffer-list tick
announces a connection; removing its key announces disconnection. Opening ticks
drive readiness and do not enter `protocol_receiver`.

The queue preserves complete message boundaries, so the in-process receiver calls
`protocol_receiver` directly. The sender writes each message from
`SenderOutput.messages` separately. A connection failure retries with bounded
randomised exponential delay while the address remains requested.
Stopping an address graph disconnects its peer. A protocol error is logged and
disconnects the affected connection.

## WebSocket transport

`web::register_remote_transport(transports, options)` registers the `ws` and `wss`
schemes with wire encoding. Both use the native WebSocket client service.
The optional [browser remote transport](../../../extensions/browser/remote/README.md)
registers the same schemes for Wasm graphs through browser WebSocket.

`<hg/web/protocol.hpp>` provides
`register_websocket_protocol_client(catalogue, endpoint, url, options)`. It registers
one shared implementation for `protocol_client` and `connection_ready` at that
endpoint. `ReconnectOptions` defaults to a 100 ms
initial delay and a 30 s maximum delay. The client retries failed handshakes and
established disconnections while the graph runs. Each retry uses full jitter over
the exponential delay capped at `max_delay`; a successful 101 response resets the
delay. Requests wait for the first successful handshake. A disconnect clears
queued session requests. The receiver retains clients and symbols while final
frames drain, then resets them at the next successful handshake before processing
new frames. The sender starts that connection with each active client's current
initial payload before its request data. Register the existing WebSocket client
transport in the same graph. The protocol endpoint is a scalar service parameter;
named endpoint filters select its URL registration.

On the server, `protocol_handler(process_requests)` wraps a processing graph for
use with `websocket_handler(route, ...)`. The processing graph accepts
`TSD<i64, TSD<i64, TSB<operators::ReceivedMessage>>>` and returns
`TSD<i64, TSD<i64, TSB<operators::SerialisedMessage>>>`. Outer keys identify
WebSocket connections; inner keys identify protocol clients on that connection.
Independent maps run each connection's receiver and sender. The processing graph
runs outside those maps, allowing its request and reply paths to have separate
dependencies.

The wrappers use the WebSocket `List<buffer>` payload. Each protocol record is one
binary WebSocket message. Sending retains the header and payload buffers; the
receiver consumes the complete buffer list supplied by the WebSocket transport.

Each connection has one sender and one receiver shared by its logical clients.
Client request and reply wiring remains separate. A protocol error is logged and
closes the affected WebSocket connection. Native WebSocket uses code 1002;
browser WebSocket uses application code 4002.
