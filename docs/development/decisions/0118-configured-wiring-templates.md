# Configured wiring templates

Status: accepted

## Decision

Explicit type arguments and replacement call signatures configure the original
concrete wiring-template type. The template retains a shared `WiringDefinition`
and an immutable configuration. The definition owns the declaration signature,
implementation behavior, and declaration identity. The configuration owns the
effective signature and explicit type bindings. See the
[wiring contract](../design/graph-wiring.md#wiring-template-call).

Operator copies share registered overloads. Service registration compares
declaration identity and resolves type bindings separately. Wiring retains the
definitions and configurations needed by deferred construction.

## Context

Higher-order wiring and service registration accept ordinary wiring templates.
Configuring a template must preserve that interface and its concrete C++ type.
Shared declaration ownership keeps move-only callbacks alive and makes later
overload registrations visible to existing configured copies. Separating
declaration identity from effective signatures lets generic services share one
declaration while selecting different resolved implementation instances.
