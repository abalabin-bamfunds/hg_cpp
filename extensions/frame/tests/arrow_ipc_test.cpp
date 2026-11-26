#include <hg/frame/arrow_ipc.hpp>

#include <arrow/io/memory.h>
#include <arrow/util/compression.h>

#include <array>
#include <cstdio>
#include <cstdint>
#include <memory>
#include <memory_resource>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace hg;
using namespace hg::frame;

template <template <typename, auto...> typename Field> struct IPCFrame {
    Field<bool> enabled;
    Field<i64> count;
    Field<double> value;
    Field<string> label;
    Field<symbol> venue;
};

template <template <typename, auto...> typename Field> struct EmptyIPCFrame {};

void require(bool condition, const char *message) {
    if (!condition)
        throw std::runtime_error{message};
}

template <typename T> T value_or_throw(arrow::Result<T> result) {
    if (!result.ok())
        throw std::runtime_error{result.status().ToString()};
    return std::move(result).ValueUnsafe();
}

std::string serialize(const FrameView<IPCFrame> &view, const arrow::ipc::IpcWriteOptions &options =
                                                                  arrow::ipc::IpcWriteOptions::Defaults()) {
    return value_or_throw(to_arrow_ipc(view, options));
}

std::shared_ptr<arrow::Table> decode(std::string bytes) {
    auto buffer = arrow::Buffer::FromString(std::move(bytes));
    auto input = std::make_shared<arrow::io::BufferReader>(std::move(buffer));
    auto reader = value_or_throw(arrow::ipc::RecordBatchStreamReader::Open(std::move(input)));
    return value_or_throw(arrow::Table::FromRecordBatchReader(reader.get()));
}

Frame<IPCFrame> make_frame() {
    return Frame<IPCFrame>{IPCFrame<Column>{
        .enabled = Column<bool>{std::vector<std::optional<bool>>{true, std::nullopt, true, false}},
        .count = Column<i64>{std::vector<std::optional<i64>>{10, std::nullopt, 30, 40}},
        .value = Column<double>{std::vector<std::optional<double>>{std::nullopt, std::nullopt, std::nullopt,
                                                                    std::nullopt}},
        .label = Column<string>{std::vector<std::optional<std::string_view>>{
            std::string_view{}, std::nullopt, std::string_view{"東京"}, std::string_view{"long label value"}}},
        .venue = Column<symbol>{std::vector<std::optional<symbol>>{
            std::nullopt, symbol{}, symbol{""}, symbol{"XNAS"}}}}};
}

Frame<IPCFrame> make_repetitive_frame(std::size_t rows) {
    const auto label = std::string_view{
        "repeated frame text value used to verify Arrow IPC compression reaches the stream writer"};
    return Frame<IPCFrame>{IPCFrame<Column>{
        .enabled = Column<bool>{std::vector<std::optional<bool>>(rows, true)},
        .count = Column<i64>{std::vector<std::optional<i64>>(rows, 17)},
        .value = Column<double>{std::vector<std::optional<double>>(rows, 3.5)},
        .label = Column<string>{std::vector<std::optional<std::string_view>>(rows, label)},
        .venue = Column<symbol>{std::vector<std::optional<symbol>>(rows, symbol{"XNAS"})}}};
}

arrow::ipc::IpcWriteOptions compressed_options(arrow::Compression::type codec_type) {
    auto options = arrow::ipc::IpcWriteOptions::Defaults();
    auto codec = value_or_throw(arrow::util::Codec::Create(codec_type));
    options.codec = std::move(codec);
    return options;
}

void verify_values(const arrow::Table &input) {
    const auto combined = value_or_throw(input.CombineChunks());
    const auto &table = *combined;
    require(table.num_rows() == 4 && table.num_columns() == 5, "IPC round trip changed the frame shape");
    require(table.schema()->field(0)->name() == "enabled" && table.schema()->field(1)->name() == "count" &&
                table.schema()->field(2)->name() == "value" && table.schema()->field(3)->name() == "label" &&
                table.schema()->field(4)->name() == "venue",
            "IPC round trip changed frame field order or names");

    const auto enabled = std::static_pointer_cast<arrow::BooleanArray>(table.column(0)->chunk(0));
    const auto count = std::static_pointer_cast<arrow::Int64Array>(table.column(1)->chunk(0));
    const auto value = std::static_pointer_cast<arrow::DoubleArray>(table.column(2)->chunk(0));
    const auto label = std::static_pointer_cast<arrow::LargeStringArray>(table.column(3)->chunk(0));
    const auto venue = std::static_pointer_cast<arrow::DictionaryArray>(table.column(4)->chunk(0));
    const auto categories = std::static_pointer_cast<arrow::LargeStringArray>(venue->dictionary());

    require(enabled->type_id() == arrow::Type::BOOL && enabled->Value(0) && enabled->IsNull(1) &&
                enabled->Value(2) && !enabled->Value(3) && enabled->null_count() == 1,
            "IPC round trip changed Boolean values or validity");
    require(count->Value(0) == 10 && count->IsNull(1) && count->Value(2) == 30 && count->Value(3) == 40,
            "IPC round trip changed integer values or validity");
    require(value->null_count() == 4, "IPC round trip changed an all-null column");
    require(label->GetView(0).empty() && label->IsNull(1) && label->GetView(2) == "東京" &&
                label->GetView(3) == "long label value",
            "IPC round trip changed string values, Unicode, empty text, or validity");
    require(venue->type_id() == arrow::Type::DICTIONARY &&
                venue->dict_type()->value_type()->id() == arrow::Type::LARGE_STRING && venue->IsNull(0) &&
                !venue->IsNull(1) && categories->IsNull(venue->GetValueIndex(1)) && !venue->IsNull(2) &&
                !categories->IsNull(venue->GetValueIndex(2)) &&
                categories->GetView(venue->GetValueIndex(2)).empty() && !venue->IsNull(3) &&
                categories->GetView(venue->GetValueIndex(3)) == "XNAS",
            "IPC round trip conflated null, default, empty, or interned symbols");
}

void test_raw_and_compressed_round_trips() {
    auto frame = make_frame();
    const auto view = FrameView<IPCFrame>{frame};
    for (const auto &options : std::array{
             arrow::ipc::IpcWriteOptions::Defaults(), compressed_options(arrow::Compression::LZ4_FRAME),
             compressed_options(arrow::Compression::ZSTD)}) {
        const auto table = decode(serialize(view, options));
        verify_values(*table);
    }
}

void test_invalid_compression_options_return_an_error() {
    auto frame = make_frame();
    const auto view = FrameView<IPCFrame>{frame};
    auto options = compressed_options(arrow::Compression::ZSTD);
    options.min_space_savings = 2.0;
    require(!to_arrow_ipc(view, options).ok(), "IPC export accepted an invalid compression threshold");
}

void test_compression_reduces_repetitive_stream_size() {
    auto frame = make_repetitive_frame(1000);
    const auto view = FrameView<IPCFrame>{frame};
    const auto raw = serialize(view);
    for (const auto codec : {arrow::Compression::LZ4_FRAME, arrow::Compression::ZSTD}) {
        const auto compressed = serialize(view, compressed_options(codec));
        require(compressed.size() < raw.size(), "Arrow IPC compression did not reduce a repetitive stream");
        const auto table = value_or_throw(decode(compressed)->CombineChunks());
        require(table->num_rows() == 1000 &&
                    std::static_pointer_cast<arrow::LargeStringArray>(table->column(3)->chunk(0))->GetView(999) ==
                        "repeated frame text value used to verify Arrow IPC compression reaches the stream writer",
                "compressed IPC round trip changed repetitive frame values");
    }
}

void test_chunked_sliced_arrow_backed_frame_view() {
    auto frame = make_frame();
    const auto view = FrameView<IPCFrame>{frame};
    const auto original = value_or_throw(copy_to_arrow(view));
    auto columns = std::vector<std::shared_ptr<arrow::ChunkedArray>>{};
    columns.reserve(static_cast<std::size_t>(original->num_columns()));
    for (auto index = 0; index != original->num_columns(); ++index) {
        const auto &column = original->column(index);
        auto array = column->chunk(0);
        if (index == 0) {
            // The second chunk starts at bit 15 and crosses a byte boundary with a null cell.
            auto builder = arrow::BooleanBuilder{};
            const auto values = std::array<std::uint8_t, 18>{
                false, false, false, false, false, false, false, false, false,
                false, false, false, false, false, true, false, true, false};
            auto validity = std::array<std::uint8_t, 18>{};
            validity.fill(1);
            validity[15] = 0;
            require(builder.AppendValues(values.data(), values.size(), validity.data()).ok(),
                    "could not build the offset Boolean source");
            require(builder.Finish(&array).ok(), "could not finish the offset Boolean source");
            array = array->Slice(14, 4);
        }
        const auto split = index % 3 + 1;
        columns.push_back(value_or_throw(arrow::ChunkedArray::Make(
            {array->Slice(0, split), array->Slice(split, 4 - split)}, column->type())));
    }
    const auto chunked = arrow::Table::Make(original->schema(), std::move(columns));
    const auto imported = value_or_throw(from_arrow<IPCFrame>(chunked));
    const auto imported_view = Scalar<Frame<IPCFrame>>::from(imported).value();
    for (const auto &options : std::array{
             arrow::ipc::IpcWriteOptions::Defaults(), compressed_options(arrow::Compression::LZ4_FRAME),
             compressed_options(arrow::Compression::ZSTD)}) {
        const auto table = decode(serialize(imported_view, options));
        require(table->column(0)->num_chunks() > 1,
                "IPC writer did not preserve numeric chunk boundaries as record batches");
        verify_values(*table);
    }
}

void test_runtime_schema_frame_view() {
    auto frame = make_frame();
    const auto view = FrameView<IPCFrame>{frame};
    const auto table = value_or_throw(copy_to_arrow(view));
    const auto imported = value_or_throw(from_arrow(table));
    const auto runtime_view = Scalar<Frame<SCHEMA>>::from(imported).value();
    verify_values(*decode(value_or_throw(to_arrow_ipc(runtime_view))));
}

void test_stream_owns_source_values() {
    for (const auto &options : std::array{
             arrow::ipc::IpcWriteOptions::Defaults(), compressed_options(arrow::Compression::LZ4_FRAME),
             compressed_options(arrow::Compression::ZSTD)}) {
        const auto bytes = [&] {
            auto frame = make_frame();
            const auto view = FrameView<IPCFrame>{frame};
            auto result = serialize(view, options);
            frame = Frame<IPCFrame>{IPCFrame<Column>{
                .enabled = Column<bool>{{false}}, .count = Column<i64>{{999}}, .value = Column<double>{{1.0}},
                .label = Column<string>{{std::string_view{"changed"}}},
                .venue = Column<symbol>{{symbol{"changed"}}}}};
            return result;
        }();
        verify_values(*decode(bytes));
    }
}

void test_empty_frames() {
    auto empty_frame = Frame<IPCFrame>{IPCFrame<Column>{
        .enabled = Column<bool>{}, .count = Column<i64>{}, .value = Column<double>{}, .label = Column<string>{},
        .venue = Column<symbol>{}}};
    const auto empty_view = FrameView<IPCFrame>{empty_frame};
    const auto empty_table = decode(serialize(empty_view));
    require(empty_table->num_rows() == 0 && empty_table->num_columns() == 5,
            "IPC round trip changed an empty frame");

    auto zero_field_frame = Frame<EmptyIPCFrame>{EmptyIPCFrame<Column>{}, 3};
    const auto zero_field_view = FrameView<EmptyIPCFrame>{zero_field_frame};
    const auto zero_field_table = decode(value_or_throw(to_arrow_ipc(zero_field_view)));
    require(zero_field_table->num_rows() == 3 && zero_field_table->num_columns() == 0,
            "IPC round trip changed a zero-field frame with rows");
}

void test_filtered_noncontiguous_frame_view() {
    auto resource = std::pmr::monotonic_buffer_resource{};
    const auto memory = allocator{resource};
    auto native = NativeFrame<IPCFrame>{};
    auto release = util::scope_exit{[&]() noexcept { native.release(memory); }};
    const auto time = MIN_DT + EvaluationTime::duration{1};
    const auto first = native.add(Row<IPCFrame>{
        .enabled = true, .count = 10, .value = 1.0, .label = std::string_view{"first"}, .venue = symbol{"XNAS"}},
        time, memory);
    const auto removed = native.add(Row<IPCFrame>{
        .enabled = false, .count = 20, .value = 2.0, .label = std::string_view{"removed"},
        .venue = symbol{"XNYS"}}, time, memory);
    const auto last = native.add(Row<IPCFrame>{
        .enabled = true, .count = 30, .value = 3.0, .label = std::string_view{"last"}, .venue = symbol{"XNAS"}},
        time, memory);
    require(native.erase(removed, time, memory), "could not remove the middle native frame row");

    const auto storage = native.scalar_storage();
    auto columns = FrameView<IPCFrame>::columns_type{};
    columns.enabled = scalar_storage_traits<Column<bool>>::read(storage.columns.enabled);
    columns.count = scalar_storage_traits<Column<i64>>::read(storage.columns.count);
    columns.value = scalar_storage_traits<Column<double>>::read(storage.columns.value);
    columns.label = scalar_storage_traits<Column<string>>::read(storage.columns.label);
    columns.venue = scalar_storage_traits<Column<symbol>>::read(storage.columns.venue);
    const auto view = FrameView<IPCFrame>{columns, native.size()};
    const auto table = value_or_throw(decode(serialize(view))->CombineChunks());
    const auto counts = std::static_pointer_cast<arrow::Int64Array>(table->column(1)->chunk(0));
    const auto labels = std::static_pointer_cast<arrow::LargeStringArray>(table->column(3)->chunk(0));
    require(table->num_rows() == 2 && counts->Value(0) == 10 && counts->Value(1) == 30 &&
                labels->GetView(0) == "first" && labels->GetView(1) == "last" && native.contains(first) &&
                native.contains(last),
            "IPC round trip changed filtered noncontiguous row order or values");
}

} // namespace

int main() {
    try {
        test_raw_and_compressed_round_trips();
        test_invalid_compression_options_return_an_error();
        test_compression_reduces_repetitive_stream_size();
        test_chunked_sliced_arrow_backed_frame_view();
        test_runtime_schema_frame_view();
        test_stream_owns_source_values();
        test_empty_frames();
        test_filtered_noncontiguous_frame_view();
        return 0;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
