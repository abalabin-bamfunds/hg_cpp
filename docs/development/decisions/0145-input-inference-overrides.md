# Input inference overrides

Status: accepted

## Decision

Provide `infer` callbacks that replace automatically inferred variable mappings
before final argument normalization and matching. Keep `resolve` as an on-demand
fallback for missing mappings. Explicit caller mappings remain constraints.
See [custom inference](../design/operators.md#custom-inference) for the contract.

## Context

`copy_with` derives replacement field types from its source schema. Those types
must guide contextual conversion of supplied values, including Python collection
arguments. Default variadic capture instead infers a schema from those values,
so a fallback resolver never receives a request for the already mapped variable.

Separating inference overrides from fallback resolution preserves existing
resolver behavior. Keeping conversion and final matching in normal wiring gives
node and graph calls the same compatibility checks. Graph wrappers retain the
construction of immutable scalar configuration after overload selection.

Operators with an inference callback bypass the resolution cache. Their prepared
calls can read scalar arguments outside the cache's tracked argument view.
