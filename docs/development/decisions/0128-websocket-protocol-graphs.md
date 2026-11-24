# WebSocket protocol graphs

Server protocol processing runs in a graph created for each WebSocket connection.
The transport owns that graph's lifetime. Decoding, request processing, and reply
encoding form one forward path, and connection shutdown releases the protocol
state with the graph.

The client uses a service to share one connection among graph clients addressing
the same endpoint. Separate request and reply wiring allows a reply to drive a
subsequent request.

The received message's symbol mapping exposes ordinary guarantees because service
references limit nested guarantees to ordinary. The receiver retains final symbol
entries internally.

See [protocol framing](../design/protocol-framing.md#websocket-transport) for the
interfaces and transport behavior.
