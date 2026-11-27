from datetime import datetime, time, timedelta, timezone
import os
import subprocess
import sys

import hgraph as hg
import pytest


EPOCH = datetime(1970, 1, 1)


def test_native_time_of_day_scalar_round_trips_exact_microseconds():
    @hg.graph
    def identity(value: hg.TS[time]) -> hg.TS[time]:
        return value

    values = [time.min, time(9, 30), time(12, 34, 56, 123456), time.max]
    assert hg.run_graph(identity, values) == values
    assert hg.TS[time] != hg.TS[timedelta]


def test_native_time_of_day_scalar_rejects_timezone_aware_values():
    @hg.graph
    def identity(value: hg.TS[time]) -> hg.TS[time]:
        return value

    with pytest.raises(TypeError, match="timezone-naive"):
        hg.run_graph(identity, [time(9, 30, tzinfo=timezone.utc)])


def test_min_dt_is_the_native_evaluation_epoch():
    assert hg.MIN_DT == EPOCH


def test_default_simulation_input_starts_one_microsecond_after_min_dt():
    @hg.graph
    def identity(value: hg.TS[int]) -> hg.TS[int]:
        return value

    result = hg.run_graph(identity, [42])

    assert result.events == ((hg.MIN_DT + timedelta(microseconds=1), 42),)


@pytest.mark.parametrize(
    "value",
    [
        datetime.min,
        datetime(1900, 2, 28, 23, 59, 59, 123456),
        EPOCH - timedelta(microseconds=1),
        EPOCH,
        EPOCH + timedelta(microseconds=1),
        datetime(2024, 2, 29, 12, 34, 56, 123456),
        datetime.max,
    ],
)
def test_native_datetime_binding_uses_exact_utc_microseconds(value):
    extension = pytest.importorskip("hgraph._hg_test_extension")
    elapsed = value - EPOCH
    expected = (elapsed.days * 86400 + elapsed.seconds) * 1_000_000 + elapsed.microseconds

    assert extension.evaluation_time_microseconds(value) == expected
    assert extension.evaluation_time_from_microseconds(expected) == value


@pytest.mark.parametrize("count", [-(1 << 63), -62135596800000001, 253402300800000000, (1 << 63) - 1])
def test_native_datetime_binding_rejects_times_outside_python_calendar(count):
    extension = pytest.importorskip("hgraph._hg_test_extension")

    with pytest.raises(OverflowError, match="outside the datetime.datetime range"):
        extension.evaluation_time_from_microseconds(count)


def test_generator_absolute_times_use_utc_microseconds():
    start = EPOCH + timedelta(microseconds=1)

    @hg.generator
    def source() -> hg.TS[int]:
        yield start, 1
        yield start + timedelta(microseconds=1), 2

    @hg.graph
    def graph() -> hg.TS[int]:
        return source()

    result = hg.run_graph(graph, start_time=start, stop_time=start + timedelta(microseconds=2))

    assert result == [1, 2]
    assert result.start_time == start
    assert result.events == ((start, 1), (start + timedelta(microseconds=1), 2))


def test_generator_timedelta_overflow_is_reported():
    @hg.generator
    def source() -> hg.TS[int]:
        yield timedelta(days=999_999_999), 1

    @hg.graph
    def graph() -> hg.TS[int]:
        return source()

    with pytest.raises(OverflowError, match="outside the hgraph.timedelta_t range"):
        hg.run_graph(graph)


def test_generator_reads_mutable_timedelta_subclass_fields_each_yield():
    class MutableTimedelta(timedelta):
        def __new__(cls):
            value = super().__new__(cls)
            value.fields = (0, 0, 1)
            return value

        @property
        def days(self):
            return self.fields[0]

        @property
        def seconds(self):
            return self.fields[1]

        @property
        def microseconds(self):
            return self.fields[2]

    @hg.generator
    def source() -> hg.TS[int]:
        delay = MutableTimedelta()
        yield delay, 1
        delay.fields = (0, 0, 2)
        yield delay, 2

    @hg.graph
    def graph() -> hg.TS[int]:
        return source()

    result = hg.run_graph(graph)
    assert [value for _, value in result.events] == [1, 2]
    assert result.events[1][0] - result.events[0][0] == timedelta(microseconds=2)


def test_generator_timedelta_cache_retains_replaces_and_releases_exact_values():
    first = timedelta(microseconds=1)
    second = timedelta(microseconds=2)
    start = EPOCH + timedelta(microseconds=1)
    observed = []

    @hg.generator
    def source() -> hg.TS[int]:
        first_delay = first
        yield first_delay, 1
        yield first_delay, 2
        first_delay = None
        observed.append(("first", sys.getrefcount(first)))
        yield start + timedelta(microseconds=3), 3
        second_delay = second
        yield second_delay, 4
        second_delay = None
        observed.append(("replacement", sys.getrefcount(first), sys.getrefcount(second)))
        yield start + timedelta(microseconds=6), 5

    @hg.graph
    def graph() -> hg.TS[int]:
        return source()

    first_references = sys.getrefcount(first)
    second_references = sys.getrefcount(second)
    result = hg.run_graph(graph, start_time=start, stop_time=start + timedelta(microseconds=7))

    assert [value for _, value in result.events] == [1, 2, 3, 4, 5]
    assert observed == [("first", first_references + 1),
                        ("replacement", first_references, second_references + 1)]
    assert sys.getrefcount(first) == first_references
    assert sys.getrefcount(second) == second_references


def test_generator_timedelta_cache_releases_on_early_stop():
    delay = timedelta(seconds=10)
    start = EPOCH + timedelta(microseconds=1)
    references = sys.getrefcount(delay)

    @hg.generator
    def source() -> hg.TS[int]:
        local_delay = delay
        yield local_delay, 1
        local_delay = None
        yield start + timedelta(seconds=20), 2

    @hg.graph
    def graph() -> hg.TS[int]:
        return source()

    hg.run_graph(graph, start_time=start, run_time=timedelta(microseconds=1))

    assert sys.getrefcount(delay) == references


def test_generator_timedelta_cache_releases_after_failure():
    delay = timedelta(microseconds=1)
    start = EPOCH + timedelta(microseconds=1)
    references = sys.getrefcount(delay)

    @hg.generator
    def source() -> hg.TS[int]:
        yield delay, 1
        yield object(), 2

    @hg.graph
    def graph() -> hg.TS[int]:
        return source()

    with pytest.raises(ValueError, match="must be datetime or timedelta"):
        hg.run_graph(graph, start_time=start)

    assert sys.getrefcount(delay) == references


def test_generator_preserves_timedelta_field_property_exception():
    failure = RuntimeError("days property failed")

    class BrokenTimedelta(timedelta):
        @property
        def days(self):
            raise failure

    @hg.generator
    def source() -> hg.TS[int]:
        yield BrokenTimedelta(seconds=1), 1

    @hg.graph
    def graph() -> hg.TS[int]:
        return source()

    with pytest.raises(RuntimeError) as error:
        hg.run_graph(graph)
    assert error.value is failure


def test_generator_preserves_datetime_utcoffset_exception():
    failure = RuntimeError("utcoffset failed")

    class BrokenDatetime(datetime):
        def utcoffset(self):
            raise failure

    @hg.generator
    def source() -> hg.TS[int]:
        yield BrokenDatetime(2024, 1, 1), 1

    @hg.graph
    def graph() -> hg.TS[int]:
        return source()

    with pytest.raises(RuntimeError) as error:
        hg.run_graph(graph)
    assert error.value is failure


def test_timedelta_scalar_rejects_unnormalized_subclass_fields():
    class UnnormalizedTimedelta(timedelta):
        @property
        def seconds(self):
            return 86_400

    @hg.graph
    def identity(value: hg.TS[timedelta]) -> hg.TS[timedelta]:
        return value

    with pytest.raises(TypeError, match="normalized datetime.timedelta fields"):
        hg.run_graph(identity, [UnnormalizedTimedelta(seconds=1)])


def test_timedelta_scalar_preserves_field_property_exception():
    failure = RuntimeError("days property failed")

    class BrokenTimedelta(timedelta):
        @property
        def days(self):
            raise failure

    @hg.graph
    def identity(value: hg.TS[timedelta]) -> hg.TS[timedelta]:
        return value

    with pytest.raises(RuntimeError) as error:
        hg.run_graph(identity, [BrokenTimedelta(seconds=1)])
    assert error.value is failure


def test_datetime_scalar_preserves_utcoffset_exception():
    failure = RuntimeError("utcoffset failed")

    class BrokenDatetime(datetime):
        def utcoffset(self):
            raise failure

    @hg.graph
    def identity(value: hg.TS[datetime]) -> hg.TS[datetime]:
        return value

    with pytest.raises(RuntimeError) as error:
        hg.run_graph(identity, [BrokenDatetime(2024, 1, 1)])
    assert error.value is failure


@pytest.mark.parametrize("zone", ["EST5", "JST-9"])
def test_datetime_conversion_and_clock_scheduling_ignore_process_timezone(zone):
    pytest.importorskip("hgraph._hg_test_extension")
    environment = os.environ.copy()
    environment["TZ"] = zone
    source = r'''
from datetime import datetime, timedelta
import time
import hgraph as hg
from hgraph import _hg_test_extension as extension

if hasattr(time, "tzset"):
    time.tzset()
epoch = datetime(1970, 1, 1)
assert datetime.fromtimestamp(0) != epoch
assert extension.evaluation_time_microseconds(epoch) == 0
assert extension.evaluation_time_from_microseconds(-1) == epoch - timedelta(microseconds=1)
observed = []
start = epoch + timedelta(microseconds=1)

@hg.node
def source(clock: hg.EvaluationClock = None, scheduler: hg.Scheduler = None) -> datetime:
    observed.append(clock.evaluation_time)
    assert clock.now == clock.evaluation_time
    if len(observed) == 1:
        scheduler.schedule_at(start + timedelta(microseconds=1))
    return clock.evaluation_time

@hg.graph
def graph() -> hg.TS[datetime]:
    return source()

result = hg.run_graph(graph, start_time=start, stop_time=start + timedelta(microseconds=2))
expected = [start, start + timedelta(microseconds=1)]
assert observed == expected
assert result == expected
assert result.start_time == start
assert result.events == tuple(zip(expected, expected))
observed.clear()
assert hg.run_graph(graph) == expected
assert observed == expected
'''
    result = subprocess.run(
        [sys.executable, "-c", source], env=environment, capture_output=True, text=True, timeout=15
    )

    assert result.returncode == 0, result.stdout + result.stderr
