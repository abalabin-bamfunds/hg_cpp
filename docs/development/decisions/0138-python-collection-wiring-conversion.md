# Python collection arguments in wiring

Status: accepted

## Decision

Fixed wiring arguments resolve Python collection values against the receiving
collection declaration. Inference gathers item, key, and value types before
constructing native scalar storage. Empty collections can use mappings supplied
by other arguments or explicit specialization.

The bindings record structural source types when constructing collection
arguments and retain the Python values until destination conversion. Operator
cache keys use these source types. Type-only inference permits cache reuse;
value-dependent inference and failed candidate conversions prevent it.

The Python bindings register these operations by the exact runtime instance of
an unmapped built-in collection class and the destination scalar descriptor class.
Extension modules register additional destination classes through the same API.
Native argument normalization applies these operations before ordinary signature
matching and constant lifting.

## Context

A Python tuple can supply a homogeneous List or a fixed Tuple. Its class alone
does not describe its elements or determine that choice. Recording its structure
once provides element types without choosing the destination representation.
Resolving it at the shared argument-normalization boundary gives nodes, graphs,
and operator overloads the same receiving-declaration
rules while preserving ordinary Python-object and extension mappings. Selecting
by both source and destination lets an extension define its own interpretation
of an existing source representation without changing the source's integration
module.

See [Python scalar collections](../design/python.md#python-nodes) and
[scalar inference](../design/scalar-api.md#scalar-inference).
