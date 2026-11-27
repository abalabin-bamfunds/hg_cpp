# Scalar values and schemas

When a complete record or collection should update together, use a scalar type
inside `TS`. HG treats it as one current value, even when it contains multiple fields
or items.

## Built-in mappings

For numbers, text, timestamps, and complete collections, use the following scalar
annotations. Their mappings also determine which values can connect across Python
and C++ nodes:

| Python | C++ | Behavior |
| --- | --- | --- |
| `int` | `i64` | Signed 64-bit integer |
| `float` | `double` | Native floating-point value |
| `bool` | `bool` | Boolean |
| `str` | `string` | UTF-8 text at the Python boundary |
| `Buffer` | `buffer` | Owning handle to contiguous or chained binary storage |
| `Symbol` | `util::symbol` | Interned text; null differs from empty text |
| `datetime.date` | `date_t` | Calendar date without a time or timezone |
| `datetime.time` | `time_of_day_t` | Time since midnight with microsecond precision, without a timezone |
| `datetime.datetime` | `date_time_t` | Timezone-naive UTC timestamp with microsecond precision |
| `datetime.timedelta` | `timedelta_t` | Signed 64-bit microseconds |
| `tuple[T, ...]` | `List<T>` | Homogeneous immutable scalar sequence |
| `tuple[A, B]` | `Tuple<A, B>` | Fixed heterogeneous scalar sequence |
| `dict[K, V]`, `Mapping[K, V]` | `Dict<K, V>` | Scalar key/value dictionary |
| `frozenset[T]` | `Set<T>` | Immutable scalar set |

Python mutable `list[T]` annotations are unsupported. Use `tuple[T, ...]`; conversion
accepts tuples and lists when the expected type is known, owns the stored value, and
returns immutable tuples. Optional tuple items are unsupported.

`Mapping[K, V]`, `MutableMapping[K, V]`, and `frozendict[K, V]` annotations
select the same native dictionary scalar as `dict[K, V]`. The declared key and
value types control graph matching and conversion. Mapping values are stored as
native dictionary snapshots.

Python 3.12 type aliases can name scalar, collection, and time-series annotations.
Generic aliases substitute their type parameters throughout nested annotations:

```python
type Price = float
type PriceMap[KEY] = dict[KEY, Price]

@hgraph.compute_node
def count_prices(values: hgraph.TS[PriceMap[str]]) -> hgraph.TS[int]:
    return len(values.value)
```

Python node, graph, and operator calls use the receiving collection declaration
to resolve collection arguments. For example, `(1, 2)` supplies a homogeneous
list to `TS[tuple[int, ...]]` and resolves `ITEM` in `TS[tuple[ITEM, ...]]` to `int`.
The same rules apply to nested collections, fixed tuples, sets, and dictionaries.
An empty collection requires its types from the declaration, explicit type
arguments, or another argument. Without a collection declaration, a raw tuple
does not select between a homogeneous list and a fixed tuple.

Use `Buffer(data)` to copy a contiguous bytes-like value into native buffer storage,
or `Buffer()` for an empty value. Passing a `Buffer` through a graph retains its
storage. `bytes(value)` copies its contents into Python bytes, joining chained
blocks when needed. Annotate a collection of buffers as `tuple[Buffer, ...]`.

`frozenset[T]` and `typing.FrozenSet[T]` declare native scalar sets. Conversion
accepts Python sets and frozensets when the expected type is known, owns a snapshot,
and returns an immutable frozenset. Items must be hashable scalar types; optional
items and mutable `set[T]` annotations are unsupported. `TS[frozenset[T]]` publishes
a complete scalar set per tick; `TSS[T]` publishes [set changes](input-views.md#collection-views).

Timestamp conversion interprets a timezone-naive `datetime` as UTC:
`datetime(1970, 1, 1)` maps to the Unix epoch. Values before and after the epoch
retain microsecond precision, independently of the machine's timezone.
Conversion rejects timezone-aware values, `date`, and `time` objects.

Date conversion uses Python's year range, 1 through 9999. Native dates outside
that range raise `OverflowError` when converted to Python. A `datetime` does not
implicitly convert to a date; use the library's explicit temporal conversion.

Time-of-day values range from `00:00:00` through `23:59:59.999999`.
C++ constructs them from a duration, for example `time_of_day_t{9h + 30min}`.
Construction rejects durations outside that range. Python conversion accepts
timezone-naive `datetime.time` values. See the
[temporal reference](library-temporal.md) for fields and conversions.

C++ chrono literals such as `10s`, `10ms`, and `1h` work directly as duration
scalar arguments after `using namespace std::chrono_literals;`. Wiring converts
them to `timedelta_t` and checks the signed 64-bit microsecond range. Finer units
and floating-point durations require an explicit
`std::chrono::duration_cast<timedelta_t>`.

Python dictionary node arguments use a read-only callback-scoped mapping view. `copy()`
materializes it. C++ `Scalar<T>` borrows a value; `ScalarValue<T>` owns one. Retain
owning values beyond a callback or allocation scope.

Native owning List, Set, and Dict copies retain immutable storage when their
runtime types match. Borrowed views do not retain storage. Copying mutable
collection state creates an independent snapshot; later state changes preserve
that snapshot. An explicitly supplied memory resource must outlive every owning
copy that uses its storage.

C++ `std::array` values become scalar lists when their elements have a canonical
scalar mapping. For example, `ScalarValue{std::array{1, 2}}` owns a `List<i64>`.
Arrays also work directly as graph arguments, including named arguments. The
list owns its elements independently of the source array.

## Enums

Use an enum when a scalar has named alternatives. Each enum declaration is a
distinct scalar type. Enums work as time series values, collection items and
keys, and schema fields. An enum and its underlying integer type are distinct
graph types; convert explicitly when an integer is required.

Ordering compares underlying numeric values. Graph conversion uses the normal
`convert` operator: `convert[TS[int]](sides)` in Python or
`convert[type<TS<i64>>](sides)` in C++. Select `TS[Side]` or `TS<Side>` for the
reverse conversion. Conversion rejects values outside the destination's numeric
range.

In C++, use an enum with a fixed underlying type and register its members through
`enum_traits`. Scoped enums have a fixed underlying type; unscoped enums require
an explicit enum base.

```cpp
enum class Side : std::uint8_t { BUY = 1, SELL = 2 };

template <>
struct hg::enum_traits<Side> : hg::enum_members<Side::BUY, Side::SELL> {};
```

HG derives member names from these values. The scalar stores the native enum
value. Named values format as `Side.BUY`; values without a registered name
format as their underlying integer.

Python integer-valued `enum.Enum` and `enum.IntEnum` classes declare native enum
scalars automatically:

```python
from enum import Enum

class Side(Enum):
    BUY = 1
    SELL = 2
```

Python scalar conversion returns a member of the original class and requires
a member of that class as input. Bare integers and members of another enum
class are rejected at this boundary. Conversion to Python raises if the class
cannot represent a native value. All declared values must fit a common signed
or unsigned 64-bit representation. Unsupported integer ranges are rejected
during registration.
String-valued enums and `Flag` classes use
[Python object scalars](#python-object-scalars).

For a node that accepts any native enum time series, use `In<TS<ENUM>>` in C++ or
`TS[SIDE]` with `SIDE = TypeVar("SIDE", bound=Enum)` in Python. Reusing the same
variable for several parameters requires the arguments to have the same enum
type. C++ code accesses a generic enum scalar through `Scalar<ENUM>`.

Native extensions use `hg::python::export_enum(python_class, enum_type)` from
`<hg/python/enum.hpp>` to associate a Python enum class with an existing
`EnumScalarType`. Exported classes share the native semantic descriptor.
The class must provide the native member names and values; additional aliases
may refer to those values.

## Schemas

To give record fields names and checked types, declare them with Python `@schema`. `Bundle[Schema]`
is a scalar compound value; `TSB[Schema]` projects fields to separate time series. Explicit time
series fields pass through to the TSB projection. Scalar `Optional[T]` fields preserve absence in
the scalar bundle; that optional presence is not projected to TSB fields, which use ordinary time
series validity.

C++ schema templates declare `Field<T>` members. `Bundle<Schema>` supplies the scalar
projection and `TSB<Schema>` the time series projection. Schema identity, field types,
and inheritance determine compatibility, not matching text names alone. Schemas support
single inheritance. Python optional direct self-fields support recursive scalar bundles;
mutually recursive references and recursion through scalar collections are
supported when recursive fields refer to the schema class directly. Recursive
`Bundle[...]` and `TSB[...]` fields are unsupported. Python schema declarations
resolve on first native use. Module-level forward references resolve
automatically; local mutual references use
`resolve_schemas(Left, Right, namespace=locals())`. Required by-value cycles
are unsupported. Generic schemas support self and mutual recursion when each
recursive reference preserves its type arguments. Resolution rejects recursive
references that change their type arguments.

Treat Python schema instances and their field values as immutable when using
them as scalar values. Conversion can return the original Python instance and
reuse native storage when that instance is published again. Original instance
fields retain their supplied Python objects; native field projections return
converted values. Standard
`dataclass(frozen=True)` classes can be decorated with `@schema` to reject
ordinary attribute assignment.

Schema declarations also have qualified names. C++ derives
the name from the qualified schema declaration and normalises known scalar
template arguments. Python uses the class's module and qualified name. A native
schema exported to Python keeps its native name. Aliases keep the name of the
underlying declaration.

Use an explicit name to preserve a declaration's name across a code move or to
match a declaration written in another language in a separate process:

```python
@schema(name="market/Quote")
class Quote:
    bid: float
    ask: float
```

```cpp
template <template <typename, auto...> typename Field> struct Quote {
    static constexpr auto schema_name = "market/Quote";
    Field<double> bid;
    Field<double> ask;
};
```

The override applies to that declaration. Derived declarations use their own
code-derived name unless they supply another override.

For a resolved generic schema, `schema.qualified_name()` includes its resolved
bindings, for example `market/Quote[VALUE=i64]`. The resolved descriptor retains
these bindings through guarantee and reference transformations.

### Schema metadata

Use `@schema(metadata={...})` to attach extension configuration to a declaration:

```python
@schema(metadata={"extension.owner": "market", "extension.columns": ("bid", "ask")})
class Quote:
    bid: float
    ask: float
```

Metadata names are strings. Values can be primitive scalars, native enums,
or nonempty homogeneous tuples or lists of those values. Empty sequences,
mixed item types, nested collections, `None`, and Python object scalars are
unsupported. Values must compare equal to themselves, so NaN is rejected.
Metadata owns its values; changing the original dictionary or list
does not change the declaration. Sequences are returned as tuples.

Both schema projections and generic specializations retain metadata. Derived
declarations inherit base entries and replace entries supplied under the same
name. HG leaves interpretation of extension names to the extension.

Read an entry with `TSB[Quote].schema_type.metadata("extension.owner")`.
A missing name raises `KeyError`.

## Python object scalars

To pass an application object through a graph, use its Python class as a scalar
annotation. An existing native mapping takes precedence; other classes require no
registration or schema. Inheritance determines scalar compatibility; the graph
retains the actual Python object by reference. Objects used
this way must be immutable, including state affecting hashing or equality. `None`
remains a no-update sentinel and cannot be stored as an object scalar.

Parameterized classes use the same object storage. Their declared arguments
participate in native type identity, matching, and inference. Generic arguments
are invariant: `TS[Box[int]]` and `TS[Box[str]]` are distinct types. The declared
annotation supplies arguments erased by Python instances; conversion checks the
origin class without inspecting object contents.

`getitem` infers a Python object's result scalar type from its `__getitem__` return
annotation. `getattr` uses the attribute annotation. Supply `getitem[ResultType](value,
key)` or `getattr[ResultType](value, name)` if inference is unavailable. This bracketed
type is a scalar type; collection time series selection does not take it. Exceptions
from Python equality, hashing, or attribute/item access propagate to the runner.

## Python dataclasses

To use an existing Python domain model, keep it as an ordinary dataclass.
`TS[Model]` retains each Python instance, including its identity, descriptors,
frozen behavior, and inheritance. `TSB[Model]` gives its readable fields separate
time series. An explicit `@schema` decoration selects the native Bundle storage
described above.

Forwarding a dataclass does not require HG-compatible field annotations. Field
reflection and TSB lifting require annotations supported by HG.

An optional field containing `None` invalidates its projected time series while
the containing object remains valid. A later present field revalidates the
projection.

Readable fields include stored fields, including `init=False`, and
descriptor-backed `InitVar[T]` fields. They exclude `ClassVar` and ordinary
`InitVar` declarations. Discovery does not evaluate descriptors.
Bundle schemas preserve a compatible single dataclass inheritance chain. Behavior
mixins do not add fields. Multiple dataclass bases and incompatible field overrides
use a flattened schema.
`hgraph.reflection.fields(Model)` returns scalar annotations;
`hgraph.reflection.fields(TSB[Model])` returns time-series annotations.
`hgraph.reflection.resolved_type` accepts a resolved native type or a live wiring
point. The module also exposes scalar, key, value, and element types; fixed TSL
size; reference dereferencing and category predicates; and Python operator overloads.
Collection reflection preserves `REF` wrappers in contained types.

To inspect the engine's normalized node or graph signature, call
`hgraph.reflection.parsed_signature(definition)`. Its read-only `input_types` mapping
and `output_type` preserve unresolved variables, inferred guarantees, and explicit
specialization. `inspect.signature` continues to return Python annotations.
Use `hgraph.reflection.schema_type(bundle_type)` to compare bundle schema identity
independently of the bundle's guarantee.

Use `combine[TS[Model]](*args, **kwargs)` to construct instances from changing
arguments. It binds the Python constructor signature and preserves omitted
defaults, default factories, and `__post_init__`. Supplied time series must be
valid. `convert[TS[Model]](bundle)` constructs a dataclass from a complete bundle
of ordinary fields. Constructor-only arguments, descriptor-backed InitVars,
and stored `init=False` fields require explicit construction. See the
[migration example](../how-to/migrate-from-hgraph.md#python-domain-models).

For a generic dataclass, `TSB[Box[int]]` substitutes `int` in its fields.
Generic graph matching enforces shared variables and declared constraints.
Supply concrete types at the top-level graph boundary.
