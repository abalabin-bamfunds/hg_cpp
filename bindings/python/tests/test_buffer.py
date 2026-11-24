import gc

import pytest

import hgraph as hg
from hgraph._hg_test_extension import native_buffer_chain


def test_buffer_copies_bytes_like_values_and_native_handles():
    source = bytearray(b"payload")
    value = hg.Buffer(source)
    copied = hg.Buffer(value)
    source[0] = ord("P")

    assert bytes(value) == b"payload"
    assert bytes(copied) == b"payload"
    assert len(value) == 7
    assert bytes(hg.Buffer()) == b""
    assert len(hg.Buffer()) == 0


def test_buffer_requires_contiguous_bytes_like_values():
    with pytest.raises(TypeError, match="bytes-like"):
        hg.Buffer(object())

    with pytest.raises(TypeError, match="contiguous"):
        hg.Buffer(memoryview(b"abcdef")[::2])


def test_run_graph_recognizes_and_converts_buffer_scalars():
    @hg.graph
    def identity(value: hg.TS[hg.Buffer]) -> hg.TS[hg.Buffer]:
        return value

    result = hg.run_graph(identity, hg.Buffer(b"graph payload"))[0]
    assert isinstance(result, hg.Buffer)
    assert bytes(result) == b"graph payload"


def test_run_graph_recognizes_buffer_values_in_tick_sequences():
    @hg.graph
    def identity(value: hg.TS[hg.Buffer]) -> hg.TS[hg.Buffer]:
        return value

    values = [hg.Buffer(b"first tick"), hg.Buffer(b"second tick")]
    result = hg.run_graph(identity, values)
    assert [bytes(value) for value in result] == [b"first tick", b"second tick"]


def test_run_graph_converts_tuples_of_buffers():
    @hg.graph
    def identity(value: hg.TS[tuple[hg.Buffer, ...]]) -> hg.TS[tuple[hg.Buffer, ...]]:
        return value

    values = (hg.Buffer(b"first"), hg.Buffer(b"second"))
    result = hg.run_graph(identity, values)[0]
    assert tuple(bytes(value) for value in result) == (b"first", b"second")


def test_native_chained_buffer_survives_scalar_conversion():
    value = native_buffer_chain()
    gc.collect()

    assert isinstance(value, hg.Buffer)
    assert bytes(value) == b"native chained buffer payload"
    assert len(value) == len(bytes(value))
