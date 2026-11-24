# Python generic schema classes

Status: accepted

## Context

Python scalar conversion associates a Python class with one concrete native
scalar type. Generic schema resolution must retain that association when graph
wiring infers the concrete type arguments.

## Decision

Return cached concrete classes when a Python generic schema is specialized.
Represent its native declaration identity as a runtime schema identity and
ordered type arguments. Use native schema matching and resolution for explicit
specialization and graph inference. Materialize the same cached class when
conversion first encounters an inferred concrete schema.

## Consequences

Converted values retain their concrete schema class. Type arguments remain
part of identity even when no field uses them. Scalar and time series
projections share the declaration identity.

See [Python schemas](../design/python.md#time-series-types) for the API.
