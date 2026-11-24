# Protocol message framing

The protocol uses transport message boundaries to delimit records. Symbol text and
tick payloads therefore need no length field. A transport must preserve complete
messages and their order.

Symbol definitions are separate records because a
[serialised payload retains sender-local symbol identifiers](0108-wire-symbol-references.md)
and can be reused across connections. Data records add a client identifier so one
connection can carry multiple logical clients. Removal records withdraw an
individual client.

Data encoding retains the original payload buffers and adds a header buffer. This
allows a transport with gather-write support to send the message without copying
the payload. Decoding retains the receive buffer's payload view.

See [protocol framing](../design/protocol-framing.md) for the record layout and API
contract.
