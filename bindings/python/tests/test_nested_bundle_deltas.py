import hgraph as hg


def test_dictionary_of_bundles_applies_inner_dictionary_deltas():
    @hg.schema
    class NestedBundle:
        entries: hg.TSD[str, hg.TS[int]]

    @hg.compute_node
    def emit_nested(tick: hg.TS[int]) -> hg.TSD[str, hg.TSB[NestedBundle]]:
        if tick.value == 0:
            return {"outer": {"entries": {"x": 1, "y": 2}}}
        if tick.value == 1:
            return {"outer": {"entries": {"y": 20}}}
        if tick.value == 2:
            return {"outer": {"entries": {"x": hg.REMOVE}}}
        return {"outer": {"entries": {"z": 30}}}

    @hg.compute_node
    def inspect_nested(
        tick: hg.TS[int], values: hg.TSD[str, hg.TSB[NestedBundle]]
    ) -> hg.TS[object]:
        inner = values["outer"]["entries"]
        delta = inner.delta_value
        return tick.value, dict(delta) if delta is not None else None, dict(inner.value)

    @hg.graph
    def nested_deltas(tick: hg.TS[int]) -> hg.TS[object]:
        return inspect_nested(tick, emit_nested(tick))

    assert hg.run_graph(nested_deltas, [0, 1, 2, 3]) == [
        (0, {"x": 1, "y": 2}, {"x": 1, "y": 2}),
        (1, {"y": 20}, {"x": 1, "y": 20}),
        (2, {"x": hg.REMOVE}, {"y": 20}),
        (3, {"z": 30}, {"y": 20, "z": 30}),
    ]
