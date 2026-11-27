import os
import subprocess
import sys
import textwrap
import types
from dataclasses import dataclass
from datetime import date, datetime

os.environ.setdefault("HG_PYTHON_FRAME_TYPE", "arrow")

import pyarrow as pa
import pytest

import hgraph as hg
from hg_frame import Frame, NativeFrame


@hg.schema
class Quote:
    bid: float
    ask: float


@hg.schema
class NullableFields:
    row_id: int
    enabled: bool
    note: str


@dataclass(frozen=True)
class TemporalQuote:
    day: date
    timestamp: datetime


@hg.schema
class QuoteBundle:
    quote: Frame[Quote]


def arrow_quote(bid: float = 100.5, ask: float = 101.5) -> pa.Table:
    return pa.table({"ask": [ask], "bid": [bid]})


class ArrowStreamOnly:
    def __init__(self, table: pa.Table):
        self.table = table

    def __arrow_c_stream__(self, requested_schema=None):
        return self.table.__arrow_c_stream__(requested_schema)


@hg.graph
def frame_identity(value: hg.TS[Frame[Quote]]) -> hg.TS[Frame[Quote]]:
    return value


def test_run_graph_uses_global_frame_format_and_reorders_input_columns():
    assert os.environ["HG_PYTHON_FRAME_TYPE"] == "arrow"

    result = hg.run_graph(frame_identity, hg.ticks([arrow_quote()]))

    assert isinstance(result[0], pa.Table)
    assert result[0].column_names == ["bid", "ask"]
    assert result[0].to_pydict() == {"bid": [100.5], "ask": [101.5]}


@pytest.mark.parametrize("representation", ["arrow", "native", "polars", "pandas"])
def test_run_graph_accepts_frame_constants_and_histories(representation):
    first = arrow_quote()
    second = arrow_quote(102.5, 103.5)

    if representation == "native":
        native_values = []

        @hg.compute_node(frame="native")
        def capture_native_frame(value: hg.TS[Frame[Quote]]) -> hg.TS[int]:
            native_values.append(value.value)
            return value.value.size

        @hg.graph
        def native_graph(value: hg.TS[Frame[Quote]]) -> hg.TS[int]:
            return capture_native_frame(value)

        hg.run_graph(native_graph, hg.ticks([first, second]))
        first, second = native_values
    elif representation == "polars":
        polars = pytest.importorskip("polars")
        first, second = (polars.from_arrow(frame) for frame in (first, second))
    elif representation == "pandas":
        pandas = pytest.importorskip("pandas")
        first, second = (frame.to_pandas(types_mapper=pandas.ArrowDtype) for frame in (first, second))

    constant = hg.run_graph(frame_identity, first)
    history = hg.run_graph(frame_identity, [first, None, hg.INVALID, second])

    assert [value.to_pydict() for value in constant] == [{"bid": [100.5], "ask": [101.5]}]
    assert [None if value is None else value.to_pydict() for value in history] == [
        {"bid": [100.5], "ask": [101.5]}, None, None, {"bid": [102.5], "ask": [103.5]}
    ]


@pytest.mark.parametrize(
    "representation", [None, "native", "arrow", "pandas", "polars"],
    ids=["native-default", "native", "arrow", "pandas", "polars"],
)
def test_global_frame_format_can_be_selected_with_environment(representation):
    selected = representation or "native"
    if selected == "pandas":
        pytest.importorskip("pandas")
    if selected == "polars":
        pytest.importorskip("polars")

    program = textwrap.dedent(
        f"""
        import pyarrow as pa
        import hgraph as hg
        import hg_frame
        from hg_frame import Frame

        @hg.schema
        class Quote:
            bid: float

        if {selected!r} == "native":
            expected_type = hg_frame.NativeFrame
        elif {selected!r} == "arrow":
            expected_type = pa.Table
        elif {selected!r} == "pandas":
            import pandas
            expected_type = pandas.DataFrame
        else:
            import polars
            expected_type = polars.DataFrame

        @hg.compute_node
        def echo(value: hg.TS[Frame[Quote]]) -> hg.TS[Frame[Quote]]:
            assert isinstance(value.value, expected_type)
            return value.value

        @hg.graph
        def graph(value: hg.TS[Frame[Quote]]) -> hg.TS[Frame[Quote]]:
            return echo(value)

        result = hg.run_graph(graph, hg.ticks([pa.table({{"bid": [100.5]}})]))
        assert isinstance(result[0], expected_type)
        """
    )
    environment = os.environ.copy()
    if representation is None:
        environment.pop("HG_PYTHON_FRAME_TYPE", None)
    else:
        environment["HG_PYTHON_FRAME_TYPE"] = representation
    result = subprocess.run(
        [sys.executable, "-c", program], capture_output=True, text=True, env=environment
    )
    assert result.returncode == 0, result.stdout + result.stderr


def test_frame_input_accepts_arrow_c_stream():
    result = hg.run_graph(frame_identity, hg.ticks([ArrowStreamOnly(arrow_quote())]))

    assert result[0].column_names == ["bid", "ask"]
    assert result[0].to_pydict() == {"bid": [100.5], "ask": [101.5]}


def test_frame_input_accepts_pandas_interchange():
    pandas = pytest.importorskip("pandas")
    frame = pandas.DataFrame(
        {"ask": [101.5], "bid": [100.5]}, index=pandas.Index(["row-1"], name="record")
    )

    result = hg.run_graph(frame_identity, hg.ticks([frame]))

    assert result[0].column_names == ["bid", "ask"]
    assert result[0].to_pydict() == {"bid": [100.5], "ask": [101.5]}


def test_frame_input_accepts_polars_interchange():
    polars = pytest.importorskip("polars")
    frame = polars.DataFrame({"ask": [101.5], "bid": [100.5]})

    result = hg.run_graph(frame_identity, hg.ticks([frame]))

    assert result[0].column_names == ["bid", "ask"]
    assert result[0].to_pydict() == {"bid": [100.5], "ask": [101.5]}


@pytest.mark.parametrize("representation", ["native", "arrow", "pandas", "polars"])
@pytest.mark.parametrize("row_counts", [[1], [0, 1, 0]], ids=["populated", "empty-populated-empty"])
def test_node_frame_formats_roundtrip_to_global_capture(representation, row_counts):
    pandas = pytest.importorskip("pandas") if representation == "pandas" else None
    polars = pytest.importorskip("polars") if representation == "polars" else None

    @hg.compute_node(frame=representation)
    def echo(value: hg.TS[Frame[Quote]]) -> hg.TS[Frame[Quote]]:
        if representation == "native":
            assert isinstance(value.value, NativeFrame)
        elif representation == "arrow":
            assert isinstance(value.value, pa.Table)
            assert value.value.column_names == ["bid", "ask"]
            assert value.value.schema.types == [pa.float64(), pa.float64()]
        elif representation == "pandas":
            assert isinstance(value.value, pandas.DataFrame)
            assert list(value.value.columns) == ["bid", "ask"]
            assert list(value.value.dtypes) == [
                pandas.ArrowDtype(pa.float64()), pandas.ArrowDtype(pa.float64())
            ]
        else:
            assert isinstance(value.value, polars.DataFrame)
            assert value.value.columns == ["bid", "ask"]
            assert value.value.schema == {"bid": polars.Float64, "ask": polars.Float64}
        return value.value

    @hg.graph
    def graph(value: hg.TS[Frame[Quote]]) -> hg.TS[Frame[Quote]]:
        return echo(value)

    inputs = [arrow_quote().slice(0, count) for count in row_counts]
    result = hg.run_graph(graph, hg.ticks(inputs))

    assert [frame.num_rows for frame in result] == row_counts
    assert isinstance(result[0], pa.Table)
    for frame in result:
        assert frame.column_names == ["bid", "ask"]
        assert frame.schema.types == [pa.float64(), pa.float64()]
    assert [frame.to_pydict() for frame in result] == [
        {"bid": [100.5] if count else [], "ask": [101.5] if count else []} for count in row_counts
    ]


def test_lifecycle_callbacks_use_the_node_frame_format():
    pandas = pytest.importorskip("pandas")
    callbacks = []

    @hg.node(frame="pandas")
    def count_rows(value: Frame[Quote]) -> int:
        assert isinstance(value, pandas.DataFrame)
        return len(value)

    @count_rows.start
    def start(value: Frame[Quote]):
        assert isinstance(value, pandas.DataFrame)
        callbacks.append("start")

    @count_rows.stop
    def stop(value: Frame[Quote]):
        assert isinstance(value, pandas.DataFrame)
        callbacks.append("stop")

    @hg.graph
    def graph() -> hg.TS[int]:
        return count_rows(arrow_quote())

    assert hg.run_graph(graph) == [1]
    assert callbacks == ["start", "stop"]


def test_generic_node_specialization_retains_its_frame_format():
    polars = pytest.importorskip("polars")

    @hg.compute_node(frame="polars")
    def echo[SCHEMA](value: hg.TS[Frame[SCHEMA]]) -> hg.TS[Frame[SCHEMA]]:
        assert isinstance(value.value, polars.DataFrame)
        return value.value

    specialized_echo = echo[Quote]

    @hg.graph
    def graph(value: hg.TS[Frame[Quote]]) -> hg.TS[Frame[Quote]]:
        return specialized_echo(value)

    result = hg.run_graph(graph, hg.ticks([arrow_quote()]))

    assert isinstance(result[0], pa.Table)
    assert result[0].to_pydict() == {"bid": [100.5], "ask": [101.5]}


def test_reexported_callback_uses_its_defining_module_options():
    polars = pytest.importorskip("polars")
    module_options = globals().get("__hg_node_options__")
    callback_module = types.ModuleType("reexported_frame_callback")
    callback_module.__hg_node_options__ = {"frame": "native"}
    sys.modules[callback_module.__name__] = callback_module
    globals()["__hg_node_options__"] = {"frame": "polars"}
    try:
        def count_rows(value: hg.TS[Frame[Quote]]) -> hg.TS[int]:
            assert isinstance(value.value, polars.DataFrame)
            return value.value.height

        count_rows.__module__ = callback_module.__name__
        node = hg.compute_node(count_rows)

        @hg.graph
        def graph(value: hg.TS[Frame[Quote]]) -> hg.TS[int]:
            return node(value)

        assert hg.run_graph(graph, hg.ticks([arrow_quote()])) == [1]
    finally:
        if module_options is None:
            globals().pop("__hg_node_options__", None)
        else:
            globals()["__hg_node_options__"] = module_options
        del sys.modules[callback_module.__name__]


def test_hierarchical_frame_field_uses_each_node_frame_format():
    polars = pytest.importorskip("polars")

    @hg.compute_node(frame="native")
    def count_native(value: hg.TS[QuoteBundle]) -> hg.TS[int]:
        assert isinstance(value.value.quote, NativeFrame)
        return value.value.quote.size

    @hg.compute_node(frame="polars")
    def count_polars(value: hg.TS[QuoteBundle]) -> hg.TS[int]:
        assert isinstance(value.value.quote, polars.DataFrame)
        return value.value.quote.height

    @hg.graph
    def graph(value: hg.TS[QuoteBundle]) -> hg.TS[int]:
        return count_native(value) + count_polars(value)

    bundle = QuoteBundle(quote=arrow_quote())
    assert hg.run_graph(graph, hg.ticks([bundle])) == [2]


def test_module_and_node_options_override_global_frame_format():
    pandas = pytest.importorskip("pandas")
    polars = pytest.importorskip("polars")
    module_options = globals().get("__hg_node_options__")
    globals()["__hg_node_options__"] = {"frame": "polars"}
    try:
        @hg.compute_node
        def module_frame(value: hg.TS[Frame[Quote]]) -> hg.TS[int]:
            assert isinstance(value.value, polars.DataFrame)
            return value.value.height

        @hg.compute_node(frame="native")
        def node_frame(value: hg.TS[Frame[Quote]]) -> hg.TS[int]:
            assert isinstance(value.value, NativeFrame)
            return value.value.size

        @hg.compute_node(frame="pandas")
        def pandas_frame(value: hg.TS[Frame[Quote]]) -> hg.TS[int]:
            assert isinstance(value.value, pandas.DataFrame)
            assert isinstance(value.value["bid"].dtype, pandas.ArrowDtype)
            return len(value.value)

        @hg.graph
        def count_rows(value: hg.TS[Frame[Quote]]) -> hg.TS[int]:
            return module_frame(value) + node_frame(value) + pandas_frame(value)

        assert hg.run_graph(count_rows, hg.ticks([arrow_quote()])) == [3]
    finally:
        if module_options is None:
            globals().pop("__hg_node_options__", None)
        else:
            globals()["__hg_node_options__"] = module_options


def test_shared_nested_scalar_uses_each_node_frame_format():
    polars = pytest.importorskip("polars")

    @hg.compute_node(frame="native")
    def native_list(value: hg.TS[tuple[Frame[Quote], ...]]) -> hg.TS[int]:
        assert isinstance(value.value[0], NativeFrame)
        return value.value[0].size

    @hg.compute_node(frame="polars")
    def polars_list(value: hg.TS[tuple[Frame[Quote], ...]]) -> hg.TS[int]:
        assert isinstance(value.value[0], polars.DataFrame)
        return value.value[0].height

    @hg.graph
    def count_rows(value: hg.TS[tuple[Frame[Quote], ...]]) -> hg.TS[int]:
        return native_list(value) + polars_list(value)

    assert hg.run_graph(count_rows, hg.ticks([(arrow_quote(),)])) == [2]


def test_native_frame_keeps_storage_after_graph_run_and_supports_arrow_stream():
    retained = []

    @hg.compute_node(frame="native")
    def keep_frame(value: hg.TS[Frame[Quote]]) -> hg.TS[int]:
        retained.append(value.value)
        return value.value.size

    @hg.graph
    def graph(value: hg.TS[Frame[Quote]]) -> hg.TS[int]:
        return keep_frame(value)

    assert hg.run_graph(graph, hg.ticks([arrow_quote(), arrow_quote(102.5, 103.5)])) == [1, 1]
    assert [frame.size for frame in retained] == [1, 1]

    copied = pa.RecordBatchReader.from_stream(retained[0]).read_all()
    assert copied.column_names == ["bid", "ask"]
    assert copied.to_pydict() == {"bid": [100.5], "ask": [101.5]}

    native_input_result = hg.run_graph(frame_identity, hg.ticks([retained[1]]))
    assert native_input_result[0].to_pydict() == {"bid": [102.5], "ask": [103.5]}


@pytest.mark.parametrize(
    "table",
    [
        pa.table({"bid": [100.5], "unknown": [101.5]}),
        pa.Table.from_arrays([pa.array([100.5]), pa.array([101.5])], names=["bid", "bid"]),
    ],
    ids=["wrong-names", "duplicate-names"],
)
def test_frame_input_rejects_columns_that_do_not_match_schema(table):
    with pytest.raises((TypeError, ValueError)):
        hg.run_graph(frame_identity, hg.ticks([table]))


@pytest.mark.parametrize(
    "table",
    [
        pa.table({"row_id": [1], "enabled": [True]}),
        pa.table({"row_id": [1], "enabled": [True], "note": ["ok"], "extra": [1]}),
        pa.table({"row_id": ["one"], "enabled": [True], "note": ["ok"]}),
    ],
    ids=["missing-field", "extra-field", "wrong-column-type"],
)
def test_frame_input_rejects_missing_extra_and_wrongly_typed_columns(table):
    @hg.graph
    def identity(value: hg.TS[Frame[NullableFields]]) -> hg.TS[Frame[NullableFields]]:
        return value

    with pytest.raises((TypeError, ValueError)):
        hg.run_graph(identity, hg.ticks([table]))


def test_pandas_frame_roundtrip_preserves_nullable_arrow_columns():
    pandas = pytest.importorskip("pandas")
    source = pa.table(
        {"note": ["ok", None], "enabled": [True, None], "row_id": [1, None]}
    ).to_pandas(types_mapper=pandas.ArrowDtype)

    @hg.compute_node(frame="pandas")
    def echo(value: hg.TS[Frame[NullableFields]]) -> hg.TS[Frame[NullableFields]]:
        assert value.value.dtypes.to_list() == [
            pandas.ArrowDtype(pa.int64()),
            pandas.ArrowDtype(pa.bool_()),
            pandas.ArrowDtype(pa.large_string()),
        ]
        return value.value

    @hg.graph
    def graph(value: hg.TS[Frame[NullableFields]]) -> hg.TS[Frame[NullableFields]]:
        return echo(value)

    result = hg.run_graph(graph, hg.ticks([source]))

    assert result[0].column_names == ["row_id", "enabled", "note"]
    assert result[0].to_pydict() == {"row_id": [1, None], "enabled": [True, None], "note": ["ok", None]}


def test_temporal_dataclass_frame_roundtrip_preserves_date_and_datetime():
    day = date(2026, 11, 25)
    timestamp = datetime(2026, 11, 25, 12, 30, 45)
    source = pa.table(
        {
            "timestamp": pa.array([timestamp], type=pa.timestamp("us")),
            "day": pa.array([day], type=pa.date32()),
        }
    )

    @hg.compute_node(frame="pandas")
    def echo(value: hg.TS[Frame[TemporalQuote]]) -> hg.TS[Frame[TemporalQuote]]:
        assert value.value["day"].to_list() == [day]
        assert value.value["timestamp"].to_list() == [timestamp]
        return value.value

    @hg.graph
    def graph(value: hg.TS[Frame[TemporalQuote]]) -> hg.TS[Frame[TemporalQuote]]:
        return echo(value)

    result = hg.run_graph(graph, hg.ticks([source]))

    assert result[0].column_names == ["day", "timestamp"]
    assert result[0].column("day").type == pa.date32()
    assert result[0].column("timestamp").type == pa.timestamp("us")
    assert result[0].to_pydict() == {"day": [day], "timestamp": [timestamp]}
