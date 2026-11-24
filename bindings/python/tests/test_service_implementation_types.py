from dataclasses import dataclass

import hgraph as hg


@dataclass
class Calendar:
    pass


@dataclass
class WeekendCalendar(Calendar):
    pass


def test_generic_service_implementation_accepts_named_type_configuration():
    @hg.reference_service
    def value() -> hg.TS[int]:
        pass

    @hg.service_impl(interfaces=value)
    def implementation[T: Calendar](calendar_tp: type[T]) -> hg.TS[int]:
        return hg.operators.const_(1 if calendar_tp is WeekendCalendar else 0)

    catalogue = hg.ServiceCatalogue()
    catalogue.register_impl(implementation, calendar_tp=WeekendCalendar)

    @hg.graph
    def client() -> hg.TS[int]:
        return value()

    assert hg.run_graph(client, catalogue=catalogue) == [1]


def test_specialized_service_implementation_accepts_positional_type_configuration():
    @hg.reference_service
    def value(key: int) -> hg.TS[int]:
        pass

    @hg.service_impl(interfaces=value)
    def implementation[T: Calendar](key: int, calendar_tp: type[T]) -> hg.TS[int]:
        assert calendar_tp is WeekendCalendar
        return hg.operators.const_(key)

    catalogue = hg.ServiceCatalogue()
    catalogue.register_impl(value, implementation[WeekendCalendar], WeekendCalendar)

    @hg.graph
    def client() -> hg.TS[int]:
        return value(42)

    assert hg.run_graph(client, catalogue=catalogue) == [42]


def test_multiservice_type_configuration_and_service_filters_use_their_own_types():
    @hg.reference_service
    def first(calendar_tp: type[Calendar]) -> hg.TS[int]:
        pass

    @hg.reference_service
    def second(calendar_tp: type[Calendar]) -> hg.TS[int]:
        pass

    @hg.graph
    def implementation[T: WeekendCalendar](calendar_tp: type[T]) -> None:
        assert calendar_tp is WeekendCalendar
        first.implementation_replies(hg.operators.const_(20), Calendar)
        second.implementation_replies(hg.operators.const_(22), Calendar)

    @hg.graph
    def client() -> hg.TS[int]:
        return first(Calendar) + second(Calendar)

    for positional, named in (((WeekendCalendar,), {}), ((), {"calendar_tp": WeekendCalendar})):
        catalogue = hg.ServiceCatalogue()
        registration = catalogue.register_multiservice(implementation, *positional, **named)
        registration.register_impl(first, calendar_tp=Calendar)
        registration.register_impl(second, calendar_tp=Calendar)

        assert hg.run_graph(client, catalogue=catalogue) == [42]


def test_nested_type_value_is_converted_for_service_implementation_configuration():
    @hg.schema
    class Record:
        value: hg.TS[int]

    @hg.reference_service
    def value() -> hg.TS[int]:
        pass

    @hg.service_impl(interfaces=value)
    def implementation[KEY, SCHEMA: Record](
        time_series_tp: type[hg.TSD[KEY, hg.REF[hg.TSB[SCHEMA]]]],
    ) -> hg.TS[int]:
        assert time_series_tp == hg.TSD[str, hg.REF[hg.TSB[Record]]]
        return hg.operators.const_(42)

    catalogue = hg.ServiceCatalogue()
    catalogue.register_impl(
        implementation,
        time_series_tp=hg.TSD[str, hg.REF[hg.TSB[Record]]],
    )

    @hg.graph
    def client() -> hg.TS[int]:
        return value()

    assert hg.run_graph(client, catalogue=catalogue) == [42]
