import pytest
from dataclasses import dataclass
from typing import Generic, Optional, Type, TypeVar

import hgraph as hg


def test_type_parameter_is_inferred_and_passed_to_a_node_as_a_python_type():
    @hg.compute_node
    def reconstruct[VALUE](value: hg.TS[VALUE], tp: type[VALUE] = hg.AUTO_RESOLVE) -> hg.TS[VALUE]:
        assert tp in (int, float)
        return tp(value.value)

    @hg.graph
    def integer(value: hg.TS[int]) -> hg.TS[int]:
        return reconstruct(value)

    @hg.graph
    def floating(value: hg.TS[float]) -> hg.TS[float]:
        return reconstruct(value)

    assert hg.run_graph(integer, [3, 8]) == [3, 8]
    assert hg.run_graph(floating, [1.5, 2.25]) == [1.5, 2.25]


def test_builtin_type_annotation_is_canonical_after_scalar_alias_registration():
    from hgraph._hg_test_extension import register_double_type

    class Measure:
        def __float__(self):
            return 1.5

    assert register_double_type(Measure)

    @hg.compute_node
    def identity(value: hg.TS[float], tp: type[float] = hg.AUTO_RESOLVE) -> hg.TS[float]:
        assert tp is float
        return tp(value.value)

    @hg.graph
    def graph(value: hg.TS[float]) -> hg.TS[float]:
        return identity(value)

    assert hg.run_graph(graph, [1.5, 2.25]) == [1.5, 2.25]


def test_type_parameter_can_resolve_to_a_time_series_type():
    @hg.graph
    def identity[VALUE](
        value: hg.TS[VALUE],
        tp: type[hg.TS[VALUE]] = hg.AUTO_RESOLVE,
    ) -> hg.TS[VALUE]:
        assert tp == hg.TS[int]
        return value

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[int]:
        return identity(value)

    assert hg.run_graph(graph, [2, 7]) == [2, 7]

    @hg.compute_node
    def return_time_series_type[VALUE](
        value: hg.TS[VALUE], tp: type[hg.TS[VALUE]]
    ) -> hg.TS[VALUE]:
        assert tp == hg.TS[int, hg.final]
        return value.value

    @hg.graph
    def explicit_type_graph[VALUE](
        value: hg.TS[VALUE], tp: type[hg.TS[VALUE]]
    ) -> hg.TS[VALUE]:
        assert tp == hg.TS[int, hg.final]
        return value

    @hg.graph
    def explicit_type_node_graph(value: hg.TS[int]) -> hg.TS[int]:
        return return_time_series_type[int](value, tp=hg.TS[int, hg.final])

    assert hg.run_graph(explicit_type_graph[int], [3, 8], tp=hg.TS[int, hg.final]) == [3, 8]
    assert hg.run_graph(explicit_type_node_graph, [4, 9]) == [4, 9]


def test_nested_type_value_default_resolves_at_graph_and_node_boundaries():
    @hg.schema
    class Record:
        value: hg.TS[int]

    @hg.compute_node
    def count[KEY, SCHEMA: Record](
        value: hg.TSD[KEY, hg.REF[hg.TSB[SCHEMA]]],
        tp: type[hg.TSD[KEY, hg.REF[hg.TSB[SCHEMA]]]] = hg.AUTO_RESOLVE,
    ) -> hg.TS[int]:
        assert tp == hg.TSD[str, hg.REF[hg.TSB[Record]]]
        return len(value)

    @hg.graph
    def inspect[KEY, SCHEMA: Record](
        value: hg.TSD[KEY, hg.REF[hg.TSB[SCHEMA]]],
        tp: type[hg.TSD[KEY, hg.REF[hg.TSB[SCHEMA]]]] = hg.AUTO_RESOLVE,
    ) -> hg.TS[int]:
        assert tp == hg.TSD[str, hg.REF[hg.TSB[Record]]]
        return count(value)

    @hg.graph
    def identity(value: hg.TSB[Record]) -> hg.TSB[Record]:
        return value

    @hg.graph
    def graph(value: hg.TSD[str, hg.TSB[Record]]) -> hg.TS[int]:
        return inspect(hg.map(identity, value))

    assert hg.run_graph(graph, [{"a": {"value": 3}}, {"b": {"value": 7}}]) == [1, 2]


def test_generic_graph_can_be_specialized_by_declared_type_parameter_order():
    @hg.graph
    def identity[VALUE](value: hg.TS[VALUE]) -> hg.TS[VALUE]:
        return value

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[int]:
        return identity[int](value)

    assert hg.run_graph(graph, [2, 7]) == [2, 7]
    assert hg.run_graph(identity[int], [3, 8]) == [3, 8]

    @hg.graph
    def constant_graph() -> hg.TS[int]:
        return identity[int](hg.operators.const_(4))

    assert hg.run_graph(constant_graph) == [4]


def test_explicit_generic_type_arguments_preserve_root_and_contained_references():
    @hg.graph
    def identity[VALUE: hg.TimeSeries](value: VALUE) -> VALUE:
        return value

    @hg.compute_node(active=("trigger",), valid=("trigger",))
    def inspect_reference(
        trigger: hg.TS[bool], reference: hg.REF[hg.TS[int]], target: hg.TS[int]
    ) -> hg.TS[bool]:
        return not reference.valid and not target.valid

    @hg.graph
    def root_reference() -> hg.TS[bool]:
        missing = hg.operators.nothing[hg.REF[hg.TS[int]]]()
        forwarded = identity[hg.REF[hg.TS[int], hg.final]](missing)
        assert forwarded.type_name == "REF<TS<i64>, final>"
        return inspect_reference(hg.operators.const_(True), forwarded, forwarded)

    @hg.graph
    def ordinary_reference_argument() -> hg.TS[bool]:
        missing = hg.operators.nothing[hg.REF[hg.TS[int]]]()
        forwarded = identity[hg.REF[hg.TS[int]]](missing)
        assert forwarded.type_name == "REF<TS<i64>, final>"
        return inspect_reference(hg.operators.const_(True), forwarded, forwarded)

    @hg.graph
    def contained_reference() -> hg.TSL[hg.REF[hg.TS[int]], 1]:
        missing = hg.operators.nothing[hg.TSL[hg.REF[hg.TS[int]], 1]]()
        forwarded = identity[hg.TSL[hg.REF[hg.TS[int]], 1, hg.final]](missing)
        assert forwarded.type_name == "TSL<REF<TS<i64>, final>, 1, final>"
        return forwarded

    assert hg.run_graph(root_reference) == [True]
    assert hg.run_graph(ordinary_reference_argument) == [True]
    assert hg.run_graph(contained_reference, capture_output=False) is None


def test_multiple_generic_graph_parameters_use_python_declaration_order():
    @hg.graph
    def select[VALUE, KEY](key: hg.TS[KEY], value: hg.TS[VALUE]) -> hg.TS[KEY]:
        return key

    @hg.graph
    def graph(key: hg.TS[int], value: hg.TS[str]) -> hg.TS[int]:
        return select[str, int](key, value)

    assert hg.run_graph(graph, [4, 9], ["a", "b"]) == [4, 9]
    assert hg.run_graph(select[str, int], [4, 9], ["a", "b"]) == [4, 9]


def test_type_parameter_is_inferred_from_a_type_value():
    @hg.graph
    def zero[VALUE](tp: type[VALUE] = hg.AUTO_RESOLVE) -> hg.TS[VALUE]:
        return hg.operators.const_(tp(0))

    @hg.graph
    def graph() -> hg.TS[float]:
        return zero(float)

    assert hg.run_graph(graph) == [0.0]


def test_explicit_type_parameter_resolves_an_output_with_no_typed_inputs():
    @hg.graph
    def zero[VALUE](tp: type[VALUE] = hg.AUTO_RESOLVE) -> hg.TS[VALUE]:
        return hg.operators.const_(tp(0))

    @hg.graph
    def graph() -> hg.TS[float]:
        return zero[float]()

    assert hg.run_graph(graph) == [0.0]


def test_typing_type_annotation_accepts_python_type_arguments():
    @hg.graph
    def zero[VALUE](tp: Type[VALUE] = hg.AUTO_RESOLVE) -> hg.TS[VALUE]:
        return hg.operators.const_(tp(0))

    @hg.graph
    def graph() -> hg.TS[int]:
        return zero(int)

    assert hg.run_graph(graph) == [0]


def test_generic_node_specializations_keep_distinct_types_in_one_graph():
    @hg.compute_node
    def identity[VALUE](value: hg.TS[VALUE]) -> hg.TS[VALUE]:
        return value.value

    @hg.compute_node
    def pair(left: hg.TS[int], right: hg.TS[float]) -> hg.TS[tuple[int, float]]:
        return left.value, right.value

    @hg.graph
    def graph(integer: hg.TS[int], floating: hg.TS[float]) -> hg.TS[tuple[int, float]]:
        return pair(identity[int](integer), identity[float](floating))

    assert hg.run_graph(graph, [1, 2], [1.5, 2.5]) == [(1, 1.5), (2, 2.5)]


def test_plain_node_specialization_accepts_scalar_and_time_series_inputs():
    @hg.node
    def identity[VALUE](value: VALUE) -> VALUE:
        return value

    @hg.graph
    def scalar() -> hg.TS[int]:
        return identity[int](3)

    @hg.graph
    def time_series(value: hg.TS[float]) -> hg.TS[float]:
        return identity[float](value)

    assert hg.run_graph(scalar) == [3]
    assert hg.run_graph(time_series, [1.25, 2.5]) == [1.25, 2.5]


def test_schema_type_argument_uses_the_scalar_schema_type():
    @hg.schema
    class Record:
        value: int

    @hg.compute_node
    def reconstruct[VALUE](value: hg.TS[VALUE], tp: type[VALUE] = hg.AUTO_RESOLVE) -> hg.TS[VALUE]:
        assert tp is Record
        return tp(value.value.value)

    @hg.graph
    def graph(value: hg.TS[Record]) -> hg.TS[Record]:
        return reconstruct[Record](value)

    assert [item.value for item in hg.run_graph(graph, [Record(4), Record(9)])] == [4, 9]


def test_type_values_can_vary_across_ticks_with_one_graph_topology():
    class Instrument:
        pass

    class Equity(Instrument):
        pass

    @hg.compute_node
    def identity(value: hg.TS[type[Instrument]]) -> hg.TS[type[Instrument]]:
        return value.value

    @hg.graph
    def graph(value: hg.TS[type[Instrument]]) -> hg.TS[type[Instrument]]:
        return identity(value)

    assert hg.run_graph(graph, [Instrument, Equity]) == [Instrument, Equity]


def test_type_values_in_schema_fields_can_vary_across_ticks():
    class Instrument:
        pass

    class Equity(Instrument):
        pass

    @hg.schema
    class Record:
        instrument_type: type[Instrument]

    @hg.compute_node
    def name(value: hg.TS[Record]) -> hg.TS[str]:
        return value.value.instrument_type.__name__

    @hg.graph
    def graph(value: hg.TS[Record]) -> hg.TS[str]:
        return name(value)

    assert hg.run_graph(
        graph,
        [Record(instrument_type=Instrument), Record(instrument_type=Equity)],
    ) == ["Instrument", "Equity"]


def test_type_values_reject_descriptors_outside_the_declared_type():
    class Instrument:
        pass

    @hg.graph
    def graph(value: hg.TS[type[Instrument]]) -> hg.TS[type[Instrument]]:
        return value

    with pytest.raises((TypeError, ValueError)):
        hg.run_graph(graph, [str])


def test_type_values_can_be_generic_aliases():
    ITEM = TypeVar("ITEM")

    class Box(Generic[ITEM]):
        pass

    @hg.compute_node
    def identity(value: hg.TS[type[Box[int]]]) -> hg.TS[type[Box[int]]]:
        return value.value

    @hg.graph
    def graph(value: hg.TS[type[Box[int]]]) -> hg.TS[type[Box[int]]]:
        return identity(value)

    assert hg.run_graph(graph, [Box[int], Box[int]]) == [Box[int], Box[int]]


def test_type_values_and_generic_aliases_are_single_inputs():
    ITEM = TypeVar("ITEM")

    class Instrument:
        pass

    class Box(Generic[ITEM]):
        pass

    @hg.graph
    def class_graph(value: hg.TS[type[Instrument]]) -> hg.TS[type[Instrument]]:
        return value

    @hg.graph
    def generic_alias_graph(value: hg.TS[type[Box[int]]]) -> hg.TS[type[Box[int]]]:
        return value

    assert hg.run_graph(class_graph, Instrument) == [Instrument]
    assert hg.run_graph(generic_alias_graph, Box[int]) == [Box[int]]


def test_parameterized_python_types_are_invariant_in_generic_arguments():
    ITEM = TypeVar("ITEM")

    class Base:
        pass

    class Derived(Base):
        pass

    class Box(Generic[ITEM]):
        pass

    @hg.graph
    def graph(value: hg.TS[type[Box[Base]]]) -> hg.TS[type[Box[Base]]]:
        return value

    with pytest.raises((TypeError, ValueError)):
        hg.run_graph(graph, [Box[Derived]])


def test_pep604_optional_annotations_remain_optional_scalar_types():
    assert hg._native_type(int | None).accepts_absent_scalar
    with pytest.raises(TypeError, match="unsupported union annotation"):
        hg._native_type(int | str)
    with pytest.raises(TypeError, match="unsupported union annotation"):
        hg._native_type(int | str | None)


def test_non_dataclass_generic_python_objects_keep_their_specialization():
    ITEM = TypeVar("ITEM")

    class Box(Generic[ITEM]):
        def __init__(self, value: ITEM):
            self.value = value

    @hg.compute_node
    def unwrap(value: hg.TS[Box[int]]) -> hg.TS[int]:
        return value.value.value

    @hg.graph
    def graph(value: hg.TS[Box[int]]) -> hg.TS[int]:
        return unwrap(value)

    assert hg.run_graph(graph, [Box(3), Box(8)]) == [3, 8]


def test_special_generic_alias_with_concrete_arguments_is_a_native_type():
    from typing import _SpecialGenericAlias, get_args, get_origin

    class Instrument:
        pass

    class Expression:
        def __class_getitem__(cls, parameters):
            arguments, result = parameters
            arguments = tuple(arguments)
            return _SpecialGenericAlias(cls, len(arguments) + 1)[(*arguments, result)]

    expression_type = Expression[[Instrument], str]
    expression_without_result = Expression[[Instrument], type(None)]

    assert get_origin(expression_type) is Expression
    assert get_args(expression_type) == (Instrument, str)
    assert expression_type.__parameters__ == ()
    assert hg._native_type(expression_type).python_type is expression_type
    assert hg._native_type(expression_without_result).python_type is expression_without_result


def test_generic_dataclass_type_argument_keeps_its_python_alias():
    ITEM = TypeVar("ITEM")

    @dataclass(frozen=True)
    class Box(Generic[ITEM]):
        value: ITEM

    @hg.compute_node
    def reconstruct[VALUE](value: hg.TS[VALUE], tp: type[VALUE] = hg.AUTO_RESOLVE) -> hg.TS[VALUE]:
        assert tp == Box[int]
        return value.value

    @hg.graph
    def graph(value: hg.TS[Box[int]]) -> hg.TS[Box[int]]:
        return reconstruct[Box[int]](value)

    assert hg.run_graph(graph, [Box(4), Box(9)]) == [Box(4), Box(9)]


def test_resolving_a_custom_generic_alias_preserves_its_python_type_value():
    from typing import _SpecialGenericAlias

    ITEM = TypeVar("ITEM")

    class Instrument:
        pass

    class Expression:
        def __class_getitem__(cls, parameters):
            arguments, result = parameters
            arguments = tuple(arguments)
            return _SpecialGenericAlias(cls, len(arguments) + 1)[(*arguments, result)]

    expected_type = Expression[[Instrument], str]

    @hg.compute_node
    def reconstruct[VALUE](value: hg.TS[VALUE], tp: type[VALUE] = hg.AUTO_RESOLVE) -> hg.TS[VALUE]:
        assert tp == expected_type
        return value.value

    @hg.graph
    def graph[ITEM](value: hg.TS[Expression[[ITEM], str]]) -> hg.TS[Expression[[ITEM], str]]:
        return reconstruct(value)

    expression = Expression()
    assert hg.run_graph(graph[Instrument], [expression]) == [expression]


def test_registered_scalar_mapping_takes_precedence_for_generic_aliases():
    from hgraph._hg_test_extension import register_double_type

    ITEM = TypeVar("ITEM")

    class Measure(Generic[ITEM]):
        pass

    assert register_double_type(Measure)
    assert hg._native_type(Measure[int]).python_type is float


def test_type_value_reconstructs_dictionary_and_tuple_aliases():
    @hg.compute_node
    def dictionary[VALUE](value: hg.TS[VALUE], tp: type[VALUE] = hg.AUTO_RESOLVE) -> hg.TS[VALUE]:
        assert tp == dict[int, str]
        return tp(value.value)

    @hg.compute_node
    def tuple_value[VALUE](value: hg.TS[VALUE], tp: type[VALUE] = hg.AUTO_RESOLVE) -> hg.TS[VALUE]:
        assert tp == tuple[int, ...]
        return tp(value.value)

    @hg.compute_node
    def fixed_tuple[VALUE](value: hg.TS[VALUE], tp: type[VALUE] = hg.AUTO_RESOLVE) -> hg.TS[VALUE]:
        assert tp == tuple[int, str]
        return tp(value.value)

    @hg.compute_node
    def frozen_set[VALUE](value: hg.TS[VALUE], tp: type[VALUE] = hg.AUTO_RESOLVE) -> hg.TS[VALUE]:
        assert tp == frozenset[int]
        return tp(value.value)

    @hg.graph
    def dictionary_graph(value: hg.TS[dict[int, str]]) -> hg.TS[dict[int, str]]:
        return dictionary(value)

    @hg.graph
    def tuple_graph(value: hg.TS[tuple[int, ...]]) -> hg.TS[tuple[int, ...]]:
        return tuple_value(value)

    @hg.graph
    def fixed_tuple_graph(value: hg.TS[tuple[int, str]]) -> hg.TS[tuple[int, str]]:
        return fixed_tuple(value)

    @hg.graph
    def frozen_set_graph(value: hg.TS[frozenset[int]]) -> hg.TS[frozenset[int]]:
        return frozen_set(value)

    assert hg.run_graph(dictionary_graph, [{1: "a"}]) == [{1: "a"}]
    assert hg.run_graph(tuple_graph, [(1, 2)]) == [(1, 2)]
    assert hg.run_graph(fixed_tuple_graph, [(1, "a")]) == [(1, "a")]
    assert hg.run_graph(frozen_set_graph, [frozenset({1, 2})]) == [frozenset({1, 2})]


def test_operator_type_value_resolves_auto_resolve_after_explicit_specialization():
    VALUE = TypeVar("VALUE")

    @hg.operator(type_params=(VALUE,))
    def reconstruct(value: hg.TS[VALUE], tp: type[VALUE] = hg.AUTO_RESOLVE) -> hg.TS[VALUE]: ...

    @reconstruct.overload
    @hg.compute_node
    def reconstruct_impl(value: hg.TS[VALUE], tp: type[VALUE] = hg.AUTO_RESOLVE) -> hg.TS[VALUE]:
        return tp(value.value)

    @hg.graph
    def graph(value: hg.TS[float]) -> hg.TS[float]:
        return reconstruct[float](value)

    assert hg.run_graph(graph, [1.25, 2.5]) == [1.25, 2.5]


def test_operator_selected_compute_node_uses_type_and_scalar_defaults_and_accepts_overrides():
    VALUE = TypeVar("VALUE")

    @hg.operator(type_params=(VALUE,))
    def construct(
        value: hg.TS[VALUE], tp: type[VALUE] = hg.AUTO_RESOLVE, offset: int = 2
    ) -> hg.TS[VALUE]: ...

    @construct.overload
    @hg.compute_node
    def construct_impl(
        value: hg.TS[VALUE], tp: type[VALUE] = hg.AUTO_RESOLVE, offset: int = 2
    ) -> hg.TS[VALUE]:
        return tp(value.value + offset)

    @hg.graph
    def use_defaults(value: hg.TS[int]) -> hg.TS[int]:
        return construct(value)

    @hg.graph
    def override_defaults(value: hg.TS[float]) -> hg.TS[float]:
        return construct(value, tp=float, offset=4)

    assert hg.run_graph(use_defaults, [3, 8]) == [5, 10]
    assert hg.run_graph(override_defaults, [1.5, 2.5]) == [5.5, 6.5]


def test_generic_operator_uses_declared_type_parameter_order_for_output_only_specialization():
    @hg.operator
    def zero[VALUE](tp: type[VALUE] = hg.AUTO_RESOLVE) -> hg.TS[VALUE]: ...

    VALUE = zero.function.__type_params__[0]

    @zero.overload
    @hg.source_node
    def zero_impl(tp: type[VALUE] = hg.AUTO_RESOLVE) -> hg.TS[VALUE]:
        return tp(0)

    @hg.graph
    def graph() -> hg.TS[float]:
        return zero[float]()

    assert hg.run_graph(graph) == [0.0]


def test_dispatch_accepts_a_generic_pep695_signature_directly():
    class Base:
        pass

    class Derived(Base):
        pass

    def _pricing_model[VALUE: Base](value: hg.TS[VALUE]) -> hg.TS[VALUE]:
        return value

    @hg.compute_node
    def base(value: hg.TS[Base]) -> hg.TS[Base]:
        return value.value

    @hg.compute_node
    def derived(value: hg.TS[Derived]) -> hg.TS[Derived]:
        return value.value

    pricing_model = hg.dispatch(_pricing_model, [base, derived])

    @hg.graph
    def graph(value: hg.TS[Base]) -> hg.TS[Base]:
        return pricing_model(value)

    base_value = Base()
    derived_value = Derived()
    assert hg.run_graph(graph, [base_value, derived_value]) == [base_value, derived_value]


def test_dispatch_preserves_output_only_generic_specialization():
    class Base:
        def __init__(self, value: int):
            self.value = value

    class Derived(Base):
        pass

    def _pricing_model[PRICE](value: hg.TS[Base]) -> hg.TS[PRICE]:
        ...

    PRICE = _pricing_model.__type_params__[0]

    @hg.compute_node
    def implementation(value: hg.TS[Base]) -> hg.TS[float]:
        return float(value.value.value + 1)

    pricing_model = hg.dispatch(_pricing_model, [implementation])

    @hg.graph
    def graph(value: hg.TS[Base]) -> hg.TS[float]:
        return pricing_model[float](value)

    assert hg.run_graph(graph, [Base(2), Derived(7)]) == [3.0, 8.0]


def test_type_value_can_precede_its_inference_source():
    @hg.compute_node
    def reconstruct[VALUE](tp: type[VALUE], value: hg.TS[VALUE]) -> hg.TS[VALUE]:
        assert tp is int
        return tp(value.value)

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[int]:
        return reconstruct(tp=hg.AUTO_RESOLVE, value=value)

    assert hg.run_graph(graph, [2, 6]) == [2, 6]


def test_specialized_generic_optional_default_resolves_before_scalar_conversion():
    @hg.graph
    def add[VALUE](value: hg.TS[VALUE], offset: VALUE | None = None) -> hg.TS[VALUE]:
        return value if offset is None else value + offset

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[int]:
        return add[int](value, offset=2)

    assert hg.run_graph(graph, [3, 8]) == [5, 10]


def test_map_resolves_a_generic_optional_none_default_from_each_mapped_input():
    @hg.graph
    def add[VALUE](value: hg.TS[VALUE], offset: VALUE | None = None) -> hg.TS[VALUE]:
        return value if offset is None else value + offset

    @hg.graph
    def graph(values: hg.TSD[int, hg.TS[int]]) -> hg.TS[int]:
        return hg.map(add, values)[1]

    assert hg.run_graph(graph, [{1: 3, 2: 8}]) == [3]


def test_legacy_specialization_preserves_an_untyped_optional_default():
    VALUE = TypeVar("VALUE")

    @hg.graph
    def add(value: hg.TS[VALUE], offset: VALUE | None = None) -> hg.TS[VALUE]:
        return value if offset is None else value + offset

    @hg.graph
    def graph(value: hg.TS[int]) -> hg.TS[int]:
        return add[hg.TS[int], int](value)

    assert hg.run_graph(graph, [3, 8]) == [3, 8]


def test_specialized_output_only_graph_keeps_type_argument_in_switch():
    @hg.graph
    def zero[VALUE]() -> hg.TS[VALUE]:
        return hg.operators.const_(0.0)

    @hg.graph
    def graph(key: hg.TS[int]) -> hg.TS[float]:
        return hg.switch_(key, {1: zero[float]})

    assert hg.run_graph(graph, [1]) == [0.0]


def test_map_uses_a_graph_type_value_default():
    @hg.graph
    def reconstruct[VALUE](value: hg.TS[VALUE], tp: type[VALUE] = hg.AUTO_RESOLVE) -> hg.TS[VALUE]:
        return value + tp(0)

    @hg.graph
    def graph(values: hg.TSD[int, hg.TS[int]]) -> hg.TS[int]:
        return hg.map(reconstruct, values)[1]

    assert hg.run_graph(graph, [{1: 3, 2: 8}]) == [3]


def test_switch_uses_a_graph_type_value_default():
    @hg.graph
    def reconstruct[VALUE](value: hg.TS[VALUE], tp: type[VALUE] = hg.AUTO_RESOLVE) -> hg.TS[VALUE]:
        return value + tp(0)

    @hg.graph
    def graph(key: hg.TS[int], value: hg.TS[int]) -> hg.TS[int]:
        return hg.switch_(key, {1: reconstruct}, value)

    assert hg.run_graph(graph, [1, 1], [3, 8]) == [3, 8]


def test_switch_uses_a_default_for_an_output_only_specialized_graph():
    @hg.graph
    def constant[VALUE](tp: type[VALUE] = hg.AUTO_RESOLVE) -> hg.TS[VALUE]:
        return hg.operators.const_(tp(7))

    @hg.graph
    def graph(key: hg.TS[int]) -> hg.TS[float]:
        return hg.switch_(key, {1: constant[float]})

    assert hg.run_graph(graph, [1]) == [7.0]


def test_concrete_type_default_override_and_legacy_specialization():
    VALUE = TypeVar("VALUE")

    @hg.graph
    def reconstruct(value: hg.TS[VALUE], tp: type[VALUE] = int) -> hg.TS[VALUE]:
        return value + tp(0)

    @hg.graph
    def use_default(values: hg.TSD[int, hg.TS[int]]) -> hg.TS[int]:
        return hg.map(reconstruct[hg.TS[int], type[int]], values)[1]

    @hg.graph
    def override_default(values: hg.TSD[int, hg.TS[float]]) -> hg.TS[float]:
        return hg.map(reconstruct, values, tp=float)[1]

    assert hg.run_graph(use_default, [{1: 3, 2: 8}]) == [3]
    assert hg.run_graph(override_default, [{1: 1.5, 2: 2.5}]) == [1.5]


def test_reduce_uses_a_graph_type_value_default():
    @hg.graph
    def add[VALUE](
        left: hg.TS[VALUE], right: hg.TS[VALUE], tp: type[VALUE] = hg.AUTO_RESOLVE
    ) -> hg.TS[VALUE]:
        assert tp is int
        return left + right

    @hg.graph
    def graph(values: hg.TSD[int, hg.TS[int]]) -> hg.TS[int]:
        return hg.reduce(add, values)

    assert hg.run_graph(graph, [{1: 3, 2: 4, 3: 8}]) == [15]


def test_specialized_graph_in_switch_rejects_conflicting_argument_type():
    @hg.graph
    def identity[VALUE](value: hg.TS[VALUE]) -> hg.TS[VALUE]:
        return value

    @hg.graph
    def graph(key: hg.TS[int], value: hg.TS[str]) -> hg.TS[str]:
        return hg.switch_(key, {1: identity[int]}, value)

    with pytest.raises(RuntimeError, match="generic type"):
        hg.run_graph(graph, [1], ["value"])


def test_resolved_type_parameter_rejects_a_conflicting_explicit_type():
    @hg.compute_node
    def reconstruct[VALUE](value: hg.TS[VALUE], tp: type[VALUE] = hg.AUTO_RESOLVE) -> hg.TS[VALUE]:
        return tp(value.value)

    @hg.graph
    def invalid(value: hg.TS[float]) -> hg.TS[float]:
        return reconstruct(value, tp=int)

    with pytest.raises((TypeError, ValueError)):
        hg.run_graph(invalid, [1.5])


def test_unresolved_auto_resolve_type_parameter_is_rejected():
    @hg.graph
    def zero[VALUE](tp: type[VALUE] = hg.AUTO_RESOLVE) -> hg.TS[VALUE]:
        return hg.operators.const_(tp(0))

    with pytest.raises((TypeError, ValueError)):
        hg.run_graph(zero)


def test_type_argument_cannot_include_annotation_modifiers():
    @hg.graph
    def identity[VALUE](value: hg.TS[VALUE]) -> hg.TS[VALUE]:
        return value

    with pytest.raises(TypeError, match="annotation modifiers"):
        identity[hg.Annotated[int, hg.final]]


def test_type_value_rejects_annotation_modifiers():
    @hg.compute_node
    def construct[VALUE](tp: type[VALUE]) -> hg.TS[VALUE]:
        return tp(1)

    @hg.graph
    def graph() -> hg.TS[int]:
        return construct[int](tp=Optional[int])

    with pytest.raises(TypeError, match="annotation modifiers"):
        hg.run_graph(graph)


def test_whole_time_series_type_argument_preserves_its_root_guarantee():
    @hg.graph
    def forward[SERIES: hg.TimeSeries](value: SERIES) -> SERIES:
        return value

    @hg.compute_node
    def finalize(value: hg.TS[int]) -> hg.TS[int, hg.final]:
        return value.value

    @hg.graph
    def source() -> hg.TS[int, hg.final]:
        return forward[hg.TS[int, hg.final]](finalize(hg.operators.const_(4)))

    assert hg.run_graph(source) == [4]


def test_whole_time_series_specialization_rejects_a_weaker_source_guarantee():
    @hg.graph
    def forward[SERIES: hg.TimeSeries](value: SERIES) -> SERIES:
        return value

    @hg.graph
    def source(value: hg.TS[int]) -> hg.TS[int]:
        return forward[hg.TS[int, hg.final]](value)

    with pytest.raises(ValueError, match="generic type"):
        hg.run_graph(source, [4, 7])


def test_schema_type_argument_resolves_from_a_time_series_schema_input():
    @hg.schema
    class Quote:
        price: int

    @hg.schema
    class Trade:
        size: int

    SCHEMA = TypeVar("SCHEMA", Quote, Trade)

    @hg.graph
    def identity(value: hg.TSB[SCHEMA], tp: type[SCHEMA] = hg.AUTO_RESOLVE) -> hg.TSB[SCHEMA]:
        assert tp is Quote
        return value

    @hg.graph
    def automatic(value: hg.TSB[Quote]) -> hg.TSB[Quote]:
        return identity(value)

    @hg.graph
    def explicit(value: hg.TSB[Quote]) -> hg.TSB[Quote]:
        return identity(value, Quote)

    @hg.graph
    def conflicting(value: hg.TSB[Quote]) -> hg.TSB[Quote]:
        return identity(value, Trade)

    @hg.graph
    def reversed(value_type: type[SCHEMA], value: hg.TSB[SCHEMA]) -> hg.TSB[SCHEMA]:
        assert value_type is Quote
        return value

    @hg.graph
    def reversed_input(value: hg.TSB[Quote]) -> hg.TSB[Quote]:
        return reversed(Quote, value)

    rows = [{"price": 3}, {"price": 8}]
    assert hg.run_graph(automatic, rows) == rows
    assert hg.run_graph(explicit, rows) == rows
    assert hg.run_graph(reversed_input, rows) == rows
    with pytest.raises((TypeError, ValueError), match="generic type"):
        hg.run_graph(conflicting, rows)


def test_schema_type_argument_reverse_conversion_uses_first_native_schema_class():
    from hgraph._hg_test_extension import export_duplicate_native_tsb_schema

    class FirstPythonClass:
        pass

    class SecondPythonClass:
        pass

    export_duplicate_native_tsb_schema(FirstPythonClass)
    export_duplicate_native_tsb_schema(SecondPythonClass)
    SCHEMA = TypeVar("SCHEMA", FirstPythonClass, SecondPythonClass)

    @hg.compute_node
    def schema_class_name(value: hg.TSB[SCHEMA], tp: type[SCHEMA]) -> hg.TS[str]:
        return tp.__name__

    @hg.graph
    def graph(value: hg.TSB[SecondPythonClass]) -> hg.TS[str]:
        return schema_class_name(value, SecondPythonClass)

    assert hg.run_graph(graph, [{"value": 3}]) == ["FirstPythonClass"]


def test_generic_schema_type_argument_resolves_from_a_time_series_schema_input():
    ITEM = TypeVar("ITEM")

    @hg.schema
    class Box(Generic[ITEM]):
        value: ITEM

    SCHEMA = TypeVar("SCHEMA", bound=Box)

    @hg.graph
    def identity(value: hg.TSB[SCHEMA], tp: type[SCHEMA] = hg.AUTO_RESOLVE) -> hg.TSB[SCHEMA]:
        assert tp is Box[int]
        return value

    @hg.graph
    def concrete(value: hg.TSB[Box[int]]) -> hg.TSB[Box[int]]:
        return identity(value)

    rows = [{"value": 5}, {"value": 9}]
    assert hg.run_graph(concrete, rows) == rows


def test_bounded_schema_type_argument_auto_resolves_to_a_derived_schema():
    @hg.schema
    class Base:
        value: int

    @hg.schema
    class Derived(Base):
        extra: int

    SCHEMA = TypeVar("SCHEMA", bound=Base)

    @hg.graph
    def identity(value: hg.TSB[SCHEMA], tp: type[SCHEMA] = hg.AUTO_RESOLVE) -> hg.TSB[SCHEMA]:
        assert tp is Derived
        return value

    @hg.graph
    def concrete(value: hg.TSB[Derived]) -> hg.TSB[Derived]:
        return identity(value)

    rows = [{"value": 5, "extra": 9}]
    assert hg.run_graph(concrete, rows) == rows


def test_time_series_schema_with_time_series_fields_has_a_python_type_annotation():
    @hg.schema
    class QuoteWithSeries:
        price: hg.TS[int]

    SCHEMA = TypeVar("SCHEMA", bound=QuoteWithSeries)

    @hg.graph
    def identity(value: hg.TSB[SCHEMA], tp: type[SCHEMA] = hg.AUTO_RESOLVE) -> hg.TSB[SCHEMA]:
        assert tp is QuoteWithSeries
        return value

    @hg.graph
    def concrete(value: hg.TSB[QuoteWithSeries]) -> hg.TSB[QuoteWithSeries]:
        return identity(value)

    rows = [{"price": 3}, {"price": 8}]
    assert hg.run_graph(concrete, rows) == rows
