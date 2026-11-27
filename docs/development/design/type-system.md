# Type system

## Purpose

The type system gives wiring, graph compilation, and node code one description
of every scalar and time series type. It defines type identity, compatibility,
generic signatures, and time series guarantees.

## Type model

Generic and resolved types use one hierarchy rooted at `Type`. Its main
categories are scalar, time series, and graph types. Each type exposes its
structure through the applicable interface. Matching and resolution use virtual
operations on these interfaces.

`Type::format_name()` returns the type's formal diagnostic name as a
`std::string_view` into an interned string. Each type caches its name.
Built-in and extension types implement `append_name(result)` and delegate nested
arguments to their cached name accessors. The default `Type` name is `type`,
and the default `ScalarType` name is `scalar`.

`type_cast<T>()` casts between the structural categories in `TypeVisitor`.
Pointer casts return null on mismatch. Reference casts throw `std::bad_cast`.

Composite types expose their immediate type descriptors through
`Type::for_each_child_type()`. An extension composite reports every contained
type argument and child; the caller owns recursive traversal and cycle handling.
This is required for signature checks to inspect extension types nested inside
built-in composites.

Generic and resolved instances of one type form share its semantic interface.
For example, both `TS<float, G>` and `TS<float, final>` are time series value
types. `TSD<K, V>` remains a time series dictionary type before its components
are resolved.

`is_scalar()`, `is_time_series()`, and `is_graph()` report the known category. A
variable over `Type` reports none until resolution. Every parameter in a
resolved signature reports one supported category.

`supports_value_covariance()` reports whether the type implementation can
inspect every supported value representation and recover its concrete semantic
type as an accepted subtype of the declared type. The identity may come from
the runtime descriptor or from the value representation. The method defaults
to false. Dispatch uses this capability to select inputs for runtime type
dispatch. Inputs without this capability are not selected.
See [runtime dispatch](operators.md#runtime-dispatch) for input selection and
output adaptation rules.

Every `Type` must be registered. Registered objects have process lifetime.
Static declaration helpers cache references to registered objects. Dynamic
composition can register unnamed types automatically. This is required to retain
type pointers after a graph or wiring template is destroyed.

Registration and canonical lookup run on one thread during wiring, compilation,
or evaluation. Node code can discover a concrete scalar subtype when constructing
a value during evaluation. Registration failures propagate and abort the current
operation; continued registry use after a registration failure is unsupported.
Completed descriptors support concurrent reads.

Registries, canonical lookup indexes, and registered descriptors remain alive
through process shutdown.

Primitive and variable declaration helpers use
`TypeRegistry::instance().get_or_create_static<Declaration, Descriptor>(factory)`
to return one canonical descriptor across shared libraries. The declaration
type and descriptor type together identify the registry entry. The factory
runs only when that entry is absent and returns an unregistered descriptor
in `util::static_storage<T>`. The storage retains the object without running
its destructor at process shutdown. `VariableRegistry` provides the same
operation for non-type variables.

On macOS, a library that uses engine types must use default symbol
visibility. macOS gives a hidden-visibility type a distinct `std::type_info`
in each library, so registry lookup and runtime type checks do not match it.
`hg::python` sets default visibility for its consumers.

The first shared library that creates a static descriptor owns its storage
and its embedded registry entry. That library must remain loaded for the life
of the process, including when later lookups come from other libraries.
Any library that implements a registered descriptor's virtual functions must
also remain loaded until process termination.

`TypeRegistry::register_static()` registers a process-static object without
canonical lookup. Use `TypeRegistry::instance().register_owned()` to transfer
dynamic ownership. These operations return stable typed references. Static
registration and lookup allocate no memory; primitive accessors remain
`noexcept`. Type objects cannot be copied or moved.

`TypeRegistry::instance().get_or_create<Descriptor, Hash>(key, factory)` provides
a shared cache for ordinary canonical factories.
The factory defines the identity key, validates semantic requirements, and constructs
an unregistered descriptor. The registry owns the cache and descriptor and retains
one canonical object per key.
Descriptor, key, and hash types identify separate cache families.

Composite declaration helpers and partial resolution use the same category
factory. Generic composite keys contain their argument descriptor pointers and
size or guarantee values or variable pointers. C++ declarations, Python
declarations, and resolution therefore return the same descriptor for identical
arguments. Independent variables retain distinct identities.

Factories can request other types but must not request their own key recursively.
Recursive descriptor construction registers a stable descriptor before resolving
its children. It connects the children, finalizes derived properties, and validates
the completed descriptors before returning to the caller.

`VariableRegistry` retains non-type metadata such as guarantee and size variables.
Type variables register through `TypeRegistry`; their variable interface shares
that object's lifetime. Independent variables keep separate identities even when
their names match. Category factories define canonical type identity and own
the construction and completion of recursive descriptors.

Resolved objects are immutable and canonical. Equivalent types have the same
address, so exact equality is a pointer comparison. Modules can register types
before an engine exists.

A C++ time series declaration exposes its semantic type through `type()`.
This constructs a neutral declaration: an omitted root guarantee is `ordinary`,
including for references. [Collection guarantees](#collection-guarantees) still
apply. Generic declarations retain their declared variables:

```cpp
TS<float>::type()
REF<TS<float>>::type()
TSD<i64, TS<float>>::type()
TS<SCALAR>::type()
```

Scalar variable declarations expose the same access, for example
`SCALAR::type()`. Resolved scalar types come from their type registry.

Runtime types define physical storage separately from this hierarchy.

A graph type contains its parameter types and optional time series result type.
Its nested variables use the surrounding signature's type map. The
[`GRAPH` declaration](operators.md#graph-arguments) can also attach a structural
constraint to its signature parameter. Structural constraints and graph
argument values are stored separately from their process-lifetime types.
Type-only signature resolution resolves the boundary types. Wiring argument
validation also checks the parameter's structural constraint against the actual
graph argument.

## Runtime types

A runtime type pairs a semantic type with a physical layout and the operations
that interpret and manage its data. Its data can occupy separate locations. A
semantic type can have several runtime types. Runtime types for different
semantic types can share an implementation and physical layout.

Type resolution produces semantic types. Graph compilation selects runtime
types and uses them to lay out values and select entry points. A runtime type
used in initial runtime storage provides a position-independent initial value
that supports byte-copy initialization.

The process owns registered and composed runtime types. Graph compilation
reuses them across graphs.

`RuntimeTypeRegistry` provides canonical lookup and ownership for runtime
descriptors. It shares the keyed lookup and publication algorithm with dynamic
semantic type registration. Runtime factories identify the semantic type,
implementation, and selected component runtime types. Normalize components
before lookup. Resolution mode and unused supplied runtime types do not
distinguish identical representations.

Engine-created C++ scalar runtime descriptors are canonical across shared
libraries, keyed by C++ declaration and runtime descriptor type. Distinct
physical representations of one semantic type retain separate descriptors.
Recursive construction publishes a stable shell before resolving its fields;
only its creator completes the descriptor. Static runtime descriptors follow
the [static descriptor lifetime requirements](#type-model).

When a default runtime requires C++ type information, the canonical semantic
factory records a lazy callback. Registration stores this callback without
constructing the runtime type. C++ scalar defaults use `scalar_storage_traits<T>`;
time series providers use their runtime traits. Every resolved built-in time
series descriptor also records a default runtime callback. Composite callbacks
obtain the defaults of their components recursively.

Default runtime resolution ignores supplied runtime layouts and registered
alternate representations. Ordinary runtime resolution can preserve supplied
component layouts.

Literal input descriptors retain semantic time series types. Wiring obtains
their default runtime types before constructing the source nodes. A literal's
payload does not select its storage representation, including when the input is
empty or contains only skipped ticks.

## Schemas

`Schema` is the shared field descriptor for hierarchical scalars, time series
bundles, and extension types. `SchemaType` is the category used by schema
variables. Each field records its name, semantic `Type`, and optional presence.
The owning type validates its field category and defines compatibility. Runtime
types provide storage and field access.

`SchemaTypeOwner` reports the schema parameter owned directly by a type and its
role: scalar schema or time-series schema. The role does not propagate through
schema fields or generic arguments; each nested owner determines its own role.
A signature rejects one variable used as both a scalar value type and a schema
type, and rejects one schema variable used as both a scalar schema and a
time-series schema. Output inference applies the same checks when the inferred
output becomes known. Schema declaration identity groups related projection
descriptors for these checks; `TypeMap` bindings remain keyed by the variable
descriptor. Variables with distinct identities remain independent, even when
their names match. `TS_SCHEMA` is one shared schema variable, so repeated uses
in a signature require a consistent mapping.

A schema records its name, declaration identity, base schema, ordered direct
fields, and flattened fields. A redefinition keeps the inherited field position,
requires a compatible narrower type, and preserves required presence. Field
variables resolve through the ordinary `TypeMap`.

The canonical key contains the name, declaration identity, base pointer,
ordered direct fields, and declaration-local metadata. Field equality compares
name, canonical type pointer, and optionality. Metadata equality compares names
and scalar values without depending on dictionary entry order. Metadata values
must support reflexive equality; metadata hashing uses names only. The factory
returns one registered descriptor per key.

`Schema::direct_metadata()` returns entries declared on that schema.
`Schema::metadata()` returns the effective dictionary: base entries followed by
derived entries, which replace base entries with the same name. Metadata is
immutable and owns copies of its scalar values. Extensions can read a borrowed
value with `metadata().find(name)`; the returned `ScalarData` remains valid for
the schema lifetime. `copy_with(overrides, remove)` returns a new metadata value:
it removes the listed names, then adds or replaces entries from `overrides`.
An override wins when its name also appears in `remove`. Missing removal names
have no effect, and the original metadata remains unchanged.

`SchemaRegistration` reserves runtime schemas and retains their descriptors.
The caller finalizes their fields before `commit()` completes derived properties
and validation.

A C++ declaration such as `Quote` is identified by the concrete schema
instantiation `Quote<details::schema_identity_field>`. This keeps aliases of one
schema declaration identical across scalar and time series projections. A
runtime declaration uses a unique `RuntimeSchemaId` allocated by
`new_runtime_schema_id()`. Anonymous schemas use no declaration identity.
Separate declarations remain distinct when their fields match.
See the [schema alias identity decision](../decisions/0091-schema-alias-identity.md).

A C++ schema template declared as `RequestSchema<Field, PAYLOAD>` uses its
primary template and scalar type arguments as its declaration identity. This
applies to templates with a leading field-template parameter followed by one
or more supported scalar type parameters. Aliases retain that identity.
Resolution resolves every argument, including arguments absent from the fields.
Resolving `RequestSchema<Field, VALUE>` with `VALUE=bytes` produces the same
canonical schema as `RequestSchema<Field, bytes>`.

Matching these schema templates requires the same primary template, compatible
arguments, and matching ordered fields. Different concrete arguments remain
distinct. Other C++ schema declarations keep their concrete-instantiation
identity. See the [schema template identity decision](../decisions/0110-schema-template-identity.md).

Python generic schemas use the same template identity with a runtime declaration
ID as the primary template. Explicit specialization and graph type inference
resolve the ordered arguments through the same type map. See
[Python schemas](python.md#time-series-types).

### Unique schema names

Use a schema's qualified declaration name and resolved generic bindings to name
its concrete form across processes. Display names and process-local declaration
identities retain their existing roles in diagnostics and compatibility.

Schema templates with automatic template identity format their resolved
arguments in the qualified name, for example `transport::RequestSchema<bytes>`.
Generic resolution and direct concrete declarations produce the same name.

C++ declarations derive their qualified name from the underlying schema
instantiation. Aliases retain the original declaration's name. Reflected template
arguments use semantic names for recognised scalar types;
the internal field-template argument is removed. Python declarations use
`__module__.__qualname__`. Exporting a native schema to Python retains its native
name. A declaration can supply an explicit name when its code-derived name is
unsuitable.

A concrete schema uses its qualified declaration name. Resolving a generic
schema retains its declared parameters and their resolved bindings, ordered by
parameter name. `Schema::qualified_name()` returns the concrete name, for example
`market/Quote[VALUE=i64]`, directly from the resolved descriptor.
Fields and recursive references are not part of the name. Guarantee and reference
transformations preserve the bindings.
`Type::format_qualified_name()` returns a cached, interned `std::string_view`.
Containers delegate to their contained types; schemas and native structs provide
qualified names. Its `append_qualified_name(result)` hook defaults to the diagnostic
name. Extensions override the hook when their qualified name differs.
Binding a schema name invalidates registered types' qualified-name caches before
subsequent reads. Name binding, like type registration, precedes concurrent reads.

`Schema::declared_variables()` records variables whose bindings are named
separately from the template arguments. Schema factories accept this list
explicitly or infer it from the supplied fields and base, excluding variables
in the declaration's template arguments. Resolution preserves the list even
when substitution also places one of these variables in a template argument.
C++ declaration adapters supply the list so node-injected guarantee variables
do not become schema parameters.

Python schema descriptors expose the concrete name as `qualified_name`.
Names do not change compatibility, scalar storage, graph state, or serialisation
behavior.
Runtime factories accept an optional `qualified_name` after schema metadata;
resolution and schema transformations preserve it.
Resolved generic bindings participate in the canonical descriptor key. This is
required to distinguish instantiations whose fields become equal after a
guarantee or reference transformation. The qualified declaration name does not
participate in the key. A factory call that omits the name preserves an existing
name; the first supplied name binds the descriptor, and a conflicting name
raises an error. Anonymous schemas have no qualified declaration name.

Projections retain that declaration identity and record their actual field types:

| Use | Descriptor fields |
| --- | --- |
| `Bundle<Quote>` | `bid: double`, `ask: double` |
| `TSB<Quote>` | `bid: TS<double>`, `ask: TS<double>` |

These projections have distinct canonical keys. Optional presence describes an
absent field; extensions define nullable cell values through their column values.
TSB guarantee and reference transformations preserve declaration-local metadata.
Common-schema construction requires matching declaration-local metadata at each
base level.
Extensions construct descriptors through `schema(name, identity, base, fields,
metadata)` or `anonymous_schema(fields, metadata)`. Runtime registration passes
the same metadata to `SchemaRegistration::reserve_schema`. The metadata argument
defaults to empty.

### Shared C++ schemas

A C++ schema declares fields through a supplied field template. A schema can
declare one base with `schema_extends<Base, Field>`. A derived schema can add
fields or redefine an inherited field. `bundle_extends` is a compatibility alias
for `schema_extends`. A declaration can supply local metadata with a static
`metadata()` function returning `SchemaMetadata`; the function is optional and
omitted metadata is empty. Both the hierarchical scalar and time series bundle
projections collect metadata from the declaration. For example:

```cpp
static auto metadata() {
    return hg::make_schema_metadata({hg::schema_metadata_entry(
        "extension.version", hg::ScalarValue<hg::i64>{1})});
}
```

`schema_metadata_entry` accepts a `Scalar` or `ScalarValue`; the metadata factory
copies the value. Metadata values need equality but not hashing.

`details::schema_reflection<Schema, ReflectionField>` provides engine and
extension access to C++ schemas. Logical fields retain base order; a redefined
field replaces the inherited field at its logical index. `field<Index>` and
`field_name<Index>()` describe that order. `make<Field>(factory)` constructs the
complete aggregate directly, including hidden base fields. The factory's
`make<ReflectedField>(logical_index)` returns each field initializer.

`schema_concat<Field, Parts...>` combines the complete fields of several schemas
in argument order. Field names must be distinct across parts. Each part retains
its field order and visible field types, including inherited fields and
redefinitions. The resulting descriptor contains the combined fields directly;
it declares no base schema. C++ field access uses the part subobjects.

A schema that derives from `schema_concat` declares no additional data members.
Use `schema_extends` to add or redefine fields after composition. Construction
initializes every part subobject, including hidden inherited fields and empty
bases. Offset capture and field access use the same reflection interface as
ordinary schemas.

`fields(schema)` returns a tuple of references to the logical fields and
preserves constness. The reflected field descriptor supplies
`rebind<Field>`. Actual field wrappers support access by adding an implicit
constructor taking `details::FieldProbe&`:

```cpp
Field(details::FieldProbe &probe) noexcept { probe.record(this); }
```

This constructor leaves the field valid and safely destructible without a
usable wrapped value. `field_offsets<Field>()` captures offsets from a local
`Schema<Field>` object and caches them once per schema and field wrapper.
After cache initialization, obtaining a tuple reads the cache once and
constructs no schema object.

## Scalar types

Scalar types separate graph identity and compatibility from C++ storage. Each
registered scalar type has a fully qualified `Symbol`. A C++ type has one
default graph type, while several graph types can share the same storage type.

A concrete time series declaration uses a supported scalar declaration. Raw
C++ integer values canonicalize to `i64` at construction and wiring boundaries,
so time series signatures use `i64` rather than `int`.

`EvaluationTime` is a scalar type. Graph code can use it directly and as a
component of another scalar type, such as `List<EvaluationTime>`.

`Opaque<T>` carries private C++ data as a scalar. `TS<Opaque<T>>` supports
payloads that meet the [runtime storage requirements](#runtime-types).
Compatibility requires the same `T`. See the
[scalar API](scalar-api.md#c-source-values) for ownership and optional operations.

A scalar list has one scalar item type. `List<SCALAR>` accepts any resolved
scalar item type. Each list is homogeneous.

A scalar tuple has a fixed number of positional scalar items, written
`Tuple<T...>`. Its canonical identity is the ordered sequence of item types.
Compatibility requires equal item counts and compatible types at each position.
Item variables resolve through the ordinary `TypeMap`. `TUPLE` accepts any
resolved scalar tuple. `Tuple<>` is the empty tuple. A tuple remains distinct
from a scalar list even when every item has the same type.

A scalar set has one hashable scalar item type, written `Set<T>`. A scalar
dictionary maps hashable scalar keys to scalar values, written `Dict<K, V>`.

`STRUCT` accepts any registered compound scalar. Compound scalar compatibility
is nominal. Its fields provide structural access after type resolution; they do
not make two distinct C++ aggregate types compatible.

`HIERARCHICAL` accepts any registered hierarchical scalar. Its fields provide
structural access after type resolution. Declared base relationships determine
compatibility between concrete hierarchical scalar types.

### Hierarchical scalars

`Bundle<Schema>` declares a hierarchical scalar. Its fields are scalar
declarations. `Field<T, optional>` marks an optional field; fields are required
by default. Each schema has nominal identity, and a base type accepts its
declared derived types.

`Bundle<SCHEMA>` captures the supplied hierarchical scalar's semantic schema. Resolving
the captured schema returns its canonical hierarchical scalar type, including
the existing type for a C++ declaration. Runtime-defined schemas use the same
type factory and composed storage.

Scalar C++ schemas can declare scalar variables in fields, collections, tuples,
nested bundles, bases, and template arguments. `Bundle<Schema>` remains generic
until its variables resolve to scalar types; unresolved declarations have no
runtime scalar type. A resolved C++ schema and its concrete declaration share
one canonical hierarchical scalar type, regardless of which is registered
first.

`HierarchicalScalarType` is the engine and extension interface for this family.
`GenericHierarchicalScalarType` holds the unresolved schema;
`ResolvedHierarchicalScalarType` provides concrete fields, inheritance, and
capabilities. `HierarchicalScalarRuntimeType` always references a resolved type.

The extension factory `hierarchical_scalar_type(schema)` returns the canonical
resolved bundle type. It registers a resolved scalar schema when needed and
reuses an existing type for the same schema. Runtime-defined and anonymous
schemas use the same canonical association.

Compatibility is covariant through `List` items and `Dict` values. `Set` items
and `Dict` keys remain invariant because lookup requires one hash and equality
domain.

Each resolved hierarchical scalar has a `HierarchicalScalarRuntimeType`.
The composed runtime type records field layout, optional-field presence, and
the value's actual hierarchical type. A base view of a derived value therefore
exposes the derived fields and their actual types.

The same schema can describe a hierarchical scalar and a time series bundle.
`Bundle<Schema>` requires every field to be a supported scalar declaration.
`TSB<Schema>` preserves an explicitly declared time series field and projects a
supported scalar field `T` to `TS<T>`. `TS<Bundle<Schema>>` is a time series
value whose value is the complete hierarchical scalar. An `optional` property
permits an absent `Bundle` field. In a TSB, it configures the typed input field;
the structural TSB field remains present.

Hierarchical scalar schemas can refer to themselves or each other directly and
through scalar collections. Registration reserves descriptor identities before
resolving recursive fields. Completion calculates scalar capabilities across the
connected descriptors before validating hash-key requirements.

Required direct hierarchical fields must not form a recursive cycle. Every
direct cycle must contain an optional field. The check traverses every tuple
item. A scalar list, set, or dictionary terminates the direct cycle because
an empty collection has a finite value.

The [scalar API](scalar-api.md) defines C++ access and ownership.

## Time series types

Each time series form exposes its components through a `TimeSeriesType`
interface. For example, `TSD<K, V, G>` exposes its key type, item time series
type, and guarantee.

`TimeSeriesType::target_type()` returns the type itself. A reference type
returns the time series type that it references.
`TimeSeriesType::dereferenced_type()` returns the type that a non-reference
consumer observes, applying the [reference guarantee limit](#reference-guarantees)
when the supplied type is a reference. TSL item inference uses this operation.
`TimeSeriesType::reference_free_type()` removes references recursively from a
resolved type. A type with contained references must implement this operation;
the base implementation rejects it. Value `TS_T` matching captures this type.
Matching `REF<TS_T>` captures the declared reference target instead.

A variable scalar component provides a type-erased scalar view. A variable time
series component provides a type-erased time series view. This lets one compiled
node implementation work with any resolved component type accepted by its
signature.

The public borrowed views are `Scalar<T>` for scalars and `In<T>` for time
series. `Out<T>` provides time series mutation. The template argument controls
the available typed or generic operations; separate public view hierarchies are
not required.

External time series families use the
[provider API](time-series-providers.md) for declaration metadata, runtime
registration, and view binding.

### Time series bundles

A named `TSB` uses the shared C++ schema model and nominal compatibility through
declared schema inheritance.

A named `TSB` input also accepts an unnamed, automatically bound `TSB` with a
compatible item schema. When the target fields keep their source positions,
graph compilation maps the item offsets directly.

TSB fields use declaration order for positional storage access. When compatible
schemas declare fields in different orders, wiring normalizes the source to the
target order before binding positional access or forming a reference.

A TSB uses the shared `Schema` descriptor with present time series fields. A C++
schema produces typed input and output access. It can declare time series fields
explicitly:

```cpp
template<template<typename, auto...> class Field>
struct Quote {
    Field<TS<symbol>> name;
    Field<TS<float>, optional> value;
};

In<TSB<Quote>> quote;
```

It can instead declare scalar fields for use by both `Bundle` and `TSB`:

```cpp
template<template<typename, auto...> class Field>
struct Quote {
    Field<symbol> name;
    Field<double, optional> value;
};
```

Field properties configure the typed input view. Wiring and output field views
retain the field type and ignore input-only properties.

## Variables

Variables express relationships between types in one signature. Reusing a
variable requires each occurrence to resolve to the same value.

C++ variable declarations manage descriptor lifetime and registration
automatically. Use their `type()` when constructing runtime signatures.

`ScalarVariable<Name>` declares a scalar type variable in C++ code. `SCALAR`
is the default declaration. Declarations with different names map
independently. Additional template arguments constrain the accepted scalar
types, as in `ScalarVariable<"Number", float, double>`.

When a supplied variable declares alternatives, the expected variable must accept
every supplied alternative. Each check uses an independent trial type map. A
successful match records the supplied variable as the expected variable's mapping;
the concrete trial mappings are discarded. Matching signatures in both directions
requires equivalent accepted alternatives.

`TimeSeriesVariable<Name>` declares a time series type variable. `TS_T` is the
default declaration. A variable can expose its top-level guarantee as a
separate variable:

```cpp
inline constexpr auto G = guarantee_variable<"G">;
using T = TimeSeriesVariable<"T">;

In<T::with<G>> input;
```

`T` and `G` retain separate mappings. A literal guarantee in `T::with<G>`
requires that guarantee or a stronger one.

Use a guarantee variable with a minimum to restrict inputs while capturing
their actual guarantee:

```cpp
inline constexpr auto G = guarantee_variable<"G", TimeSeriesGuarantee::deduplicated>;
```

This accepts deduplicated, final, and const inputs. Omitting the minimum leaves
the variable unconstrained.

`SizeVariableDeclaration<Name>` declares a fixed time series list size
variable. `SIZE` is the default declaration. For example,
`TSL<TS_T, SIZE>` captures both the item time series type and the list size.

`SchemaVariableDeclaration<Name>` declares a schema variable.
`BundleSchemaVariableDeclaration<Name, Field>` retains the template form used by
C++ schema parameters. `SCHEMA` is the default declaration. It captures a resolved
`Schema`, including its ordered field names, types, and optional presence. Its identity is shared
across reflection field adapters. Reusing the variable requires the same
descriptor; each owning type validates the captured fields. `Bundle<SCHEMA>`
requires scalar fields; `TSB<SCHEMA>` requires present time series fields.

`schema_type<SCHEMA>` exposes the variable for resolvers and explicit type
mappings. Concrete `schema_type<Quote>` exposes the TSB projection of `Quote`.

`EqualityComparable` and `Hashable` require the corresponding scalar
operation. A scalar variable view exposes an operation when its declaration
requires it:

```cpp
using KEY = ScalarVariable<"KEY", EqualityComparable, Hashable>;
```

C++ scalar types derive these properties from their value operations. A
collection scalar has a property when its item type has that property.

Runtime variable descriptors are engine and extension APIs. Each descriptor
derives from `Variable`. `TypeVariableType<Category>` also
implements its type category, so `TypeVariableType<ScalarType>` can be used
wherever a scalar type is required. A schema variable is a
`TypeVariableType<SchemaType>`.
Size and guarantee variables derive only from `Variable`.

A root-category variable can restrict its value to alternative declarations:

```cpp
using K = ScalarVariable<"K", Hashable>;
using KEY = TypeVariable<"KEY", K, TS<K>>;
```

`Union<"key", K, TS<K>>` declares an inline union with the name `key`. Reusing
the same named union declaration in one signature selects the same concrete
type. Give independent unions different names; variables inside their
alternatives still share mappings when they use the same declaration.

A node parameter can resolve scalar alternatives, or scalar alternatives plus
one time series alternative, to a concrete parameter type. A union containing
only time series alternatives, or more than one time series alternative, is
graph-only. Graph parameters can retain materialisation options; node parameters
consume the selected concrete form.

Each alternative matches the original supplied type using normal reference
rules. Constraints and the outer-variable mapping use the observed type after
reference transparency and guarantee limits. Variables in every matching
alternative also map. Compatible overlapping alternatives combine their
mappings; conflicting mappings reject the match as ambiguous.

`Type::accepts()` checks directional compatibility without retaining variable
mappings. `Type::match()` checks the same compatibility and extends a supplied
`TypeMap` for resolution.

Matching can relate generic types, including mappings from one type variable to
another. Composite types match their children using the same map. Supplied sizes
and guarantees must be concrete; matching does not alias size or guarantee
variables.

`Type::resolve()` applies mappings. A mapped variable can still name a generic
type; composite resolution retains a generic descriptor when its substituted
children remain generic. Repeated partial resolution reuses the descriptor.

`TypeMap` holds the mappings produced for one signature resolution. It is keyed
by `const Variable*` and stores:

```cpp
std::variant<const Type*, TimeSeriesGuarantee, Size, WindowPeriod, VariableAlias>
```

The variable declaration provides its identity. Each resolution operation uses
a separate `TypeMap`, so the same declaration can resolve independently in
different signatures.

`VariableAlias` represents an identity mapping for a size, guarantee, or window-period
variable. Type-variable aliases use `const Type*`. Parameter resolution retains an
identity-mapped variable in its parameter representation, so existing composite
resolution can rebuild generic types.

## Signature resolution

`Signature::match()` matches parameter names, parameter types, and the output of
another declaration using one map. It does not run resolvers or require concrete
types. Declaration equivalence requires matching in both directions with separate
maps, so independent variables cannot replace a shared variable.

Resolution produces one concrete and internally consistent signature
before graph compilation:

1. Infer mappings from supplied argument types, apply any
   [inference callbacks](operators.md#custom-inference), and check arguments
   against the resulting parameter types.
2. Resolve every parameter and output type from that map.

Signature completion rejects unresolved parameter and output types. Concrete type
factories reject unresolved children before creating a descriptor or runtime layout.

`Signature::resolve(type_map)` returns a signature with the supplied mappings applied.
It resolves parameter and output types through their existing `resolve()` operations.
Its local map supplies identity mappings for otherwise unmapped variables. It preserves
defaults, parameter properties, and resolver callbacks without executing the callbacks
or modifying the supplied map.

A wiring template call can seed the `TypeMap`. Argument matching must agree
with each seeded map entry. This resolves variables that appear only in outputs.
When the explicit seed fully resolves an input declaration, matching uses that
concrete declaration and its normal compatibility rules. For example, an
explicitly bound TSB schema can accept reference fields through ordinary
reference-to-value matching. Variables inferred from supplied arguments retain
their normal consistency requirements across the signature.

An explicit type argument seeds this map before signature resolution. A wiring
construct can declare the order of its positional type parameters. Named type
mappings do not require that declaration:

```cpp
using RESULT = hg::TimeSeriesVariable<"RESULT">;

auto source = hg::node<RESULT>([](hg::Out<RESULT>) {});

source[hg::type<hg::TS<hg::i64>>]();
source[hg::type<RESULT> = hg::type<hg::TS<hg::i64>>]();
source[hg::type<RESULT> = hg::TS<hg::i64>::type()]();
```

Named mappings also accept a runtime `const Type &` descriptor on the right
side. Both forms use the same validation.

An explicit type argument may be a partially resolved composite. Matching checks
its fixed components and binds its remaining variables from supplied arguments.
The supplied descriptor is retained for that variable, preserving reference
types at the root and inside collections. Inferred matching continues to store
the type produced by its normal reference compatibility rules. Signature
completion still rejects unresolved parameter and output types.

Guarantee variables accept an explicit `TimeSeriesGuarantee` in the same brackets:

```cpp
inline constexpr auto G = hg::guarantee_variable<"G">;
auto copy = hg::node([](hg::In<hg::TS<hg::i64, G>> value,
                        hg::Out<hg::TS<hg::i64, G>> output) { output.copy(value); });

copy[G = hg::TimeSeriesGuarantee::ordinary](input);
```

Type and guarantee mappings can share one bracket expression. An explicit
guarantee must satisfy the variable's minimum and agree with any existing
explicit mapping. Matching accepts stronger input guarantees while retaining
the explicitly selected guarantee.

Positional arguments follow only the declared order. Wiring rejects an
incompatible value or a value that conflicts with another mapping or a supplied
argument. Indexing a wiring construct returns a configured value of the same
wiring-template type. The value retains
its definition and bindings and supports repeated wiring calls, including when
the original construct was temporary.

Reference matching is transparent at every level of a type. A non-reference
parameter matches the target with the
[reference guarantee limit](#reference-guarantees). A reference parameter
matches the declared target and separately matches its own guarantee. A direct
source contributes a `const` reference guarantee because its generated reference
never changes target.

Resolution retains the original argument type for graph compilation. This lets
compilation preserve, create, or dereference a reference after type variables
have been resolved from its target.

This also classifies each plain C++ node parameter as a scalar or time
series input. A plain `float` parameter can accept `float` or `TS<float, G>`;
the graph-code argument selects the category.

A node template can provide a function to resolve a variable that matching did
not map. The function returns a resolved value and can use the `TypeMap` and
declared wiring-time scalars. A scalar requested by the function resolves its
parameter as a scalar. Functions are evaluated on demand, with dependency
cycle detection.

An `infer` callback can replace an automatically inferred mapping before final
argument conversion and matching. Explicit mappings remain constraints. See
[custom inference](operators.md#custom-inference) for declaration and execution
rules.

[Operator overload resolution](operators.md) applies these rules independently
to each candidate before comparing applicable signatures.

Graph compilation uses the resolved signature to select direct, reference, or
representation bindings.

### Types passed as scalars

`TypeOf<T>` is a scalar whose value is a resolved graph type compatible with
`T`.

Wiring represents a supplied type `X` as the canonical scalar type `TypeOf<X>`.
Matching then applies the normal type rules to `T` and `X`:

- `TypeOf<V>` maps type variable `V` to `X`.
- `TypeOf<TSD<K, V>>` checks that `X` is a compatible TSD and maps `K` and `V`.

An explicitly supplied type retains `X` when passed to the graph body or node
callback, including when the declared parameter accepts a broader type.

`TS<TypeOf<T>>` carries type descriptors as time-series values. The scalar value
stores the actual descriptor separately from its declared `TypeOf<T>` constraint.
Publication checks that descriptor against the resolved declaration. Equality
and hashing use the actual descriptor. A published value does not contribute
type mappings or change the graph's resolved types.

Declare `AUTO_RESOLVE` as a type-valued parameter's default so callers can omit
the argument. Wiring supplies the parameter's type from the completed type map.
The default does not contribute a mapping. Other arguments, explicit specialization, or
variable resolvers must supply every required mapping; an unresolved type is a
wiring error. Matching an explicit type value checks the same mappings and
rejects conflicts. Parameter order does not change these rules.

A caller can override the default with an explicit type. A type-valued parameter
without a default is required. Explicitly passing `AUTO_RESOLVE` follows the
same resolution rules as omission of a defaulted argument. The native C++
implementation owns these rules; language bindings convert annotations and
values at their boundary.

## Time series guarantees

Guarantees let wiring prove update behavior and let graph compilation select
the required publication checks. Every resolved time series type has one value
from the closed `TimeSeriesGuarantee` set:

| Guarantee | Constraint |
| --- | --- |
| `ordinary` | Any number of value updates |
| `deduplicated` | Suppress a requested value equal to the current value |
| `final` | Publish at most one update |
| `const` | Publish one update at the time series start time |

The guarantees are ordered from strongest to weakest:

```text
const -> final -> deduplicated -> ordinary
```

The C++ enumerator for `const` is `const_`.

An input accepts a source with the same or a stronger guarantee. A guarantee
variable can declare a literal minimum. When several inputs map the same
variable, it resolves to their weakest guarantee. A scalar contributes `const`.

`TimeSeriesType::common_type()` combines resolved time series with matching
structure. It selects the weakest guarantee at each corresponding time series,
including collection items and reference targets. Reference guarantees and
target guarantees combine independently. List sizes and dictionary key types
must match. Two named or two unnamed bundle schemas must have matching
declaration identities, bases, metadata, and field order. A named bundle can
also combine with an unnamed bundle whose flattened fields have the same names
and order. The result retains the named schema and combines corresponding field
types. Scalar types must match exactly,
and references combine only with references. The operation returns a canonical
type, or null for unresolved or incompatible types. This lets one output
represent alternative producers without discarding their shared time series
structure.

An omitted guarantee on a node or graph parameter accepts and preserves the
source guarantee. Node output construction applies output defaults: an omitted
guarantee resolves to `ordinary`, except that a `REF` output resolves to
`deduplicated`. An explicit `ordinary` guarantee disables this default.

A graph result declaration uses declaration semantics. Its omitted guarantee,
including a `REF` guarantee, resolves to `ordinary`. Wiring checks the returned
point against that declaration and returns the point unchanged, preserving any
stronger guarantee for downstream consumers. An explicit graph result guarantee
remains a minimum requirement.

Wiring-point annotation checks use normal type compatibility, including
contained time series. An omitted reference guarantee accepts the supplied
guarantee; an explicit guarantee remains a minimum requirement. The annotation
retains the wiring point's actual type.

Node output construction applies defaults to the output and its contained time
series. A reference target is a neutral declaration, not an output owned by
that reference. For example, `Out<TSD<K, REF<V>>>` defaults its item references
to `deduplicated`; `Out<REF<TSD<K, REF<V>>>>` defaults only the root reference.

For example, a plain callable `add(double, double)` captures each input guarantee
independently and infers its output guarantee:

```text
lhs:    TypeVar<Type, double, TS<double, G1>>
rhs:    TypeVar<Type, double, TS<double, G2>>
output: TS<double, weakest observed input guarantee>
```

Explicit declarations can share a guarantee variable between inputs and output
to propagate the weakest input guarantee. Output publication enforces the
resolved guarantee.

The start time is when a time series becomes observable: the first outer cycle
for a fixed graph output, the inner graph start cycle for an inner graph output,
or the creation cycle for a dynamic collection item. The
[validity design](time-series-validity.md#invalidation-and-revalidation) defines
how guarantees constrain invalidation.

### Guarantee propagation

A node template can calculate its output guarantee from resolved inputs and
scheduling behavior. The rule must hold for every implementation selected by
the template.

- Lifting a scalar into a time series produces `const`.
- An identity operation preserves its input guarantee.
- An output that can update only at start is `const`.
- An output that can update at most once is `final`.
- A value transformation preserves `deduplicated` when it preserves inequality
  or the output enforces deduplication.

The calculation includes input activity, validity constraints, and every way
the node can schedule evaluation.

### Callable output inference

A C++ callable returning a plain scalar infers the weakest observed input
guarantee when every time series input is `required`, scalar values are
required, activity is static, and evaluation is input-driven. Scalars
contribute `const`. Passive inputs also contribute their observed guarantee.
Reference inputs follow normal [reference matching](#signature-resolution).

Scalar-only calls use default first-cycle scheduling and infer `const`.
Disabling that scheduling gives an ordinary output. With time series inputs,
an inferred `const` output requires an active input to schedule its first
update; otherwise the output is ordinary.

Optional inputs or returns, dynamic activity, and independent startup
scheduling with time series inputs retain an ordinary output. An explicit
`Out<>` supplies its declared guarantee. Aggregate, runtime-signature, and
Python node declarations retain their output rules.

If inference selects `deduplicated` but the result scalar lacks equality,
the output is ordinary. An explicit deduplicated output requires equality.

### Collection guarantees

A collection guarantee applies recursively to its contained time series. A
contained time series keeps a stronger guarantee that it declares explicitly.
Resolved collection types store these effective guarantees.

```text
TSD<K, TS<T, ordinary>, deduplicated>
    -> items are TS<T, deduplicated>

TSD<K, TS<T, const>, final>
    -> items remain TS<T, const>
```

The collection also retains its own guarantee. For example,
`TSD<K, TS<T, final>, ordinary>` can change over time while each item updates at
most once. A `final` collection prevents later contained updates. A `const`
collection has its complete observable value at its start time.

`TimeSeriesType::with_guarantees_from(source)` retains the receiver's requested
type structure and strengthens each matching guarantee from a compatible,
resolved source. It carries the inherited reference guarantee limit through
collections until each requested child's reference form is known, following the
[reference guarantee rules](#reference-guarantees).
`do_with_guarantees_from()` reconstructs matching types; the default handles the
root guarantee. Extension types containing time series override it to retain
contained guarantees and pass the inherited limit to their children. Collection
implementations use their canonical constructors; TSB reconstruction retains the
requested schema declaration and metadata.

### Reference guarantees

In `REF<TS_T, G>`, `G` applies to changes of the reference. The target `TS_T`
retains its guarantee. When a non-reference parameter receives a reference,
type resolution limits the guarantees exposed by the dereferenced input:

| Reference guarantee | Limit on exposed guarantees |
| --- | --- |
| `ordinary` or `deduplicated` | `ordinary` |
| `final` | `final` |
| `const` | `const` |

Each exposed guarantee becomes the weaker of its target guarantee and this
limit. The limit applies recursively to collection items. At a contained
explicit `REF`, it limits the reference's guarantee and preserves its target
type. Matching an explicit reference parameter keeps the reference and target
guarantees separate. Direct non-reference arguments keep their guarantees.

Matching retains the supplied child types until each parameter's category is
known. For example, an ordinary reference to `TSD<K, TS<T, final>>`
can supply `TSD<K, REF<TS<T, final>, ordinary>>`. Its generated item references
can change, but each target still updates at most once.

`Type::match()` handles reference compatibility. Engine and extension types
implement type-specific matching through `do_match()`. Its three-argument
overload receives the inherited reference limit; the default implementation
calls the two-argument overload with a canonical limited type. Collection
implementations pass the original child types and limit to `Type::match()`.

For example, an ordinary reference to a final fixed TSL exposes ordinary items.
Changing the reference can sample a different final list and publish another
item value. A deduplicated reference can also select distinct targets with equal
values: reference deduplication compares references, not sampled target values.

`TimeSeriesType::with_guarantee_limit()` returns a canonical resolved type with
the requested limit applied to the root and every contained time series.
Extension types with contained time series must override it to apply the limit
recursively. Reference types apply the limit only to the reference and preserve
their target. This is required to resolve signatures from the input behavior
defined by [reference sampling](time-series-references.md#input-sampling).

### Enforcement

Graph compilation selects output publication behavior from the resolved
guarantee. A suppressed mutation keeps the current last updated time and does
not schedule subscribers. Scalar types provide equality for deduplication;
collections use their change records.

An accepted mutation schedules publication. Restoring the previous value later
in the same invocation does not cancel publication. A collection can therefore
tick with empty final change sets. Collection storage enforces effective child
guarantees before it notifies subscribers.

## Errors

A direct signature call reports a matching, variable resolution, or constraint
failure through a structured type-resolution exception. It identifies the
affected parameter or output and the incompatible types. Operator resolution
records the same information as an expected candidate rejection, as defined in
[operator diagnostics](operators.md#diagnostics).

`time_series_value_type()` throws `TypeResolutionError` when deduplication is
requested for a scalar without equality. This is required to reject an
inapplicable output type without stopping overload resolution.
