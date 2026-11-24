# Python application compatibility follow-up

Dataclass schemas, construction, generic schemas, reflection, TSB `copy_with`,
and type-valued arguments are implemented in the compatibility lane. Native
C++ matching and inference serve both C++ and Python callers. Application
compatibility is being validated against the selected local `hg_oap` tests.

The [Python design](../design/python.md),
[type system](../design/type-system.md#types-passed-as-scalars), and
[migration guide](../../user/how-to/migrate-from-hgraph.md) define the selected
contracts. Public contract tests live in `bindings/python/tests/`:

- `test_dataclass_schema_contract.py` and `test_dataclass_construction_contract.py`.
- `test_schema_generic_contract.py` and `test_type_argument_contract.py`.
- `test_reflection_contract.py` and `test_bundle_copy_with_contract.py`.
- `test_optional_scalar_contract.py` and `test_context_inputs.py`.

## Application validation

Use the selected local `hg_oap` checkout, including its pricing edits. Migrate
tests in isolation, preserve their assertions, and classify failures before
changing engine behavior. Synthetic contract tests alone do not establish
application compatibility.

Verify dataclass discovery and construction against actual ExprClass models:

- Inherited descriptors and descriptor overrides.
- Multiple inheritance and Python field selection.
- Metadata that hides application fields.
- Defaults, computed fields, and constructor-only InitVars in graph composition.

Keep generated inventories and logs under ignored build directories. Preserve
newly discovered behavior as focused regression tests and add verified migration
steps to the migration guide.

Check Python schema-registration ownership at interpreter shutdown. Reflected
dataclass round-trips currently emit nanobind leak diagnostics even without
type-valued arguments.

Check catalogue ownership at interpreter shutdown. Module-global catalogues and
implementation graphs emit nanobind leak diagnostics with both specialized and
unspecialized services, including explicit registration without `@service_impl`.
The equivalent specialized graph with a function-local catalogue exits cleanly.

Python scalar defaults, including `AUTO_RESOLVE`, are registered in native node
and graph signatures. An optional scalar default of `None` contributes no type
mapping; its type must resolve from other arguments or specialization. Defaults
for explicit time-series parameters remain handled by the Python call binder
and require explicit arguments through native higher-order calls.

## Implemented contracts

The maintained contracts cover:

- [Python object scalars](../../user/reference/scalars.md#python-object-scalars),
  including invariant generic arguments and aliases such as
  `Expression[[Instrument], str]`.
- [Type-valued streams](../../user/reference/types.md#type-valued-scalars),
  including `FutureContractSeries.future_type: type[Instrument]`.
- [Explicit absence in construction](../design/python.md#construction) and
  [optional field projection](../../user/reference/scalars.md#python-dataclasses).
- [Named contexts](../../user/reference/graph-code.md#context-inputs), including
  optional scalar contexts and evaluation-scoped context-manager activation.
- [Positional specialization migration](../../user/how-to/migrate-from-hgraph.md#generic-definitions-and-type-arguments).

Native and Python tests cover these contracts. Migrated unit-conversion tests
cover optional named contexts and evaluation cleanup. Partial and named
specialization remain deferred until a concrete use requires a separate contract.
