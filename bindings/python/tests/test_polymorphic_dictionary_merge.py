from dataclasses import dataclass

import hgraph as hg
import pytest


@dataclass
@hg.schema
class Request:
    symbol: str


@dataclass
@hg.schema
class Add(Request):
    quantity: int


@dataclass
@hg.schema
class Remove(Request):
    reason: str


def test_merge_keeps_different_derived_dictionary_values():
    @hg.compute_node
    def snapshot(values: hg.TSD[str, hg.TS[hg.Bundle[Request]]]) -> hg.TS[object]:
        return dict(values.value)

    @hg.graph
    def merge_requests(
        adds: hg.TSD[str, hg.TS[hg.Bundle[Request]]],
        removes: hg.TSD[str, hg.TS[hg.Bundle[Request]]],
    ) -> hg.TS[object]:
        return snapshot(hg.operators.merge(adds, removes))

    add = Add("ADD", 2)
    remove = Remove("REMOVE", "expired")
    result = hg.run_graph(
        merge_requests,
        [{"add": add}],
        [{"remove": remove}],
    )[0]
    assert result == {"add": add, "remove": remove}
    assert type(result["add"]) is Add
    assert type(result["remove"]) is Remove


@pytest.mark.xfail(
    raises=ValueError,
    strict=True,
    reason="merge's variadic common-type construction requires compatible declared scalar types",
)
def test_merge_adapts_derived_dictionary_values_to_base_item_type():
    @hg.compute_node
    def snapshot(values: hg.TSD[str, hg.TS[hg.Bundle[Request]]]) -> hg.TS[object]:
        return dict(values.value)

    @hg.graph
    def merge_requests(
        base: hg.TSD[str, hg.TS[hg.Bundle[Request]]],
        removes: hg.TSD[str, hg.TS[hg.Bundle[Remove]]],
    ) -> hg.TS[object]:
        return snapshot(hg.operators.merge(base, removes))

    add = Add("ADD", 2)
    remove = Remove("REMOVE", "expired")
    updated_remove = Remove("REMOVE", "cancelled")
    result = hg.run_graph(
        merge_requests,
        [{"add": add}, None, None],
        [{"remove": remove}, {"remove": updated_remove}, {"remove": hg.REMOVE}],
    )
    assert result == [
        {"add": add, "remove": remove},
        {"add": add, "remove": updated_remove},
        {"add": add},
    ]
    assert type(result[0]["add"]) is Add
    assert type(result[0]["remove"]) is Remove
    assert type(result[1]["remove"]) is Remove


def test_merge_explicitly_casts_add_and_remove_dictionaries_to_request():
    @hg.compute_node
    def snapshot(values: hg.TSD[str, hg.TS[hg.Bundle[Request]]]) -> hg.TS[object]:
        return dict(values.value)

    @hg.graph
    def merge_requests(
        adds: hg.TSD[str, hg.TS[hg.Bundle[Add]]],
        removes: hg.TSD[str, hg.TS[hg.Bundle[Remove]]],
    ) -> hg.TS[object]:
        add_requests = hg.operators.cast[hg.TSD[str, hg.TS[hg.Bundle[Request]]]](adds)
        remove_requests = hg.operators.cast[hg.TSD[str, hg.TS[hg.Bundle[Request]]]](removes)
        return snapshot(hg.operators.merge(add_requests, remove_requests))

    add = Add("ADD", 2)
    remove = Remove("REMOVE", "expired")
    updated_remove = Remove("REMOVE", "cancelled")
    result = hg.run_graph(
        merge_requests,
        [{"add": add}, None, None],
        [{"remove": remove}, {"remove": updated_remove}, {"remove": hg.REMOVE}],
    )

    assert result == [
        {"add": add, "remove": remove},
        {"add": add, "remove": updated_remove},
        {"add": add},
    ]
    assert type(result[0]["add"]) is Add
    assert result[0]["add"].quantity == 2
    assert type(result[0]["remove"]) is Remove
    assert result[0]["remove"].reason == "expired"
    assert type(result[1]["remove"]) is Remove
    assert result[1]["remove"].reason == "cancelled"
