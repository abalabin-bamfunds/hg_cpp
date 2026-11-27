import os
import subprocess
import sys
import textwrap

import pytest


def _run_shutdown_script(script):
    environment = os.environ.copy()
    environment["PYTHONDONTWRITEBYTECODE"] = "1"
    result = subprocess.run(
        [sys.executable, "-c", textwrap.dedent(script)],
        capture_output=True,
        text=True,
        env=environment,
        timeout=30,
    )
    output = f"stdout:\n{result.stdout}\nstderr:\n{result.stderr}"
    assert result.returncode == 0, output
    assert "nanobind: leaked" not in result.stderr, output


@pytest.mark.parametrize(
    "script",
    [
        """
        import hgraph as hg

        @hg.schema
        class Payload:
            value: int

        hg.resolve_schemas(Payload)
        assert Payload._native_schema
        """,
        """
        from typing import Generic, TypeVar

        import hgraph as hg

        VALUE = TypeVar("VALUE")

        @hg.schema
        class Box(Generic[VALUE]):
            value: VALUE

        assert Box[int] is Box[int]
        assert Box[int]._native_schema
        """,
        """
        import hgraph as hg
        from hgraph._hg_test_extension import export_native_pair_schema

        class NativePair:
            pass

        export_native_pair_schema(NativePair)
        assert NativePair._native_schema
        assert NativePair._native_time_series_schema
        """,
        """
        import gc
        import weakref
        from enum import Enum

        import hgraph as hg

        def register_enum():
            class Side(Enum):
                BUY = 1

            hg._scalar_type(Side)
            return weakref.ref(Side)

        enum_class = register_enum()
        assert enum_class() is not None
        hg._shutdown()
        gc.collect()
        assert enum_class() is None
        """,
        """
        import gc
        import weakref
        from enum import Enum

        import hgraph as hg
        from hgraph._hg_test_extension import export_native_enum

        def register_enum():
            class NativeSide(Enum):
                UP = -3
                DOWN = 8

            export_native_enum(NativeSide)
            return weakref.ref(NativeSide)

        enum_class = register_enum()
        assert enum_class() is not None
        hg._shutdown()
        gc.collect()
        assert enum_class() is None
        """,
        """
        import hgraph as hg

        def check_exception_identity(operation):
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

            try:
                hg.run_graph(graph, [1])
            except RuntimeError as raised:
                assert raised is error
            else:
                raise AssertionError("graph execution did not raise the stored exception")

        check_exception_identity("hash")
        check_exception_identity("equality")
        """,
        """
        import sys

        import hgraph as hg
        from hgraph._hg_test_extension import (
            native_node_lifecycle,
            native_stop_exception,
            reset_native_node_lifecycle,
        )

        reset_native_node_lifecycle()
        unraisable = []
        previous_hook = sys.unraisablehook

        @hg.graph
        def graph(value: hg.TS[int]) -> None:
            native_stop_exception(value)

        sys.unraisablehook = lambda args: unraisable.append((type(args.exc_value), str(args.exc_value)))
        try:
            assert hg.run_graph(graph, [1]) is None
        finally:
            sys.unraisablehook = previous_hook

        assert unraisable == [(ValueError, "native stop Python failure")]
        assert native_node_lifecycle() == (0, 0, 1, 1)
        """,
        """
        import gc
        import weakref

        import hgraph as hg

        finalized = []

        class FinalizingMeta(type):
            def __del__(cls):
                finalized.append(cls.__name__)
                hg._shutdown()

        def register_schema():
            @hg.schema
            class Payload(metaclass=FinalizingMeta):
                value: int

            return weakref.ref(Payload)

        payload = register_schema()
        assert payload() is not None
        hg._shutdown()
        gc.collect()
        assert payload() is None
        assert finalized == ["Payload"]
        """,
        """
        import gc
        import weakref
        from dataclasses import dataclass
        from types import GenericAlias
        from typing import Generic, TypeVar

        import hgraph as hg

        VALUE = TypeVar("VALUE")

        def register_dataclass():
            @dataclass
            class Box(Generic[VALUE]):
                value: VALUE

            # Avoid Box[int]: typing caches that alias and keeps Box alive.
            hg.reflection.fields(GenericAlias(Box, (int,)))
            return weakref.ref(Box)

        box = register_dataclass()
        assert box() is not None
        hg._shutdown()
        gc.collect()
        assert box() is None
        """,
        """
        import hgraph as hg
        from hgraph._hg import _shutdown

        @hg.schema
        class Payload:
            value: int

        named_symbol = hg.Symbol("shutdown-symbol")
        null_symbol = hg.Symbol()
        assert named_symbol is hg.Symbol("shutdown-symbol")
        assert null_symbol is hg.Symbol()

        _shutdown()
        _shutdown()
        """,
    ],
    ids=[
        "scalar-schema",
        "generic-schema",
        "native-schema",
        "automatic-enum",
        "native-enum",
        "key-exception",
        "native-stop",
        "reentrant",
        "dataclass-reflection",
        "twice-symbols",
    ],
)
def test_python_references_are_released_before_interpreter_shutdown(script):
    _run_shutdown_script(script)
