# Remote request/reply services

A remote binding includes its public name, resolved parameter and output types,
and scalar arguments. This allows one public name to select several resolved
service instances without introducing a second consumer-local name.

The protocol client sends the binding as its initial payload and a dictionary of
per-client request bundles as subsequent payloads. The receiver decodes each
bundle using the published signature. Mapping directly over the decoded client
dictionary preserves declared field guarantees and allocates a fresh local
service client ID for each client lifetime.

Request submission and reply retrieval use separate maps. This preserves the
service framework's separate wiring paths, including when a reply contributes to
a subsequent request. Connection and protocol-client keys remain outside these
maps so equal client IDs on different connections remain independent.

See [services](../design/services.md#remote-requestreply-services) for the API and
[protocol framing](../design/protocol-framing.md) for transport composition.
