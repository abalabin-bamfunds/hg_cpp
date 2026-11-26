# Mesh

## Purpose

`mesh(graph, arguments...)` runs one inner runtime graph for each selected key.
It uses the same argument, key-set, key-argument, output, and overload rules as
[`map`](map.md) and preserves [graph output inference](graph-wiring.md#graph-templates).
A branch can also read another branch output by key:

```cpp
auto result = mesh(
    [](auto value, auto dependency_key) {
        return combine(value, mesh()[dependency_key]);
    },
    values, dependencies);
```

`mesh()[key]` is available only while the mesh graph is being wired. The
mesh graph output type determines its type: a graph output `B` makes
`mesh()[key]` a `REF<B>`. Wiring must therefore know `B` before it wires the
selection. A graph signature, an annotated lambda result, or an explicit type
argument can provide it.
If `B` is unresolved when the selection is wired, wiring reports an error.
The graph result can depend on the selection's type, so resolving the selection
from that result would create a recursive type dependency.

A mesh can have a name:

```cpp
auto result = mesh("name"_n = "prices", graph, arguments...);
auto selected = mesh("prices")[key];
```

During wiring, `if (mesh())` tests whether any mesh branch is being wired, and
`if (mesh("prices"))` tests whether that named mesh encloses the current graph.
The check reads the active wiring scopes and does not create a dependency or
require the mesh output type. Python uses the same check with
`if mesh("prices"):`.

`mesh()[key]` selects from the nearest enclosing mesh. `mesh("name")[key]`
selects from the named enclosing mesh. Names must be unique among active
enclosing mesh scopes. Name resolution happens during wiring; runtime selection
does not compare names.

## Dependencies

The key can be a scalar or a scalar-value time series. An invalid time series
key clears that dependency. A changed key replaces the previous dependency.

Depending on a missing key creates its branch. A branch remains present while
its key is in the selected key set or another live branch depends on it. A
branch stops after both conditions become false. Several dependencies on one
branch share its runtime graph and output.

Dependencies persist across outer cycles. A clean dependency branch is not
evaluated again. When a dependency branch has work in the current cycle, mesh
evaluates it before resuming the branch that depends on it. This ordering is
iterative and each branch evaluates at most once in the outer cycle.

When a branch replaces its output reference, its output item notifies each live
dependency node before that node's branch continues in the same outer cycle.

A dependency can occur inside any number of ordinary nested graphs, maps,
switches, and meshes. Each runtime dependency-node instance owns one dependency
edge. Instances of one compiled dependency node therefore depend independently.

A branch cannot select itself, directly or indirectly. Mesh reports the cycle
as a runtime error.

## Captured failures

When [`try_except`](evaluation.md#captured-graph-exceptions) keeps a graph
running after a branch callback fails, mesh invalidates that branch's output
reference. It notifies dependent lookups before their branches resume. A later
successful evaluation revalidates the reference, including when its target is
unchanged.

Branches in nested meshes report failures independently. A failed inner branch
does not invalidate an enclosing branch that handles the missing value and
produces a valid result.

## Lifecycle and scheduling

Mesh compiles the graph once and creates one runtime instance per live key.
Immediate and timed scheduling follow the [nested graph rules](nested-graphs.md#evaluation).

Stopping branches release their dependencies before the dependency branches
stop. Invalidating a dependency key and stopping its dependency node both
deactivate the dependency. The node retains ownership of its dependency edge
until its runtime storage is destroyed. Destruction removes subscribers before
destroying dependency outputs. This preserves reference lifetime across the
stopping cycle.
