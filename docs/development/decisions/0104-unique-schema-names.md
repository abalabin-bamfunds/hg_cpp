# Unique schema names

Status: accepted

## Decision

Keep qualified declaration names separate from display names and process-local
schema identity. Derive C++ names from the concrete schema declaration and
normalise known scalar template arguments through their semantic names. Python
uses module and qualified class names; native exports retain native names.
Declarations can override the derived name.

Use the qualified declaration name directly. A resolved generic schema retains
its declared parameters and concrete bindings, for example
`market/Quote[VALUE=i64]`. Include these bindings in descriptor canonicalisation.
This is required to distinguish instantiations whose fields become equal after
guarantee and reference transformations. Fields and recursive references are not
part of the name.

## Consequences

The name API does not define a wire format or change scalar storage or graph
state.
The [type system](../design/type-system.md#unique-schema-names) defines the
current naming contract.
