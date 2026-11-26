#include <hg/frame/arrow_ipc.hpp>

#include <arrow/io/interfaces.h>
#include <arrow/util/byte_size.h>

#include <algorithm>
#include <limits>
#include <new>

namespace hg::frame::arrow_ipc_details {

namespace {

class StringOutputStream final : public arrow::io::OutputStream {
  public:
    StringOutputStream() { set_mode(arrow::io::FileMode::WRITE); }

    arrow::Status Close() override {
        closed_ = true;
        return arrow::Status::OK();
    }

    bool closed() const override { return closed_; }

    arrow::Result<std::int64_t> Tell() const override { return static_cast<std::int64_t>(bytes_.size()); }

    arrow::Status Write(const void *data, std::int64_t size) override {
        if (closed_)
            return arrow::Status::Invalid("cannot write to a closed IPC output stream");
        if (size < 0)
            return arrow::Status::Invalid("IPC output write size is negative");
        if (static_cast<std::uint64_t>(size) > bytes_.max_size() - bytes_.size() ||
            size > std::numeric_limits<std::int64_t>::max() - static_cast<std::int64_t>(bytes_.size()))
            return arrow::Status::CapacityError("IPC stream exceeds the output string size limit");
        if (size == 0)
            return arrow::Status::OK();
        try {
            bytes_.append(static_cast<const char *>(data), static_cast<std::size_t>(size));
        } catch (const std::bad_alloc &) {
            return arrow::Status::OutOfMemory("could not grow the IPC output string");
        }
        return arrow::Status::OK();
    }

    arrow::Status reserve(std::int64_t size) {
        if (size < 0 || static_cast<std::uint64_t>(size) > bytes_.max_size())
            return arrow::Status::CapacityError("IPC stream exceeds the output string size limit");
        try {
            bytes_.reserve(static_cast<std::size_t>(size));
        } catch (const std::bad_alloc &) {
            return arrow::Status::OutOfMemory("could not reserve the IPC output string");
        }
        return arrow::Status::OK();
    }

    std::string finish() {
        closed_ = true;
        return std::move(bytes_);
    }

  private:
    std::string bytes_;
    bool closed_{};
};

} // namespace

arrow::Result<std::string> write(const arrow::Table &table, const arrow::ipc::IpcWriteOptions &options) {
    auto output = StringOutputStream{};
    // Each additional column chunk boundary can split a record batch. Allow metadata space per possible batch;
    // unusually wide schemas can still grow the string. Compressed streams grow from one allowance instead of
    // reserving the uncompressed buffer size. Neither estimate requires a second serialization pass.
    constexpr auto batch_allowance = std::int64_t{4096};
    auto metadata_allowance = batch_allowance;
    if (!options.codec) {
        for (const auto &column : table.columns()) {
            const auto extra_chunks = std::max(column->num_chunks() - 1, 0);
            if (extra_chunks > (std::numeric_limits<std::int64_t>::max() - metadata_allowance) / batch_allowance)
                return arrow::Status::CapacityError("IPC stream exceeds the signed 64-bit size limit");
            metadata_allowance += extra_chunks * batch_allowance;
        }
    }
    const auto payload_size = options.codec ? std::int64_t{} : arrow::util::TotalBufferSize(table);
    // Fragmentation can make the metadata estimate larger than a small payload. Let those streams grow instead.
    metadata_allowance = std::min(metadata_allowance, std::max(payload_size, batch_allowance));
    if (payload_size > std::numeric_limits<std::int64_t>::max() - metadata_allowance)
        return arrow::Status::CapacityError("IPC stream exceeds the signed 64-bit size limit");
    ARROW_RETURN_NOT_OK(output.reserve(payload_size + metadata_allowance));
    ARROW_ASSIGN_OR_RAISE(auto writer, arrow::ipc::MakeStreamWriter(&output, table.schema(), options));
    ARROW_RETURN_NOT_OK(writer->WriteTable(table));
    ARROW_RETURN_NOT_OK(writer->Close());
    return output.finish();
}

} // namespace hg::frame::arrow_ipc_details
