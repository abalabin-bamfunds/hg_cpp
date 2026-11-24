# Descriptor-class operation dispatch

Status: accepted

## Context

One extension descriptor class can describe many schemas or runtime layouts.
Registering the same behavior during every descriptor's construction duplicates
registration work and requires callbacks to capture descriptor-specific state.
Separate family registries also give optional operations different selection rules.

## Decision

Scalar and time-series optional operations share `TypeDispatch`. Extensions
register one operations record per exact dynamic C++ descriptor class. Callbacks
receive the semantic or runtime descriptor needed for the action.

Selection checks the runtime instance, runtime class, semantic instance, then
semantic class. Each action skips records that do not provide it. Semantic-only
operations check the semantic instance and class. A serializer can supply its
declared semantic type explicitly.

A projection and its write handler describe one encoding and must come from the
same record. Other actions select independently. Mutation handlers remain
registered for runtime classes that support the mutation.

## Consequences

Extensions register behavior once, separately from type construction. Schemas
and alternate layouts reuse it without per-descriptor callback captures.
Existing exact-instance registrations remain available. Python scalar
conversions use the same registry implementation while retaining per-object
registration ownership.

See [optional operations](../design/scalar-api.md#optional-operations) and
[provider queue operations](../design/time-series-providers.md#queue-messages).
