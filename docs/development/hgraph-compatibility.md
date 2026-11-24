# hgraph compatibility

Use HG's documented contracts when adapting hgraph graphs. Similar operator
names do not establish identical typing, timing, or collection semantics.
The [library contract](design/library.md) defines HG behavior; regression tests
provide executable examples.

## Comparison sources

The upstream comparison uses hgraph 0.5.42 at
`c34dba1db8a1c873ee303796db4c8fc48c8cc5be` and the 0.8 development snapshot at
`d36be500ec8b6fda77ff077566f891ffcf5c84a8`. Upstream paths below refer to those
snapshots. Their test APIs and implementation details differ from HG's.

## Contract differences

| Area | HG contract |
| --- | --- |
| Numeric operands | Overload resolution uses exact operand types. It does not implicitly promote an integer operand to double. |
| Extrema | `mins` and `maxs` retain running extrema; `min_` and `max_` support unary, pairwise, variadic, and collection forms. See the [extrema contract](../user/reference/library-collections.md) for validity and fallback behavior. |
| Dictionary values | TSD `values_` returns a scalar List by default; the distinct-value TSS form requires an explicit result type. Key membership and valid-item membership are distinct. |
| Conversion | `convert` requires an explicit output time-series type. Supported shapes and guarantees are defined by the library contract. |
| Higher-order graphs | `map` supports scalar dictionaries and TSD. Dynamic higher-order reduction consumes TSD. Fixed-list operator reductions and scalar collection folds are separate interfaces. |
| Reduction | A singleton is forwarded directly. The default applies to a valid TSD without valid items; an invalid TSD remains invalid. The reduction operation must be associative and commutative. |
| Duration selection | The first valid input event establishes the origin. `drop` forwards on an input event at or after the deadline. Timer-only held-value publication is a different contract. |
| Service feedback | A service implementation that calls another service can require explicit request feedback. Installation arguments pass root values explicitly; registration does not implicitly capture a lexical context. |

See [reduction](design/reduce.md), [mapping](design/map.md),
[services](design/services.md), and
[duration selection](../user/reference/library-selection.md#take-drop-step).

## Findings to resolve

Keep these findings until their contracts and reproductions have been checked
against the current code. A recorded mismatch does not authorize changing the
documented behavior.

| Finding | Evidence and next check |
| --- | --- |
| Initially empty mapped output | [Nested explicit-key map regression](../../tests/library/deep_nested_map_removal_patterns_test.cpp): removing the final key while selecting a new branch can leave the new map invalid, so a downstream reduction cannot publish its default. Define initially empty output validity in the map contract and verify the complete trace. |
| Mixed base and derived merge declarations | [Python dictionary merge tests](../../bindings/python/tests/test_polymorphic_dictionary_merge.py) retain an expected failure for variadic common-type construction. Compatible concrete values alone do not resolve incompatible declared alternatives. |
| Callable node state | [Callable signature support](../../include/hg/node/details/callable_signature.hpp) excludes state parameters from plain callable declarations. Aggregate node definitions support `State<T>`; reconcile the callable interface with the [node contract](design/node-api.md#private-state). |
| Python collection constants | Raw tuple arguments do not infer homogeneous List types through generic operator captures. Forwarding an annotated scalar collection also loses its native type information. Preserve collection type information through Python wiring before extending constant handling; [combine tests](../../bindings/python/tests/test_library_combine.py) cover explicitly typed time-series inputs. |
| Predicate inference after switch | [Predicate filtering tests](../../tests/library/predicate_filter_patterns_test.cpp) use an explicitly typed predicate where a generic lambda cannot infer a type after an erased switch result. Check callable inference separately from runtime filtering. |
| Recursive service replies | [Service composition tests](../../tests/library/service_composition_test.cpp) retain a recursive reproduction with request feedback only. Adapt reply feedback and the resulting output delay before classifying the cycle as a runtime defect. |

## Further comparison work

The earlier source surveys identified the following candidates. Recheck current
HG support before implementing an overload or declaring a capability absent.

- Review equality and conversion for scalar collections, compound values,
  extension types, and mixed scalar/time-series arguments.
- Compare temporal rounding, fields, formatting, timezone types, and
  wall-clock observation against the documented HG temporal interfaces.
- Compare durable record/replay, checkpoint recovery, distributed execution,
  inspection tools, and external adapters as separate workflows. Tick
  serialization and concurrent queues do not establish those capabilities.

Functions supplied during wiring are covered by `node(fn)(x, y)` and its normal
[plain parameter](design/node-api.md#plain-c-parameters) promotion and output
rules. Separate `apply` and `call` operators are not required for these functions.
Runtime callable values, including functions carried by time series, remain
deferred until a concrete use case requires them.

Resettable `count`, collection event-count lag, TSS subset membership, scalar
extrema, and empty-result defaults are implemented and covered by native and
Python library tests. Collection event-count lag advances on root ticks.

Additional regression selection should cover:

| Source requirement | Existing HG evidence and remaining check |
| --- | --- |
| Reference metadata across concrete, generic, REF, and signal declarations | [Reference runtime tests](../../tests/evaluation/time_series/time_series_reference_test.cpp) and [consumer tests](../../tests/library/reference_consumer_test.cpp); compare the declaration combinations in upstream `python/tests/test_ref_signal_views.py`. |
| Stateful field identity after dispatch reselection | [Dispatch composition tests](../../tests/evaluation/dispatch_composition_patterns_test.cpp); compare unchanged-field reselection with a genuine source change from `python/tests/test_switch_reference_identity.py`. |
| Reduction cardinality with a non-identity default | Compare three live items and complete removal after four items from `python/tests/test_reduce_zero_semantics.py`; keep the singleton contract above. |
| Initially invalid dictionary children | Compare insertion before value assignment, evaluation gating, invalidation, removal, and recreation from `python/tests/test_all_valid_parity.py`. |
| Frame, Arrow, and Web graphs | Use the current extension tests in `extensions/frame/tests/`, `extensions/web/tests/`, and `extensions/web/tests_python/`. Match operations and supported types before comparing graph outputs. |

Keep implemented regression cases in the normal test suites. Update this page
when a finding is resolved or a comparison requirement changes; generated
upstream inventories and dated test-run output belong in build or CI artifacts.
