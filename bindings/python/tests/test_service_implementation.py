import gc
import weakref

import hgraph as hg
import pytest

def test_service_impl_registers_a_single_reference_graph():
    @hg.reference_service
    def value() -> hg.TS[int]:
        pass

    @hg.service_impl(interfaces=value)
    def implementation() -> hg.TS[int]:
        return hg.operators.const_(42)

    catalogue = hg.ServiceCatalogue()
    catalogue.register_impl(implementation)

    @hg.graph
    def client() -> hg.TS[int]:
        return value()

    assert hg.run_graph(client, catalogue=catalogue) == [42]

def test_service_impl_registers_a_request_reply_graph():
    @hg.service
    def double(value: hg.TS[int]) -> hg.TS[int]:
        pass

    @hg.compute_node
    def double_values(values: hg.TSD[int, hg.TS[int]]) -> hg.TSD[int, hg.TS[int]]:
        return {key: values[key].value * 2 for key in values.valid_keys()}

    @hg.service_impl(interfaces=double)
    def implementation(value: hg.TSD[int, hg.TS[int]]) -> hg.TSD[int, hg.TS[int]]:
        return double_values(value)

    catalogue = hg.ServiceCatalogue()
    catalogue.register_impl(implementation)

    @hg.graph
    def client(value: hg.TS[int]) -> hg.TS[int]:
        return double(value)

    assert hg.run_graph(client, [2, 3, 5], catalogue=catalogue) == [4, 6, 10]

def test_service_impl_registers_a_subscription_graph():
    @hg.subscription_service
    def lookup(key: hg.TS[int, hg.final]) -> hg.TS[int]:
        pass

    @hg.compute_node
    def responses(keys: hg.TSS[int]) -> hg.TSD[int, hg.TS[int]]:
        return {key: key * 10 for key in keys.value}

    @hg.service_impl(interfaces=lookup)
    def implementation(keys: hg.TSS[int]) -> hg.TSD[int, hg.TS[int]]:
        return responses(keys)

    catalogue = hg.ServiceCatalogue()
    catalogue.register_impl(implementation)

    @hg.source_node
    def key() -> hg.TS[int, hg.final]:
        return 7

    @hg.graph
    def client() -> hg.TS[int]:
        return lookup(key())

    assert hg.run_graph(client, catalogue=catalogue) == [70]

def test_service_impl_registers_an_outputless_request_sink():
    received = []

    @hg.service
    def observe(value: hg.TS[int]) -> None:
        pass

    @hg.compute_node
    def collect(values: hg.TSD[int, hg.TS[int]]) -> None:
        for key in values.valid_keys():
            received.append(values[key].value)

    @hg.service_impl(interfaces=observe)
    def implementation(value: hg.TSD[int, hg.TS[int]]) -> None:
        collect(value)

    catalogue = hg.ServiceCatalogue()
    catalogue.register_impl(implementation)

    @hg.graph
    def client(value: hg.TS[int]) -> None:
        observe(value)

    hg.run_graph(client, [9], catalogue=catalogue)
    assert received == [9]

def test_service_impl_keeps_the_explicit_catalogue_apis():
    @hg.reference_service
    def value() -> hg.TS[int]:
        pass

    @hg.source_node
    def source() -> hg.TS[int]:
        return 42

    @hg.graph
    def implementation() -> hg.TS[int]:
        return source()

    catalogue = hg.ServiceCatalogue()
    catalogue.register_impl(service=value, implementation=implementation)

    @hg.graph
    def client() -> hg.TS[int]:
        return value()

    assert hg.run_graph(client, catalogue=catalogue) == [42]

def test_service_impl_shares_one_graph_across_two_services():
    source_calls = []

    @hg.reference_service
    def left() -> hg.TS[int]:
        pass

    @hg.reference_service
    def right() -> hg.TS[int]:
        pass

    @hg.source_node(deduplicate=False)
    def source() -> hg.TS[int]:
        source_calls.append(len(source_calls) + 1)
        return 21 * source_calls[-1]

    @hg.service_impl(interfaces=(left, right))
    @hg.graph
    def implementation() -> "None":
        output = source()
        left.implementation_replies(output)
        right.implementation_replies(output)

    catalogue = hg.ServiceCatalogue()
    catalogue.register_impl(implementation)

    @hg.graph
    def client() -> hg.TS[int]:
        return left() + right()

    assert hg.run_graph(client, catalogue=catalogue) == [42]
    assert source_calls == [1]

def test_service_impl_uses_matching_installation_scalars_as_claim_filters():
    @hg.service
    def multiply(value: hg.TS[int], mode: int) -> hg.TS[int]:
        pass

    @hg.reference_service
    def scale(mode: int) -> hg.TS[int]:
        pass

    @hg.compute_node
    def multiply_values(values: hg.TSD[int, hg.TS[int]], factor: int) -> hg.TSD[int, hg.TS[int]]:
        return {key: values[key].value * factor for key in values.valid_keys()}

    @hg.service_impl(interfaces=(multiply, scale))
    def implementation(mode: int = 2, factor: int = 3) -> None:
        requests = multiply.implementation_requests(mode)
        values = hg.operators.getattr(requests, hg.symbol("value"))
        multiply.implementation_replies(multiply_values(values, factor), mode)
        scale.implementation_replies(hg.operators.const_(mode * factor), mode)

    catalogue = hg.ServiceCatalogue()
    catalogue.register_impl(implementation)
    catalogue.register_impl(implementation, 4, factor=5)

    @hg.graph
    def client(value: hg.TS[int]) -> hg.TS[int]:
        return multiply(value, 2) + multiply(value, 4) + scale(2) + scale(4)

    assert hg.run_graph(client, [1], catalogue=catalogue) == [34]

def test_service_impl_preserves_generic_graph_specialization():
    @hg.service
    def echo(value: hg.TS[int]) -> hg.TS[int]:
        pass

    @hg.service_impl(interfaces=echo)
    def implementation[VALUE](
        value: hg.TSD[int, hg.TS[VALUE]],
    ) -> hg.TSD[int, hg.TS[VALUE]]:
        return value

    implementation = implementation[int]
    catalogue = hg.ServiceCatalogue()
    catalogue.register_impl(implementation)

    @hg.graph
    def client(value: hg.TS[int]) -> hg.TS[int]:
        return echo(value)

    assert hg.run_graph(client, [3, 5], catalogue=catalogue) == [3, 5]

def test_service_impl_retains_node_callable_and_metadata():
    @hg.reference_service
    def value(path: str) -> hg.TS[int]:
        pass

    @hg.source_node
    def node_implementation(path: str) -> hg.TS[int]:
        """Return the number of characters in the selected path."""
        return len(path)

    callable_reference = weakref.ref(node_implementation.function)
    implementation = hg.service_impl(interfaces=value)(node_implementation)
    del node_implementation
    gc.collect()

    assert callable_reference() is not None
    assert implementation.__name__ == "node_implementation"
    assert implementation.__doc__ == "Return the number of characters in the selected path."

    catalogue = hg.ServiceCatalogue()
    catalogue.register_impl(implementation, path="market")

    @hg.graph
    def client() -> hg.TS[int]:
        return value("market")

    assert hg.run_graph(client, catalogue=catalogue) == [6]

def test_service_impl_validates_interfaces_and_multiservice_output():
    @hg.reference_service
    def left() -> hg.TS[int]:
        pass

    @hg.reference_service
    def right() -> hg.TS[int]:
        pass

    with pytest.raises(ValueError, match="at least one"):
        hg.service_impl(interfaces=())
    with pytest.raises(ValueError, match="duplicates"):
        hg.service_impl(interfaces=(left, left))
    with pytest.raises(TypeError, match="service declarations"):
        hg.service_impl(interfaces=(left, object()))

    with pytest.raises(TypeError, match="cannot have an output"):
        @hg.service_impl(interfaces=(left, right))
        def implementation() -> hg.TS[int]:
            return hg.operators.const_(1)

def test_service_impl_reports_a_missing_multiservice_reply_port():
    @hg.reference_service
    def left() -> hg.TS[int]:
        pass

    @hg.reference_service
    def right() -> hg.TS[int]:
        pass

    @hg.source_node
    def source() -> hg.TS[int]:
        return 1

    @hg.service_impl(interfaces=(left, right))
    def implementation() -> None:
        left.implementation_replies(source())

    catalogue = hg.ServiceCatalogue()
    catalogue.register_impl(implementation)

    @hg.graph
    def client() -> hg.TS[int]:
        return left() + right()

    with pytest.raises(RuntimeError, match="missing implementation_replies"):
        hg.run_graph(client, catalogue=catalogue)

def test_service_impl_reports_a_duplicate_multiservice_reply_port():
    @hg.reference_service
    def left() -> hg.TS[int]:
        pass

    @hg.reference_service
    def right() -> hg.TS[int]:
        pass

    @hg.source_node
    def source() -> hg.TS[int]:
        return 1

    @hg.service_impl(interfaces=(left, right))
    def implementation() -> None:
        output = source()
        left.implementation_replies(output)
        right.implementation_replies(output)
        right.implementation_replies(output)

    catalogue = hg.ServiceCatalogue()
    catalogue.register_impl(implementation)

    @hg.graph
    def client() -> hg.TS[int]:
        return left() + right()

    with pytest.raises(RuntimeError, match="more than once"):
        hg.run_graph(client, catalogue=catalogue)
