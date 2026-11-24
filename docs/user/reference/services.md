# Services

If a graph should request data or work while the application chooses its provider,
use a service to separate the contract from its installed implementation. Declare the
contract in graph code and supply a `ServiceCatalogue` to the runner.

## Declarations

Choose a reference service for a shared result, a subscription service for values
selected by key, or request/reply for work performed on each client's request:

| Kind | Python | C++ | Implementation input/output |
| --- | --- | --- | --- |
| Reference | `@reference_service` | `reference_service<Prototype>` | Scalar configuration to shared result |
| Subscription | `@subscription_service` | `subscription_service<Prototype>` | Set of requested keys to dictionary of results |
| Request/reply | `@service` | `service<Prototype>` | Request dictionaries keyed by client id to reply dictionary |

All service parameters need annotations. Python outputs use explicit time series
annotations. C++ prototypes use time series declaration types, not runtime input views.
An outputless request service is a sink; reference and subscription services require
outputs.

Subscription keys require a final-or-stronger guarantee. Their implementation receives
`TSS<K>` and returns `TSD<K, Result>`. Request/reply implementations receive TSD inputs
keyed by service client id and publish replies under those same ids. A client remains
active while any request input is valid; removing it removes its request. Subscription
implementations follow the shared key set.

## Catalogue registration

To keep a Python implementation beside the service declarations it implements, use
`@service_impl(interfaces=...)`. Register that implementation with the catalogue:

```python
from hgraph import TS, ServiceCatalogue, graph, reference_service, run_graph, service_impl
from hgraph.operators import const_


@reference_service
def clock() -> TS[int]:
    pass


@service_impl(interfaces=clock)
def clock_implementation() -> TS[int]:
    return const_(42)


@graph
def client() -> TS[int]:
    return clock()


catalogue = ServiceCatalogue()
catalogue.register_impl(clock_implementation)
print(run_graph(client, catalogue=catalogue))
```

Output:

```text
[42]
```

`interfaces` accepts one declaration or a non-empty tuple or list of distinct declarations.
Apply the decorator to a graph function, an existing `@graph`, or a node without injected
parameters. Wrap a node with injected parameters in a graph function that calls it.
An implementation with one interface receives that service's implementation inputs and
returns its output, or `None` for a sink.

For an ordinary graph without this decorator, or in C++, use
`catalogue.register_impl(declaration, implementation, ...arguments)`.
Named arguments matching scalar service parameters filter its
selection. Other arguments configure the implementation. Service identity, resolved type mappings,
scalar values, and registration specificity determine matching. Missing or ambiguous matches are
wiring errors.

Python passes `catalogue=catalogue` to the runner. C++ uses `GraphRunOptions{.services =
&catalogue}`. Keep the catalogue and its definitions alive through graph construction
and execution.

## Generic service declarations

Supply explicit type arguments when a service's result type cannot be inferred
from its inputs. Python uses the function's declared type parameter order,
including parameters used only in the output:

```python
@reference_service
def initial[VALUE]() -> TS[VALUE]:
    ...

integer_initial = initial[int]
```

Use the specialized declaration in service calls, catalogue registrations,
`@service_impl(interfaces=...)`, and client or implementation request/reply methods.
The native type resolver checks bounds and rejects arguments that conflict with
the specialization. C++ supplies the same mappings with
`initial[type<VALUE> = type<std::int64_t>]`.

Specializations retain the original service identity. Requirements with the same
resolved signature and scalar arguments share an implementation instance;
different resolved signatures use separate instances. An unspecialized declaration
can still infer its types from its arguments. See
[generic graph signatures](graph-code.md#generic-signatures) for Python type parameters.

## Remote request/reply implementations

To call a service in another graph from C++, include `<hg/remote_service.hpp>`,
link `hg::library`, and publish the server's resolved service instance:

```cpp
RemoteServices published;
published.publish("quotes", quote[type<PRICE> = type<double>],
                  "venue"_n = symbol{"LSE"});
```

Pass `remote_service_handler(published)` to the protocol transport handler. For the
WebSocket transport, this is
`web::websocket_handler("/services", web::protocol_handler(remote_service_handler(published)))()`.
The server catalogue supplies the ordinary local implementation of `quote`.

Register the consumer's implementation with the same public name, resolved types,
and scalar arguments:

```cpp
remote_service(catalogue, quote[type<PRICE> = type<double>],
               "wss://host/services", "quotes", "venue"_n = symbol{"LSE"});
```

Install the transport in that catalogue for the destination endpoint. For WebSocket,
use `web::register_websocket_protocol_client(catalogue, endpoint, url)` and register
the existing WebSocket client transport. Client graph code then calls `quote(...)` normally.
The public name can be reused for different resolved types or scalar arguments.
Publish all instances during ordinary graph wiring, before constructing the handler.
Constructing the handler closes publication on that registry, including its copies;
later `publish()` calls throw. Service implementations must not publish remote services.

To keep the last reply visible during reconnects, pass `retain_replies` to
`remote_service`. The proxy switches each client's reply when its replacement becomes valid.
Without this flag, disconnect invalidates the reply.

To send current requests automatically on reconnect, pass `resend_requests`.
Without this flag, each client waits for a new request tick after reconnect,
including when its request changed while disconnected. That first tick sends the
complete current request; subsequent ticks send deltas. Requests waiting for the
first connection are sent when it becomes ready.

The flags are independent and can accompany scalar filters:

```cpp
remote_service(catalogue, quote[type<PRICE> = type<double>],
               "wss://host/services", "quotes", retain_replies, resend_requests,
               "venue"_n = symbol{"LSE"});
```

## Feedback implementations

If service requests need to cross into a later cycle, use
`feedback_service_implementation(service, implementation)` to wrap a request or
subscription implementation and delay requests by one cycle before delivery. Register the
wrapper with the same filters and installation arguments. The service must accept
requests and have an output; the implementation must have an output. Feedback changes
request delivery; it is not a general permission for same-cycle dependency cycles.

## Multiservice implementations

To let several services share one Python implementation graph, declare
`@service_impl(interfaces=(clock, lookup))` and call
`catalogue.register_impl(implementation, ...arguments)`. The graph must return `None`.
The catalogue binds its installation arguments and defaults, then uses matching scalar
parameter names as filters for each declared service. All installation arguments still
configure the shared graph.

For explicit registration in either language, use
`register_multiservice(graph)` to register the graph and its service claims.
Its registration object's `register_impl(service, ...filters)` adds claims. Inside that
graph, each service exposes `implementation_requests` where it has requests, and
`implementation_replies(output, ...scalar_arguments)` where it has replies. Ports take
all scalar service parameters.

Python multiservice registrations require named scalar filters. Specialize the
service declaration consistently in its claims and request/reply methods. C++ also
supplies catch-all registration facilities. Use explicit matching scalar arguments
for ports; mismatched claims fail during wiring.

## Queue-backed implementations

If an external worker handles a service request, the implementation graph can dispatch the request
and return a queue source carrying the worker's replies. The request sink retains the client id; the
worker writes `{client_id: reply}` to a queue declared as `TSD<service_client_id_t, ReplyType>` in
C++. Python can use a queue source with the corresponding integer-keyed reply dictionary.

Use realtime execution to wait for replies, retain one queue-handle copy per producer,
and stop or join workers through lifecycle cleanup. Queue closure rejects writes before
stop callbacks run. See [sources and queues](sources.md) for writer lifetime and
concurrency rules.
