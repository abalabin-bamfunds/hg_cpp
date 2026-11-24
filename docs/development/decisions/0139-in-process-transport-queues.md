# In-process transport queues

The in-process transport delivers messages through an ordinary outer-graph queue
with output `TSD<i64, TS<List<buffer>>>`. Connection graphs consume entries from
this dictionary. The queue source remains alive when a connection graph stops.

Each endpoint allocates its own connection identifiers. A destination contains
the receiving endpoint's queue handle and connection identifier. Sending retains
the supplied buffers without copying their payload bytes. An empty buffer list
announces a connection; removing its dictionary entry announces disconnection.
The source's key-set removal sink releases the corresponding local destination.

A process registry resolves listener addresses and synchronizes connection setup
and endpoint shutdown. Message writes use copied queue handles directly and do
not acquire the registry mutex. Graph shutdown closes retained queue handles
through the existing [queue lifecycle](../design/time-series-types.md#queue-messages).
