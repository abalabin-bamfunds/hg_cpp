# Cached symbol identifiers

Symbols retain a pointer to their interned `std::string` and compare by pointer.
The process-wide table stores string-derived entries with immutable 32-bit
identifiers in `util::hash_set`. `symbol::id()` downcasts the string pointer to
read the cached identifier without hashing or locking.

Interning assigns the table size before insertion as the identifier while holding
the table mutex. Entries are never erased, so identifiers remain unique for the
process lifetime. The null symbol uses `UINT32_MAX`.

This preserves the symbol representation while supplying inexpensive local
identifiers for serialization. See the [scalar API](../design/scalar-api.md#built-in-declarations).
