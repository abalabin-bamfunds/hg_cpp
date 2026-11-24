# Connection-scoped remote codecs

Status: partially superseded by
[transport-owned services](0140-transport-owned-services.md). That decision replaces
the endpoint readiness lookup with runtime addresses and connection session IDs.
Codec state remains scoped to a physical connection.

The remote proxy creates request encoding, protocol request submission, and reply
decoding graphs for each live transport connection. This is required to sample
the current requests when a connection starts and to give reply decoding fresh
output storage.

The transport exposes readiness through a reference service shared with its
protocol-client implementation. Each proxy creates a unique protocol client ID
for a ready connection. Separate request and reply maps use that ID as their constant key.
This preserves the service framework's independent request and reply dependencies
and its constant client-ID requirement.

See [remote services](../design/services.md#remote-requestreply-services) for the
proxy lifecycle and [protocol framing](../design/protocol-framing.md#service-declarations)
for the shared connection services.
