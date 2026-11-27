import re
import subprocess
import sys


def _run_logging_script(tmp_path, source, level="debug"):
    log_path = tmp_path / "native.log"
    prelude = f'''
import sys

import hgraph as hg
import hgraph.logging as native_logging

config = native_logging.Config()
config.level = native_logging.Level.{level}
config.file = sys.argv[1]
config.pattern = "{{message}}"
native_logging.initialize(config)
'''
    script = prelude + source + "\nnative_logging.flush()\n"
    result = subprocess.run(
        [sys.executable, "-c", script, str(log_path)], capture_output=True, text=True, timeout=10
    )
    assert result.returncode == 0, result.stdout + result.stderr
    return log_path.read_text(encoding="utf-8") if log_path.exists() else ""


def test_node_logger_is_injected_and_formats_messages(tmp_path):
    messages = _run_logging_script(
        tmp_path,
        '''
import inspect

@hg.node
def echo(value: int, log: hg.LOGGER = None) -> int:
    log.debug("debug")
    log.info("value=%s", value)
    log.warning("warning")
    log.error("error")
    log.critical("critical")
    return value

assert list(inspect.signature(echo).parameters) == ["value"]

@hg.graph
def pipeline(value: hg.TS[int]) -> hg.TS[int]:
    result = echo(value)
    return result

assert hg.run_graph(pipeline, [7]) == [7]
''',
    )
    assert re.search(r"\[graph=\d+ node=", messages), messages
    assert "echo[" in messages, messages
    assert "debug" in messages, messages
    assert "value=7" in messages, messages
    assert "warning" in messages and "error" in messages and "critical" in messages, messages


def test_disabled_logger_levels_do_not_convert_messages_or_arguments(tmp_path):
    messages = _run_logging_script(
        tmp_path,
        '''
class Unformatted:
    def __str__(self):
        raise AssertionError("a disabled log call converted its message")

@hg.source_node
def source(log: hg.LOGGER = None) -> hg.TS[int]:
    log.info(Unformatted())
    log.info("%s", Unformatted())
    return 1

native_logging.set_level(native_logging.Level.warning)
assert native_logging.level() is native_logging.Level.warning
assert not native_logging.enabled(native_logging.Level.info)

@hg.graph
def graph() -> hg.TS[int]:
    return source()

assert hg.run_graph(graph) == [1]
''',
        level="debug",
    )
    assert messages == ""


def test_lifecycle_logger_and_retained_proxy_follow_callback_scope(tmp_path):
    messages = _run_logging_script(
        tmp_path,
        '''
retained = []

@hg.compute_node
def identity(value: hg.TS[int], log: hg.LOGGER = None) -> hg.TS[int]:
    retained.append(log)
    log.info("evaluated")
    return value.value

@identity.start
def start(log: hg.LOGGER = None):
    log.info("started")

@identity.stop
def stop(log: hg.LOGGER = None):
    log.info("stopped")

@hg.graph
def pipeline(value: hg.TS[int]) -> hg.TS[int]:
    return identity(value)

assert hg.run_graph(pipeline, [4]) == [4]
try:
    retained[0].info("late")
except RuntimeError as error:
    assert "outside its callback" in str(error)
else:
    raise AssertionError("a retained logger must reject calls after its callback")
''',
    )
    assert "started" in messages and "evaluated" in messages and "stopped" in messages, messages
    assert "late" not in messages, messages


def test_generator_logger_uses_lease_during_close_and_rejects_late_calls(tmp_path):
    messages = _run_logging_script(
        tmp_path,
        '''
from datetime import timedelta

retained = []

@hg.generator
def source(log: hg.LOGGER = None) -> hg.TS[int]:
    retained.append(log)
    try:
        log.info("generator started")
        yield timedelta(seconds=1), 8
    finally:
        log.info("generator closed")

@hg.graph
def graph() -> hg.TS[int]:
    return source()

hg.run_graph(graph, run_time=timedelta(microseconds=1))
try:
    retained[0].info("late generator call")
except RuntimeError as error:
    assert "outside generator advancement" in str(error)
else:
    raise AssertionError("a retained generator logger must reject calls outside advancement")
''',
    )
    assert "generator started" in messages, messages
    assert "generator closed" in messages, messages
    assert "late generator call" not in messages, messages


def test_logger_prefix_identifies_nodes_and_runtime_graph_instances(tmp_path):
    messages = _run_logging_script(
        tmp_path,
        '''
@hg.compute_node
def first(value: hg.TS[int], log: hg.LOGGER = None) -> hg.TS[int]:
    log.info("first step")
    return value.value

@hg.compute_node
def second(value: hg.TS[int], log: hg.LOGGER = None) -> hg.TS[int]:
    log.info("second step")
    return value.value

@hg.graph
def pipeline(value: hg.TS[int]) -> hg.TS[int]:
    first_result = first(value)
    return second(first_result)

assert hg.run_graph(pipeline, [1]) == [1]
assert hg.run_graph(pipeline, [2]) == [2]
''',
    )
    instance_ids = re.findall(r"\[graph=(\d+) node=", messages)
    assert len(instance_ids) == 4, messages
    assert len(set(instance_ids)) == 2, messages
    assert instance_ids.count(instance_ids[0]) == 2, messages
    assert instance_ids.count(instance_ids[2]) == 2, messages
    assert "first_result" in messages and "second[" in messages, messages
    assert "first step" in messages and "second step" in messages, messages
