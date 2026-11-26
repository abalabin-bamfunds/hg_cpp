# Positional-only wiring parameters

Status: accepted

## Decision

Store positional-only binding on declaration parameters. Operator prototypes
apply it to the corresponding overload parameter, including when the overload
uses another name. Matching named arguments remain available for named variadic
capture. See [graph wiring](../design/graph-wiring.md#positional-only-parameters)
for the binding rules.

## Context

`copy_with(source, value=replacement)` must distinguish the source argument from
a replacement field named `value`. Overloads can name their source parameter
differently, so reserving either name would restrict supported field names.
Normal argument binding must make both names available to replacement capture.
This rule requires no property in resolved signatures or runtime inputs.
