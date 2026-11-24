# Transport-owned services

Status: accepted

`RemoteTransports` owns its connection and encoded request/reply service
declarations. Its explicit `register_services(catalogue)` call registers one
shared implementation through the ordinary service API. The transport
configuration retains the registered wiring templates; `ServiceCatalogue`
does not store transport-specific configuration.

The shared implementation groups runtime address requests and wires each
transport definition at the outer graph. This keeps transport sources alive
while individual connection graphs stop or restart. Equal address strings
share a connection. A fresh session identifier distinguishes reconnects.

Connection address requests cross feedback before selecting wanted addresses
and returning sessions. This is required to let a directory hosted through the
same manager supply addresses for other connections without a dependency cycle.
Outgoing messages and received replies retain their ordinary service delivery.

Only connection-service requests open connections. Transport graphs return
separate readiness and reply dictionaries, and outputless send maps consume
outgoing messages. The returned dictionaries have no node dependency on outgoing
messages. This is required to let received replies contribute to new requests
through ordinary service wiring.

Each transport registration supplies its encoder and decoder graphs. The proxy
wires a branch for each registered scheme and scopes codec state to the selected
connection session. Each listener binds the same codec pair explicitly when it
constructs its remote-service handler. This lets one publication serve several
transports while service declarations and implementations remain independent of
transport and encoding.

The graph interfaces are defined in
[protocol framing](../design/protocol-framing.md#transport-registration).
