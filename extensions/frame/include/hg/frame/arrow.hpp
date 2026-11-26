#pragma once

#include <hg/frame/frame.hpp>
#include <hg/frame/literal.hpp>

#include <arrow/api.h>
#include <arrow/array/data.h>
#include <arrow/array/util.h>
#include <arrow/buffer.h>
#include <arrow/util/bit_util.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <typeinfo>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace hg::frame {

namespace arrow_details {

template <typename T> concept arrow_cell_type = cell_type<T>;
template <typename T>
concept arrow_numeric_cell_type = std::same_as<T, bool> || std::same_as<T, i64> || std::same_as<T, double>;

using scalar_runtime_factory = std::unique_ptr<ScalarRuntimeType> (*)();
const ScalarRuntimeType &canonical_scalar_runtime(const ScalarType &type, const std::type_info &identity,
                                                  scalar_runtime_factory factory);

template <arrow_numeric_cell_type T> std::shared_ptr<arrow::DataType> data_type() {
    if constexpr (std::same_as<T, bool>)
        return arrow::boolean();
    else if constexpr (std::same_as<T, i64>)
        return arrow::int64();
    else
        return arrow::float64();
}

template <arrow_numeric_cell_type T> constexpr auto arrow_type_id = [] {
    if constexpr (std::same_as<T, bool>)
        return arrow::Type::BOOL;
    else if constexpr (std::same_as<T, i64>)
        return arrow::Type::INT64;
    else
        return arrow::Type::DOUBLE;
}();

inline arrow::Status check_length(std::size_t size) {
    if (size > static_cast<std::size_t>(std::numeric_limits<std::int64_t>::max()))
        return arrow::Status::CapacityError("frame value exceeds Arrow's signed 64-bit length limit");
    return arrow::Status::OK();
}

class ArrowRuntimeFrameStorage;
FrameReadStorage frame_read_storage(const ArrowRuntimeFrameStorage &storage, const RuntimeType *runtime);
const ScalarRuntimeType &runtime_schema_frame_scalar_runtime(const FrameType &type);

template <typename Semantic> class ArrowScalarRuntimeBase : public ScalarRuntimeType {
  protected:
    using ScalarRuntimeType::ScalarRuntimeType;
};

template <arrow_numeric_cell_type T> arrow::Status check_array_buffers(const std::shared_ptr<arrow::Array> &array) {
    if (!array || array->type_id() != arrow_type_id<T>)
        return arrow::Status::TypeError("Arrow column has an unsupported physical type");
    const auto &buffers = array->data()->buffers;
    if (buffers.size() < 2)
        return arrow::Status::Invalid("Arrow array has fewer than two buffers");
    for (const auto &buffer : buffers)
        if (buffer && !buffer->is_cpu())
            return arrow::Status::NotImplemented("Arrow buffers must be on the CPU");
    return arrow::Status::OK();
}

inline arrow::Status check_cpu_buffers(const std::shared_ptr<arrow::Array> &array) {
    if (!array)
        return arrow::Status::Invalid("Arrow array is null");
    for (const auto &buffer : array->data()->buffers)
        if (buffer && !buffer->is_cpu())
            return arrow::Status::NotImplemented("Arrow buffers must be on the CPU");
    return arrow::Status::OK();
}

inline bool is_string_type(arrow::Type::type type) noexcept {
    return type == arrow::Type::STRING || type == arrow::Type::LARGE_STRING || type == arrow::Type::STRING_VIEW;
}

inline bool is_integer_type(arrow::Type::type type) noexcept {
    switch (type) {
    case arrow::Type::INT8:
    case arrow::Type::INT16:
    case arrow::Type::INT32:
    case arrow::Type::INT64:
    case arrow::Type::UINT8:
    case arrow::Type::UINT16:
    case arrow::Type::UINT32:
    case arrow::Type::UINT64:
        return true;
    default:
        return false;
    }
}

inline std::string_view string_value(const arrow::Array &array, std::int64_t index) noexcept {
    switch (array.type_id()) {
    case arrow::Type::STRING:
        return static_cast<const arrow::StringArray &>(array).GetView(index);
    case arrow::Type::LARGE_STRING:
        return static_cast<const arrow::LargeStringArray &>(array).GetView(index);
    case arrow::Type::STRING_VIEW:
        return static_cast<const arrow::StringViewArray &>(array).GetView(index);
    default:
        std::terminate();
    }
}

inline arrow::Status validate_string_array(const std::shared_ptr<arrow::Array> &array) {
    if (!array || !is_string_type(array->type_id()))
        return arrow::Status::TypeError("Arrow text array must use string, large_string, or string_view");
    ARROW_RETURN_NOT_OK(check_cpu_buffers(array));
    return arrow::Status::OK();
}

inline arrow::Status validate_symbol_array(const std::shared_ptr<arrow::Array> &array) {
    if (!array || array->type_id() != arrow::Type::DICTIONARY)
        return arrow::Status::TypeError("Arrow symbol column must use a dictionary array");
    ARROW_RETURN_NOT_OK(check_cpu_buffers(array));
    const auto dictionary = std::static_pointer_cast<arrow::DictionaryArray>(array);
    if (!is_integer_type(dictionary->dict_type()->index_type()->id()))
        return arrow::Status::TypeError("Arrow symbol dictionary indices must be integers");
    ARROW_RETURN_NOT_OK(check_cpu_buffers(dictionary->indices()));
    return validate_string_array(dictionary->dictionary());
}

inline bool is_symbol_type(const arrow::DataType &type) noexcept {
    if (type.id() != arrow::Type::DICTIONARY)
        return false;
    const auto &dictionary = static_cast<const arrow::DictionaryType &>(type);
    return is_integer_type(dictionary.index_type()->id()) && is_string_type(dictionary.value_type()->id());
}

template <arrow_cell_type T> arrow::Status check_chunked_buffers(const std::shared_ptr<arrow::ChunkedArray> &column) {
    if constexpr (std::same_as<T, date_t>) {
        if (!column || !column->type()->Equals(*arrow::date32()))
            return arrow::Status::TypeError("Arrow date column must use date32");
        for (const auto &chunk : column->chunks())
            ARROW_RETURN_NOT_OK(check_cpu_buffers(chunk));
        return arrow::Status::OK();
    } else if constexpr (std::same_as<T, date_time_t>) {
        const auto expected_type = arrow::timestamp(arrow::TimeUnit::MICRO);
        if (!column || !column->type()->Equals(*expected_type))
            return arrow::Status::TypeError("Arrow datetime column must use timezone-free timestamp[us]");
        for (const auto &chunk : column->chunks())
            ARROW_RETURN_NOT_OK(check_cpu_buffers(chunk));
        return arrow::Status::OK();
    } else if constexpr (std::same_as<T, string> || std::same_as<T, symbol>) {
        if (!column)
            return arrow::Status::Invalid("Arrow column is null");
        if constexpr (std::same_as<T, string>) {
            if (!is_string_type(column->type()->id()))
                return arrow::Status::TypeError("Arrow string column must use string, large_string, or string_view");
        } else {
            if (!is_symbol_type(*column->type()))
                return arrow::Status::TypeError("Arrow symbol column must use integer-indexed string categories");
        }
        for (const auto &chunk : column->chunks()) {
            if constexpr (std::same_as<T, string>)
                ARROW_RETURN_NOT_OK(validate_string_array(chunk));
            else
                ARROW_RETURN_NOT_OK(validate_symbol_array(chunk));
        }
        return arrow::Status::OK();
    }
    else {
        if (!column || column->type()->id() != arrow_type_id<T>)
            return arrow::Status::TypeError("Arrow column type does not match the frame schema");
        for (const auto &chunk : column->chunks())
            ARROW_RETURN_NOT_OK(check_array_buffers<T>(chunk));
        return arrow::Status::OK();
    }
}

template <arrow_cell_type T> arrow::Status validate_chunked(const std::shared_ptr<arrow::ChunkedArray> &column) {
    ARROW_RETURN_NOT_OK(check_chunked_buffers<T>(column));
    ARROW_RETURN_NOT_OK(column->ValidateFull());
    return arrow::Status::OK();
}

template <arrow_cell_type T> class ArrowColumnReadSource final : public ColumnReadSource<T> {
  public:
    ArrowColumnReadSource() = default;
    ArrowColumnReadSource(hg::details::FieldProbe &probe) noexcept { probe.record(this); }
    explicit ArrowColumnReadSource(std::shared_ptr<arrow::ChunkedArray> column) { bind(std::move(column)); }

    void bind(std::shared_ptr<arrow::ChunkedArray> column) {
        column_ = std::move(column);
        starts_.clear();
        symbol_readers_.clear();
        starts_.reserve(column_ ? column_->num_chunks() + 1 : 0);
        if constexpr (std::same_as<T, symbol>)
            symbol_readers_.reserve(column_ ? column_->num_chunks() : 0);
        auto position = std::size_t{};
        if (!column_)
            return;
        starts_.push_back(0);
        for (const auto &chunk : column_->chunks()) {
            if constexpr (std::same_as<T, symbol>) {
                auto reader = std::make_shared<SymbolChunkReader>();
                reader->array = chunk;
                const auto &dictionary = *static_cast<const arrow::DictionaryArray *>(chunk.get());
                const auto &values = *dictionary.dictionary();
                reader->symbols.reserve(static_cast<std::size_t>(values.length()));
                for (auto index = std::int64_t{}; index != values.length(); ++index) {
                    if (values.IsNull(index))
                        reader->symbols.emplace_back(symbol{});
                    else
                        reader->symbols.emplace_back(string_value(values, index));
                }
                symbol_readers_.push_back(std::move(reader));
            }
            position += static_cast<std::size_t>(chunk->length());
            starts_.push_back(position);
        }
    }

    std::size_t size() const noexcept override {
        return column_ == nullptr ? 0 : static_cast<std::size_t>(column_->length());
    }

    std::optional<cell_value_t<T>> cell(std::size_t position) const override {
        if (position >= size())
            throw std::out_of_range{"Arrow column cell position"};
        const auto end = std::upper_bound(starts_.begin(), starts_.end(), position);
        const auto index = static_cast<std::size_t>(std::distance(starts_.begin(), end) - 1);
        const auto &chunk = column_->chunk(static_cast<int>(index));
        const auto local = position - starts_[index];
        if (chunk->IsNull(static_cast<std::int64_t>(local)))
            return std::nullopt;
        if constexpr (source_backed_column_type<T>) {
            if constexpr (std::same_as<T, symbol>)
                return read_value(symbol_readers_[index].get(), local);
            else
                return read_value(chunk.get(), local);
        } else {
            const auto value_position = static_cast<std::size_t>(chunk->offset()) + local;
            if constexpr (std::same_as<T, bool>) {
                const auto *values = chunk->data()->buffers[1]->data();
                return arrow::bit_util::GetBit(values, static_cast<std::int64_t>(value_position));
            } else {
                const auto *values = chunk->data()->buffers[1]->data_as<T>();
                return values[value_position];
            }
        }
    }

    void visit_batches(void *target, typename ColumnReadSource<T>::batch_visitor visit) const override {
        if (column_ == nullptr)
            return;
        auto chunk_index = std::size_t{};
        for (const auto &chunk : column_->chunks()) {
            const auto current_chunk = chunk_index++;
            const auto length = static_cast<std::size_t>(chunk->length());
            if (length == 0)
                continue;
            const auto &buffers = chunk->data()->buffers;
            const auto offset = static_cast<std::uint64_t>(chunk->offset());
            const auto all_valid = chunk->null_count() == 0;
            const auto all_invalid = chunk->null_count() == chunk->length();
            auto validity = ColumnBatch<T>::Validity::all_valid();
            if (all_invalid) {
                validity = ColumnBatch<T>::Validity::all_invalid();
            } else if (!all_valid) {
                validity = ColumnBatch<T>::Validity::from_bitmap(buffers[0]->data(), offset);
            }
            if constexpr (source_backed_column_type<T>) {
                const void *context = chunk.get();
                if constexpr (std::same_as<T, symbol>)
                    context = symbol_readers_[current_chunk].get();
                const auto source = ColumnBatchSource<T>{context, &read_value, 0};
                std::invoke(visit, target, ColumnBatch<T>{offset, length, source, validity});
            } else if constexpr (std::same_as<T, bool>) {
                const auto *values = buffers[1] == nullptr ? nullptr : buffers[1]->data() + offset / 8;
                std::invoke(visit, target, ColumnBatch<T>{offset, length, values, offset % 8, validity});
            } else {
                const auto *values = buffers[1] == nullptr
                                         ? nullptr
                                         : buffers[1]->data_as<T>() + static_cast<std::size_t>(offset);
                std::invoke(visit, target, ColumnBatch<T>{offset, length, values, 0, validity});
            }
        }
    }

  private:
    struct SymbolChunkReader {
        std::shared_ptr<arrow::Array> array;
        std::vector<symbol> symbols;
    };

    static cell_value_t<T> read_value(const void *context, std::size_t position) noexcept {
        if constexpr (std::same_as<T, string>) {
            const auto &array = *static_cast<const arrow::Array *>(context);
            return string_value(array, static_cast<std::int64_t>(position));
        } else if constexpr (std::same_as<T, symbol>) {
            const auto &reader = *static_cast<const SymbolChunkReader *>(context);
            const auto &array = *reader.array;
            const auto &dictionary = static_cast<const arrow::DictionaryArray &>(array);
            const auto value_index = dictionary.GetValueIndex(static_cast<std::int64_t>(position));
            return reader.symbols[static_cast<std::size_t>(value_index)];
        } else if constexpr (std::same_as<T, date_t>) {
            const auto &array = *static_cast<const arrow::Array *>(context);
            const auto *values = array.data()->buffers[1]->data_as<std::int32_t>();
            const auto day = values[static_cast<std::size_t>(array.offset()) + position];
            return date_t{std::chrono::days{static_cast<std::chrono::days::rep>(day)}};
        } else if constexpr (std::same_as<T, date_time_t>) {
            const auto &array = *static_cast<const arrow::Array *>(context);
            const auto *values = array.data()->buffers[1]->data_as<std::int64_t>();
            const auto microseconds = values[static_cast<std::size_t>(array.offset()) + position];
            return date_time_t{std::chrono::microseconds{microseconds}};
        }
    }

    std::shared_ptr<arrow::ChunkedArray> column_;
    std::vector<std::size_t> starts_;
    std::vector<std::shared_ptr<SymbolChunkReader>> symbol_readers_;
};

template <typename Storage, typename Value> struct ArrowScalarValueRead;

template <arrow_cell_type T> struct ArrowScalarValueRead<ArrowColumnReadSource<T>, ColumnView<T>> {
    static ColumnView<T> read(const ArrowColumnReadSource<T> &source) { return ColumnView<T>{source}; }
};

template <arrow_numeric_cell_type T>
arrow::Result<std::shared_ptr<arrow::Array>> make_array(const ColumnBatch<T> &batch) {
    ARROW_RETURN_NOT_OK(check_length(batch.size));
    constexpr auto packed_values = std::same_as<T, bool>;
    if constexpr (packed_values) {
        if (batch.value_bit_offset > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
            return arrow::Status::CapacityError("Arrow value buffer exceeds the signed 64-bit size limit");
    }
    const auto value_bit_offset = [&] {
        if constexpr (packed_values)
            return static_cast<std::int64_t>(batch.value_bit_offset);
        else
            return std::int64_t{};
    }();
    if constexpr (packed_values) {
        if (batch.size > static_cast<std::size_t>(std::numeric_limits<std::int64_t>::max() - value_bit_offset))
            return arrow::Status::CapacityError("Arrow value buffer exceeds the signed 64-bit size limit");
    } else if (batch.size > static_cast<std::size_t>(std::numeric_limits<std::int64_t>::max() / sizeof(T))) {
        return arrow::Status::CapacityError("Arrow value buffer exceeds the signed 64-bit size limit");
    }

    const auto bitmap_bits = batch.size + static_cast<std::size_t>(value_bit_offset);
    const auto bitmap_bytes = bitmap_bits / 8 + (bitmap_bits % 8 != 0);
    const auto value_bytes = [&] {
        if constexpr (packed_values)
            return bitmap_bytes;
        else
            return batch.size * sizeof(T);
    }();
    const auto byte_size = static_cast<std::int64_t>(value_bytes);
    const auto first_invalid = batch.valid.first_invalid(batch.first_slot, batch.size);
    auto null_count = std::int64_t{};
    std::shared_ptr<arrow::Buffer> validity;
    if (first_invalid != batch.size) {
        auto validity_bytes = std::vector<std::uint8_t>(bitmap_bytes, 0);
        if (first_invalid != 0)
            arrow::bit_util::SetBitsTo(validity_bytes.data(), value_bit_offset,
                                       static_cast<std::int64_t>(first_invalid), true);
        null_count = 1;
        for (auto position = first_invalid + 1; position != batch.size; ++position) {
            if (batch.is_valid(position)) {
                arrow::bit_util::SetBit(validity_bytes.data(),
                                        value_bit_offset + static_cast<std::int64_t>(position));
            } else {
                ++null_count;
            }
        }
        validity = arrow::Buffer::FromVector(std::move(validity_bytes));
    }

    std::shared_ptr<arrow::Buffer> values;
    if (batch.values != nullptr) {
        values = std::make_shared<arrow::Buffer>(reinterpret_cast<const std::uint8_t *>(batch.values), byte_size);
    } else {
        if (null_count != static_cast<std::int64_t>(batch.size))
            return arrow::Status::Invalid("Arrow export found valid cells without a value buffer");
        ARROW_ASSIGN_OR_RAISE(auto allocation, arrow::AllocateBuffer(byte_size));
        if (byte_size != 0)
            std::memset(allocation->mutable_data(), 0, static_cast<std::size_t>(byte_size));
        values = std::shared_ptr<arrow::Buffer>{std::move(allocation)};
    }

    auto data = arrow::ArrayData::Make(data_type<T>(), static_cast<std::int64_t>(batch.size),
                                       {std::move(validity), std::move(values)}, null_count, value_bit_offset);
    return arrow::MakeArray(data);
}

template <typename ArrowValue> class FixedWidthArrayBuilder {
  public:
    explicit FixedWidthArrayBuilder(std::size_t size) : expected_size_{size} {
        if (size > static_cast<std::size_t>(std::numeric_limits<std::int64_t>::max() / sizeof(ArrowValue))) {
            status_ = arrow::Status::CapacityError("Arrow value buffer exceeds the signed 64-bit size limit");
            return;
        }
        values_.resize(size);
        validity_.resize(size / 8 + (size % 8 != 0), 0);
    }

    template <arrow_cell_type T, typename Convert>
    void append(const ColumnBatch<T> &batch, Convert &&convert) {
        if (!status_.ok())
            return;
        if (batch.size > expected_size_ - position_) {
            status_ = arrow::Status::Invalid("column batches exceed the column view length");
            return;
        }
        for (auto offset = std::size_t{}; offset != batch.size; ++offset, ++position_) {
            if (!batch.is_valid(offset)) {
                ++null_count_;
                continue;
            }
            if (!batch.has_values()) {
                status_ = arrow::Status::Invalid("column batch has valid cells without a value buffer");
                return;
            }
            auto value = std::invoke(convert, batch.value_at(offset));
            if (!value.ok()) {
                status_ = value.status();
                return;
            }
            values_[position_] = std::move(value).ValueUnsafe();
            arrow::bit_util::SetBit(validity_.data(), static_cast<std::int64_t>(position_));
        }
    }

    arrow::Result<std::shared_ptr<arrow::Array>> finish(const std::shared_ptr<arrow::DataType> &type) {
        ARROW_RETURN_NOT_OK(status_);
        if (position_ != expected_size_)
            return arrow::Status::Invalid("column batch lengths do not match the column view");
        std::shared_ptr<arrow::Buffer> validity;
        if (null_count_ != 0)
            validity = arrow::Buffer::FromVector(std::move(validity_));
        auto values = arrow::Buffer::FromVector(std::move(values_));
        return arrow::MakeArray(arrow::ArrayData::Make(type, static_cast<std::int64_t>(expected_size_),
                                                       {std::move(validity), std::move(values)}, null_count_));
    }

  private:
    std::size_t expected_size_;
    std::size_t position_{};
    std::vector<ArrowValue> values_;
    std::vector<std::uint8_t> validity_;
    std::int64_t null_count_{};
    arrow::Status status_ = arrow::Status::OK();
};

template <arrow_numeric_cell_type T>
arrow::Result<std::shared_ptr<arrow::ChunkedArray>> export_column(const ColumnView<T> &column, bool copy_values) {
    ARROW_RETURN_NOT_OK(check_length(column.size()));
    if (copy_values) {
        if constexpr (!std::same_as<T, bool>) {
            auto builder = FixedWidthArrayBuilder<T>{column.size()};
            column.batches([&](const auto &batch) {
                builder.append(batch, [](T value) -> arrow::Result<T> { return value; });
            });
            ARROW_ASSIGN_OR_RAISE(auto array, builder.finish(data_type<T>()));
            return arrow::ChunkedArray::Make({std::move(array)}, data_type<T>());
        } else {
            auto dense_values = std::vector<std::uint8_t>(column.size() / 8 + (column.size() % 8 != 0), 0);
            auto validity_bytes = std::vector<std::uint8_t>(column.size() / 8 + (column.size() % 8 != 0), 0);
            auto position = std::size_t{};
            auto null_count = std::int64_t{};
            auto status = arrow::Status::OK();
            column.batches([&](const auto &batch) {
                if (!status.ok())
                    return;
                if (batch.size > column.size() - position) {
                    status = arrow::Status::Invalid("column batches exceed the column view length");
                    return;
                }
                for (auto offset = std::size_t{}; offset != batch.size; ++offset, ++position) {
                    if (!batch.is_valid(offset)) {
                        ++null_count;
                        continue;
                    }
                    if (!batch.has_values()) {
                        status = arrow::Status::Invalid("column batch has valid cells without a value buffer");
                        return;
                    }
                    if (batch.value_at(offset))
                        arrow::bit_util::SetBit(dense_values.data(), static_cast<std::int64_t>(position));
                    arrow::bit_util::SetBit(validity_bytes.data(), static_cast<std::int64_t>(position));
                }
            });
            ARROW_RETURN_NOT_OK(status);
            if (position != column.size())
                return arrow::Status::Invalid("column batch lengths do not match the column view");

            std::shared_ptr<arrow::Buffer> validity;
            if (null_count != 0)
                validity = arrow::Buffer::FromVector(std::move(validity_bytes));
            auto values = arrow::Buffer::FromVector(std::move(dense_values));
            auto array = arrow::MakeArray(arrow::ArrayData::Make(
                data_type<T>(), static_cast<std::int64_t>(column.size()),
                {std::move(validity), std::move(values)}, null_count));
            return arrow::ChunkedArray::Make({std::move(array)}, data_type<T>());
        }
    }

    auto chunks = std::vector<std::shared_ptr<arrow::Array>>{};
    auto status = arrow::Status::OK();
    column.batches([&](const auto &batch) {
        if (!status.ok())
            return;
        auto result = make_array(batch);
        if (!result.ok()) {
            status = result.status();
            return;
        }
        chunks.push_back(std::move(result).ValueUnsafe());
    });
    ARROW_RETURN_NOT_OK(status);
    auto result = arrow::ChunkedArray::Make(std::move(chunks), data_type<T>());
    if (!result.ok())
        return result.status();
    if (result.ValueUnsafe()->length() != static_cast<std::int64_t>(column.size()))
        return arrow::Status::Invalid("column batch lengths do not match the column view");
    return std::move(result).ValueUnsafe();
}

template <typename T>
    requires(std::same_as<T, date_t> || std::same_as<T, date_time_t>)
using temporal_arrow_value_t = std::conditional_t<std::same_as<T, date_t>, std::int32_t, std::int64_t>;

template <typename T>
    requires(std::same_as<T, date_t> || std::same_as<T, date_time_t>)
std::shared_ptr<arrow::DataType> temporal_data_type() {
    if constexpr (std::same_as<T, date_t>)
        return arrow::date32();
    else
        return arrow::timestamp(arrow::TimeUnit::MICRO);
}

template <typename T>
    requires(std::same_as<T, date_t> || std::same_as<T, date_time_t>)
arrow::Result<temporal_arrow_value_t<T>> temporal_value(const cell_value_t<T> &value) {
    using ArrowValue = temporal_arrow_value_t<T>;
    if constexpr (std::same_as<T, date_t>) {
        const auto days = value.time_since_epoch().count();
        if (!std::in_range<ArrowValue>(days))
            return arrow::Status::CapacityError("date_t value is outside Arrow date32 range");
        return static_cast<ArrowValue>(days);
    } else {
        return value.time_since_epoch().count();
    }
}

template <typename T>
    requires(std::same_as<T, date_t> || std::same_as<T, date_time_t>)
arrow::Result<std::shared_ptr<arrow::ChunkedArray>> export_column(const ColumnView<T> &column, bool copy_values) {
    ARROW_RETURN_NOT_OK(check_length(column.size()));
    auto chunks = std::vector<std::shared_ptr<arrow::Array>>{};
    auto position = std::size_t{};
    auto status = arrow::Status::OK();
    if (copy_values) {
        using ArrowValue = temporal_arrow_value_t<T>;
        auto builder = FixedWidthArrayBuilder<ArrowValue>{column.size()};
        column.batches([&](const auto &batch) { builder.append(batch, &temporal_value<T>); });
        ARROW_ASSIGN_OR_RAISE(auto array, builder.finish(temporal_data_type<T>()));
        return arrow::ChunkedArray::Make({std::move(array)}, temporal_data_type<T>());
    }

    column.batches([&](const auto &batch) {
        if (!status.ok())
            return;
        if (batch.size > column.size() - position) {
            status = arrow::Status::Invalid("column batches exceed the column view length");
            return;
        }
        using ArrowValue = temporal_arrow_value_t<T>;
        auto builder = FixedWidthArrayBuilder<ArrowValue>{batch.size};
        builder.append(batch, &temporal_value<T>);
        auto result = builder.finish(temporal_data_type<T>());
        if (!result.ok()) {
            status = result.status();
            return;
        }
        position += batch.size;
        chunks.push_back(std::move(result).ValueUnsafe());
    });
    ARROW_RETURN_NOT_OK(status);
    if (position != column.size())
        return arrow::Status::Invalid("column batch lengths do not match the column view");
    return arrow::ChunkedArray::Make(std::move(chunks), temporal_data_type<T>());
}

template <typename IsValid, typename GetValue>
arrow::Result<std::shared_ptr<arrow::Array>> make_string_view_array(std::size_t size, IsValid is_valid,
                                                                    GetValue get_value) {
    ARROW_RETURN_NOT_OK(check_length(size));
    if (size > static_cast<std::size_t>(std::numeric_limits<std::int64_t>::max()) /
                   sizeof(arrow::BinaryViewType::c_type))
        return arrow::Status::CapacityError("Arrow string view descriptors exceed the signed 64-bit size limit");

    auto descriptors = std::vector<arrow::BinaryViewType::c_type>(size);
    auto validity_bytes = std::vector<std::uint8_t>(size / 8 + (size % 8 != 0), 0);
    auto null_count = std::int64_t{};
    auto buffers = std::vector<std::shared_ptr<arrow::Buffer>>{nullptr, nullptr};
    for (auto position = std::size_t{}; position != size; ++position) {
        auto &descriptor = descriptors[position];
        if (!std::invoke(is_valid, position)) {
            ++null_count;
            continue;
        }
        arrow::bit_util::SetBit(validity_bytes.data(), static_cast<std::int64_t>(position));
        const auto value = std::invoke(get_value, position);
        if (value.size() > static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max()))
            return arrow::Status::CapacityError("Arrow string_view value exceeds its signed 32-bit length limit");
        const auto length = static_cast<std::int32_t>(value.size());
        if (value.size() <= arrow::BinaryViewType::kInlineSize) {
            descriptor.inlined.size = length;
            if (!value.empty())
                std::memcpy(descriptor.inlined.data.data(), value.data(), value.size());
            continue;
        }
        if (buffers.size() - 2 > static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max()))
            return arrow::Status::CapacityError("Arrow string_view export has too many payload buffers");
        descriptor.ref.size = length;
        std::memcpy(descriptor.ref.prefix.data(), value.data(), arrow::BinaryViewType::kPrefixSize);
        descriptor.ref.buffer_index = static_cast<std::int32_t>(buffers.size() - 2);
        descriptor.ref.offset = 0;
        buffers.push_back(std::make_shared<arrow::Buffer>(
            reinterpret_cast<const std::uint8_t *>(value.data()), static_cast<std::int64_t>(value.size())));
    }

    if (null_count != 0)
        buffers[0] = arrow::Buffer::FromVector(std::move(validity_bytes));
    buffers[1] = arrow::Buffer::FromVector(std::move(descriptors));
    auto data = arrow::ArrayData::Make(arrow::utf8_view(), static_cast<std::int64_t>(size), std::move(buffers),
                                       null_count);
    return arrow::MakeArray(data);
}

inline arrow::Result<std::shared_ptr<arrow::ChunkedArray>> export_column(const ColumnView<string> &column,
                                                                        bool copy_values) {
    ARROW_RETURN_NOT_OK(check_length(column.size()));
    if (copy_values) {
        auto builder = arrow::LargeStringBuilder{};
        auto position = std::size_t{};
        auto status = arrow::Status::OK();
        column.batches([&](const auto &batch) {
            if (!status.ok())
                return;
            if (batch.size > column.size() - position) {
                status = arrow::Status::Invalid("column batches exceed the column view length");
                return;
            }
            for (auto offset = std::size_t{}; offset != batch.size; ++offset, ++position) {
                if (!batch.is_valid(offset)) {
                    status = builder.AppendNull();
                } else {
                    status = builder.Append(batch.value_at(offset));
                }
                if (!status.ok())
                    return;
            }
        });
        ARROW_RETURN_NOT_OK(status);
        if (position != column.size())
            return arrow::Status::Invalid("column batch lengths do not match the column view");
        auto array = std::shared_ptr<arrow::Array>{};
        ARROW_RETURN_NOT_OK(builder.Finish(&array));
        return arrow::ChunkedArray::Make({std::move(array)}, arrow::large_utf8());
    }

    auto chunks = std::vector<std::shared_ptr<arrow::Array>>{};
    auto position = std::size_t{};
    auto status = arrow::Status::OK();
    column.batches([&](const auto &batch) {
        if (!status.ok())
            return;
        if (batch.size > column.size() - position) {
            status = arrow::Status::Invalid("column batches exceed the column view length");
            return;
        }
        auto result = make_string_view_array(
            batch.size, [&](std::size_t offset) { return batch.is_valid(offset); },
            [&](std::size_t offset) { return batch.value_at(offset); });
        if (!result.ok()) {
            status = result.status();
            return;
        }
        position += batch.size;
        chunks.push_back(std::move(result).ValueUnsafe());
    });
    ARROW_RETURN_NOT_OK(status);
    if (position != column.size())
        return arrow::Status::Invalid("column batch lengths do not match the column view");
    auto result = arrow::ChunkedArray::Make(std::move(chunks), arrow::utf8_view());
    if (!result.ok())
        return result.status();
    return std::move(result).ValueUnsafe();
}

class ArrowSymbolBuilder {
  public:
    explicit ArrowSymbolBuilder(bool copy_values) : copy_values_{copy_values} { values_.emplace_back(); }

    arrow::Status append(const std::optional<symbol> &value) {
        if (!value)
            return indices_.AppendNull();
        if (!value->has_value())
            return indices_.Append(0);

        const auto text = value->text();
        auto [entry, inserted] = indices_by_text_.try_emplace(text, 0);
        if (inserted) {
            if (values_.size() > static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max()))
                return arrow::Status::CapacityError("Arrow symbol dictionary exceeds its signed 32-bit index limit");
            entry->second = static_cast<std::int32_t>(values_.size());
            values_.emplace_back(text);
        }
        return indices_.Append(entry->second);
    }

    arrow::Result<std::shared_ptr<arrow::Array>> finish() {
        auto indices = std::shared_ptr<arrow::Array>{};
        ARROW_RETURN_NOT_OK(indices_.Finish(&indices));
        auto categories = std::shared_ptr<arrow::Array>{};
        if (copy_values_) {
            auto builder = arrow::LargeStringBuilder{};
            ARROW_RETURN_NOT_OK(builder.AppendNull());
            for (auto index = std::size_t{1}; index != values_.size(); ++index)
                ARROW_RETURN_NOT_OK(builder.Append(values_[index]));
            ARROW_RETURN_NOT_OK(builder.Finish(&categories));
        } else {
            ARROW_ASSIGN_OR_RAISE(categories, make_string_view_array(
                values_.size(), [](std::size_t position) { return position != 0; },
                [&](std::size_t position) { return values_[position]; }));
        }
        return arrow::DictionaryArray::FromArrays(arrow::dictionary(arrow::int32(), categories->type()), indices,
                                                  categories);
    }

  private:
    bool copy_values_;
    arrow::Int32Builder indices_;
    std::vector<std::string_view> values_;
    std::unordered_map<std::string_view, std::int32_t> indices_by_text_;
};

inline arrow::Result<std::shared_ptr<arrow::ChunkedArray>> export_column(const ColumnView<symbol> &column,
                                                                        bool copy_values) {
    ARROW_RETURN_NOT_OK(check_length(column.size()));
    if (copy_values) {
        auto builder = ArrowSymbolBuilder{true};
        auto position = std::size_t{};
        auto status = arrow::Status::OK();
        column.batches([&](const auto &batch) {
            if (!status.ok())
                return;
            if (batch.size > column.size() - position) {
                status = arrow::Status::Invalid("column batches exceed the column view length");
                return;
            }
            for (auto offset = std::size_t{}; offset != batch.size; ++offset, ++position) {
                if (!batch.is_valid(offset))
                    status = builder.append(std::nullopt);
                else
                    status = builder.append(batch.value_at(offset));
                if (!status.ok())
                    return;
            }
        });
        ARROW_RETURN_NOT_OK(status);
        if (position != column.size())
            return arrow::Status::Invalid("column batch lengths do not match the column view");
        ARROW_ASSIGN_OR_RAISE(auto array, builder.finish());
        return arrow::ChunkedArray::Make({std::move(array)},
                                         arrow::dictionary(arrow::int32(), arrow::large_utf8()));
    }

    auto chunks = std::vector<std::shared_ptr<arrow::Array>>{};
    auto position = std::size_t{};
    auto status = arrow::Status::OK();
    column.batches([&](const auto &batch) {
        if (!status.ok())
            return;
        if (batch.size > column.size() - position) {
            status = arrow::Status::Invalid("column batches exceed the column view length");
            return;
        }
        auto builder = ArrowSymbolBuilder{false};
        for (auto offset = std::size_t{}; offset != batch.size; ++offset) {
            if (!batch.is_valid(offset))
                status = builder.append(std::nullopt);
            else
                status = builder.append(batch.value_at(offset));
            if (!status.ok())
                return;
        }
        auto result = builder.finish();
        if (!result.ok()) {
            status = result.status();
            return;
        }
        position += batch.size;
        chunks.push_back(std::move(result).ValueUnsafe());
    });
    ARROW_RETURN_NOT_OK(status);
    if (position != column.size())
        return arrow::Status::Invalid("column batch lengths do not match the column view");
    auto result = arrow::ChunkedArray::Make(std::move(chunks),
                                           arrow::dictionary(arrow::int32(), arrow::utf8_view()));
    if (!result.ok())
        return result.status();
    return std::move(result).ValueUnsafe();
}

inline arrow::Result<std::shared_ptr<arrow::ChunkedArray>> export_column(const ColumnView<> &column,
                                                                          bool copy_values) {
    return visit_cell_type(column.cell_type(), [&](auto identity) {
        using T = typename decltype(identity)::type;
        return export_column(column.view<T>(), copy_values);
    });
}

enum class FrameExport { borrow, copy, ipc };

template <FrameExport Mode, template <template <typename, auto...> typename> typename Schema>
arrow::Result<std::shared_ptr<arrow::Table>> export_runtime_frame(const FrameView<Schema> &frame) {
    ARROW_RETURN_NOT_OK(check_length(frame.size()));
    auto fields = std::vector<std::shared_ptr<arrow::Field>>{};
    auto columns = std::vector<std::shared_ptr<arrow::ChunkedArray>>{};
    const auto &schema = frame.schema();
    try {
        details::require_flat_frame_schema(schema, "Arrow frame export");
    } catch (const std::invalid_argument &error) {
        return arrow::Status::TypeError(error.what());
    }
    fields.reserve(schema.field_count());
    columns.reserve(schema.field_count());
    for (auto index = std::size_t{}; index != schema.field_count(); ++index) {
        const auto &field = schema.field(index);
        const auto source = frame.column(index);
        ARROW_ASSIGN_OR_RAISE(auto column, visit_cell_type(source.cell_type(), [&](auto identity) {
            using T = typename decltype(identity)::type;
            constexpr auto copy_values = Mode == FrameExport::copy ||
                                         (Mode == FrameExport::ipc &&
                                          (std::same_as<T, string> || std::same_as<T, symbol>));
            return export_column(source.template view<T>(), copy_values);
        }));
        if (column->length() != static_cast<std::int64_t>(frame.size()))
            return arrow::Status::Invalid("frame column length does not match the frame row count");
        fields.push_back(arrow::field(std::string{field.name.text()}, column->type(), true));
        columns.push_back(std::move(column));
    }
    return arrow::Table::Make(arrow::schema(std::move(fields)), std::move(columns),
                              static_cast<std::int64_t>(frame.size()));
}

template <typename Semantic, typename Storage, typename Value>
class ArrowScalarRuntime final : public ArrowScalarRuntimeBase<Semantic> {
    using Base = ArrowScalarRuntimeBase<Semantic>;

  public:
    ArrowScalarRuntime()
        : Base{scalar_type_traits<Semantic>::type(), sizeof(Storage), alignof(Storage), false, true, false} {}

    void read_value(ScalarDataMode mode, std::uintptr_t data, void *destination) const override {
        static_cast<void>(mode);
        auto value = ArrowScalarValueRead<Storage, Value>::read(*reinterpret_cast<const Storage *>(data));
        std::construct_at(static_cast<Value *>(destination), std::move(value));
    }

    void construct_initial_value(void *destination) const noexcept override {
        std::construct_at(static_cast<Storage *>(destination));
    }
    void copy_construct(void *destination, const void *source, allocator &) const override {
        std::construct_at(static_cast<Storage *>(destination), *static_cast<const Storage *>(source));
    }
    std::size_t hash(const void *) const noexcept override { return 0; }
    bool equals_same_type(const void *value, const ScalarData &other) const override {
        const auto left = ArrowScalarValueRead<Storage, Value>::read(*static_cast<const Storage *>(value));
        return column_values_equal(left, hg::details::scalar_data_value<Semantic>(other));
    }
    void destroy(void *value, allocator &) const noexcept override { std::destroy_at(static_cast<Storage *>(value)); }
    bool accepts_input(const ScalarRuntimeType &source) const noexcept override { return &source == this; }

  protected:
    void do_construct_from_input(void *destination, const ScalarData &source, allocator &) const override {
        std::construct_at(static_cast<Storage *>(destination), *static_cast<const Storage *>(source.data()));
    }
    void do_assign_from_input(void *destination, const ScalarData &source) const override {
        auto replacement = *static_cast<const Storage *>(source.data());
        *static_cast<Storage *>(destination) = std::move(replacement);
    }
};

template <typename Semantic, typename Storage, typename Value>
const ArrowScalarRuntime<Semantic, Storage, Value> &scalar_runtime() {
    return static_cast<const ArrowScalarRuntime<Semantic, Storage, Value> &>(canonical_scalar_runtime(
        scalar_type_traits<Semantic>::type(), typeid(Storage), []() -> std::unique_ptr<ScalarRuntimeType> {
            return std::make_unique<ArrowScalarRuntime<Semantic, Storage, Value>>();
        }));
}

template <arrow_cell_type T>
const ArrowScalarRuntime<Column<T>, ArrowColumnReadSource<T>, ColumnView<T>> &column_scalar_runtime() {
    static_cast<void>(cpp_scalar_runtime_type<Column<T>>());
    return scalar_runtime<Column<T>, ArrowColumnReadSource<T>, ColumnView<T>>();
}

using ArrowRuntimeFrameColumn =
    std::variant<ArrowColumnReadSource<bool>, ArrowColumnReadSource<i64>, ArrowColumnReadSource<double>,
                 ArrowColumnReadSource<date_t>, ArrowColumnReadSource<date_time_t>,
                 ArrowColumnReadSource<string>, ArrowColumnReadSource<symbol>>;

class ArrowRuntimeFrameStorage {
  public:
    ArrowRuntimeFrameStorage() = default;
    ArrowRuntimeFrameStorage(std::shared_ptr<arrow::Table> input, const hg::Schema &input_schema)
        : table{std::move(input)}, schema{std::addressof(input_schema)},
          size{static_cast<std::size_t>(table->num_rows())} {
        details::require_flat_frame_schema(input_schema, "Arrow frame import");
        columns.reserve(schema->field_count());
        for (auto index = std::size_t{}; index != schema->field_count(); ++index) {
            const auto &field = schema->field(index);
            columns.push_back(visit_cell_type(*field.type, [&](auto identity) {
                using T = typename decltype(identity)::type;
                return ArrowRuntimeFrameColumn{
                    std::in_place_type<ArrowColumnReadSource<T>>,
                    table->column(static_cast<int>(index))};
            }));
        }
    }

    std::shared_ptr<arrow::Table> table;
    const hg::Schema *schema{};
    std::vector<ArrowRuntimeFrameColumn> columns;
    std::size_t size{};
};

template <arrow_cell_type T> void bind_runtime_arrow_column_view(const void *source, void *destination) {
    const auto &column = std::get<ArrowColumnReadSource<T>>(*static_cast<const ArrowRuntimeFrameColumn *>(source));
    *static_cast<ColumnView<T> *>(destination) = ColumnView<T>{column};
}

inline FrameColumnReadBinding runtime_arrow_frame_column_binding(const void *context, std::size_t index) {
    const auto &storage = *static_cast<const ArrowRuntimeFrameStorage *>(context);
    const auto &field = storage.schema->field(index);
    const auto *column = std::addressof(storage.columns.at(index));
    return visit_cell_type(*field.type, [&](auto identity) {
        using T = typename decltype(identity)::type;
        return FrameColumnReadBinding{std::addressof(cpp_scalar_type<T>()), column,
                                      &bind_runtime_arrow_column_view<T>, nullptr};
    });
}

inline FrameReadStorage frame_read_storage(const ArrowRuntimeFrameStorage &storage, const RuntimeType *runtime) {
    auto result = FrameReadStorage{};
    result.schema = storage.schema;
    result.valid = true;
    result.size = storage.size;
    result.columns_context = std::addressof(storage);
    result.column_binding = &runtime_arrow_frame_column_binding;
    result.source_owner = std::addressof(storage);
    result.source_runtime = runtime;
    return result;
}

inline arrow::Status validate_frame(const std::shared_ptr<arrow::Table> &table, const hg::Schema &schema) {
    if (!table)
        return arrow::Status::Invalid("Arrow table is null");
    if (!schema.is_resolved())
        return arrow::Status::Invalid("Arrow frame import requires a resolved schema");
    try {
        details::require_flat_frame_schema(schema, "Arrow frame import");
    } catch (const std::invalid_argument &error) {
        return arrow::Status::TypeError(error.what());
    }
    if (table->num_columns() != static_cast<int>(schema.field_count()) ||
        table->columns().size() != schema.field_count())
        return arrow::Status::Invalid("Arrow table column count does not match the frame schema");

    for (auto index = std::size_t{}; index != schema.field_count(); ++index) {
        const auto &field = schema.field(index);
        if (field.optional)
            return arrow::Status::Invalid("Arrow frame schema fields must be present");
        if (table->field(static_cast<int>(index))->name() != field.name.text())
            return arrow::Status::Invalid("Arrow table column name does not match the frame schema");

        arrow::Status status;
        if (field.type == std::addressof(cpp_scalar_type<bool>())) {
            status = check_chunked_buffers<bool>(table->column(static_cast<int>(index)));
        } else if (field.type == std::addressof(cpp_scalar_type<i64>())) {
            status = check_chunked_buffers<i64>(table->column(static_cast<int>(index)));
        } else if (field.type == std::addressof(cpp_scalar_type<double>())) {
            status = check_chunked_buffers<double>(table->column(static_cast<int>(index)));
        } else if (field.type == std::addressof(cpp_scalar_type<date_t>())) {
            status = check_chunked_buffers<date_t>(table->column(static_cast<int>(index)));
        } else if (field.type == std::addressof(cpp_scalar_type<date_time_t>())) {
            status = check_chunked_buffers<date_time_t>(table->column(static_cast<int>(index)));
        } else if (field.type == std::addressof(cpp_scalar_type<string>())) {
            status = check_chunked_buffers<string>(table->column(static_cast<int>(index)));
        } else if (field.type == std::addressof(cpp_scalar_type<symbol>())) {
            status = check_chunked_buffers<symbol>(table->column(static_cast<int>(index)));
        } else {
            return arrow::Status::TypeError("frame schema has an unsupported cell type");
        }
        ARROW_RETURN_NOT_OK(status);
    }
    return table->ValidateFull();
}

} // namespace arrow_details

// The result borrows cell buffers and is valid only while the source view remains unchanged in its HG invocation.
template <arrow_details::arrow_cell_type T>
arrow::Result<std::shared_ptr<arrow::ChunkedArray>> borrow_arrow(const ColumnView<T> &column) {
    return arrow_details::export_column(column, false);
}

inline arrow::Result<std::shared_ptr<arrow::ChunkedArray>> borrow_arrow(const ColumnView<> &column) {
    return arrow_details::export_column(column, false);
}

// Numeric and Boolean copies initialize null-cell value bytes. Text copies own their output buffers.
template <arrow_details::arrow_cell_type T>
arrow::Result<std::shared_ptr<arrow::ChunkedArray>> copy_to_arrow(const ColumnView<T> &column) {
    return arrow_details::export_column(column, true);
}

inline arrow::Result<std::shared_ptr<arrow::ChunkedArray>> copy_to_arrow(const ColumnView<> &column) {
    return arrow_details::export_column(column, true);
}

template <template <template <typename, auto...> typename> typename Schema>
arrow::Result<std::shared_ptr<arrow::Table>> borrow_arrow(const FrameView<Schema> &frame) {
    return arrow_details::export_runtime_frame<arrow_details::FrameExport::borrow>(frame);
}

// Each copied frame column contains one dense, owned chunk, even when the source has multiple batches.
template <template <template <typename, auto...> typename> typename Schema>
arrow::Result<std::shared_ptr<arrow::Table>> copy_to_arrow(const FrameView<Schema> &frame) {
    return arrow_details::export_runtime_frame<arrow_details::FrameExport::copy>(frame);
}

// Imports retain the supplied Arrow arrays. Their buffers must remain alive through those Arrow owners; importing
// a borrowed export does not extend the HG source lifetime. Use copy_to_arrow before retaining borrowed data.
template <arrow_details::arrow_cell_type T>
arrow::Result<ScalarValue<>> from_arrow(std::shared_ptr<arrow::ChunkedArray> column) {
    ARROW_RETURN_NOT_OK(arrow_details::validate_chunked<T>(column));
    auto storage = arrow_details::ArrowColumnReadSource<T>{std::move(column)};
    const auto &runtime = arrow_details::column_scalar_runtime<T>();
    auto value = Scalar<Column<T>>::from(runtime, std::addressof(storage));
    return ScalarValue<>{value};
}

inline arrow::Result<ScalarValue<>> from_arrow(std::shared_ptr<arrow::Table> table, const hg::Schema &schema) {
    ARROW_RETURN_NOT_OK(arrow_details::validate_frame(table, schema));
    auto storage = arrow_details::ArrowRuntimeFrameStorage{std::move(table), schema};
    try {
        details::validate_frame_key_uniqueness(arrow_details::frame_read_storage(storage, nullptr));
    } catch (const std::invalid_argument &error) {
        return arrow::Status::Invalid(error.what());
    }
    const auto &type = frame_type(schema);
    const auto &runtime = arrow_details::runtime_schema_frame_scalar_runtime(type);
    auto value = Scalar<Frame<hg::SCHEMA>>::from(runtime, std::addressof(storage));
    return ScalarValue<>{value};
}

inline arrow::Result<ScalarValue<>> from_arrow(std::shared_ptr<arrow::Table> table) {
    if (!table)
        return arrow::Status::Invalid("Arrow table is null");

    auto fields = std::vector<SchemaField>{};
    fields.reserve(static_cast<std::size_t>(table->num_columns()));
    for (auto index = 0; index != table->num_columns(); ++index) {
        const auto field = table->field(index);
        for (auto prior = 0; prior != index; ++prior)
            if (table->field(prior)->name() == field->name())
                return arrow::Status::Invalid("Arrow table has duplicate column names");

        const ScalarType *cell_type{};
        if (field->type()->id() == arrow::Type::INT64)
            cell_type = std::addressof(cpp_scalar_type<i64>());
        else if (field->type()->id() == arrow::Type::BOOL)
            cell_type = std::addressof(cpp_scalar_type<bool>());
        else if (field->type()->id() == arrow::Type::DOUBLE)
            cell_type = std::addressof(cpp_scalar_type<double>());
        else if (field->type()->id() == arrow::Type::DATE32)
            cell_type = std::addressof(cpp_scalar_type<date_t>());
        else if (field->type()->id() == arrow::Type::TIMESTAMP) {
            const auto expected_type = arrow::timestamp(arrow::TimeUnit::MICRO);
            if (!field->type()->Equals(*expected_type))
                return arrow::Status::TypeError("frame datetime import requires timezone-free timestamp[us]");
            cell_type = std::addressof(cpp_scalar_type<date_time_t>());
        }
        else if (arrow_details::is_string_type(field->type()->id()))
            cell_type = std::addressof(cpp_scalar_type<string>());
        else if (arrow_details::is_symbol_type(*field->type()))
            cell_type = std::addressof(cpp_scalar_type<symbol>());
        else
            return arrow::Status::TypeError(
                "Arrow frame import supports boolean, int64, float64, date32, timestamp[us], string, and symbol fields");
        fields.push_back({util::symbol{field->name()}, cell_type, false});
    }

    try {
        return from_arrow(std::move(table), anonymous_schema(fields));
    } catch (const std::invalid_argument &error) {
        return arrow::Status::Invalid(error.what());
    }
}

template <template <template <typename, auto...> typename> typename Schema>
arrow::Result<ScalarValue<>> from_arrow(std::shared_ptr<arrow::Table> table) {
    const auto *schema = dynamic_cast<const hg::Schema *>(std::addressof(frame_schema_type<Schema>()));
    if (schema == nullptr)
        return arrow::Status::Invalid("Arrow frame import requires a resolved schema");
    return from_arrow(std::move(table), *schema);
}

} // namespace hg::frame
