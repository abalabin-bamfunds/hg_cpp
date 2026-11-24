from dataclasses import dataclass
import gc
import weakref
from typing import TypeVar

import pytest

import hgraph as hg


def test_output_only_service_type_resolves_for_ordinary_registration():
    @hg.reference_service
    def initial[VALUE]() -> hg.TS[VALUE]:
        pass

    @hg.graph
    def implementation() -> hg.TS[int]:
        return hg.operators.const_(42)

    catalogue = hg.ServiceCatalogue()
    catalogue.register_impl(initial[int], implementation)

    @hg.graph
    def integer_client() -> hg.TS[int]:
        return initial[int]()

    assert hg.run_graph(integer_client, catalogue=catalogue) == [42]


def test_service_type_parameters_follow_declaration_order_and_isolate_resolved_types():
    @hg.reference_service
    def initial[PRICE: hg.TimeSeries, KEY](key: KEY) -> PRICE:
        pass

    @hg.graph
    def integer_implementation(key: str) -> hg.TS[int]:
        return hg.operators.const_(len(key))

    @hg.graph
    def text_implementation(key: str) -> hg.TS[str]:
        return hg.operators.const_(key)

    catalogue = hg.ServiceCatalogue()
    catalogue.register_impl(initial[hg.TS[int], str], integer_implementation, key="market")
    catalogue.register_impl(initial[hg.TS[str], str], text_implementation, key="market")

    @hg.compute_node
    def combine(integer: hg.TS[int], text: hg.TS[str]) -> hg.TS[int]:
        return integer.value + len(text.value)

    @hg.graph
    def client() -> hg.TS[int]:
        return combine(initial[hg.TS[int], str]("market"), initial[hg.TS[str], str]("market"))

    assert hg.run_graph(client, catalogue=catalogue) == [12]


def test_nested_schema_types_resolve_across_multiservice_registration():
    @hg.schema
    class SingleLegOrder:
        order_id: hg.TS[str]

    @hg.schema
    class MultiLegOrder:
        order_id: hg.TS[str]
        leg_count: hg.TS[int]

    @hg.schema
    class OrderState[SCHEMA: (SingleLegOrder, MultiLegOrder)]:
        requested: hg.TSB[SCHEMA]
        confirmed: hg.TSB[SCHEMA]

    @hg.reference_service
    def initial[VALUE]() -> hg.TS[VALUE]:
        pass

    @hg.reference_service
    def order_states[SCHEMA: (SingleLegOrder, MultiLegOrder)]() -> hg.TSD[str, hg.TSB[OrderState[SCHEMA]]]:
        pass

    @hg.source_node
    def states() -> hg.TSD[str, hg.TSB[OrderState[SingleLegOrder]]]:
        return {"order-1": {"requested": {"order_id": "A"}, "confirmed": {"order_id": "A"}}}

    integer_initial = initial[int]
    single_leg_states = order_states[SingleLegOrder]

    @hg.service_impl(interfaces=(integer_initial, single_leg_states))
    def implementation() -> None:
        integer_initial.implementation_replies(hg.operators.const_(42))
        single_leg_states.implementation_replies(states())

    catalogue = hg.ServiceCatalogue()
    catalogue.register_impl(implementation)

    @hg.graph
    def integer_client() -> hg.TS[int]:
        return initial[int]()

    @hg.graph
    def order_client() -> hg.TS[str]:
        return order_states[SingleLegOrder]()["order-1"].requested.order_id

    assert hg.run_graph(integer_client, catalogue=catalogue) == [42]
    assert hg.run_graph(order_client, catalogue=catalogue) == ["A"]

    with pytest.raises(TypeError, match="schema declaration"):
        order_states[int]


def test_generic_scalar_schema_argument_is_converted_for_service_calls():
    @dataclass(frozen=True)
    class Request[VALUE]:
        value: VALUE

    @hg.reference_service
    def lookup[VALUE](request: Request[VALUE]) -> hg.TS[int]:
        pass

    request = Request[int](9)

    @hg.graph
    def implementation(request: Request[int]) -> hg.TS[int]:
        return hg.operators.const_(90)

    catalogue = hg.ServiceCatalogue()
    service = lookup[int]
    service_reference = weakref.ref(service)
    catalogue.register_impl(service, implementation, request=request)
    del service
    gc.collect()
    assert service_reference() is not None

    @hg.graph
    def client() -> hg.TS[int]:
        return lookup[int](request)

    assert hg.run_graph(client, catalogue=catalogue) == [90]


def test_inferred_generic_scalar_filter_remains_supported():
    @hg.service
    def echo[VALUE](value: hg.TS[VALUE], mode: VALUE) -> hg.TS[VALUE]:
        pass

    @hg.graph
    def implementation(value: hg.TSD[int, hg.TS[int]], mode: int) -> hg.TSD[int, hg.TS[int]]:
        return value

    @hg.graph
    def client(value: hg.TS[int]) -> hg.TS[int]:
        return echo(value, mode=3)

    catalogue = hg.ServiceCatalogue()
    catalogue.register_impl(echo, implementation, mode=3)

    assert hg.run_graph(client, [2, 4], catalogue=catalogue) == [2, 4]


def test_specialized_split_request_reply_and_feedback_keep_service_identity():
    @hg.service
    def echo[VALUE](value: hg.TS[VALUE]) -> hg.TS[VALUE]:
        pass

    @hg.graph
    def implementation[VALUE](value: hg.TSD[int, hg.TS[VALUE]]) -> hg.TSD[int, hg.TS[VALUE]]:
        return value

    service = echo[int]
    feedback = hg.feedback_service_implementation(service, implementation[int])

    @hg.graph
    def client(value: hg.TS[int]) -> hg.TS[int]:
        client_id = hg.service_client_id()
        replies = echo[int].client_replies(client_id)
        echo[int].client_requests(client_id, value)
        return replies

    catalogue = hg.ServiceCatalogue()
    catalogue.register_impl(echo[int], feedback)

    assert hg.run_graph(client, [3, 5], catalogue=catalogue) == [None, 3, 5]


def test_specialized_split_request_reply_uses_multiservice_registration():
    @hg.service
    def echo[VALUE](value: hg.TS[VALUE]) -> hg.TS[VALUE]:
        pass

    service = echo[int]

    @hg.graph
    def implementation() -> None:
        requests = service.implementation_requests()
        service.implementation_replies(hg.operators.getattr(requests, hg.symbol("value")))

    @hg.graph
    def split_client(value: hg.TS[int]) -> hg.TS[int]:
        client_id = hg.service_client_id()
        replies = echo[int].client_replies(client_id)
        echo[int].client_requests(client_id, value)
        return replies

    @hg.graph
    def inferred_client(value: hg.TS[int]) -> hg.TS[int]:
        return echo(value)

    catalogue = hg.ServiceCatalogue()
    registration = catalogue.register_multiservice(implementation)
    registration.register_impl(echo[int])

    assert hg.run_graph(split_client, [3, 5], catalogue=catalogue, capture_output=True) == [3, 5]
    assert hg.run_graph(inferred_client, [7], catalogue=catalogue) == [7]


def test_specialized_subscription_service_uses_schema_key_type():
    @hg.subscription_service
    def lookup[KEY](key: hg.TS[KEY, hg.final]) -> hg.TS[int]:
        pass

    @hg.compute_node
    def responses(keys: hg.TSS[str]) -> hg.TSD[str, hg.TS[int]]:
        return {key: len(key) for key in keys.value}

    @hg.graph
    def implementation(keys: hg.TSS[str]) -> hg.TSD[str, hg.TS[int]]:
        return responses(keys)

    @hg.source_node
    def key() -> hg.TS[str, hg.final]:
        return "market"

    @hg.graph
    def client() -> hg.TS[int]:
        return lookup[str](key())

    catalogue = hg.ServiceCatalogue()
    catalogue.register_impl(lookup[str], implementation)

    assert hg.run_graph(client, catalogue=catalogue) == [6]


def test_specialized_sink_service_receives_requests():
    received = []

    @hg.service
    def observe[VALUE](value: hg.TS[VALUE]) -> None:
        pass

    @hg.compute_node
    def collect(values: hg.TSD[int, hg.TS[int]]) -> None:
        for key in values.valid_keys():
            received.append(values[key].value)

    @hg.graph
    def implementation(value: hg.TSD[int, hg.TS[int]]) -> None:
        collect(value)

    @hg.graph
    def client(value: hg.TS[int]) -> None:
        observe[int](value)

    catalogue = hg.ServiceCatalogue()
    catalogue.register_impl(observe[int], implementation)

    hg.run_graph(client, [4, 6], catalogue=catalogue)

    assert received == [4, 6]


def test_service_specialization_checks_arity_bounds_and_legacy_typevars():
    @hg.service
    def bounded[VALUE: int](value: hg.TS[VALUE]) -> hg.TS[VALUE]:
        pass

    with pytest.raises(TypeError, match="requires 1 type arguments"):
        bounded[int, str]
    with pytest.raises(ValueError, match="type argument does not satisfy"):
        bounded[str]

    @hg.service
    def generic[VALUE](value: hg.TS[VALUE]) -> hg.TS[VALUE]:
        pass

    with pytest.raises(ValueError, match="conflict"):
        generic[int][str]

    VALUE = TypeVar("VALUE")

    @hg.service
    def legacy(value: hg.TS[VALUE]) -> hg.TS[VALUE]:
        pass

    with pytest.raises(TypeError, match="Python 3.13 generic function syntax"):
        legacy[int]


def test_service_specialization_shares_unbounded_schema_type_arguments_with_tsb_inputs():
    @hg.schema
    class Quote:
        value: int

    @hg.schema
    class Trade:
        value: int

    @hg.service
    def lookup[SCHEMA](schema_type: type[SCHEMA], value: hg.TSB[SCHEMA]) -> hg.TS[int]:
        pass

    @hg.graph
    def matching(value: hg.TSB[Quote]) -> hg.TS[int]:
        return lookup[Quote](Quote, value)

    @hg.graph
    def conflicting(value: hg.TSB[Quote]) -> hg.TS[int]:
        return lookup[Quote](Trade, value)

    catalogue = hg.ServiceCatalogue()
    with pytest.raises(RuntimeError, match="no matching implementation"):
        hg.run_graph(matching, [{"value": 1}], catalogue=catalogue)

    with pytest.raises(RuntimeError, match="generic type.*parameter 'schema_type'"):
        hg.run_graph(conflicting, [{"value": 1}], catalogue=catalogue)


def test_native_service_can_be_specialized_after_export():
    from hgraph._hg_test_extension import export_native_generic_service

    @hg.service
    def echo[VALUE](value: hg.TS[VALUE]) -> hg.TS[VALUE]:
        pass

    export_native_generic_service(echo)
    export_native_generic_service(echo)

    @hg.graph
    def implementation(value: hg.TSD[int, hg.TS[int]]) -> hg.TSD[int, hg.TS[int]]:
        return value

    @hg.graph
    def client(value: hg.TS[int]) -> hg.TS[int]:
        return echo[int](value)

    catalogue = hg.ServiceCatalogue()
    catalogue.register_impl(echo[int], implementation)

    assert hg.run_graph(client, [3, 5], catalogue=catalogue) == [3, 5]
