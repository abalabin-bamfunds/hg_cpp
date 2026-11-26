#pragma once

#include <hg/frame/arrow.hpp>

#include <arrow/ipc/api.h>

#include <string>

namespace hg::frame {

namespace arrow_ipc_details {

arrow::Result<std::string> write(const arrow::Table &table, const arrow::ipc::IpcWriteOptions &options);

} // namespace arrow_ipc_details

/**
 * Serialize a frame view as an owning Arrow IPC stream.
 *
 * The returned string owns the complete stream and remains valid after the source changes or is destroyed.
 * Serialization borrows numeric and Boolean values synchronously, packs strings and symbol dictionaries as
 * large_utf8, and writes directly into the returned string. Validity, dictionary indices, missing value buffers,
 * slice alignment, and compression can require temporary buffers. The source must remain valid and unchanged
 * until this returns.
 */
template <template <template <typename, auto...> typename> typename Schema>
arrow::Result<std::string>
to_arrow_ipc(const FrameView<Schema> &frame,
             const arrow::ipc::IpcWriteOptions &options = arrow::ipc::IpcWriteOptions::Defaults()) {
    ARROW_ASSIGN_OR_RAISE(auto table, arrow_details::export_runtime_frame<arrow_details::FrameExport::ipc>(frame));
    return arrow_ipc_details::write(*table, options);
}

} // namespace hg::frame
