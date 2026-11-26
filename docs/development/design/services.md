# Graph services

This document defines the graph service model and the runtime behavior that service
implementations must preserve.

## Purpose

A service lets graph code exchange time series with one part of the outer graph
without passing wiring points through every enclosing graph. A service declaration
has an operator-like identity and a client-facing signature.

A service implementation does not need to be available when a client is wired. The
root graph wiring collects service requirements, wires matching implementations after
ordinary graph wiring, and then topologically sorts the completed graph.

## Service declarations

`S...` below denotes scalar service parameters. Their order is preserved. Their values
participate in implementation multiplicity.

| Declaration | Client signature | Implementation signature |
| --- | --- | --- |
| Reference | `auto(S...) -> R` | `auto(S...) -> R` |
| Subscription | `auto(TS<K, final>, S...) -> R` | `auto(TSS<K>, S...) -> TSD<K, R>` |
| Service | `auto(A..., S...) -> R` | `auto(TSD<service_client_id_t, A>..., S...) -> TSD<service_client_id_t, R>` |

A reference service exposes one implementation output to any number of clients.

Each subscription call is a distinct runtime client. Its key input must have a final
guarantee. The runtime counts requests for each key and exposes a deduplicated `TSS<K>`
to the implementation. A client observes the output item for its key. A valid existing
item can be sampled immediately. A missing item produces an invalid client result. The
implementation controls when its output ticks; a new request does not imply a
same-cycle reply.

Each service call is a distinct runtime client with a unique `service_client_id_t` identifier. Every client
time-series argument is exposed as a separate dictionary with the same identifier set.
Service declarations may interleave time-series and scalar parameters. Implementations receive the
time-series dictionaries first, followed by the scalar parameters, preserving order within each group.
The client observes the corresponding item of the implementation output dictionary.
Subscription services require an output. Outputless clients use a service.

Graph code can wire a service client's request and reply paths separately when both use
the same `TS<service_client_id_t, const_>` input. `client_requests(id, ...)` accepts the
service's time-series and scalar arguments. `client_replies(id, ...)` accepts its scalar
arguments and returns the selected reply time series. The ID must be a const time series;
`service_client_id()` creates a unique ID source for ordinary clients. The scalar arguments
identify the same implementation instance in both calls. Generic services may need an
explicit type map on `client_replies` to resolve the reply type.

```cpp
auto id = service_client_id();
auto reply = echo.client_replies(id, route);
auto request = make_request(reply);
echo.client_requests(id, request, route);
```

This allows request processing to depend on a reply while the implementation's response
source remains independent of the request input.

## Implementation multiplicity

One implementation instance serves requirements with the same:

- service identity
- resolved service signature
- scalar service argument values

Service identity belongs to the shared declaration. Copies and explicitly
configured service templates retain that identity. Their effective signatures
contain their type bindings, so different resolved signatures still select
separate implementation instances. Registrations and client requirements retain
the definitions and configurations they use.

A generic implementation graph can therefore be wired more than once for different
resolved types or scalar values. More than one implementation candidate can be
installed for a service. A registration can restrict applicability by matching named
service scalar values.

Regular implementation graphs can take installation-specific time-series inputs and
scalars in addition to their service signature. These arguments do not affect service
multiplicity unless they are also service parameters. `register_impl` receives those
installation arguments after the generated service inputs and resolved service scalars.
A named scalar argument whose name matches a scalar service parameter filters the
registration; that filter is not passed again to the implementation graph. Other
arguments are passed to the implementation graph in order. Named arguments must match
the implementation graph's parameter names.

An implementation can receive one or more scalar service parameters as named
`TSD<service_client_id_t, TS<S, final>>` inputs instead of scalar `S` inputs. Each
matching field lifts that parameter into a per-client final time series. The
catalogue groups instances by service identity, resolved signature, and values
of scalar parameters that remain scalar inputs. It wires one implementation for
each group. Exact implementations take precedence; overlapping applicable
catch-all registrations are an error. This form applies to services, not
reference or subscription services.

Each unmatched scalar instance retains its original clients and client IDs. Its
request-forwarding provider writes the clients' request references and `id -> s`
entries into the group's request output. It removes both when a client withdraws.
The lifted scalar item is final for that client's active lifetime. A new activation
after withdrawal creates a new dictionary item. The group's replies are delivered
to the original instances by client ID. Ordinary service clients retain the same
runtime state and request-binding interface.

For an output service whose implementation needs to read its own clients' requests,
register `feedback_service_implementation(service, implementation)` as the implementation.
The returned wiring template delays each generated request input by one cycle and runs the supplied
implementation in `nested()`. It exposes the implementation's signature and forwards
scalar and installation arguments unchanged.
The catalogue applies the same registration and type-mapping rules as for an ordinary
implementation graph.

## Wiring and type resolution

A service call resolves its client-facing signature and result type before an
implementation is selected. An unresolved result type is a wiring error unless the
caller supplies the required type mapping explicitly.

Service clients do not assume that an implementation reply is a const reference.
Wiring fixes a reference form with the declared output guarantee before
implementation selection. The selected implementation may supply a direct time
series or a reference. Its output is adapted to the inherited boundary transport
when the implementation is wired. Reference target changes then reach clients
through normal reference notifications, including across nested graphs.

The root `GraphWiring` stores requirements from outer and inner graph wiring.
Finalization groups compatible requirements, selects and wires their implementations,
and repeats until implementation graphs introduce no new requirements. It reports
missing, incompatible, ambiguous, and cyclic requirements with the service call paths
that produced them.

`run_graph` selects a catalogue through `GraphRunOptions::services`.
It finalizes services after root wiring and before
graph compilation. Code that manages wiring and compilation directly calls
`ServiceCatalogue::build` at the same point.

The compiler topologically sorts the completed graph after service finalization.
Implementation insertion order does not define evaluation order.

## Request delivery

Subscription and service requests are delivered in the same outer cycle as their
clients. Each implementation instance has a generated provider node in the outer
graph. Compilation places that provider after all of its clients.

Each compiled graph assigns dense local service binding indices. At runtime, each binding
points to a `ServiceRequestBinding` owned by the provider node. Nested-graph metadata maps
the local indices to the enclosing graph's indices. The startup context passes the
corresponding bindings through any number of graph boundaries. A generated client retains
its binding during startup and performs no later service lookup. Service
responses use inherited time-series bindings instead.

The provider state constructs an `Out<>` against the provider node's output storage,
runtime type, evaluation context, and graph allocator. Clients mutate that output
directly. The first accepted mutation schedules the provider. Its evaluation function
does no work; normal node-output publication publishes the accumulated changes after
all clients have run. This ordering applies to clients in the root graph and in nested
graphs.

### Subscription clients

A subscription implementation receives the output of one generated request provider:

```text
generated client nodes -> TSD<K, TS<int64_t>> provider output
                                      |
                            contained TSS<K> -> implementation
```

Each service call creates a distinct hidden client node with a required
`TS<K, final>` input. The node has no output and is not deduplicated. Its runtime state
contains the provider-output pointer and the requested key's item identifier. The
service result is wired separately as an ordinary `getitem` of the implementation's
`TSD<K, R>` output.

The client adds its key to the provider dictionary when the input is valid. It removes
that request when the input view is invalidated or the client stops. Each dictionary
item stores the number of clients requesting that key. The client erases the item when
the count reaches zero. The contained `TSS<K>` therefore adds a key on a `0 -> 1`
transition and removes it on a `1 -> 0` transition. Other count changes do not tick the
set. The key value cannot change while the input remains valid because the input has a
final guarantee; invalidation and later rebinding can still withdraw the request and
start another one.

The result `getitem` uses the client's key without feedback delay. A new client can
therefore sample an existing result produced for the same key immediately.

### Service clients

A service call creates a generated request node with the client time-series arguments as
active inputs and the client ID as a const input. The ID source is independent of request
validity. The service result is an ordinary `getitem` of the implementation output by this
identifier.

The provider output is a runtime bundle with one
`TSD<service_client_id_t, REF<A>>` field for each time-series argument. The implementation
receives each field as a named `TSD<service_client_id_t, A>` argument, where each time-series
guarantee in `A` is limited to ordinary. The provider reference has an ordinary guarantee,
so the implementation cannot rely on a stronger client-side guarantee. The argument name
is the service parameter name. While at least one value input is valid, the client keeps
its identifier in every request dictionary. An unbound reference argument has an invalid
item under that identifier. The client removes its identifier from every field when all
value inputs are invalid or when the client stops. Changes to a referenced argument reach
the implementation through normal reference notification; they do not require another
provider-output mutation.

Implementation outputs use ordinary forward dependencies. A reply can reach downstream
clients in the cycle in which the implementation publishes it. Reference services have
no request path. Service delivery does not use pending evaluation or same-cycle
re-entry.

## Remote request/reply services

`hg::library` owns remote proxy/stub graphs and transport-independent protocol
framing and connection processing. Core `hg::hg` supplies service wiring, type
resolution, buffers, and tick codecs. `hg::web` binds the protocol to WebSockets.
The library also provides a queue-backed transport between graphs in one process.
Core does not depend on the protocol or web extension; the protocol does not
depend on WebSockets.

`<hg/remote_service.hpp>` publishes fully resolved request/reply service instances
and registers remote implementations. A binding is an interned signature string
containing a configurable public name, ordered parameter names and qualified types,
the output type, and normalized scalar argument types and values. Matching compares
the complete string. A public name can therefore
identify several resolved types or scalar configurations.

The proxy uses one protocol client per resolved service instance and connection
session. `RemoteTransports` groups equal runtime addresses into a shared physical
connection and selects the registered transport by URI scheme. Its connection
service supplies the connected address and a fresh session ID after each reconnect.
The proxy selects the registered encoder and decoder when wiring each transport
branch. A new session starts fresh graphs for the protocol client ID, request
encoding and submission, and reply decoding. Disconnect withdraws the old protocol
client. See [transport registration](protocol-framing.md#transport-registration).

Registration selects two independent wiring-time flags. `retain_replies` switches
each client's reply reference when that client's replacement reply becomes valid.
A previous decoder stays alive while any current client selects its reply.
Without this flag, disconnect invalidates the reply.

`resend_requests` samples current requests on every new connection. Without this
flag, each client waits for a request tick after reconnect, even if its request
changed while disconnected. Activating that client's request reference supplies
the complete current request before later deltas. The first connection sends
pending requests with either policy.

The initial payload serialises the binding. Subsequent payloads serialise a
dictionary of request bundles, retaining original service client IDs. Reply wiring
is independent of request wiring, so a reply can contribute to another request
to that instance.

Publication occurs during ordinary graph wiring, before handler construction.
The registry retains each service definition and its configured type bindings;
the original service value may be local or temporary.
See the [remote service API](../../user/reference/services.md).

`remote_service_handler(published, transports, scheme)` binds the registered
encoder and decoder for one listener. `remote_service_handler(published)` uses the
wire encoding. The same publication can serve several listeners and transports.
The handler accepts nested connection and protocol-client dictionaries. It selects
a published binding from each protocol client's first payload and partitions clients
by binding. It deserialises each request dictionary
with the resolved service parameter types. A map over its original client IDs allocates
fresh local service client IDs. Independent request and reply maps use those IDs.
Replies retain the original client IDs within each protocol client before
serialisation. Removing a request key stops that local client. A new connection
creates new local clients.

Transport implementations are registered independently of service declarations
and local implementations. Remote services support request/reply services.

### Discovery

`discover_service` is an ordinary request/reply service with signature
`auto(TS<symbol>) -> TS<string>`. Its request is the existing remote binding
identity. `remote_service_identity(public_name, service, scalar_arguments...)`
constructs that identity using the same resolution and scalar normalization as
publication and proxy registration.

`remote_service_discovery_impl(addresses)` supplies an implementation graph over
an application-supplied `TSD<symbol, TS<string>>`. Each client selects a reference to
its identity's address through the dictionary selection operator. Updates,
invalidation, removal, and revalidation propagate through that reference. The
application passes the discovery reply to the runtime-address `remote_service`
registration. Transport selection and connection sharing remain owned by
`RemoteTransports`.

`register_services` accepts `TSD<symbol, TS<string>>` and returns a Boolean
acknowledgement. `remote_service_directory_impl()` implements registration and
discovery in one multiservice graph. Registrations remain keyed by their service
client ID, so withdrawing one publisher cannot remove another publisher's entries.
For each identity, the directory selects the address whose current validity period
started first. It uses `race(values(publishers))`; equal start times select the
lowest occupied slot in the dictionary's values projection. An address update
preserves its selection priority; invalidation and later revalidation start a
new validity period.

`register_remote_directory` registers remote proxies for both directory services
at a known bootstrap address, with `resend_requests` enabled. `advertise_services`
submits the published binding identities at the listener's advertised address.
The address's validity controls registration lifetime. The address-free
`remote_service` overload resolves the binding identity through `discover_service`.

Remote stub client removal withdraws a publisher's registrations when its
connection closes. Failure detection belongs to the transport. The directory
adds no registration lease or heartbeat protocol.

## Multiservice implementations

A multiservice graph wires once and can implement several registered service claims.
Register each service signature and scalar filter that the graph handles:

```cpp
auto registration = catalogue.register_multiservice(implementation_graph);
registration.register_impl(clock);
registration.register_impl(lookup);
registration.register_impl(transform);
```

The catalogue can build independent root graphs repeatedly. Multiservice wiring state
and reply wiring points are scoped to one `build()` call.

Inside the graph, `implementation_requests(...)` provides the request time series
and `implementation_replies(...)` associates an output with a service instance.
Subscription requests are a single `TSS<K>` wiring point. Service requests are
addressable by the declared parameter names because each parameter has its own
`TSD<service_client_id_t, A>` input:

```cpp
auto requests = transform.implementation_requests();
transform.implementation_replies(respond(operators::getattr(requests, "value"_sym)));
lookup.implementation_replies(respond_to(lookup.implementation_requests()));
clock.implementation_replies(clock_output());
```

A multiservice graph can register a catch-all claim for one service scalar. The
lifted scalar is explicit because a multiservice graph has no outer signature
from which the catalogue can infer it:

```cpp
registration.register_catch_all(transform, "instance"_sym);

auto requests = transform.implementation_requests_for_catch_all("instance"_sym);
transform.implementation_replies_for_catch_all(
    respond(operators::getattr(requests, "value"_sym),
            operators::getattr(requests, "instance"_sym)),
    "instance"_sym);
```

The catch-all request bundle contains each ordinary service request field and a
`TSD<service_client_id_t, TS<S, final>>` field for the lifted scalar `S`. An
optional named scalar argument on the registration and both port calls filters
the unlifted scalar parameters.

For each resolved signature and set of unlifted scalar values, the catalogue
creates one shared catch-all request provider. Each original client retains its
ordinary service binding and client ID. Each original service instance has one
forwarding provider that sends its clients' request references and
`client_id -> lifted scalar` items to the shared provider. The
catch-all reply dictionary is then bound to each selected original service
instance by client ID. Exact implementation claims take precedence over
catch-all claims. Multiple catch-all claims are ambiguous only when no exact
claim matches the service instance. A catch-all port with no selected clients
has an empty request collection; it does not create a synthetic scalar item.

Reference services have no requests. Outputless services require requests
but no reply. A multiservice graph must return no graph output; attach each service
output through `implementation_replies(...)`. Every used service port must match a
registered claim. A request or reply may be declared only once for a service
instance. Unclaimed, missing, duplicate, and incompatible ports are wiring errors.

A claim can supply explicit type mappings and named scalar filters. The graph may
claim the same service more than once when the filters select different scalar
values. A filter selects which service instances the claim handles; pass the same
scalar arguments to the implementation port to identify the corresponding
instance. Multiservice installation arguments are passed to the graph like regular
implementation arguments.
