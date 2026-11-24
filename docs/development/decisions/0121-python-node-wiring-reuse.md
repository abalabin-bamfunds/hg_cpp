# Python node wiring reuse

Status: accepted

## Decision

Python node definitions follow the common [node-call reuse](../design/graph-wiring.md#node-call)
policy, including generators and nodes with injected state. Node decorators expose
`deduplicate=False` to request independent wired nodes for equal calls.

## Context

State belongs to a runtime node. Reusing that node also shares its state and
scheduled evaluation, as it does for C++ nodes. Internal state does not require
independent instances. A definition whose side effects require independent
instances selects that policy explicitly.
