import hgraph as hg


def test_mesh_presence_selects_a_mesh_dependency_or_the_fallback():
    @hg.graph
    def mesh_or_fallback(key: hg.TS[int]) -> hg.TS[int]:
        if selected := hg.mesh("prices"):
            return selected[key]
        return key + 100

    @hg.graph
    def leaf(value: hg.TS[int]) -> hg.TS[int]:
        return value

    @hg.graph
    def dependent(value: hg.TS[int]) -> hg.TS[int]:
        return mesh_or_fallback(1)

    @hg.graph
    def branch(key: hg.TS[int], value: hg.TS[int]) -> hg.TS[int]:
        return hg.switch_(key, {1: leaf, 2: dependent}, value)

    @hg.compute_node
    def make_values(trigger: hg.TS[int]) -> hg.TSD[int, hg.TS[int]]:
        return {1: trigger.value, 2: trigger.value * 10}

    @hg.graph
    def graph(trigger: hg.TS[int]) -> hg.TS[int]:
        fallback = mesh_or_fallback(1)
        prices = hg.mesh(branch, make_values(trigger), name="prices", __key_arg__=0)
        return fallback + prices[2]

    assert not hg.mesh()
    assert not hg.mesh("prices")
    assert hg.run_graph(graph, [1, 2]) == [102, 103]


def test_named_mesh_presence_tracks_nested_wiring_scopes():
    @hg.graph
    def inner_branch(value: hg.TS[int]) -> hg.TS[int]:
        assert hg.mesh()
        assert hg.mesh("outer")
        assert hg.mesh("inner")
        assert not hg.mesh("missing")
        return value

    @hg.compute_node
    def make_value(trigger: hg.TS[int]) -> hg.TSD[int, hg.TS[int]]:
        return {1: trigger.value}

    @hg.graph
    def outer_branch(value: hg.TS[int]) -> hg.TS[int]:
        assert hg.mesh("outer")
        assert not hg.mesh("inner")
        inner = hg.mesh(inner_branch, make_value(value), name="inner")
        assert hg.mesh("outer")
        assert not hg.mesh("inner")
        return inner[1]

    @hg.graph
    def graph(trigger: hg.TS[int]) -> hg.TS[int]:
        values = hg.mesh(outer_branch, make_value(trigger), name="outer")
        return values[1]

    assert hg.run_graph(graph, [7]) == [7]
