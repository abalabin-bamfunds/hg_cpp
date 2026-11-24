# Python scalar conversion cache

Status: accepted

## Decision

String and schema conversions use one bidirectional identity cache in the
Python binding. A cache entry retains its Python object and holds a non-owning
native storage identity. Reverse lookup includes the actual native runtime type because one Python
object can convert to different scalar representations.

Shared storage lifetime provides non-resurrecting retention and final-release
notification. Final release removes cache mappings before native deallocation.
This is required to release cached Python objects without keeping native
storage alive. Python reference destruction uses the existing deferred-release
mechanism when the GIL is absent.

The first Python-to-native conversion validates and constructs native fields.
Later compatible conversions reuse storage. Python scalar immutability is an
author contract; conversion does not recursively verify it. The cache can
return the original schema instance, so Python access preserves its field
objects while native access reads the converted fields.

The shared lifetime mechanism contains no Python state. The
[collection cache extension](0115-python-collection-conversion-cache.md) applies
this contract to shared scalar collections with weak observation and copy on
write. See the
[scalar API](../design/scalar-api.md#shared-scalar-storage-lifetime) and
[Python integration](../design/python.md).

## Context

Python nodes repeatedly reconstruct schema instances from native bundles and
convert unchanged instances back to native fields. The string conversion cache
already needs the same identity, retention, and cleanup operations. Sharing
these operations avoids separate lifetime rules for each scalar representation.
