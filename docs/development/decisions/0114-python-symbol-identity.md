# Python symbol identity

Status: accepted

## Decision

Store an immutable native symbol identifier on each Python `Symbol`. The Python
binding owns an identifier-indexed table containing native symbols and their
canonical Python objects, with a separate entry for the null symbol.
Construction and conversion use this table under the GIL.

This supersedes the text-keyed cache in
[Python symbol values](0046-python-symbol-values.md). The value semantics remain
unchanged. See [Python integration](../design/python.md) for conversion behavior.

## Context

Native symbol identifiers are stable for the process lifetime. Reusing them
avoids text conversion, text hashing, and native interning during repeated
conversion of a Python `Symbol`. Plain strings still require native interning.
Symbols require no shared-storage retention or final-release notification, so
their identity table remains separate from the string and schema conversion cache.
