import pytest
from itertools import count

import hgraph as hg

_option_ids = count()


def test_node_option_parser_uses_node_over_module_default_and_stays_with_lifecycle_hooks():
    option = f"_test_conversion_{next(_option_ids)}"
    selected = []

    def parse(value):
        selected.append(value)
        return hg._PythonScalarConversionContext()

    hg._register_node_option_parser(option, parse)
    module_options = globals().get("__hg_node_options__")
    globals()["__hg_node_options__"] = {option: "module"}
    try:
        @hg.node(**{option: "node"})
        def node_selected(value: int) -> int:
            return value + 1

        globals()["__hg_node_options__"] = {option: "hook_module"}

        @node_selected.start
        def start(value: int) -> None:
            pass

        assert selected == ["node"]
        globals()["__hg_node_options__"] = {option: "module"}

        @hg.node
        def module_selected(value: int) -> int:
            return value + 1

        @hg.graph
        def graph(value: hg.TS[int]) -> hg.TS[int]:
            return node_selected(value) + module_selected(value)

        assert selected == ["node", "module"]
        assert hg.run_graph(graph, [1, 2]) == [4, 6]
    finally:
        if module_options is None:
            globals().pop("__hg_node_options__", None)
        else:
            globals()["__hg_node_options__"] = module_options


def test_invalid_node_option_registration_does_not_consume_the_name():
    option = f"_test_conversion_{next(_option_ids)}"

    with pytest.raises(TypeError, match="parser must return a conversion context"):
        hg._register_node_option_parser(option, lambda value: None, default="native")

    hg._register_node_option_parser(option, lambda value: hg._PythonScalarConversionContext())


def test_extension_node_options_require_the_extension_parser():
    with pytest.raises(TypeError, match="has no registered parser"):

        @hg.compute_node(frame="native")
        def frame_node(value: hg.TS[int]) -> hg.TS[int]:
            return value.value


@pytest.mark.parametrize("name", ["function", "active", "valid", "mode"])
def test_node_option_registration_rejects_names_owned_by_node_decorators(name):
    with pytest.raises(ValueError, match="already used by a node decorator"):
        hg._register_node_option_parser(name, lambda value: hg._PythonScalarConversionContext())
