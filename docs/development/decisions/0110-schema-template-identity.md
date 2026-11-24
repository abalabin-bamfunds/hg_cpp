# C++ schema template identity

Status: accepted

## Context

A generic service signature must match concrete instantiations of its schema
template. Resolving its schema must produce the same canonical descriptor and
qualified name as declaring the concrete schema directly. Template arguments
remain part of identity even when the schema fields do not use them.

## Decision

Recognize C++ schema templates with a leading field-template parameter followed
by one or more supported scalar type parameters. Represent their identity as
the primary template and ordered semantic argument types. Resolve those types
through the ordinary type map. Scalar and time series projections share this
identity; aliases preserve it.

Require matching template arguments and ordered fields during generic matching.
Format qualified names from the primary template and its semantic arguments.
Keep the existing concrete-instantiation identity for other schema declarations.

## Consequences

A public nested schema alias can refer to `RequestSchema<Field, PAYLOAD>` without
requiring an explicit family marker. `RequestSchema<bytes>` and
`RequestSchema<buffer>` remain distinct. The descriptor has no separate family
identity or duplicate argument metadata.

See [schemas](../design/type-system.md#schemas) for the current contract.
