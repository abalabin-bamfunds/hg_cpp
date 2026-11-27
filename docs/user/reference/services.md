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

Configure the transports that the application uses. Transport configuration stays
outside the service catalogue. Register transport definitions before constructing
remote implementations and handlers. Include `<hg/protocol/in_process_transport.hpp>`
for in-process transport or `<hg/web/protocol.hpp>` and link `hg::web` for WebSockets:

```cpp
RemoteTransports transports;
protocol::register_in_process_remote_transport(transports);
web::register_remote_transport(transports);
transports.register_services(catalogue);
```

The in-process transport uses native tick encoding and can carry owning C++ scalars
without wire codecs. WebSocket transports use wire encoding. Register the existing
WebSocket client transport when using `ws` or `wss` addresses.

Register the consumer's implementation with the same public name, resolved types,
and scalar arguments:

```cpp
remote_service(catalogue, quote[type<PRICE> = type<double>],
               "wss://host/services", "quotes", transports,
               "venue"_n = symbol{"LSE"});
```

The address can also be a `wp<TS<string>>`. Changing it selects the connection for
the new address. Equal addresses share a connection, and the URI scheme selects the
registered transport and encoding. Client graph code calls `quote(...)` normally.

On the server, pass a handler using the listener's encoding to the transport:

```cpp
protocol::in_process_handler(
    "inproc://quotes", remote_service_handler(published, transports, symbol{"inproc"}))();

web::websocket_handler(
    "/services", web::protocol_handler(remote_service_handler(published, transports, symbol{"ws"})))();
```

The server catalogue supplies the ordinary local implementation of `quote`. One
publication can serve several listeners. The public name can be reused for
different resolved types or scalar arguments.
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
               "wss://host/services", "quotes", transports, retain_replies, resend_requests,
               "venue"_n = symbol{"LSE"});
```

### Remote service discovery

To select a destination from a directory, include `<hg/remote_service_discovery.hpp>`
and call `discover_service`. It accepts the remote binding identity and returns a
live `TS<string>` address. Construct the identity with the same public name,
resolved service declaration, and scalar arguments used by `remote_service`:

```cpp
const auto instance = quote[type<PRICE> = type<double>];
const auto identity = remote_service_identity("quotes", instance, "venue"_n = symbol{"LSE"});
const auto address = discover_service(const_(identity)).as<TS<string>>();

remote_service(catalogue, instance, address, "quotes", transports,
               "venue"_n = symbol{"LSE"});
```

To populate the directory from publisher graphs, install its shared implementation
and publish its registration and discovery services:

```cpp
auto directory = catalogue.register_multiservice(remote_service_directory_impl());
directory.register_impl(register_services);
directory.register_impl(discover_service);

auto published = RemoteServices{};
published.publish("register_services", register_services);
published.publish("discover_service", discover_service);
```

Serve `published` through a remote-service handler at the directory's known address.
In publisher and consumer graphs, configure that address once:

```cpp
register_remote_directory(catalogue, directory_address, transports);
```

A publisher calls `advertise_services(published, advertised_address)` after declaring
its published services. The `TS<string>` advertised address must become valid when
the listener is ready and become invalid when it stops accepting connections. The
call returns `TS<bool>` acknowledging registration; the registration remains active
when the caller ignores that output. Publishers need their own reachable listener
address as well as the directory address.

For a WebSocket listener, construct its ready address with
[`websocket_server_url`](../extensions/web.md#advertising-a-listener):

```cpp
advertise_services(published, web::websocket_server_url("/services"));
```

Pass a second argument to override the advertised host with an IP or DNS name,
either as a string or as `wp<TS<string>>`. This is required when the listener binds
to a wildcard address.

Consumers can then register a remote implementation without supplying its address:

```cpp
remote_service(catalogue, instance, "quotes", transports,
               "venue"_n = symbol{"LSE"});
```

The directory selects the first active publisher for each identity. Later publishers
remain available for failover. Equal validity-start times select the lowest occupied
slot in the dictionary's values projection. Address updates preserve priority.
Updates from the selected publisher propagate to consumers. Revalidation starts
a new validity period. Invalidating or removing the selected address chooses
another active publisher, or invalidates discovery when none remain. Stopping
or disconnecting a publisher withdraws its registrations.
Failure detection follows the transport's disconnect detection; registrations have
no separate expiry timer. Directory clients resubmit
registrations and lookup identities after reconnect, including after a directory restart.

For an application-managed directory, supply a `TSD<symbol, TS<string>>` keyed by
the same identities and register its provider during outer graph wiring:

```cpp
catalogue.register_impl(discover_service, remote_service_discovery_impl(addresses));
```

An address update selects the new destination. A missing or invalid dictionary
item invalidates the discovery reply; adding or revalidating the item makes its
address available again. Existing `retain_replies` and `resend_requests` policies
apply to the remote implementation.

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
