# Testing

## Purpose

The test suite verifies graph correctness, supported interfaces, and performance
constraints. Node and graph behavior tests construct graph code through public
node and graph APIs and use `run_graph`. Tests for engine invariants use the
engine API that owns the invariant.

## Coverage model

Structured Catch2 tags are the source of coverage information. Generated
coverage reports read these tags. Do not maintain a separate list of covered
combinations.

Use `[dimension:value]` for each applicable dimension:

- `feature`: `compilation`, `compilation-order`, `inherited-time-series`, `scalar-api`, `scalar-storage`,
  `scalar-collection`, `global-state`, `visitor`, `type-system`,
  `node-api`, `state`, `wiring`, `context-time-series`, `graph-compilation`, `test-graph`, `evaluation-context`,
  `evaluation-scratch`, `borrowed-input`,
  `lifecycle`, `finalization`, `try-except`, `scheduling`, `timed-scheduling`, `simulation`, `realtime`, `wall-clock`, `profiling`,
  `input-activity`, `validity`,
  `invalidation`, `operator`, `merge`, `constant`, `graph-argument`, `map`, `switch`, `dispatch`,
  `wiring-defaults`,
  `time-series-storage`, `time-series-view`, `time-series-provider`, `collection-change`, `reference`, `sampling`, `feedback`,
  `item-id-remapping`, `service`, `remote-service`, `protocol`, `getitem`, `getattr`, `nested-graph`, `mesh`,
  `multiservice`, `reduce`, `late-bound-wiring`, `http`, `websocket`, `browser`,
  `variadic-wiring`, `pivot`, or `wiring-materialisation`
- `series`: `value`, `fixed-tsl`, `sparse-tsl`, `tss`, `tsd`, `tsb`, `tsw`, `reference`, or `generic`
- `schema`: `named`, `unnamed`, `generic`, or `local`
- `representation`: `native`, `free`, or `covariant`
- `scalar`: `byte`, `bytes`, `buffer`, `i64`, `integer`, `floating-point`, `boolean`, `string`, `symbol`, `date`, `time-of-day`, `evaluation-time`, `timedelta`,
  `enum`, `opaque`, `compound`, `hierarchical`, `list`, `tuple`, `set`, `dict`, or `generic`
- `storage`: `inline`, `fixed`, or `variable`
- `declaration`: `concrete`, `partially-generic`, `generic`, or `runtime`
- `binding`: `direct`, `value-to-reference`, `reference-to-value`, `reference-to-reference`, `covariant`, or
  `representation`
- `shape`: `single-node`, `chain`, `fan-out`, `diamond`, `nested`, `doubly-nested`, `deeply-nested`, `multiple`,
  `source`, or `sink`
- `activity`: `active` or `passive`
- `validity`: `required`, `optional`, or `all-valid`
- `guarantee`: `ordinary`, `deduplicated`, `final`, or `const`
- `input-guarantee`: `valid-items`
- `transition`: `first-tick`, `update`, `invalidation`, `revalidation`, `addition`, `removal`, `resurrection`,
  `start`, `stop`, `restart`, or `lifecycle`
- `definition`: `aggregate`, `function`, or `runtime`

Use lower-case kebab-case values in tags. For example:

```cpp
TEST_CASE("a reference input samples its target",
          "[feature:reference][series:value][binding:reference-to-value][shape:single-node]")
```

A test can omit a dimension that cannot affect the behavior at its test level.
If values from two tagged dimensions do not form a complete combination, split
the test. Mark utility tests that do not participate in graph coverage with
`[coverage-exempt]` instead of structured coverage tags.

Add each feature and its applicable dimensions to the test areas below before
implementing it. Select combinations that exercise each code path,
compatibility boundary, failure mode, and regression. Use pairwise combinations
for independent dimensions and explicit combinations for higher-order behavior.

With Python 3.13 or newer, build the `test-coverage-report` target to validate
the tags and write `test-coverage.md` to the build directory.

## Test layout

- `tests/utils`: independent utilities
- `tests/value`: scalar and time series value access and storage
- `tests/type`: type matching and resolution
- `tests/wiring`: graph construction and wiring-template calls
- `tests/graph`: graph compilation and compiled layout
- `tests/evaluation`: evaluation context, engines, lifecycle, scheduling, storage, time series, and validity
- `tests/node`: node declaration and invocation interfaces
- `tests/testing`: test utilities
- `tests/library`: standard library overloads, in the separate `hg_library_tests` binary

Name a test file after the feature it covers. Split node and graph behavior by
value type when the type changes the expected behavior.

Start each file with a simple test of its core behavior. Order the remaining
tests from simple cases to specialized behavior and failures. Place declarations
needed only by later tests after the first test.

Keep each test case focused on one behavior. Define a test-only function, node,
or graph in the test case that uses it. When an interface requires a
namespace-scope type, place its declaration immediately before the test case.
Keep other declarations at file scope only when multiple test cases share them.
Separate node and graph definitions with a blank line.

Tests may use `using namespace hg;` to avoid repeated qualification.

Use the simplest applicable [node declaration](design/node-api.md). Prefer plain C++
parameters and a return value for scalar computations:

```cpp
const auto increment = node([](i64 value) { return value + 1; });
```

Use `In<>` for time series operations or constraints that plain parameters
cannot express, and `Out<>` for explicit output modification. Use an aggregate
definition when required by the behavior or declaration form under test.

Keep the graph, input sequence, and expected results visible in the test case.
Prefer literal input sequences and infer their types from the graph signature.
Specify an input type only when the signature leaves it unresolved or selecting
a runtime representation is part of the test. Keep a custom source when its
declaration, lifecycle, or output mutation is under test.

Assert output deltas when they establish the behavior. Use test-local counters
or event logs for evaluation counts, callbacks, and lifetime requirements that
outputs cannot establish. Observe input properties through normal node APIs.

Before replacing a test, identify the requirement established by each assertion
and preserve it in the replacement. Add cases for concrete gaps found during
this review. Coverage tags identify tested combinations; assertions must
establish the claimed behavior. A test that claims independent behavior across
items or graph instances must exercise and observe more than one.

`run_graph` accepts a wiring template or a graph function. Arguments follow the
[normal execution rules](design/graph-wiring.md#direct-execution). A sequence interpreted
as ticks defines updates one microsecond apart. An empty `std::optional` skips
its cycle. Captured output supports one position per
microsecond and uses an empty position when the output did not update.

Pass shared [graph run options](design/graph-wiring.md#direct-execution) immediately
after the graph to configure [graph services](design/services.md) and profiling:

```cpp
auto options = GraphRunOptions{
    .services = &catalogue,
    .recorder = profiler.recorder(),
};
auto actual = run_graph(graph, options, {1, 2}, {10, 20});
```

Omit the options argument to use the defaults:

```cpp
auto actual = run_graph(graph, {1, 2}, {10, 20});
```

Tests use `EvaluationEngine::simulation` by default. Input sequences and
output capture also support realtime execution. `GraphRunOptions::start_time`
sets the first input time and the origin of captured result positions.
Input positions remain one microsecond apart.
The [run limits](design/evaluation.md#run-limits) bound evaluation of the input
sequences; result positions for unevaluated inputs remain empty.
Defaults and shared options follow [direct execution](design/graph-wiring.md#direct-execution).

Explicit `GraphRunInput` and `GraphRunLiteralInput` descriptors always describe
tick sequences. `input<TS_T>(sequence)` adds a concrete type to a literal
descriptor. Literal sequences use the
[output literal syntax](design/node-api.md#output-parameters). Each sequence element
describes one cycle's delta. Source nodes borrow the
sequences for the synchronous run and call `Out::apply()` for each tick.
Use `literal::SKIP` for a skipped cycle:

```cpp
auto actual = run_graph(dictionary_sum, {
    {{"a", 10}, {"b", 20}},
    {{"b", literal::REMOVE}},
    literal::SKIP,
    {{"a", 11}},
});
CHECK(actual.equals<i64>({30, 10, std::nullopt, 11}));
```

An empty collection matching the parameter type supplies one initial empty
collection. Use `ticks({})` to supply no ticks explicitly.

C++ runner arguments bind positionally. Omit trailing parameters that have a
[wiring default](design/graph-wiring.md#default-arguments). Python runner arguments
use normal positional and named binding.

Literal inputs require a non-variadic parameter list. Concrete time series parameters and plain node
parameters supply input types. A plain node parameter supplies its time series alternative; its value
type must be resolved. Input types come from the signature, so empty and skip-only sequences work too. Use
`input<TSD<string, TS<i64>>>({...})` for an unresolved input declaration, or
`input(time_series_type, {...})` to supply a semantic time series type selected
at runtime. Literal sources use the type's default runtime representation.
Raw brace calls support one through four inputs when every argument is a
brace sequence. Use `ticks({...})` or a typed range to mix a history with
ordinary scalar arguments. Pass `GraphRunLiteralInput` descriptors or a
contiguous range of descriptors for more inputs. Construct
span-backed sequences with `GraphRunLiteralInput(ticks)`. Descriptor lifetime and
copy behavior are specified in [graph execution](../user/reference/execution.md#arguments).

Result capture supports `TS`, `TSL`, `TSS`, `TSD`, `TSB`, and `TSW`, including nested
collections. Capture dereferences a returned reference. Collections containing
references require `GraphRunOptions::capture_output = false`.
A result owns the serialized deltas in a shared buffer chain.
Built-in comparisons read borrowed payloads. Indexed scalar access returns an
owning `ScalarValue<T>` copy in `std::optional`; call `.view()` to use the
scalar interface. The copied value can outlive the result.

`events()` returns captured event times; `event_count()` reports their count.
`visit_event(index, visitor)` calls `visitor(time, type, valid, reader)` for one
event. Event indexing does not enumerate empty microsecond positions.

`visit_tick(index, visitor)` reads a captured tick without copying its scalar
values. It calls `visitor(type, valid, reader)` after the root header and returns
`false` for a skipped cycle. An invalid tick has no payload. The visitor borrows
the reader and scalar values only for its call; it must leave stored values
intact and read at most one payload. Repeated calls read the same tick.

Top-level reference outputs use ordinary reference-to-value binding. Capture
rejects reference-valued collection items. Provider-defined time series types
use their registered `TimeSeriesTickOperations` write and discard handlers.
Register `TickLiteralComparison` by semantic time-series type to compare their
literal payloads. The framework handles invalid ticks before calling the
comparison handler. A handler reads a valid payload from the supplied reader,
advances past exactly one payload on success, and leaves encoded values intact.

For comparisons across cycles, set `TickLiteralComparison::create_state` instead
of `compare`. Each `equals()` call creates a separate `TickLiteralComparisonState`
for each nested time series lifetime. Its `compare()` receives the zero-based
output cycle index, including skipped cycles. HG checks invalidation expectations
and calls `invalidate()`, including when an enclosing collection invalidates.
`finish()` checks the accumulated result when the time series is removed or the
comparison ends. Removing and re-adding a collection item creates new comparison
state. Setting `create_state` takes precedence over the stateless callback.

Scalar expectations use [scalar literal construction](design/scalar-api.md#literals),
including provider handlers. Collection comparisons interpret removal
instructions at their defined positions. Other bare and tagged
[sentinels](design/scalar-api.md#sentinels) reach the scalar consumer or extension
comparison handler unchanged.

Compare collection output deltas with the same literal syntax used for inputs:

```cpp
auto identity = [](wp<TSD<string, TS<i64>>> input) { return input; };
auto actual = run_graph(identity, {
    {{"a", 10}, {"b", 20}},
    {{"b", literal::REMOVE}},
    literal::SKIP,
});
CHECK(actual.equals({
    {{"a", 10}, {"b", 20}},
    {{"b", literal::REMOVE}},
    literal::SKIP,
}));
```

Each expected tick describes the complete delta for that cycle. Set item order
and collection entry order do not affect comparison. Use `literal::SKIP` for no
publication, `{}` for a published empty collection delta, and `literal::INVALID`
for invalidation. Scalar `equals<T>()` and indexed scalar access use
`std::nullopt` for skipped and invalidated cycles.

`test_wiring` creates a `GraphWiring` and `WiringContext` for a `void` callable.
Use it when the behavior under test ends during wiring and does not require
graph compilation or evaluation.

## Test areas

### Utilities

- compile-time strings, symbols, named arguments, aggregate reflection, and C++ schema reflection and construction
- exact-type schema field offsets, const field references, shadowed fields, empty bases, multilevel inheritance,
  aligned and tail-padded layouts, concurrent first use, and construction without intermediate base moves
- buffer allocation, contiguous chunks, chain rollover, concurrent reservations, ordered commit visibility,
  ring-full rollover, allocation-failure rollback, and reservation-scoped reads of completed prefixes for cleanup
- constant-size scalar value handles
- visitor dispatch for concrete and generic scalar and time series views, including base-interface fallback, no
  matching overload, external scalar and time series dispatch, runtime-type precedence, and recursion through collections
- thread-local context storage
- scope-bound cleanup and release
- scheduling bit iteration
- stable-address storage, shared occupancy, and incremental hash containers

### Value system

- canonical scalar conversion
- borrowed and owning scalar lifetime, including owning copies retained across
  successful and failed time series scalar replacement
- shared scalar storage retention, final-release notification, hook ownership,
  weak observation preventing in-place mutation, and failed retention after the
  strong reference count reaches zero
- consuming scalar transfer, compatible allocator resources, representation
  conversion, and assignment failure cleanup
- typed and erased scalar access, casts, equality, and hashing
- fixed, variable, inline, and graph-accounted storage
- construction, assignment, copy, and destruction
- callback-based inline scalar construction, allocation-free small values,
  construction failure, and provider rejection preserving one callback invocation
- opaque values and scalar collections, including generic and nested types
- native enum storage, sparse and negative members, full unsigned underlying range,
  symbolic and unnamed-value formatting, literal construction, ordering, hashing,
  collection keys, schema fields, and native and wire buffer round trips
- shared immutable List, Set, and Dict ownership, same-runtime copies, empty values,
  retained allocation pools, direct-resource lifetime, and construction-failure cleanup
- unique mutable collection state, independent published snapshots, and nested
  mutable views acquired before a snapshot
- fixed-length scalar tuples: positional type identity and compatibility, generic
  resolution, typed and erased item access, conditional equality and hashing,
  literal construction, shared ownership, and partial-construction cleanup
- compound scalar metadata, native access, generic field access, nesting, equality, hashing, and invalid declarations
- hierarchical scalar identity, schema metadata, inheritance, field narrowing, and container variance
- Python schema metadata ownership, native scalar and homogeneous sequence conversion,
  inherited replacement, recursive declarations, generic specialization, and both projections
- schema-capturing hierarchical scalar views and construction, runtime field inspection through base annotations,
  shared-handle ownership, and programmatic field-count, type, and presence validation
- provider-defined canonical and copy runtimes, borrowed read-view descriptors, generic source-runtime preservation,
  and publication through time-series outputs
- erased owning-copy runtime selection, typed selector priority, independent snapshot storage, destination
  size and alignment, and construction-failure cleanup
- scalar buffer provider writes through reserved contexts, byte and typed field alignment, and owning value replay and
  discard lifetime; value-dependent provider projection, write-handler selection, and missing projection rejection
- wire scalar codecs across buffer blocks, nested values, null and empty symbols, referenced-symbol collection,
  sender-ID resolution through borrowed callbacks, missing mappings, provider precedence, and invalid or truncated input
- hierarchical wire values with declared and derived schemas, nested covariant values, missing or incompatible schema
  names, completed scalar-schema lookup, late name binding, scalar/time-series projection name sharing, and
  exclusion of C++ schemas without external linkage
- provider scalar literal construction through typed and erased values, runtime registration precedence,
  nested construction, unsupported destinations, and construction-failure cleanup
- shared literal sentinel constants and scalar types across libraries, scalar-wrapper recognition,
  and borrowed argument identity
- time series validity, update time, mutation, and invalidation
- global state ownership, replacement, lookup, and allocation

### Type system

- resolved type identity and scalar or time series classification
- nominal enum identity, generic enum constraints, typed and generic node signatures,
  and rejection of implicit enum/integer compatibility
- process-owned dynamic declarations and type-pointer validity after graph or wiring-template destruction
- type registry lookup, schema metadata construction, and scalar string reads
  from process shutdown callbacks
- canonical factory cache identity, nested construction, registration failure propagation,
  and concurrent reads of completed descriptors
- C++ scalar runtime identity and composed time series runtime identity across shared libraries,
  including recursive descriptors and distinct physical representations
- formal type-name formatting through `Type`, including nested extension types
- registration of primitive, generic, extension, and graph types; allocation-free primitive registration;
  independent variable identities and process-lifetime ownership
- type variables, constraints, repeated variables, and lower bounds
- type-map overlays and functional variable resolution
- signature matching, resolution, and parameter category inference
- partial signature resolution through identity mappings: nested collections, size and guarantee variables,
  window periods, schema identity and inheritance, preserved defaults and parameter properties,
  and deferred resolver callbacks
- scalar-or-time-series node parameter resolution to a selected concrete form;
  graph-only unions between time series forms
- plain callable and aggregate parameters mixed with explicit views, optional
  values, canonical conversion, reference and constant bindings, scalar return
  publication, and scalar-only scheduling
- hierarchical scalar inheritance and directional compatibility through scalar containers
- shared schema identity across translation units and libraries, C++ and runtime declarations,
  ordered fields, inheritance, optional presence, field-variable resolution, and recursive descriptor completion
- unique schema names: qualified declarations, scalar template-name normalisation, aliases, explicit overrides,
  resolved generic bindings, binding preservation through guarantee and reference transformations,
  direct and staged canonical identity when template arguments alias separate field variables,
  shared projection names, recursive declarations, canonical name binding, and Python/native name preservation
- schema variables shared across reflection adapters, repeated-variable matching, and owning type field validation
- hierarchical scalar schema capture through scalar arguments, time series values, and scalar collections;
  canonical type identity shared by C++ declarations and programmatic schema construction
- operator signature specificity and ambiguity
- types passed as scalars
- guarantee compatibility, propagation, and enforcement; C++ variable minima,
  preservation of stronger guarantees, repeated-variable resolution, and overload ordering
- recursive common types, independent root and item guarantees, reference targets,
  schema identity and inheritance, named/unnamed bundle combinations, and rejection of incompatible structures
- callable scalar-return guarantee inference across scalars, time series,
  references, passive inputs, optional values, explicit outputs, startup
  scheduling, equality support, and nested graph boundaries
- neutral type declarations, input matching, and output defaults through
  collections and reference targets, for callable and aggregate definitions
- reference guarantee limits through unconstrained time series variables, collections,
  and unions; explicit reference targets; rollback of rejected structural matches
- collection types and nested types
- external declarations, public variable enumeration, runtime registration, and selection of supplied representations
- extension-owned configured output declarations, runtime selection, semantic compatibility, and preservation through invocation and invalidation
- definition output-runtime hooks for aggregate, callable, and runtime-signature nodes; resolved scalar configuration,
  flattened variadic arguments, operator cache hits, early semantic mismatch, default trait selection, node-call
  deduplication, and descriptor preservation through compilation and evaluation
- typed and runtime queue-node declarations, scalar-only parameters, injected handle exclusion,
  lifecycle callback compatibility, output runtime selection, mode validation, and per-node mode metadata
- default output representations independent of input representations, including collection children

### Wiring

- wiring-context nesting and thread isolation
- compile-time and runtime wiring-template invocation
- C++ wiring-point method extensions, operator forwarding, optional receivers,
  and pointer-sized, trivially copyable generic, TSB, and variadic representations
- scalar and time series argument resolution
- scalar lifting for every compatible node time series input, retained scalar
  origin through graph, optional, and variadic forwarding, explicit const
  arguments, direct-match preference, and ambiguous crossed preferences
- contextual wiring literals, named braces, owned nested values and strings,
  partial and empty collections, removal markers, ambiguous or unresolved
  types, lazy construction, and fixed-type graph forwarding
- optional scalar arguments and scalar ownership
- omitted wiring arguments with owned defaults, explicit overrides and absence,
  named omission, generic type resolution, constant promotion, declaration forms,
  variadic and context boundaries, and operator requirements and caching
- positional-only fixed parameters in node, graph, and operator declarations;
  defaults, named capture matching public or implementation parameter names,
  signature forwarding, map/switch/reduce calls, missing-input diagnostics, and
  unchanged named binding
- node-template and graph-template interchangeability
- explicit positional type arguments, named type mappings, and mapping conflicts
- configured templates retaining their concrete C++ type, effective signatures,
  declaration identity, callback lifetime, and later operator overload registrations
- type-valued scalar arguments, explicit descriptor preservation, `AUTO_RESOLVE`
  inference and defaults, argument order, unresolved mappings, and node deduplication
- graph-template boundaries and inner graph isolation
- wiring paths, labels, and diagnostics
- node-call deduplication, opt-out, and identity inputs
- operator overload applicability, selection, on-demand metadata and requirement resolvers, error handling, and caching
- declarative overload registration through explicit construction, including
  callable argument forwarding, aggregate definitions, class-template families,
  existing node and graph templates, registration order, retained callable ownership,
  reflected template names in wired nodes and diagnostics, and naming isolation
  between template copies and shared aggregate metadata
- unsupported output guarantees rejecting candidates without blocking applicable
  overloads in either registration order; resolver callback exceptions remaining fatal
- graph requirements, including resolved scalar inspection, rejection before body wiring, overload fallback, and diagnostics
- callable graph resolvers, including scalar-dependent resolution, schema resolution,
  requirement ordering, callback ownership, and resolution-cache separation
- aggregate and callable inference callbacks replacing automatic mappings;
  source-derived variadic destination schemas, contextual collection conversion,
  explicit mapping constraints, final compatibility checks, unchanged resolver
  fallback, forwarding, guarantees, and scalar-read cache separation
- `opt` argument matching, required-input preference, cache separation, named arguments, and variadic forwarding
- call-site passive activity through graph forwarding, typed views, scalar-backed
  points, variadic expansion, output guarantee inference, and operator caches
- required scalar preference over absence-accepting parameters, including
  promoted forms, absent arguments, type specificity, conflicting preferences,
  and mixed scalar and time series calls
- context time series declaration, lexical binding, snapshot capture and activation, explicit arguments, type
  resolution, diagnostics, and caching
- graph arguments, including signature type resolution, repeated variables, exact and pattern matching,
  structure-based caching, and callable and aggregate graphs
- graph signature types shared across different structures, constraint specificity, captured-value cache separation,
  and release of argument and overload constraint values
- incompatible types, graph ownership errors, and invalid results
- explicit value-to-reference conversion, concrete and generic targets, retained annotations,
  lazy source-form selection and reuse, context binding, reference and value consumers,
  and incompatible, ambiguous, or borrowed sources
- free TSL and TSB construction from vectors and spans, inferred types and
  guarantees, explicit empty TSL item types, named fields, and argument-storage lifetime
- static member selection after free TSL and TSB materialization without added
  nodes; retained member identity, adaptations, scalar lifting, and wiring annotations
- free TSB materialization with per-field `valid_items`, including node-template
  cache separation from ordinary fields of the same bundle type
- variadic capture by TSB and homogeneous TSL, forwarding, materialization, exact-name direct collection binding,
  nested boundaries, and operator selection
- `as` conversion of captured packs to collection arguments without implicit forwarding;
  retained annotations, scalar arguments, references, guarantees, lazy item selection,
  explicit TSB expansion, and continued forwarding of the original pack
- signature configuration for positional and named variadic graphs and nodes, type mapping, and output validation
- deferred wiring points, retained arguments, advertised materialisation options, signature form matching and completion,
  deduplicated materialisation cost, callback non-execution during matching and root collection, shared concrete demands
  across Union and concrete consumers, retained context bindings, failed transitive collection, unforced expansion,
  lazy results, and expansion caching
- immediate validation before pending-call registration; deferred errors retaining consumer, parameter, collection-item,
  and service contexts; shared request origins; callback exception causes; diagnostic lifetime; offered-form and
  matched-binding costs without additional callback execution
- map argument selection, graph-function adaptation, overload selection, graph identity, and diagnostics
- scalar Dict map sources through the selected conversion, including C++ and Python calls, named and mixed arguments,
  selected key sets, pass-through, sink graphs, and item types without equality
- mesh argument selection, dependency selection, output inference, overload selection, and diagnostics
- reducer graph adaptation, input and output compatibility, TSD item type resolution, and diagnostics
- switch case preparation, argument selection, overload selection, compatibility, and diagnostics
- dispatch type-tuple selection, branch output adaptation, compatible free and native collection outputs,
  contained reference outputs, explicit type mappings, and runtime type transitions
- dispatch cast compatibility, value and reference binding, and nested-graph composition
- service declarations, signature validation, type mapping, scalar multiplicity, installation arguments,
  implementation selection, multiservice claims and request/reply ports, and path-aware diagnostics

### Graph compilation

- topological order and cycle rejection
- node records, offsets, alignment, and size limits
- packed scalar, state, input, output, and view data
- runtime storage initialization by byte copy
- subscriber data for activity and validity changes
- start, stop, invalidation, and timed scheduling metadata
- repeated compilation and independent runtime graphs
- scalar and state destruction
- callable capture destruction after compiled graph release and compilation
  failure; typed callable metadata omission with dynamic activity and provider
  runtime access
- const nodes and their direct bindings
- `default_` adapter-node lowering, reference materialization, nested graph returns, and fallback identity
- service binding metadata alongside inherited time series metadata
- borrowed input slot metadata and bindings

### Evaluation

- `run_graph` input sequencing through brace literals, typed ranges, and runtime-selected types;
  scalar construction, nested collection deltas, removal, skip, invalidation, and revalidation;
  plain callable and aggregate parameter inference, explicit generic input types, cycle positions,
  configured start times, realtime input scheduling,
  services, profiling, and existing scalar input compatibility
- generic C++ callable inputs inferred from scalar literals and typed ranges;
  independent input types, captures, explicit descriptors, skip and invalidation,
  empty and sentinel-only inputs, mixed-type rejection, and concrete callable compatibility
- `run_graph` default and explicit simulation selection, realtime selection, engine-specific default start times,
  explicit start times, realtime stop-token forwarding, and services, global state, and profiling in both modes;
  ordinary scalar arguments, mixed initial values and update sequences, ambiguous empty collections,
  concrete top-level signatures, outputless graphs, disabled capture, and sparse timestamped output
- absolute and duration run limits, exclusive boundaries, combined limits, invalid bounds and overflow,
  idle realtime termination, exact-timer catchup, queue closure, and profiled execution
- `run_graph` output capture and literal comparison for scalar and nested collection deltas;
  scalar ownership after graph destruction, complete delta comparison, entry order independence,
  empty ticks, skipped cycles, invalidation, revalidation, and removal;
  provider scalar expectations, extension comparison handlers, and sentinel identity and argument preservation
- start, evaluation, and stop order
- node exception capture across callable, aggregate, and runtime-signature declarations;
  error publication, partial output updates and removals, later recovery, and retained item references;
  optional output invalidation, guarantee and reference-output rejection, sink nodes,
  invocation-end callback failures and cancellation, pending evaluation, queue delivery,
  capture-policy cache identity, repeated sinks, and fatal lifecycle and notification failures
- graph exception capture, default output invalidation, root-output preservation,
  forwarded-reference rejection, sinks, graph-only options, and independent policy cache identity;
  input, scalar, variadic, context, and service forwarding; collection and item outputs;
  stopped-child reference lifetime, later recovery without restart, preserved timers and private state;
  nested cancellation after a suspended mesh dependency fails, profiling, and uncaptured startup failures
- rejection of user lifecycle functions with time-series-resolved plain fields;
  invalidation placeholders, revalidation, and automatic state and dynamic-input cleanup
- one node evaluation per outer cycle
- scheduling during evaluation, including nodes in the current bit block
- active and passive inputs, including per-input runtime activity changes
- required-input validity caching, invalidation, and revalidation
- current-evaluation input modification and validity-transition queries, including
  invalidation, unchanged inputs, passive inputs, and collection items
- immediate `all_valid` queries and evaluation gating across native, free, and reference-bound collections;
  deferred item checks for passive and dynamically inactive inputs, including timer- and other-input-driven
  evaluation attempts; optional bundle fields and base-schema narrowing;
  invalid, removed, and retained dictionary items; constant and default bindings;
  and typed, generic, and runtime node declarations
- operation-specific handling of invalid `opt` arguments, including mixed required and optional inputs
- output update and invalidation propagation
- borrowed inputs supplied per runtime graph invocation, runtime-type access, update/invalidation/revalidation,
  and isolation between nested instances of the same compiled graph
- tick and complete-value copying through typed and generic outputs, current-cycle filtering,
  collection reconciliation, empty first ticks, validity transitions, free collection inputs,
  nested changes, reference values, input guarantees, output guarantees, and provider runtime dispatch
- retained tick writing and replay through a one-cycle delay node, current-cycle filtering, delta-only collection
  replay from a matching baseline, nested key changes, empty first ticks, validity transitions, payload cleanup,
  provider scalar handlers, and unsupported references
- shared native and wire provider handlers, typed scalar reads and writes, borrowed payload lifetime across buffer
  blocks, and consuming ownership transfer
- wire delta message publication, complete scalars within buffer-list entries, symbol keys and removals,
  empty symbol sets, invalidation, and passive receive dictionaries
- live and retained tick formatting, scalar formatting and extension dispatch, nested collection deltas, removal,
  invalid children, and reader preservation
- queue message serialization for scalar and collection literals, frame targets and sizes, root skip, malformed
  selectors and markers, scalar ownership, concurrent reservation rollover, and failure cleanup
- provider queue operations, runtime-class eligibility, nested collection traversal, invalidation admission,
  retry without consuming ownership, failed-write prefix cleanup, and complete payload cleanup after apply failure
- queue handle copying and moving, concurrent writes through distinct handles, closed-write rejection before
  serialization, retained handles after controller destruction, and shutdown waiting for accepted writes,
  including failures
- single-consumer engine wakeups, concurrent notification coalescing, publication visibility after wake,
  timed waits, failed-write notification, and wakeup lifetime through queue closure
- outer runtime graph queue ownership, shared admission across target nodes, closure before stop callbacks,
  typed unread-message cleanup after stop, startup and evaluation failure, finalization without stop,
  retained handles after graph destruction, inner graph rejection, and optional runtime storage
- queue-node ordinary output requirements, start and stop callbacks, scalar conversion and optional values,
  callback captures, destination selection, independent runtime graphs, retained writer copies,
  and absence of initial evaluation
- outer-cycle queue draining in standard and eliding modes, publication once per changed target, validity
  transitions, no-op advancement, whole-message pending, cross-target ordering, collection-item independence,
  cleanup before application, and fail-stop cleanup after application errors
- queue scheduling from committed messages, timer priority at cycle entry, minimum-tick chains through inner
  graphs, timer cancellation, queue-only simulation progress, and stopped-graph readiness
- committed queue readiness independent of timer deadlines and wakeup attachment before graph startup
- batch queue output validation, element literal encoding, ordered accumulation per time series, batch replacement
  across cycles, nested collection items, whole-message pending at invalidation and removal boundaries,
  owning scalar replay, unread-payload cleanup, and failure cleanup
- queue message reading for sentinel skipping, target order, padding, block rollover, committed reservation order,
  standard retry, incompatible batch output rejection, no-op advancement, typed discard, replay failure,
  and concurrent watermark growth
- queue tick application in standard and eliding modes, independent collection items, complete-message pending,
  first-conflict stopping, no-op timestamps, invalidation, revalidation, per-key dictionary tick/removal separation,
  encoded scalar ownership during inspection and replay, consuming ownership transfer, and unread-payload cleanup
  after application failure
- feedback source and sink wiring, next-cycle replay, first ticks, validity changes, guarantee compatibility,
  separate handles, and same-graph binding
- `default_` fallback selection, timestamps, modified state, and source validity transitions
- invalidation behavior selected by a node
- timed scheduling, cancellation, ordering, coalescing, stale handles after slot reuse,
  owner-node isolation across nested graphs, and graph-stop cleanup
- timer registration allocation rollback, startup and evaluation failure cleanup,
  finalization without stop, and timers registered by shutdown callbacks
- wall-clock timer readiness independent of evaluation time, overdue coalescing,
  mixed timer progression in simulation, and timer priority over queue input
- fired-handle queries throughout an outer cycle, including nested pause/resume and
  cancellation after activation; reset at the next cycle and graph stop
- simulation time progression and termination
- realtime cycle selection at exact timer boundaries, distinct exact deadlines, queue wakeups during timer waits,
  wall-clock timer readiness and coalescing, and pending queue priority through minimum-tick chains
- realtime idle and timed waits, cancellation before startup and between complete cycles, future-start waiting,
  queue closure on normal and failed runs, retained handles, and profiling
- periodic callbacks at complete outer-cycle boundaries, steady-clock intervals independent of simulation time,
  eight-cycle polling during continuous evaluation, unconditional checks before and after waits,
  idle and future-start waits without extra cycles, and exception cleanup with and without profiling
- system and injected wall-clock access during lifecycle, nested evaluation, invalidation, and failure cleanup
- shared global evaluation context and outer graph/evaluator identity across nested lifecycle calls;
  isolation between runs and invocation-local bindings, graph inputs, and scratch frames
- profile records for completed outer cycles, nested graph instances, graph lifetime, polling visibility,
  and rollback after evaluation failure; plain evaluation without a profile
- profiler node and outer-cycle histories with independent periods and retention, steady-clock durations,
  post-run enumeration and reporting, graph-ID reuse, and final-period closure
- scheduled profiler intervals with borrowed compact graph and node views, count overflow,
  independent schedules, stopped-graph metadata, callback failure cleanup, and final delivery before shutdown
- Python profiler callbacks on the reader thread, borrowed-view expiry, retained owning reports,
  and callback exception identity with graph-error precedence
- node report containment trees, static wiring paths, runtime labels, branch aggregation,
  inclusive measurements, own and total time, and checkpoint conversion to nanoseconds
- outer and inner graph failure behavior
- cycle callbacks and deferred storage reclamation
- extension invocation-end callbacks on lifecycle, evaluation, invalidation,
  and each accepted queued message; deduplication, cancellation, re-registration
  during dispatch, pending and exception cleanup, publication order, and scratch
  lifetime
- nested instance replacement in the final cycle, stopped-instance finalization,
  and instance deletion through the owning parent's allocator
- global state shared by outer and inner graphs
- context time series startup sampling, changes, validity, and use across nested graph boundaries
- mapped TSD unions, selected key sets, per-key inner graph evaluation, scheduling, and lifecycle
- bounded map storage while every cycle replaces all keys with keys that were never used before
- scalar Dict snapshots mapped to per-key graphs: unchanged values, additions, removals, invalidation,
  revalidation, and branch re-creation
- scalar Dict mapping through reference changes, nested graphs, and switches; per-key state
  across equal snapshots and mixed scalar Dict and TSD sources
- collection fields projected from mapped bundles: late explicit keys, stable field references,
  nested removals and invalidation, and aliased fields
- inner graph input reference guarantees, generic and explicitly typed map
  functions, reference-bound collections, and mapped item replacement while
  another input keeps the inner graph alive
- mesh dependency creation, key changes, shared dependencies, cycle rejection, evaluation order, and lifecycle
- structured mesh outputs, partial bundle and list updates, field and item references,
  dependency forwarding, and branch removal and recreation
- reduction through compact and nested reducers, odd item counts, defaults, sparse updates, physical item-ID changes,
  and membership changes
- switch selection, default selection, inner graph evaluation, scheduling, lifecycle, and composition with map and mesh;
  common output inference across contained references and free/native collections, both branch orders,
  downstream value/reference representations, and incompatible type rejection
- dispatch collection output validity, partial field and item updates, invalidation and revalidation,
  and held values across concrete runtime type changes
- service request deduplication, invalidation, nested graph binding propagation, provider ordering, and client removal
- structured service replies: partial field updates, native and free field references,
  independent clients, late subscribers, and client removal and recreation
- service request sinks dispatching work to a background thread and returning queued replies during realtime execution

### Time series references

- direct reference access and sampling
- value-to-reference and reference-to-value bindings
- reference changes and value observers
- dynamic subscribers and static subscriber entries
- allocation-free first node subscription, duplicate identities, promotion to
  multiple subscribers, allocation-failure rollback, and removal to empty
- internal dynamic input declaration defaults, explicit guarantees, and guarantee
  variables resolved through public inputs
- dynamic value inputs retaining the bound runtime type, replacing subscriptions,
  and releasing subscriptions during stop and failure without enlarging ordinary inputs
- references across inner graph boundaries
- dynamic collection items and outer-cycle removal lifetime
- representation creation and reuse, and bounded provider storage while every cycle replaces per-item representations
- fixed TSL and TSB item-reference adaptation, target-only updates, sampling on
  retargeting, reference and target validity, stable value-item references, and
  nested graph cleanup
- fixed collection representations created during an update preserve changed
  reference fields and sample pre-existing nested targets
- dictionary item selection with scalar and time series keys
- fixed-list item selection with scalar and time series indices
- bundle field selection through value and reference fields, including nested graph boundaries
- free collection selection through nested references, target replacement,
  invalidation, sampling, stop, and restart
- keyed subscriptions for present, missing, removed, and restored items
- keyed membership subscriptions shared across consumers, suppression of unrelated-key
  notifications, collection invalidation and retargeting, and nested-graph cleanup

### Collection time series

- TSW count and duration declarations, normalized chrono periods, generic scalar
  and period binding, minimum validation, and count-versus-duration matching
- count-window history, timestamps, wraparound, duplicate observations, minimum
  readiness, clear/reset literals, and retained removals through the outer cycle
- duration-window timer expiry at the exact lower boundary, silent and invalid
  sources, multiple evictions, simultaneous arrival/expiry, and readiness-only ticks
- elapsed duration warmup, retained readiness across empty intervals, immediate
  readiness after an empty interval, explicit reset, and independent graph instances
- structured scalar observation ownership, borrowed views, snapshots, reference
  sampling, nested window references, and dynamic graph timer cleanup
- TSW native/wire tick recording, discard, formatting, result comparison, supported
  count-window replay/queues, and rejection of ordinary duration-history mutation
- TSW captured removed values, full delta assertions, and empty readiness deltas
- set additions and removals
- TSS and TSD root invalidation, valid-empty invalidation, repeated invalidation,
  member removals and their outer-cycle lifetime, filtered valid-item removals,
  revalidation, keyed observers, copying, and retained-tick replay
- sampled set and dictionary item-ID remapping across reference changes, including ID exchanges and ordinary deltas
- fixed-list updates
- sparse-list occupied indices, size, missing-item access, additions, updates, removals,
  same-cycle removal and restoration, valid empty values, invalidation, and revalidation
- sparse-list membership independent of child validity, occupied-item `all_valid`, nested
  output notifications, exact child runtime layouts, and full-value versus delta copying
- sparse-list selection before insertion, removal lifetime, reference retargeting, and sampling
  across different runtime layouts; fixed-list access through erased list views
- sparse-list literal application, retained ticks, formatting, result comparison, queue replay,
  and generic collection operations with noncontiguous indices
- bundle fields and inheritance
- dictionary key, item, and validity changes
- direct dictionary values projected to sparse TSL without value copies or evaluation nodes,
  physical item indices, membership independent of child validity, removal and slot reuse,
  root invalidation and revalidation, and reference switching across runtime layouts
- nested dictionary representations and shared key sets
- output mutation paths and parent notifications
- literal application through typed and erased outputs, mixed nested collections,
  selected updates, empty first ticks, scalar keys and items, skip, invalidation,
  removal and readdition, written operation order, and malformed marker placement
- provider-defined children accessed through built-in collections
- provider time series literal application through erased outputs, runtime registration precedence,
  nested publication, unsupported destinations, extension-defined sentinel instances,
  tagged sentinel arguments, and provider scalar construction inside scalar time series

### Nodes and graphs

For each reusable node and graph, test:

- output values and update selection
- invalidation and revalidation
- declared guarantees
- generic and resolved types
- supported scalar and time series types
- supported graph shapes
- reported errors

### Standard library

- checked and unchecked downcasts of covariant scalars, subtype mismatches,
  invalidation and recovery, reference retargeting and target-only changes,
  output guarantees, source binding reuse, and retained wiring annotations
- scalar List and Dict indexing with scalar and time-series keys, fixed Tuple
  indexing at wiring, negative and out-of-range indices, missing keys,
  invalidation/revalidation, reference retargeting, and output guarantees
- dictionary key and value queries, duplicate values, simultaneous replacements,
  reference retargeting, invalidation and revalidation, valid empty collections,
  owning scalar values, and incremental distinct-value membership
- first-index queries for scalar lists and fixed TSLs, absent and duplicate values,
  invalid immediate items, scalar and time series search items, free collections,
  references, and output guarantees
- UTF-8 string and symbol length, indexing, slicing, repetition, and Unicode
  case conversion, including multibyte code points, combining marks, embedded
  NUL bytes, malformed input, negative and extreme indices, output limits,
  validity transitions, references, and output guarantees
- text splitting into scalar lists and fixed TSLs, separator and split limits,
  exact fixed width, trailing empty pieces, Unicode separators, and embedded NUL;
  joining scalar lists and TSLs, all-valid and optional behavior, empty values,
  reference items, free collections, and output guarantees
- built-in and nested scalar text rendering, non-finite numbers, normalized
  durations and timestamps; positional and named formatting, argument validity,
  output guarantees, and native output-stream selection with embedded NUL
- direct and formatted tick printing, nested collection changes, removal and
  invalidation, scalar format specifications, and separate print nodes
- deferred logging, level filtering before capture, scalar format specifications,
  collection deltas, backend extension formatting, ownership after graph teardown,
  and typed payload cleanup after formatting failure
- HG logging startup configuration, stdout, stderr and file output, message and
  timestamp patterns, deferred node argument ownership, runtime level changes,
  default initialization, rejection of late or repeated initialization, and
  logging macros that skip disabled argument evaluation and evaluate enabled
  arguments once
- regular-expression search with Boolean results and fixed TSL captures, empty
  and absent captures, match loss, Unicode text, backreferences, invalid patterns,
  guarantees, references, wiring-time errors, shared compiled patterns, independent
  runtime matchers, node deduplication, and resource cleanup; replacement templates with
  numbered and named groups, whole-match references, literal escapes, unmatched
  groups, zero-length matches, and invalid templates
- validity queries at startup and on validity changes; immediate collection
  validity, empty collections, references, and free collections
- signal-driven complete-value sampling, passive value inputs, preserved
  outputs on invalidation, collection reconciliation, and repeated sampling of
  const collection items
- exact deduplication, output guarantees, unchanged guaranteed inputs without
  added nodes, reference-observed guarantees, and invalidation/revalidation
- conditional filtering, reopening after missed changes and removals,
  invalidation, revalidation, and recursive output guarantee limits
- whole-input reference selection, selected-reference retargeting, unchanged
  selections, and unselected-input updates
- `race` over single fixed and sparse lists, occupied-index ties, empty lists,
  slot reuse, continuous-validity age, reference retargeting, and whole-list
  candidates in multi-argument calls
- arithmetic across scalar and time series arguments, exact type matching,
  integer and temporal wraparound, and borrowed string construction
- `ln` and `sign`, including the logarithm domain, NaN and signed zero; fixed-width
  shifts and `divmod` across scalar and time series operands, invalidation, and
  guarantee propagation
- duration scaling and division, including ties-to-even microsecond rounding,
  i64 range limits, zero and non-finite divisors; date-time and duration fields,
  including negative component normalization, i64 timestamp extremes, and
  wiring errors for unknown fields
- scalar List concatenation, append, repetition, and removal with scalar and
  time series operands; test optional invalid inputs, guarantees, nested values,
  equal-result suppression, and reference retargeting
- `type_` publication of concrete scalar types, repeated-type deduplication, and validity transitions
- conversion between scalar time series, full target type matching including
  guarantees and collection results, reference-observed guarantees, and
  rejection of unsupported targets
- collection accumulation from value events into scalar lists, scalar sets,
  TSS, scalar dictionaries, and TSD, including equal ticks, invalidation,
  optional reset, active and passive keys, output guarantees, and incompatible output types;
  composite TSD item deltas, key-only snapshots, nested removals, references,
  free bundles, and independently accumulated items
- conversion between scalar lists and fixed TSL, scalar lists and TSS, scalar
  sets and TSS, scalar dictionaries and TSD, and named scalar Bundle/TSB
  schemas; test field-name mapping, free TSL/TSB construction, partial validity,
  item invalidation and revalidation, opt-in all-valid consumption, and absence
  of extra copying nodes
- scalar List/Set conversion, TSS-to-List snapshots, and singleton collection
  conversion, including exact item types, nested collections, duplicate removal,
  and invalidation
- combine scalar List, TSS, and scalar Bundle results from scalar and time series
  arguments; test required-input gating, omission of invalid optional inputs,
  retained values across invalidation, duplicate set members, schema field order,
  optional fields, output guarantees, and typed empty packs
- named-field `copy_with` for TSB, scalar Bundle, and compound scalars; test
  unchanged source values, live retained TSB fields, wiring-only TSB construction,
  empty identity, literals, nested fields, optional absence, derived Bundle values,
  required-input invalidation, guarantees, and invalid field replacements
- combine dictionary columns into reference-backed bundles; test inferred field
  types, union keys, absent and invalid fields, dictionary invalidation and
  revalidation, removal, reference retargeting, nested items, and propagation
  without scalar copies or combine-node evaluation on ordinary value updates
- emit FIFO order and one-item-per-tick scheduling for scalar collections,
  TSS additions, fixed TSL updates, TSD additions and modifications; test
  invalidation and removal filtering, value ownership, reference rebinding,
  nested stop cleanup, output-guarantee rejection, and public key-value schema
  inputs with distinct key and value types and nominal schema compatibility
- optional addition and multiplication, initial invalidity, invalidation,
  revalidation, startup scheduling, and distinctions from explicit defaults
- stateful count and event-counted lag, including zero-lag identity, repeated
  ticks, delayed invalidation, owned scalar snapshots, unread-history cleanup,
  guarantees, references, and nested graph instances
- scalar `merge` selection, optional and empty inputs, compatible shapes,
  collection merging, fixed TSL constraints, and guarantee propagation
- disjoint dictionary `merge` reference forwarding, nested values, same-cycle
  key transfers, invalidation, revalidation, and dictionary item ID changes
- analytical `diff`, `clip`, and `ewma`, including integer wraparound,
  deduplicated inputs and outputs, changing bounds, floating-point infinities,
  warmup, invalidation, configuration errors, guarantees, and nested graph state
- counted take, drop, and step selection, including count bounds, equal valid
  ticks, skipped cycles, invalidation without advancing or resetting the count,
  take completion, collection reconciliation after skipped changes, reference
  retargeting, guarantees, and independent nested-graph state
- duration-based take and drop, including delayed first validity, exact boundaries,
  quiet boundaries without publication, invalidation, and zero duration;
  count-based slices, including bounds, strides, and complete collection sampling
- periodic resampling through schedule and sample, including the first period,
  simultaneous input changes, invalid input, collection reconciliation, and
  nested-graph stop cleanup
- running sums, extrema, and means, including skipped cycles, repeated values,
  invalidation, reset-only and simultaneous reset/value ticks, reset invalidation,
  numeric limits, NaN comparisons, guarantees, references, and independent nested graph state
- collection sums, extrema, and means, including `opt` overload selection,
  partial validity, empty results, item removal and replacement, integer limits,
  reference rebinding, free collections, output guarantees, and equal optional
  sums across invalid-to-valid transitions
- timestamp-set minimum follows additions, removals, empty sets, and revalidation
- Boolean collection reductions, including all-valid and `opt` overloads,
  empty identities, partial validity, valid-item views, item updates and removals,
  references, free collections, output guarantees, and equal results on ordinary ticks
- scalar list, set, and dictionary numeric and Boolean reductions, including empty
  results, required and optional inputs, integer wrapping, reference rebinding, and guarantees
- scalar dictionary subtraction, including distinct value types, key selection,
  invalid operands, either optional annotation, nested values, and output guarantees
- scalar set union, intersection, difference, and symmetric difference, including
  generic item types, invalidation and revalidation, optional empty inputs,
  ordinary equal-result ticks, and deduplicated output suppression
- TSS union, intersection, difference, symmetric difference, equality, and
  emptiness, including simultaneous membership changes, empty sets, required
  input gating, `opt` treating invalid inputs as empty, reference rebinding,
  reconciliation after missed changes, output guarantees, and no-op updates
- TSS and TSD membership with scalar and time series keys, repeated equal key ticks,
  physical versus valid-item membership, immediate reference-item validity,
  retained missing keys, reference samples, and output guarantees
- TSD physical and valid-item key queries, union, intersection, difference, and
  symmetric difference; independent valid-item selection on each operand, left
  precedence, root invalidation and revalidation, reference retargeting, nested
  items, target-only updates, output guarantees, and C++ and Python wiring
- TSD rekeying, partitioning, inversion, key transposition, collapse, and expansion;
  simultaneous removals and assignments, collision behavior, empty-group retention,
  independent source and mapping changes, reference rebinding and item-ID remapping,
  target-only updates without routing-node evaluation, and C++ and Python wiring
- delayed ticks and invalidation, collection delta replay, periodic tick limits,
  throttle publication times and latest-state reconciliation, debounce silence
  periods and event/expiry coincidence, timeout expiry and event resets,
  simultaneous timers and input changes, input update timestamps and elapsed
  intervals, duration bounds, and nested-graph stop cleanup
- mapped periodic sources and resampling, independent key schedules, branch removal and recreation,
  and coincident timers and input changes
- scalar equality through built-in, compound, collection, and extension views;
  ordering and Boolean operations
- guarantee propagation, equal-result tick selection, reference bindings,
  scalar-only first-cycle evaluation and compiled node counts, and nested graph composition
- C++ and Python wiring syntax, named arguments, diagnostics, lifetime checks,
  native operator exports, and installed library use
- Boolean graph operators, required-input gating, evaluation of both C++ operand
  expressions, rejection of native truth conversion, and explicit output-presence checks

### Frame extension

- dictionary-to-frame and frame-to-dictionary conversion with scalar Bundle and
  TSB items, named and wiring-time schemas, scalar and composite keys, reordered
  payload fields, null cells, invalid items, membership changes, invalidation,
  revalidation, reference remapping, and incompatible schema diagnostics
- `pivot`: horizontal source identity and grouped row levels, independent nullable
  category hierarchies, source-weighted aggregates, sparse combinations, empty
  totals, stable identities, category pruning, reference remapping, shared
  operands, captured scalars, and bounded batch publication
- grouped scalar/live literals, structural changes without rows, native retained
  capture and expectations, exact leaf deltas, recursive formatting, malformed
  payloads, invalidation, and revalidation
- Python Frame scalar constants and list histories, plus Frame snapshots nested
  in standalone scalar lists

- multi-table matching, missing and null matching components, maximal inner/outer contributor tuples,
  input-order independence, anchored probes and fallback restoration, cached scalar ownership,
  and bounded search allocation
- private multi-table runtime through normal node inputs, heterogeneous wiring-time schemas, valid empty loading,
  all-input invalidation and revalidation, simultaneous matching changes, sparse matching-component fallback,
  deferred cache-position reuse, actual reference remapping, independently stale column bitmaps, and batch boundaries
- private multi-table preserved domains, exact ordered key eligibility, source-column borrowing and computed-column
  copying, exact modified columns, inner membership loss and reentry, valid empty and borrowed-only results,
  invalidation and revalidation, stale and ignored changes, source-domain rebinds and simultaneous row-ID remappings,
  and publication across the 256-row batch boundary
- private multi-table owned results, direct and intrusive reverse associations, same-key contributor replacement,
  mixed structural and payload changes, stale source change bitmaps, aliases, string keys, fallback transitions,
  duplicate keys within and across 256-row batches, exact cell selections, and retained allocation cleanup
- owned and computed frame batch writes, sparse column selections, repeated destinations, key immutability,
  validation before mutation, completed writes on allocation failure, and batched row removal
- incremental frame joins, all join modes, declared and wiring-time schemas, duplicate fanout, nullable matching
  and payloads, exact column changes, stable result row IDs, input remappings, invalidation, and reference retargeting
- grouped numeric sums through method and operator calls, declared and wiring-time
  schemas, inferred result keys, null and composite grouping cells, captured scalar
  time series, filtered membership, source invalidation, stable group row IDs,
  recycled source row IDs, integer wraparound, floating-point special values, and
  wiring-time failures
- typed aggregation registration with generated adapters, independent operand
  updates, cached contribution moves, nullable string result ownership across
  groups and ticks, and expression evaluation without computed operand nodes
- grouped and standalone row counts, non-null counts, numeric means and extrema;
  all supported count cell types, all-null results, recovery from null results,
  duplicate extrema, updates and removals of heap entries, group moves, row-ID
  remapping, integer mean conversion, and NaN/infinity recovery
- shared aggregation operands evaluated once, independent aggregate states, exact batch publication,
  and native/wire frame tick replay with independent sender and receiver row IDs

### Python integration

- integer-valued Enum and IntEnum native conversion, aliases, class identity,
  native enum export, scalar and collection round trips, invalid-value diagnostics,
  and Python-object fallback for other enum classes
- native wiring-point method registration, overlapping receiver constraints,
  conflicting operators, normal argument forwarding, graph-return discovery,
  existing-attribute precedence, missing attributes, and saved-callable lifetime
- `copy_with` operator and method dispatch, extension overloads, named-field
  forwarding, and dataclass replacement with inherited fields and frozen values
- native schema export preserving declaration identity for TSB annotations and
  scalar Bundle conversion, including time-series-only schemas
- Python `@schema` recursion through scalar fields and scalar collections:
  module and explicit local forward references, optional self and mutual edges,
  tuple and dictionary values, argument-preserving generic self and mutual
  cycles, rejection of changing-argument recursion, mixed required/optional cycles,
  rejection of required cycles, failed-resolution retry with
  a retained exception traceback, base-before-dependency reservation,
  inherited optional constructor defaults, TSB fields and dataclass TSB
  annotations, TSB lifting, and native/Python conversion
- Python-owned dataclass identity, inherited and slotted fields, TSB lifting,
  lazy native schema backing, descriptor-safe field discovery, optional field
  metadata, forwarding unsupported field annotations, constructor signature
  binding, InitVars, defaults and factories, invalid-input gating, ordinary-field conversion,
  selected Field annotations across multiple inheritance and diamonds, per-base generic substitutions
  including reused TypeVars, and inherited generic constructor parameter binding that preserves custom
  constructor annotations and descriptor-backed InitVars;
  generic scalar and TSB inference, nested annotation substitution, shared and
  independent variables, parameter constraints, and incompatible aliases
- bidirectional string, schema, and shared collection conversion caching: Python
  identity reuse, native reverse reuse, representation compatibility, derived and
  nested schemas, weak observation and copy on write, final-release cleanup with
  and without the GIL, conversion failure, normalized collection snapshots, and
  frozen dataclass reconstruction
- identifier-indexed Python symbol conversion: canonical identity, null and empty
  text, native-first construction, table growth, stored-identifier validation,
  plain string conversion, and native schema field access
- Python generic schemas using type parameters and `typing.Generic`, cached
  specialization classes, native scalar and TSB resolution, request/reply
  services, class preservation after inferred specialization, constrained schema
  variables, and whole-time-series variables bounded by a bundle category
- PEP 695 scalar, time-series, nested and parameterized aliases, transitive
  substitution in schemas and signatures, and rejection of unresolved generic aliases
- `Mapping`, `MutableMapping` and `frozendict` annotations resolving to native
  dictionaries, with native type identity and declared key/value checking
- generic TSW count and duration period variables, minimum-period inference,
  repeated-variable consistency, output propagation, and count/duration mismatch
- homogeneous scalar tuple annotations, nested and generic items, immutable
  Python materialization, expected-type sequence conversion and ownership,
  and rejection of mutable sequence annotations
- Python collection arguments resolved from node, graph, and operator declarations:
  generic and nested List, Tuple, Set, and Dict types, empty values resolved by
  specialization or sibling arguments, graph forwarding and reuse, declared item
  compatibility, overload specificity and ambiguity, collection-kind checks,
  structural source types, cache reuse for equal source types, and fresh types
  after collection mutation
- bounded Python sequence inference at 16 items, one homogeneous source item
  type independent of long-sequence length, full fixed-Tuple validation,
  conversion failures beyond the sample, and cache exclusion when uninspected
  items can affect resolution
- scalar-inference registration by source runtime and destination descriptor
  class, extension-owned destinations, nested extension conversions, and use of
  the same operation record for inference and conversion; type-only inference
  and cache exclusion for value-dependent inference and failed conversions
- scalar frozenset annotations, nested and generic items, immutable results,
  expected-type set conversion and snapshot ownership, invalid item diagnostics,
  and conversion between scalar sets and TSS without changing TSS deltas
- timezone-naive UTC datetime conversion through scalar, time-series, nested
  scalar, clock, scheduling, and run-limit paths, including microsecond and
  pre-epoch values and independence from the machine's timezone
- conversion between scalar tuple lists and TSL/TSS, scalar dictionaries and
  TSD, named scalar Bundle/TSB schemas, partially valid free combine results,
  and collect reset and emit behavior for supported collection types;
  native key-value schema annotations on dictionary emit consumers
- fixed-length scalar tuple annotations, empty and single-item tuples, nested
  and generic items, positional conversion, arity errors, and immutable results
- scalar conversion by exact descriptor class across schemas and runtime layouts,
  generic expected types, cached handlers, nested conversion, ownership, and callback lifetime forwarding;
- declaration metadata lifetime after definition destruction and callback ownership
- interpreter shutdown after schema, Python-object, and native extension use,
  repeated registry cleanup, and absence of nanobind shutdown leak diagnostics
- scalar-or-time-series node input resolution and concrete binding
- Python node decorator activity and validity selection, passive sampling,
  empty and omitted policy defaults, lifecycle callback registration,
  optional and all-valid gating, and invalid declarations
- generator wiring reuse for equal calls, independent sources for distinct scalar
  arguments, shared iterator scheduling, and cleanup once per runtime generator
- state-node wiring reuse, explicit decorator opt-out, policy preservation through
  lifecycle registration, and independent outputless callbacks
- wiring failures preserving Python exception identity, type, traceback, and context notes
- node exception capture, diagnostic scalar conversion and ownership, later successful
  evaluation, output invalidation, argument forwarding, and uncaptured lifecycle failures
- graph exception capture, default invalidation and explicit preservation, keep-running recovery,
  sinks, forwarded-reference rejection, argument forwarding, and uncaptured startup failures
- runner engine selection, default and explicit start times, initial inputs and sparse output capture,
  profiling, explicit cancellation, stop-state lifetime, and GIL release while waiting
- Python signal processing during idle realtime waits, future-start waits, and native evaluation;
  Ctrl+C cleanup, retained-writer closure, and custom signal-handler behavior
- callback-scoped wall-clock scheduling, timer firing, and cancellation
- queue-node scalar wiring, start and stop callbacks, injected handles, and output validation
- queue delta conversion, standard and eliding modes, batch element conversion, and collection removals
- copied Python writers, concurrent submission, realtime wakeups, and closed-handle rejection before conversion
- queue payload ownership, conversion failures, startup failures, and unread-message cleanup
- Python service implementation decorators, catalogue inference, shared graph
  instances, installation defaults and scalar filters, specialization, and callable lifetime
- Python service declaration specialization in declared type parameter order,
  output-only and nested schema types, native type constraints, scalar conversion,
  instance sharing and isolation, catalogue claims, and split client and implementation methods
- Python multiservice implementation graphs with reference, subscription, and
  request/reply ports, outputless services, scalar filters, error cases, and
  catalogue, registration, service, and graph wrapper lifetime
- Python runtime dispatch on Python classes and derived schemas, explicit
  implementation lists, node and graph branches, fallback, type transitions,
  scalar arguments, sinks, and invalid declarations
- Python reduction through concrete and generic graph definitions and unannotated
  callables, captured values, sparse TSD updates,
  invalid roots and items, omitted and explicit defaults, collection and reference
  items, guarantee weakening, invalid reducer signatures, and wiring exception identity
- Python feedback through inferred connections and explicit handles, bounded loops,
  first-tick timing, sparse updates, invalidation and revalidation, collection deltas,
  independent handles and runs, guarantee compatibility, reference sampling, and
  duplicate, cross-graph, and expired-handle rejection

### Remote request/reply services

- handler construction rejects later publication through any shared registry handle;
  failed construction with an empty registry leaves publication open
- binding identity includes resolved types and scalar arguments, including named scalar binding
- reply-driven calls to the same remote service instance and routing multiple bindings over one connection
- generic request/reply round trips, declared request guarantees, repeated client IDs on separate connections,
  and connection withdrawal
- discovery identity matches remote bindings and distinguishes resolved types, scalar arguments, and public names
- discovery follows address updates, missing keys, item invalidation, removal, revalidation, and client identity changes
- discovery replies select remote destinations and follow directory changes through normal connection policies
- remotely hosted discovery and discovered services share a connection manager without a dependency cycle
- publisher registrations acknowledge receipt and populate discovery without an application-managed directory
- duplicate publishers preserve the first active address, update it without changing priority, and fail over on removal or invalidation
- registration arrival order is independent of client ID allocation; revalidation starts a new validity period
- publisher stop or disconnect removes only its registrations; reconnect and directory restart resubmit active registrations and lookup identities

### Adaptors extension

- Stream field order, reserved names, nested payloads, generic resolution, and shared native/Python schema identity
- status severity, invalid inputs, duplicate messages, registered message patterns, and origin combination
- TSD and TSL reductions over current valid items, empty collections, invalidation, removal, and reinsertion
- Python object payload identity, interpreter shutdown, and installed C++ and Python use

### Browser extension

- adaptor discovery after service expansion, multiple instances, typed configuration, and duplicate port rejection
- queue attachment, startup sampling, ordered cycle outputs, invalidation, and nested collection removals
- bounded evaluation, timer deadlines, pending queue work, failed-cycle discard, and terminal admission closure
- built-in and provider conversions, hierarchical scalar types, missing hooks, and malformed input
- direct and worker queue-to-sink round trips for `TS`, fixed `TSL`, `TSB`, `TSS`, `TSD`, and provider time series
- successive-cycle partial updates, omitted unchanged items, removals, empty collections, invalidation, and revalidation
- bulk allocation reuse, sealing ownership transfer, released-value rejection, rollback, and retained capacity
- readers and sealed values surviving host disposal, evaluation cancellation, and transport startup cleanup
- worker execution, input and output pressure, network cancellation, and wasm32 browser execution
- frame bridge scalar snapshots and incremental changes through direct and worker APIs,
  nullable cells, omitted updates, symbol identity, row removals and remappings,
  retained typed-array lifetime, malformed input, and unsupported grouped schemas
- native queue wake callbacks, callback removal before stop and disposal, terminal stop before start, startup failure,
  and independent runtime state for concurrent hosts using one compiled graph

### Browser remote transport

- wire-compatible remote service calls against a native WebSocket server through direct and worker hosts
- shared connections, independent receive and send dependencies, and reply-driven requests
- reconnect, initial-message replay, ordered repeated messages, final-message delivery before disconnect,
  client removal, and address removal
- large binary messages copied directly into the buffer retained by the graph queue
- message and send-buffer limits, malformed messages, and browser-compatible close codes
- stop and disposal with pending input, detached socket callbacks, and independent sockets for repeated graph runs

### HTTP extension

- client service registration, concurrent clients, repeated requests, and completion delivery
- client transport failures as status 599, URL validation, response limits, and request deadlines
- client cancellation, stale replies after reactivation, pending-work cleanup, and repeated graph runs
- hierarchical client authentication values, derived-type preservation through queues, and Python schema conversion
- native HTTP authentication, WebSocket handshake credentials, conflicting headers, and unsupported auth types
- distributed auth registration, per-origin graph sharing, ambient inputs, and credential graphs that call HTTP
- origin normalization, exact precedence, regex ambiguity, scope isolation, and anonymous unmatched origins
- auth waiting deadlines, multiple pending request ticks, client removal, and credential renewal without replay
- WebSocket replacement, buffered messages, and close while waiting for credentials
- scalar and dictionary handlers, ambient inputs and extra outputs, exact-path routing, and bound-port publication
- route isolation, empty servers, duplicate routes, and route removal followed by re-registration
- binary bodies, ordered duplicate headers and query parameters, and peer metadata
- keep-alive, response framing, HEAD, and status codes that omit bodies
- native static files and binary WebSockets on the same plain and TLS listener,
  MIME types, exact large-file bytes, empty files, and HTTP connection reuse
- graph-managed static directories, browser asset MIME types, graph-route precedence,
  coexistence with WebSocket routes, and missing-directory rejection
- static prefix precedence, decoded UTF-8 paths, traversal and symlink containment,
  method rejection, registration lifetime, and missing files
- mapped response lifetime across file replacement, disconnect and server stop
- native HTTP prefix routing, owning request data, response validation, worker isolation,
  queue count and byte limits, disconnected completions and shutdown
- request removal after completion or disconnection, late replies, and stop with pending requests
- independent transport state for repeated runs of one compiled graph
- Python native schema conversion and request/reply wiring
- WebSocket server and client schema wiring, binary message exchange, subprotocol negotiation, and reconnect
- WebSocket rejected handshakes, pending-handshake cancellation, URL validation, and transport failures
- protocol graph composition, symbol-valued roundtrips between graphs, and reply-driven clients sharing one connection

Windows TLS tests scope fixture trust to client options through `ca_file`.
They must not add fixture certificates to Windows certificate stores.

### Installed SDK

`tools/test_installed_sdk.py` without arguments builds and runs consumers against
the installed Python wheel. To verify a CMake install that includes the web
extension, pass its prefix and `--web`:

```sh
python tools/test_installed_sdk.py --prefix /path/to/install --web
```

This also checks that `hg_web` and `hgraph` import from that prefix. Run the web
Python tests from outside the source and build directories with only the install
prefix on `PYTHONPATH`.

### Performance and portability

The [benchmark catalog](benchmarks.md) lists maintained harnesses. The
[user benchmark guide](../user/benchmarks.md) describes common workloads.

- public and runtime object sizes
- graph and global-state allocation accounting
- compiled and runtime storage size
- scheduling, evaluation, reference, and collection benchmarks
- supported compiler builds and sanitizer runs

Build the `benchmark` preset and run `build/benchmark/benchmarks/hg_container_benchmark`
to compare the custom hash dictionary with the standard library implementation.
The [high-count map benchmark](../../benchmarks/high_count_map.md) defines the
portable map workload and the format for commit-keyed comparison results.
The [evaluation context benchmark](../../benchmarks/evaluation_context.md) measures
child-context construction and flat and nested evaluation that reads evaluation time.
