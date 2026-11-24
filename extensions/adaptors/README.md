# hg-adaptors

`hg-adaptors` provides graph APIs for application data conventions. Its first
API is Stream: a schema combining status, a message, and a structured payload.

Enable `HG_BUILD_ADAPTORS=ON` when building HG. Enable `HG_BUILD_PYTHON=ON` for
the `hg_adaptors` Python package. C++ consumers link `hg::adaptors`.

See [Stream status and payloads](../../docs/user/extensions/stream.md) for
construction, status and message operations, and collection reductions.
