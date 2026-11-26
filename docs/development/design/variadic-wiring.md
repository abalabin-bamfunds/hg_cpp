# Variadic wiring

Variadic parameters collect wiring-time arguments into a wiring record. The
record preserves argument order, names, and whether each argument was supplied
as a scalar or time series. It preserves `opt` and `valid_items` annotations
when arguments are selected or forwarded. An optional variadic parameter
accepts `opt`-qualified items; a required variadic parameter rejects them.
Each receiving parameter checks the argument's annotations, including when
materialising the pack as a collection time series.

Candidate resolution constructs each required record in a disposable wiring
overlay. The selected call constructs its records in the active `GraphWiring`.
Rejected candidates therefore do not add records to the graph.

A signature can have one `var_args` parameter followed by one `var_kwargs`
parameter. Both follow all fixed parameters. Either parameter may be omitted.
`var_args` captures positional arguments. `var_kwargs` captures named arguments
written with `"name"_n = value`. Duplicate names are rejected.

```cpp
template <template <typename, auto...> typename Field>
using ARGS = BundleSchemaVariableDeclaration<"ARGS", Field>;

template <template <typename, auto...> typename Field>
using KWARGS = BundleSchemaVariableDeclaration<"KWARGS", Field>;

graph("name"_n = "configure",
      [](wp<TSB<ARGS>, var_args> inputs,
         wp<TSB<KWARGS>, var_kwargs> options) {
          // inputs and options are independent wiring records.
      });
```

The packs normally use different schema variables because repeating one
variable requires both captured bundles to have the same schema.

A graph declares positional or named capture through a `wp` property:

```cpp
graph("name"_n = "configure", [](wp<TSB<SCHEMA>, var_kwargs> arguments) {
    auto argument = arguments["window"];
    if (argument.is_scalar()) {
        auto window = argument.scalar();
    }
});
```

Graph code can access an argument by position or name, inspect its `Type`, and
obtain either its scalar value or wiring point. Scalar extraction is available
only during graph wiring.

```cpp
arguments.size();
arguments[0];
arguments["window"];
arguments.find("window");

auto argument = arguments[0];
argument.name();
argument.type();
argument.is_scalar();
argument.is_time_series();
argument.scalar();
argument.time_series();
```

Subscript access throws when the index or name is not in the record. `find()`
returns an optional result. A selected argument is itself a wiring argument, so
graph code can pass `arguments[0]` directly to a node, graph, or operator.

The wiring record has a complete TSB projection. A supplied time series keeps
its type. A present scalar of type `S` becomes `TS<S, const_>`. An explicitly
supplied absent scalar keeps its position or name and becomes an invalid
`TS<S, final>` through `nothing`. `SCHEMA` resolves to the schema of this
normalized TSB. Wiring rejects a scalar that cannot be stored in a time series.

An [inference callback](operators.md#custom-inference) can supply a destination
schema derived from other arguments. Capture then uses each destination field
type for normal argument conversion and matching. It retains scalar versus
time-series argument origin and per-field annotations for forwarding.

A `TSL<TS_T, SIZE>` parameter with `var_args` captures homogeneous time series.
It rejects scalars and resolves `SIZE` from the capture count. An empty capture
requires a concrete item type and collection guarantee so that wiring can
resolve the list type. Capture resolves compatible item types through
[common-type resolution](type-system.md#time-series-guarantees).

A single TSL or TSB argument supplied with the variadic parameter's exact name
binds as one collection. Its items remain available as individual arguments to
resolvers and requirements. A free TSB retains its original scalar arguments
and per-field annotations. Item and field selection stays lazy. Otherwise the
argument follows the parameter's ordinary capture rules.

Passing a record to another parameter with the same capture mode preserves the
original arguments. A forwarded record cannot be combined with additional
arguments in its own pack. The other pack remains independent. Passing a record
to an ordinary TSB parameter materializes the normalized TSB. Positional fields
use their decimal positions as names in that TSB schema.

`pack.as<TSL<...>>()` or `pack.as<TSB<...>>()` exposes the pack as a collection
wiring point. It preserves lazy item selection, references, names,
guarantees, and wiring annotations without copying item values. The result no
longer forwards implicitly as a variadic pack; downstream calls use ordinary
collection argument rules. The original pack remains unchanged and can still
forward its arguments.

`args(bundle)` expands a TSB into positional wiring arguments in schema order.
`kwargs(bundle)` expands it into named wiring arguments. Expanding a free TSB
or a captured variadic pack emits its original arguments, including absent
scalars and per-argument wiring annotations; it does not materialize the TSB.
Expanding another TSB emits its time-series fields. Named fields satisfy fixed parameters
by name before remaining fields enter `var_kwargs`. Expansion happens before
signature resolution.

Resolvers and requirements see fixed arguments, positional arguments, then
named arguments. They do not see the TSB wiring records. Positional captures
use their flat argument indices as names. Named captures cannot reuse a fixed
parameter name.

A node can use the corresponding variadic input declaration:

```cpp
node([](In<TSB<SCHEMA>, var_kwargs> arguments) {
    // Every field is a time series here.
});
```

The node receives one TSB input and sees every field as a time series.
Materialization creates one free TSB node for the complete pack. Time-series
fields alias their inputs. Present scalar fields materialize through `const_`
with the graph's shared start timestamp; absent fields use `nothing`, as in the
TSB projection above. An empty pack materializes as a valid empty TSB at graph
start.

An empty variadic TSL also becomes valid when its materialization node starts.

A nested graph preserves each pack across its boundary. Each captured time
series crosses as a reference. Each captured scalar becomes immutable data in
the inner compiled graph. Free TSB arguments use these same paths. A collection
without retained original arguments crosses as one reference.

A variadic graph or node can be an operator overload. A matching fixed-parameter
overload is preferred over a variadic overload before type specificity is
compared.

The [`map` operator](map.md) accepts positional and named graph arguments through
the same variadic wiring records. Its map options are not part of those records.
