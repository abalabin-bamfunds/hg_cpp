# Interned signature bindings

Remote service bindings use one interned signature string. The string includes
the public name, resolved parameter and output types, and normalized scalar
arguments. This retains the identity defined by
[remote request/reply services](0130-remote-request-reply-services.md) without a
separate wire schema for signature metadata.

Type name accessors return cached views into interned strings. Types define
their names through append hooks and compose cached child names. Late schema
name binding clears registered qualified-name caches so enclosing types use
the assigned name. Binding precedes concurrent reads.

Scalar formatting sorts rendered set items and dictionary entries. This is
required to give equal collections the same binding text across graphs.

See [type names](../design/type-system.md#type-model) and
[remote services](../design/services.md#remote-requestreply-services).
