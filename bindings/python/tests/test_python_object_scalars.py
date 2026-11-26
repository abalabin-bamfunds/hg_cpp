import pytest

import hgraph as hg
from hgraph._hg_test_extension import (
    can_convert_python_type,
    copy_release_python_scalar_without_gil,
    native_concrete_type_name,
    python_type_supports_value_covariance,
)


def test_python_objects_keep_identity_through_base_typed_time_series():
    class Base:
        pass

    class Derived(Base):
        pass

    value = Derived()

    # Register the derived class first; its bases must still resolve to the same scalar types.
    @hg.graph
    def derived_to_base(value: hg.TS[Derived]) -> hg.TS[Base]:
        return value

    @hg.graph
    def base_to_base(value: hg.TS[Base]) -> hg.TS[Base]:
        return value

    assert hg.run_graph(derived_to_base, [value])[0] is value
    assert hg.run_graph(base_to_base, [value])[0] is value


def test_python_object_defaults_resolve_inside_list_and_bundle_scalars():
    class Value:
        pass

    @hg.schema
    class Record:
        value: Value

    first = Value()
    second = Value()
    record = Record(first)

    @hg.graph
    def list_identity(value: hg.TS[tuple[Value, ...]]) -> hg.TS[tuple[Value, ...]]:
        return value

    @hg.graph
    def bundle_identity(value: hg.TS[hg.Bundle[Record]]) -> hg.TS[hg.Bundle[Record]]:
        return value

    assert hg.run_graph(list_identity, [(first, second)]) == [(first, second)]
    result = hg.run_graph(bundle_identity, [record])
    assert type(result[0]) is Record
    assert result[0].value is first


def test_python_object_mapping_values_preserve_builtin_and_generic_identity():
    class Base:
        pass

    class Derived(Base):
        pass

    class Box[VALUE]:
        def __init__(self, value):
            self.value = value

    price = 1.25
    derived = Derived()
    generic = Box[int](7)
    values = {"price": price, "derived": derived, "generic": generic}

    @hg.graph
    def mapping_identity(value: hg.TS[dict[str, object]]) -> hg.TS[dict[str, object]]:
        return value

    @hg.graph
    def native_float(value: hg.TS[float]) -> hg.TS[float]:
        return value + 1.0

    @hg.graph
    def derived_type(value: hg.TS[dict[str, object]]) -> hg.TS[str]:
        return native_concrete_type_name(value["derived"])

    result = hg.run_graph(mapping_identity, [values])[0]
    assert result["price"] is price
    assert result["derived"] is derived
    assert result["generic"] is generic
    assert hg.run_graph(native_float, [price]) == [2.25]
    assert hg.run_graph(derived_type, [values]) == ["Derived"]


def test_python_object_mapping_values_reach_object_nodes_and_outputs():
    price = 1.25

    @hg.compute_node
    def select_price(value: hg.TS[dict[str, object]]) -> hg.TS[object]:
        return value.value["price"]

    @hg.graph
    def graph(value: hg.TS[dict[str, object]]) -> hg.TS[object]:
        return select_price(value)

    assert hg.run_graph(graph, [{"price": price}])[0] is price


def test_python_object_mapping_rejects_incompatible_concrete_values():
    class Price:
        pass

    @hg.graph
    def graph(value: hg.TS[dict[str, Price]]) -> hg.TS[dict[str, Price]]:
        return value

    with pytest.raises(TypeError, match="not an instance of the annotated scalar class"):
        hg.run_graph(graph, [{"price": 1.25}])


def test_python_object_scalar_types_report_value_covariance():
    class Base:
        pass

    class Derived(Base):
        pass

    assert python_type_supports_value_covariance(Base)
    assert python_type_supports_value_covariance(Derived)
    assert not python_type_supports_value_covariance(int)


def test_type_operator_reports_concrete_python_object_classes_from_base_typed_input():
    class Base:
        pass

    class DerivedA(Base):
        pass

    class DerivedB(Base):
        pass

    @hg.graph
    def graph(value: hg.TS[Base]) -> hg.TS[str]:
        return native_concrete_type_name(value)

    assert hg.run_graph(graph, [DerivedA(), DerivedA(), DerivedB(), Base()]) == [
        "DerivedA",
        "DerivedA",
        "DerivedB",
        "Base",
    ]


def test_type_operator_reports_concrete_dataclass_schema_from_base_typed_input():
    @hg.schema
    class BaseRecord:
        value: int

    @hg.schema
    class DerivedRecord(BaseRecord):
        extra: int

    @hg.graph
    def graph(value: hg.TS[hg.Bundle[BaseRecord]]) -> hg.TS[str]:
        return native_concrete_type_name(value)

    assert hg.run_graph(graph, [DerivedRecord(1, 2), DerivedRecord(2, 3), BaseRecord(4)]) == [
        "DerivedRecord",
        "DerivedRecord",
        "BaseRecord",
    ]


def test_python_object_scalars_support_multiple_inheritance():
    class Left:
        pass

    class Right:
        pass

    class Derived(Left, Right):
        pass

    value = Derived()

    @hg.graph
    def as_left(value: hg.TS[Derived]) -> hg.TS[Left]:
        return value

    @hg.graph
    def as_right(value: hg.TS[Derived]) -> hg.TS[Right]:
        return value

    assert hg.run_graph(as_left, [value])[0] is value
    assert hg.run_graph(as_right, [value])[0] is value


def test_object_annotation_accepts_a_previously_registered_python_class():
    class Value:
        pass

    assert can_convert_python_type(Value)

    @hg.graph
    def graph(value: hg.TS[object]) -> hg.TS[object]:
        return value

    value = Value()
    assert hg.run_graph(graph, hg.ticks([value]))[0] is value


def test_run_graph_uses_registered_object_types_to_classify_iterable_values():
    class Base:
        pass

    class Derived(Base):
        pass

    @hg.graph
    def base_values(value: hg.TS[Base]) -> hg.TS[Base]:
        return value

    @hg.graph
    def object_values(value: hg.TS[object]) -> hg.TS[object]:
        return value

    derived = [Derived(), Derived()]
    list_value = [1, 2]

    assert hg.run_graph(base_values, derived) == derived
    assert hg.run_graph(object_values, list_value) == [list_value]
    assert hg.run_graph(object_values, hg.ticks([list_value, [3, 4]])) == [list_value, [3, 4]]


def test_can_from_python_recognizes_python_object_and_builtin_scalar_types():
    class Value:
        pass

    assert can_convert_python_type(Value)
    assert can_convert_python_type(int)


def test_python_object_constants_copy_without_changing_identity():
    class Value:
        pass

    value = Value()

    @hg.graph
    def graph() -> hg.TS[Value]:
        return hg.operators.const_(value)

    assert hg.run_graph(graph)[0] is value


def test_python_object_reference_copy_and_final_release_do_not_need_the_gil():
    class Value:
        pass

    value = Value()
    assert copy_release_python_scalar_without_gil(value)
    assert type(value) is Value


def test_python_node_returning_none_produces_no_tick_for_object_scalars():
    class Value:
        pass

    value = Value()

    @hg.compute_node
    def maybe(trigger: hg.TS[int]) -> hg.TS[Value]:
        return value if trigger.value == 1 else None

    @hg.graph
    def graph(trigger: hg.TS[int]) -> hg.TS[Value]:
        return maybe(trigger)

    result = hg.run_graph(graph, [1, 2])
    assert result[0] is value
    assert result[1] is None


def test_none_is_not_a_python_object_scalar_value():
    @hg.graph
    def graph() -> hg.TS[type(None)]:
        return hg.operators.const_(None)

    with pytest.raises(ValueError, match="required scalar parameter has no value"):
        hg.run_graph(graph)


def test_tss_base_keys_use_python_hash_and_equality_across_classes():
    class Base:
        def __init__(self, value):
            self.value = value

        def __hash__(self):
            return hash(self.value)

        def __eq__(self, other):
            return isinstance(other, Base) and self.value == other.value

    class Derived(Base):
        pass

    base = Base(1)
    derived = Derived(1)

    @hg.compute_node
    def make_set(trigger: hg.TS[int]) -> hg.TSS[Base]:
        delta = hg.SetDelta()
        if trigger.value == 1:
            # SetDelta normally stores a frozenset. A list lets the engine apply
            # both candidates and exercise its own cross-class equality path.
            delta.added = [base, derived]
        else:
            delta.removed = [derived]
        return delta

    @hg.compute_node
    def inspect(value: hg.TSS[Base]) -> hg.TS[int]:
        if value.was_added(derived):
            return 1
        if value.was_removed(derived):
            return 2
        return len(value)

    @hg.graph
    def graph(trigger: hg.TS[int]) -> hg.TS[int]:
        return inspect(make_set(trigger))

    assert hg.run_graph(graph, [1, 2]) == [1, 2]


def test_tsd_base_keys_support_derived_lookup_and_removal():
    class Base:
        def __init__(self, value):
            self.value = value

        def __hash__(self):
            return hash(self.value)

        def __eq__(self, other):
            return isinstance(other, Base) and self.value == other.value

    class Derived(Base):
        pass

    base = Base(1)
    derived = Derived(1)

    @hg.compute_node
    def make_dictionary(trigger: hg.TS[int]) -> hg.TSD[Base, hg.TS[int]]:
        return {base: 10} if trigger.value == 1 else {derived: hg.REMOVE}

    @hg.compute_node
    def inspect(trigger: hg.TS[int], values: hg.TSD[Base, hg.TS[int]]) -> hg.TS[int]:
        return values[derived].value if derived in values else 0

    @hg.graph
    def graph(trigger: hg.TS[int]) -> hg.TS[int]:
        return inspect(trigger, make_dictionary(trigger))

    assert hg.run_graph(graph, [1, 2]) == [10, 0]


@pytest.mark.parametrize("operation", ["hash", "equality"])
def test_python_hash_and_equality_exceptions_keep_their_identity(operation):
    error = RuntimeError(f"{operation} failed")

    if operation == "hash":

        class Key:
            def __hash__(self):
                raise error

        added = [Key()]
    else:

        class Key:
            def __hash__(self):
                return 1

            def __eq__(self, other):
                raise error

        added = [Key(), Key()]

    @hg.compute_node
    def make_set(trigger: hg.TS[int]) -> hg.TSS[Key]:
        delta = hg.SetDelta()
        delta.added = added
        return delta

    @hg.compute_node
    def inspect(value: hg.TSS[Key]) -> hg.TS[int]:
        return len(value)

    @hg.graph
    def graph(trigger: hg.TS[int]) -> hg.TS[int]:
        return inspect(make_set(trigger))

    with pytest.raises(RuntimeError) as raised:
        hg.run_graph(graph, [1])

    assert raised.value is error


def test_unhashable_python_objects_raise_type_error_as_tss_keys():
    class Base:
        def __hash__(self):
            return 1

    class Key(Base):
        __hash__ = None

    key = Key()

    @hg.compute_node
    def make_set(trigger: hg.TS[int]) -> hg.TSS[Base]:
        delta = hg.SetDelta()
        delta.added = [key]
        return delta

    @hg.compute_node
    def inspect(value: hg.TSS[Base]) -> hg.TS[int]:
        return len(value)

    @hg.graph
    def graph(trigger: hg.TS[int]) -> hg.TS[int]:
        return inspect(make_set(trigger))

    with pytest.raises(TypeError, match="unhashable type"):
        hg.run_graph(graph, [1])


def test_unhashable_python_objects_raise_type_error_as_tsd_lookup_keys():
    class Base:
        def __init__(self, value):
            self.value = value

        def __hash__(self):
            return hash(self.value)

        def __eq__(self, other):
            return isinstance(other, Base) and self.value == other.value

    class Unhashable(Base):
        __hash__ = None

    stored = Base(1)
    missing = Unhashable(2)

    @hg.compute_node
    def make_dictionary(trigger: hg.TS[int]) -> hg.TSD[Base, hg.TS[int]]:
        return {stored: 10}

    @hg.compute_node
    def inspect(trigger: hg.TS[int], values: hg.TSD[Base, hg.TS[int]]) -> hg.TS[int]:
        return values[missing].value if missing in values else 0

    @hg.graph
    def graph(trigger: hg.TS[int]) -> hg.TS[int]:
        return inspect(trigger, make_dictionary(trigger))

    with pytest.raises(TypeError, match="unhashable type"):
        hg.run_graph(graph, [1])
