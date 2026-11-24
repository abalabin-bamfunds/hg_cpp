# Python scalar collection conversion cache

Status: accepted

## Decision

Shared List, Set, Dict, and fixed Tuple storage participates in the existing
[scalar conversion cache](0113-python-scalar-conversion-cache.md). Its
final-release hook registers a native weak observation. Storage can mutate in
place only with one strong reference and no weak observation. Otherwise, mutation
constructs replacement storage through the existing copy-on-write operations.

The cache retains the Python object without retaining native storage. Final
strong release removes the cache entry before native deallocation. The lifetime
record reuses its installed hook as the weak-observation marker. This requires
no additional allocation or reference counter.

Only normalized Python collection materializations enter the cache. Reverse
conversion can retain their live native storage. Uncached Python inputs still
construct independent native snapshots. See the
[Python conversion contract](../design/python.md) and
[shared storage lifetime](../design/scalar-api.md#shared-scalar-storage-lifetime).

## Context

Repeated collection reads otherwise reconstruct every Python item. Cached
materializations require stable native contents even when one strong owner
remains. Weak observation provides that constraint while allowing the final
strong owner to release storage and its cached Python object together.
