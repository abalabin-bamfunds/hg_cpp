#include <hg/frame/arrow_ipc.hpp>

#include <arrow/io/memory.h>
#include <arrow/util/compression.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <exception>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace hg;
using namespace hg::frame;

template <template <typename, auto...> typename Field> struct BenchmarkRows {
    Field<i64> key;
    Field<double> price;
    Field<i64> sequence;
    Field<bool> active;
    Field<string> label;
    Field<symbol> venue;

    static hg::SchemaMetadata metadata() { return key_metadata<"key">(); }
};

struct Arguments {
    std::size_t rows{1000};
    std::size_t iterations{5};
    std::size_t chunk_rows{};
    std::string_view codec{"raw"};
    std::string_view implementation{"borrowed"};
};

void require(bool condition, const char *message) {
    if (!condition)
        throw std::runtime_error{message};
}

template <typename T> T value_or_throw(arrow::Result<T> result) {
    if (!result.ok())
        throw std::runtime_error{result.status().ToString()};
    return std::move(result).ValueUnsafe();
}

std::size_t parse_size(std::string_view text, const char *option) {
    auto value = std::size_t{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size())
        throw std::invalid_argument{std::string{"invalid value for "} + option};
    return value;
}

Arguments parse_arguments(int argc, char **argv) {
    auto result = Arguments{};
    for (auto index = 1; index < argc; ++index) {
        const auto option = std::string_view{argv[index]};
        if (index + 1 == argc)
            throw std::invalid_argument{std::string{"missing value for "} + std::string{option}};
        const auto value = std::string_view{argv[++index]};
        if (option == "--rows")
            result.rows = parse_size(value, "--rows");
        else if (option == "--iterations")
            result.iterations = parse_size(value, "--iterations");
        else if (option == "--codec")
            result.codec = value;
        else if (option == "--implementation")
            result.implementation = value;
        else if (option == "--chunk-rows")
            result.chunk_rows = parse_size(value, "--chunk-rows");
        else
            throw std::invalid_argument{std::string{"unknown option: "} + std::string{option}};
    }
    if (result.iterations == 0)
        throw std::invalid_argument{"--iterations must be greater than zero"};
    if (result.rows > static_cast<std::size_t>(std::numeric_limits<i64>::max()))
        throw std::invalid_argument{"--rows exceeds Arrow's signed 64-bit row limit"};
    if (result.codec != "raw" && result.codec != "lz4" && result.codec != "zstd")
        throw std::invalid_argument{"--codec must be raw, lz4, or zstd"};
    if (result.implementation != "borrowed" && result.implementation != "copy")
        throw std::invalid_argument{"--implementation must be borrowed or copy"};
    return result;
}

Frame<BenchmarkRows> make_frame(std::size_t row_count) {
    const auto venues = std::array{symbol{"XNAS"}, symbol{"XNYS"}, symbol{"XLON"}, symbol{"XEUR"}};

    auto label_values = std::vector<std::string>{};
    label_values.reserve(row_count);
    auto keys = std::vector<std::optional<i64>>{};
    auto prices = std::vector<std::optional<double>>{};
    auto sequences = std::vector<std::optional<i64>>{};
    auto active = std::vector<std::optional<bool>>{};
    auto text = std::vector<std::optional<std::string_view>>{};
    auto symbols = std::vector<std::optional<symbol>>{};
    keys.reserve(row_count);
    prices.reserve(row_count);
    sequences.reserve(row_count);
    active.reserve(row_count);
    text.reserve(row_count);
    symbols.reserve(row_count);
    for (auto index = std::size_t{}; index != row_count; ++index) {
        keys.emplace_back(static_cast<i64>(index));
        prices.emplace_back(static_cast<double>(index % 100'000) / 100.0);
        sequences.emplace_back(static_cast<i64>(index % 10'000));
        active.emplace_back(index % 2 == 0);
        label_values.push_back(std::string{"instrument-"} + std::to_string(index));
        text.emplace_back(label_values.back());
        symbols.emplace_back(venues[index % venues.size()]);
    }

    return Frame<BenchmarkRows>{BenchmarkRows<Column>{
        .key = Column<i64>{std::move(keys)}, .price = Column<double>{std::move(prices)},
        .sequence = Column<i64>{std::move(sequences)}, .active = Column<bool>{std::move(active)},
        .label = Column<string>{std::move(text)}, .venue = Column<symbol>{std::move(symbols)}}};
}

arrow::ipc::IpcWriteOptions make_options(std::string_view codec_name) {
    auto options = arrow::ipc::IpcWriteOptions::Defaults();
    if (codec_name == "raw")
        return options;

    const auto codec_type = codec_name == "lz4" ? arrow::Compression::LZ4_FRAME : arrow::Compression::ZSTD;
    auto codec_result = arrow::util::Codec::Create(codec_type);
    if (!codec_result.ok())
        throw std::runtime_error{codec_result.status().ToString()};
    options.codec = std::move(codec_result).ValueUnsafe();
    return options;
}

arrow::Result<std::string> encode_copy(const FrameView<BenchmarkRows> &view,
                                       const arrow::ipc::IpcWriteOptions &options) {
    ARROW_ASSIGN_OR_RAISE(auto table, copy_to_arrow(view));
    ARROW_ASSIGN_OR_RAISE(auto output, arrow::io::BufferOutputStream::Create());
    ARROW_ASSIGN_OR_RAISE(auto writer, arrow::ipc::MakeStreamWriter(output, table->schema(), options));
    ARROW_RETURN_NOT_OK(writer->WriteTable(*table));
    ARROW_RETURN_NOT_OK(writer->Close());
    ARROW_ASSIGN_OR_RAISE(auto buffer, output->Finish());
    return buffer->ToString();
}

std::string encode(const FrameView<BenchmarkRows> &view, const arrow::ipc::IpcWriteOptions &options,
                   std::string_view implementation) {
    auto result = implementation == "copy" ? encode_copy(view, options) : to_arrow_ipc(view, options);
    if (!result.ok())
        throw std::runtime_error{result.status().ToString()};
    return std::move(result).ValueUnsafe();
}

std::shared_ptr<arrow::Table> decode(std::string_view bytes) {
    auto buffer = std::make_shared<arrow::Buffer>(reinterpret_cast<const std::uint8_t *>(bytes.data()),
                                                 static_cast<std::int64_t>(bytes.size()));
    auto input = std::make_shared<arrow::io::BufferReader>(std::move(buffer));
    auto reader_result = arrow::ipc::RecordBatchStreamReader::Open(std::move(input));
    if (!reader_result.ok())
        throw std::runtime_error{reader_result.status().ToString()};
    auto reader = std::move(reader_result).ValueUnsafe();
    auto table_result = arrow::Table::FromRecordBatchReader(reader.get());
    if (!table_result.ok())
        throw std::runtime_error{table_result.status().ToString()};
    return std::move(table_result).ValueUnsafe();
}

void verify_round_trip(std::string_view bytes, std::size_t rows) {
    const auto table = decode(bytes);
    require(table->num_rows() == static_cast<std::int64_t>(rows) && table->num_columns() == 6,
            "IPC round trip changed benchmark frame shape");
    require(table->field(0)->name() == "key" && table->field(1)->name() == "price" &&
                table->field(2)->name() == "sequence" && table->field(3)->name() == "active" &&
                table->field(4)->name() == "label" && table->field(5)->name() == "venue",
            "IPC round trip changed benchmark field names");
    if (rows == 0)
        return;

    const auto keys = std::static_pointer_cast<arrow::Int64Array>(table->column(0)->chunk(0));
    const auto labels = std::static_pointer_cast<arrow::LargeStringArray>(table->column(4)->chunk(0));
    const auto venues = std::static_pointer_cast<arrow::DictionaryArray>(table->column(5)->chunk(0));
    const auto last_keys = std::static_pointer_cast<arrow::Int64Array>(table->column(0)->chunks().back());
    require(keys->Value(0) == 0 && last_keys->Value(last_keys->length() - 1) == static_cast<std::int64_t>(rows - 1) &&
                labels->GetView(0) == "instrument-0" &&
                venues->type_id() == arrow::Type::DICTIONARY &&
                venues->dict_type()->value_type()->id() == arrow::Type::LARGE_STRING &&
                !venues->IsNull(0) && venues->GetValueIndex(0) >= 0,
            "IPC round trip changed benchmark frame values");
}

void run(const Arguments &arguments) {
    auto frame = make_frame(arguments.rows);
    auto view = FrameView<BenchmarkRows>{frame};
    auto imported = std::optional<ScalarValue<>>{};
    if (arguments.chunk_rows != 0 && arguments.rows != 0) {
        auto source = value_or_throw(copy_to_arrow(view));
        auto columns = std::vector<std::shared_ptr<arrow::ChunkedArray>>{};
        for (auto index = 0; index != source->num_columns(); ++index) {
            const auto &column = source->column(index);
            auto chunks = std::vector<std::shared_ptr<arrow::Array>>{};
            const auto step = std::min(arguments.chunk_rows, arguments.rows) + static_cast<std::size_t>(index);
            for (auto start = std::size_t{}; start != arguments.rows;) {
                const auto length = std::min(step, arguments.rows - start);
                const auto slice = column->Slice(static_cast<std::int64_t>(start), static_cast<std::int64_t>(length));
                chunks.insert(chunks.end(), slice->chunks().begin(), slice->chunks().end());
                start += length;
            }
            columns.push_back(value_or_throw(arrow::ChunkedArray::Make(std::move(chunks), column->type())));
        }
        imported.emplace(value_or_throw(from_arrow<BenchmarkRows>(
            arrow::Table::Make(source->schema(), std::move(columns)))));
        view = Scalar<Frame<BenchmarkRows>>::from(*imported).value();
    }
    const auto options = make_options(arguments.codec);
    verify_round_trip(encode(view, options, arguments.implementation), arguments.rows);

    static_cast<void>(encode(view, options, arguments.implementation));
    auto last = std::string{};
    const auto start = std::chrono::steady_clock::now();
    for (auto iteration = std::size_t{}; iteration != arguments.iterations; ++iteration)
        last = encode(view, options, arguments.implementation);
    const auto elapsed_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    const auto encode_ms = elapsed_ms / static_cast<double>(arguments.iterations);

    std::cout << std::fixed << std::setprecision(3)
              << "{\"operation\":\"FrameView_to_arrow_ipc\",\"implementation\":\"" << arguments.implementation
              << "\",\"includes_copy_to_arrow\":" << (arguments.implementation == "copy" ? "true" : "false")
              << ",\"includes_buffer_to_string_copy\":" << (arguments.implementation == "copy" ? "true" : "false")
              << ",\"packs_strings\":true,\"chunk_rows\":" << arguments.chunk_rows << ",\"rows\":"
              << arguments.rows << ",\"iterations\":" << arguments.iterations << ",\"codec\":\""
              << arguments.codec << "\",\"encode_ms\":" << encode_ms << ",\"bytes\":" << last.size()
              << ",\"capacity_bytes\":" << last.capacity()
              << ",\"arrow_pool_peak_bytes\":" << arrow::default_memory_pool()->max_memory() << "}\n";
}

} // namespace

int main(int argc, char **argv) {
    try {
        run(parse_arguments(argc, argv));
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
