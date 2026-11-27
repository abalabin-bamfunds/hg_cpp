#include <hg/browser_frame/register.hpp>

#include <hg/browser/browser_types.hpp>
#include <hg/browser/browser_values.hpp>
#include <hg/frame/column.hpp>
#include <hg/frame/frame.hpp>
#include <hg/frame/tick_reader.hpp>
#include <hg/frame/tsc.hpp>
#include <hg/scalar/data.hpp>
#include <hg/scalar/runtime_type.hpp>
#include <hg/time_series/native_tick_encoding.hpp>
#include <hg/type/schema.hpp>
#include <hg/util/scope_exit.hpp>

#include <bit>
#include <concepts>
#include <cstring>
#include <functional>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace hg::browser_frame {
namespace {

using namespace hg;
using namespace hg::browser;

constexpr auto column_magic = std::uint32_t{0x31434648};
constexpr auto frame_magic = std::uint32_t{0x31464648};
constexpr auto column_queue_magic = std::uint32_t{0x31514348};
constexpr auto frame_queue_magic = std::uint32_t{0x31514648};
constexpr auto column_series_magic = std::uint32_t{0x31534348};
constexpr auto frame_series_magic = std::uint32_t{0x31534648};
constexpr auto codec_version = std::uint32_t{1};
constexpr auto wire_alignment = std::size_t{8};

template <typename Function> decltype(auto) visit_browser_cell_type(const Type &type, Function &&function) {
    if (std::addressof(type) == std::addressof(bool_type()))
        return std::invoke(std::forward<Function>(function), std::type_identity<bool>{});
    if (std::addressof(type) == std::addressof(int64_type()))
        return std::invoke(std::forward<Function>(function), std::type_identity<i64>{});
    if (std::addressof(type) == std::addressof(double_type()))
        return std::invoke(std::forward<Function>(function), std::type_identity<double>{});
    if (std::addressof(type) == std::addressof(string_type()))
        return std::invoke(std::forward<Function>(function), std::type_identity<string>{});
    if (std::addressof(type) == std::addressof(symbol_type()))
        return std::invoke(std::forward<Function>(function), std::type_identity<symbol>{});
    throw std::invalid_argument{"browser frame codec supports only Boolean, i64, double, string, and symbol cells"};
}

class Writer {
  public:
    explicit Writer(std::span<std::byte> bytes) : bytes_{bytes} {}

    template <std::integral T> void write(T value) {
        using U = std::make_unsigned_t<T>;
        require(sizeof(T));
        const auto bits = static_cast<U>(value);
        for (auto index = std::size_t{}; index != sizeof(T); ++index)
            bytes_[offset_++] = static_cast<std::byte>((bits >> (index * 8)) & U{0xff});
    }

    void write_bytes(std::span<const std::byte> value) {
        if (value.empty()) return;
        require(value.size());
        std::memcpy(bytes_.data() + offset_, value.data(), value.size());
        offset_ += value.size();
    }

    void write_text(std::string_view value) {
        if (value.size() > std::numeric_limits<std::uint32_t>::max())
            throw std::length_error{"browser frame string exceeds the wire format"};
        write(static_cast<std::uint32_t>(value.size()));
        write_bytes(std::as_bytes(std::span{value.data(), value.size()}));
    }

    void align(std::size_t alignment) {
        while (offset_ % alignment != 0) write<std::uint8_t>(0);
    }

    std::size_t size() const noexcept { return offset_; }

  private:
    void require(std::size_t length) const {
        if (length > bytes_.size() - offset_) throw std::length_error{"browser frame buffer is too small"};
    }

    std::span<std::byte> bytes_;
    std::size_t offset_{};
};

class Reader {
  public:
    explicit Reader(std::span<const std::byte> bytes) : bytes_{bytes} {}

    template <std::integral T> T read() {
        using U = std::make_unsigned_t<T>;
        require(sizeof(T));
        auto value = U{};
        for (auto index = std::size_t{}; index != sizeof(T); ++index)
            value |= static_cast<U>(std::to_integer<std::uint8_t>(bytes_[offset_++])) << (index * 8);
        return static_cast<T>(value);
    }

    std::span<const std::byte> read_span(std::size_t length) {
        require(length);
        const auto result = bytes_.subspan(offset_, length);
        offset_ += length;
        return result;
    }

    std::string_view read_text() {
        const auto length = read<std::uint32_t>();
        const auto data = read_span(length);
        return {reinterpret_cast<const char *>(data.data()), data.size()};
    }

    void align(std::size_t alignment) {
        const auto padding = (alignment - offset_ % alignment) % alignment;
        for (auto index = std::size_t{}; index != padding; ++index)
            if (read<std::uint8_t>() != 0) throw std::invalid_argument{"browser frame padding is invalid"};
    }

    void finish() const {
        if (offset_ != bytes_.size()) throw std::invalid_argument{"browser frame buffer has trailing bytes"};
    }

    std::size_t remaining() const noexcept { return bytes_.size() - offset_; }

  private:
    void require(std::size_t length) const {
        if (length > bytes_.size() - offset_) throw std::invalid_argument{"browser frame buffer is truncated"};
    }

    std::span<const std::byte> bytes_;
    std::size_t offset_{};
};

std::span<const std::byte> byte_payload(const BrowserPreparedValue &value, BrowserValues &values) {
    if (value.category == BrowserPreparedValue::Category::bytes)
        return std::get<std::vector<std::byte>>(value.payload);
    if (value.category == BrowserPreparedValue::Category::handle) {
        const auto scalar = values.get(std::get<BrowserValueHandle>(value.payload));
        if (std::addressof(scalar.type()) != std::addressof(bytes_type()))
            throw std::invalid_argument{"browser frame payload handle must contain bytes"};
        return scalar_cast<bytes>(scalar).value();
    }
    throw std::invalid_argument{"browser frame values require a packed Uint8Array"};
}

void add_size(std::size_t &size, std::size_t value) {
    if (value > std::numeric_limits<std::size_t>::max() - size)
        throw std::length_error{"browser frame buffer size overflow"};
    size += value;
}

void add_product(std::size_t &size, std::size_t count, std::size_t width) {
    if (width != 0 && count > std::numeric_limits<std::size_t>::max() / width)
        throw std::length_error{"browser frame buffer size overflow"};
    add_size(size, count * width);
}

std::size_t aligned_size(std::size_t size, std::size_t alignment) {
    const auto padding = (alignment - size % alignment) % alignment;
    add_size(size, padding);
    return size;
}

template <frame::cell_type T> std::size_t encoded_cell_size(const std::optional<frame::cell_value_t<T>> &cell) {
    if constexpr (std::same_as<T, bool>) {
        return sizeof(std::uint8_t);
    } else if constexpr (std::same_as<T, i64> || std::same_as<T, double>) {
        return sizeof(std::uint64_t);
    } else {
        if (!cell) return 0;
        if constexpr (std::same_as<T, string>) {
            const auto value = *cell;
            if (value.size() > std::numeric_limits<std::uint32_t>::max())
                throw std::length_error{"browser frame string exceeds the wire format"};
            return sizeof(std::uint32_t) + value.size();
        } else {
            const auto value = *cell;
            return sizeof(std::uint8_t) + (value.has_value() ? sizeof(std::uint32_t) + value.text().size() : 0);
        }
    }
}

template <frame::cell_type T> void write_cell(Writer &writer,
                                               const std::optional<frame::cell_value_t<T>> &cell) {
    if constexpr (std::same_as<T, bool>) {
        writer.write(static_cast<std::uint8_t>(cell.value_or(false)));
    } else if constexpr (std::same_as<T, i64>) {
        writer.write(cell.value_or(0));
    } else if constexpr (std::same_as<T, double>) {
        writer.write(std::bit_cast<std::uint64_t>(cell.value_or(0.0)));
    } else if constexpr (std::same_as<T, string>) {
        if (cell) writer.write_text(*cell);
    } else if constexpr (std::same_as<T, symbol>) {
        if (!cell) return;
        writer.write(static_cast<std::uint8_t>(cell->has_value()));
        if (cell->has_value()) writer.write_text(cell->text());
    }
}

template <frame::cell_type T, typename Function>
void for_each_column_cell(const frame::ColumnView<T> &column, Function &&function) {
    column.batches([&](const frame::ColumnBatch<T> &batch) {
        for (auto index = std::size_t{}; index != batch.size; ++index) {
            auto cell = std::optional<frame::cell_value_t<T>>{};
            if (batch.is_valid(index)) cell.emplace(batch.value_at(index));
            std::invoke(function, cell);
        }
    });
}

template <frame::cell_type T> ScalarValue<frame::Column<T>> read_column_values(
    Reader &reader, std::span<const std::uint8_t> validity, allocator &memory) {
    auto *snapshot = frame::ColumnSnapshot<T>::create(memory, validity.size());
    auto release_snapshot = util::scope_exit{[&]() noexcept { snapshot->release(); }};
    if constexpr (std::same_as<T, bool>) {
        for (auto index = std::size_t{}; index != validity.size(); ++index) {
            const auto value = reader.read<std::uint8_t>();
            if (value > 1) throw std::invalid_argument{"browser frame boolean cell is invalid"};
            if (validity[index] != 0) {
                snapshot->set_valid(static_cast<frame::row_id_t>(index));
                snapshot->set_value(index, value != 0);
            }
        }
    } else if constexpr (std::same_as<T, i64>) {
        for (auto index = std::size_t{}; index != validity.size(); ++index) {
            const auto value = reader.read<i64>();
            if (validity[index] != 0) {
                snapshot->set_valid(static_cast<frame::row_id_t>(index));
                snapshot->set_value(index, value);
            }
        }
    } else if constexpr (std::same_as<T, double>) {
        for (auto index = std::size_t{}; index != validity.size(); ++index) {
            const auto value = std::bit_cast<double>(reader.read<std::uint64_t>());
            if (validity[index] != 0) {
                snapshot->set_valid(static_cast<frame::row_id_t>(index));
                snapshot->set_value(index, value);
            }
        }
    } else if constexpr (std::same_as<T, string>) {
        for (auto index = std::size_t{}; index != validity.size(); ++index) {
            if (validity[index] == 0) continue;
            const auto value = reader.read_text();
            snapshot->set_valid(static_cast<frame::row_id_t>(index));
            snapshot->set_value(index, std::string_view{value});
        }
    } else if constexpr (std::same_as<T, symbol>) {
        for (auto index = std::size_t{}; index != validity.size(); ++index) {
            if (validity[index] == 0) continue;
            const auto has_value = reader.read<std::uint8_t>();
            if (has_value > 1) throw std::invalid_argument{"browser frame symbol marker is invalid"};
            auto value = symbol{};
            if (has_value != 0) {
                const auto text = reader.read_text();
                value = symbol{text};
            }
            snapshot->set_valid(static_cast<frame::row_id_t>(index));
            snapshot->set_value(index, value);
        }
    }
    auto storage = frame::ColumnStorage<T>{snapshot};
    auto result = ScalarValue<frame::Column<T>>{Scalar<frame::Column<T>>::from(storage), memory};
    return result;
}

template <frame::cell_type T> BrowserValueHandle pack_column(const frame::ColumnView<T> &column,
                                                              BrowserValues &values) {
    if (column.size() > std::numeric_limits<std::uint32_t>::max())
        throw std::length_error{"browser column row count exceeds the wire format"};
    auto values_size = std::size_t{};
    for_each_column_cell<T>(column, [&](const auto &cell) {
        add_size(values_size, encoded_cell_size<T>(cell));
    });
    auto values_offset = std::size_t{8};
    add_size(values_offset, column.size());
    values_offset = aligned_size(values_offset, wire_alignment);
    auto capacity = values_offset;
    add_size(capacity, values_size);
    auto output = values.reserve_bytes(capacity);
    auto release = util::scope_exit{[&]() noexcept { static_cast<void>(values.release(output.handle)); }};
    auto writer = Writer{output.bytes};
    writer.write(column_magic);
    writer.write(static_cast<std::uint32_t>(column.size()));
    for_each_column_cell<T>(column, [&](const auto &cell) {
        writer.write(static_cast<std::uint8_t>(cell.has_value()));
    });
    writer.align(wire_alignment);
    for_each_column_cell<T>(column, [&](const auto &cell) { write_cell<T>(writer, cell); });
    const auto result = values.seal_bytes(output.handle, writer.size());
    release.release();
    return result;
}

using ErasedColumn = std::variant<frame::ColumnView<bool>, frame::ColumnView<i64>, frame::ColumnView<double>,
                                  frame::ColumnView<string>, frame::ColumnView<symbol>>;

std::vector<ErasedColumn> bind_columns(const frame::FrameReadStorage &storage) {
    auto columns = std::vector<ErasedColumn>{};
    columns.reserve(storage.schema->field_count());
    for (auto index = std::size_t{}; index != storage.schema->field_count(); ++index) {
        const auto &field = storage.schema->field(index);
        if (field.optional) throw std::invalid_argument{"browser frame codec does not support optional fields"};
        const auto generic = storage.generic_column(index);
        columns.push_back(visit_browser_cell_type(*field.type, [&]<typename Cell>(std::type_identity<Cell>) {
            return ErasedColumn{generic.view<Cell>()};
        }));
    }
    return columns;
}

BrowserValueHandle pack_frame(const frame::FrameReadStorage &storage, BrowserValues &values) {
    if (!storage.valid) throw std::invalid_argument{"cannot encode an invalid frame scalar"};
    const auto columns = bind_columns(storage);
    if (storage.size > std::numeric_limits<std::uint32_t>::max() ||
        columns.size() > std::numeric_limits<std::uint32_t>::max())
        throw std::length_error{"browser frame shape exceeds the wire format"};
    auto cells_size = std::size_t{};
    if (!columns.empty() && storage.size > std::numeric_limits<std::size_t>::max() / columns.size())
        throw std::length_error{"browser frame cell count overflow"};
    cells_size = storage.size * columns.size();
    auto values_size = std::size_t{};
    for (const auto &column : columns) {
        std::visit([&](const auto &typed) {
            using Cell = typename std::remove_cvref_t<decltype(typed)>::scalar_type;
            for_each_column_cell<Cell>(typed, [&](const auto &cell) {
                add_size(values_size, encoded_cell_size<Cell>(cell));
            });
        }, column);
    }
    auto values_size_with_alignment = values_size;
    add_product(values_size_with_alignment, columns.size(), 7);
    auto values_offset = std::size_t{12};
    add_size(values_offset, cells_size);
    values_offset = aligned_size(values_offset, wire_alignment);
    auto capacity = values_offset;
    add_size(capacity, values_size_with_alignment);
    auto output = values.reserve_bytes(capacity);
    auto release = util::scope_exit{[&]() noexcept { static_cast<void>(values.release(output.handle)); }};
    auto writer = Writer{output.bytes};
    writer.write(frame_magic);
    writer.write(static_cast<std::uint32_t>(storage.size));
    writer.write(static_cast<std::uint32_t>(columns.size()));
    for (const auto &column : columns)
        std::visit([&](const auto &typed) {
            using Cell = typename std::remove_cvref_t<decltype(typed)>::scalar_type;
            for_each_column_cell<Cell>(typed, [&](const auto &cell) {
                writer.write(static_cast<std::uint8_t>(cell.has_value()));
            });
        }, column);
    writer.align(wire_alignment);
    for (const auto &column : columns)
        std::visit([&](const auto &typed) {
            writer.align(wire_alignment);
            using Cell = typename std::remove_cvref_t<decltype(typed)>::scalar_type;
            for_each_column_cell<Cell>(typed, [&](const auto &cell) { write_cell<Cell>(writer, cell); });
        }, column);
    const auto result = values.seal_bytes(output.handle, writer.size());
    release.release();
    return result;
}

ScalarValue<> unpack_column(const ScalarType &type, const BrowserPreparedValue &value, BrowserValues &values,
                            allocator &memory) {
    auto reader = Reader{byte_payload(value, values)};
    if (reader.read<std::uint32_t>() != column_magic)
        throw std::invalid_argument{"browser column buffer has an unsupported format"};
    const auto count = reader.read<std::uint32_t>();
    const auto validity_bytes = reader.read_span(count);
    const auto validity = std::span{reinterpret_cast<const std::uint8_t *>(validity_bytes.data()),
                                    validity_bytes.size()};
    for (const auto bit : validity)
        if (bit > 1) throw std::invalid_argument{"browser frame validity bit is invalid"};
    reader.align(wire_alignment);
    auto result = visit_browser_cell_type(static_cast<const frame::ColumnType &>(type).cell_type(),
                                         [&]<typename Cell>(std::type_identity<Cell>) -> ScalarValue<> {
        return ScalarValue<>{read_column_values<Cell>(reader, validity, memory)};
    });
    reader.finish();
    return result;
}

ScalarValue<> unpack_frame(const frame::FrameType &type, const BrowserPreparedValue &value, BrowserValues &values,
                          allocator &memory) {
    const auto &schema = static_cast<const Schema &>(type.schema_type());
    auto reader = Reader{byte_payload(value, values)};
    if (reader.read<std::uint32_t>() != frame_magic)
        throw std::invalid_argument{"browser frame buffer has an unsupported format"};
    const auto rows = reader.read<std::uint32_t>();
    const auto columns = reader.read<std::uint32_t>();
    if (columns != schema.field_count()) throw std::invalid_argument{"browser frame column count differs"};
    if (columns != 0 && rows > std::numeric_limits<std::size_t>::max() / columns)
        throw std::length_error{"browser frame cell count overflow"};
    const auto cell_count = static_cast<std::size_t>(rows) * columns;
    const auto validity_bytes = reader.read_span(cell_count);
    const auto validity = std::span{reinterpret_cast<const std::uint8_t *>(validity_bytes.data()),
                                    validity_bytes.size()};
    for (const auto bit : validity)
        if (bit > 1) throw std::invalid_argument{"browser frame validity bit is invalid"};
    reader.align(wire_alignment);
    auto owners = std::vector<ScalarValue<>>{};
    owners.reserve(columns);
    for (auto index = std::size_t{}; index != columns; ++index) {
        reader.align(wire_alignment);
        const auto &field = schema.field(index);
        if (field.optional) throw std::invalid_argument{"browser frame codec does not support optional fields"};
        const auto column_validity = std::span<const std::uint8_t>{validity}.subspan(index * rows, rows);
        auto owner = visit_browser_cell_type(*field.type, [&]<typename Cell>(std::type_identity<Cell>) {
            return ScalarValue<>{read_column_values<Cell>(reader, column_validity, memory)};
        });
        owners.push_back(std::move(owner));
    }
    reader.finish();
    auto views = std::vector<frame::ColumnView<>>{};
    views.resize(columns);
    for (auto index = std::size_t{}; index != columns; ++index) {
        const auto &field = schema.field(index);
        views[index] = visit_browser_cell_type(*field.type, [&]<typename Cell>(std::type_identity<Cell>) {
            const auto owner = owners[index].view();
            return frame::ColumnView<>{Scalar<frame::Column<Cell>>::from(owner).value()};
        });
    }
    return ScalarValue<>{frame::make_frame_value(memory, schema, rows, views)};
}

template <frame::cell_type T> literal::TimeSeriesLiteral read_literal_cell(Reader &reader, bool present,
                                                                           BrowserLiteralBuilder &builder,
                                                                           allocator &memory) {
    if (!present) {
        auto null = ScalarValue<literal::Sentinel>{frame::NULL_VALUE, memory};
        return builder.scalar(ScalarValue<>{std::move(null), memory});
    }
    if constexpr (std::same_as<T, bool>) {
        const auto value = reader.read<std::uint8_t>();
        if (value > 1) throw std::invalid_argument{"browser frame boolean cell is invalid"};
        return builder.scalar(ScalarValue<>{ScalarValue<bool>{value != 0, memory}, memory});
    } else if constexpr (std::same_as<T, i64>) {
        return builder.scalar(ScalarValue<>{ScalarValue<i64>{reader.read<i64>(), memory}, memory});
    } else if constexpr (std::same_as<T, double>) {
        return builder.scalar(
            ScalarValue<>{ScalarValue<double>{std::bit_cast<double>(reader.read<std::uint64_t>()), memory}, memory});
    } else if constexpr (std::same_as<T, string>) {
        return builder.scalar(ScalarValue<>{ScalarValue<string>{reader.read_text(), memory}, memory});
    } else if constexpr (std::same_as<T, symbol>) {
        const auto has_value = reader.read<std::uint8_t>();
        if (has_value > 1) throw std::invalid_argument{"browser frame symbol marker is invalid"};
        auto value = symbol{};
        if (has_value != 0) value = symbol{reader.read_text()};
        return builder.scalar(ScalarValue<>{ScalarValue<symbol>{value, memory}, memory});
    }
}

literal::TimeSeriesLiteral construct_column_series(const frame::ColumnSeriesType &type,
                                                    const BrowserPreparedValue &value,
                                                    BrowserLiteralBuilder &builder, BrowserValues &values,
                                                    allocator &memory) {
    auto reader = Reader{byte_payload(value, values)};
    if (reader.read<std::uint32_t>() != column_queue_magic)
        throw std::invalid_argument{"browser TSC queue buffer has an unsupported format"};
    const auto count = reader.read<std::uint32_t>();
    if (count > reader.remaining()) throw std::invalid_argument{"browser TSC queue buffer is truncated"};
    auto cells = std::vector<literal::TimeSeriesLiteral>{};
    cells.reserve(count);
    for (auto index = std::uint32_t{}; index != count; ++index) {
        const auto present = reader.read<std::uint8_t>();
        if (present > 1) throw std::invalid_argument{"browser TSC cell validity is invalid"};
        cells.push_back(visit_browser_cell_type(type.cell_type(), [&]<typename Cell>(std::type_identity<Cell>) {
            return read_literal_cell<Cell>(reader, present != 0, builder, memory);
        }));
    }
    reader.finish();
    return builder.sequence(std::move(cells));
}

literal::TimeSeriesLiteral construct_frame_series(const frame::FrameSeriesType &type,
                                                   const BrowserPreparedValue &value,
                                                   BrowserLiteralBuilder &builder, BrowserValues &values,
                                                   allocator &memory) {
    const auto &schema = static_cast<const Schema &>(type.schema_type());
    const auto &layout = frame::details::native_frame_layout(schema);
    layout.require_flat("TSF browser queue construction");
    for (const auto &field : schema.fields())
        if (field.optional) throw std::invalid_argument{"browser frame codec does not support optional fields"};
    auto reader = Reader{byte_payload(value, values)};
    if (reader.read<std::uint32_t>() != frame_queue_magic)
        throw std::invalid_argument{"browser TSF queue buffer has an unsupported format"};
    const auto count = reader.read<std::uint32_t>();
    if (count > reader.remaining() / 5)
        throw std::invalid_argument{"browser TSF queue buffer is truncated"};
    auto changes = std::vector<literal::TimeSeriesLiteral>{};
    changes.reserve(count);
    for (auto change_index = std::uint32_t{}; change_index != count; ++change_index) {
        const auto operation = reader.read<std::uint8_t>();
        if (operation > 1) throw std::invalid_argument{"browser TSF queue operation is invalid"};
        const auto removal = operation == 1;
        if (removal && layout.key_fields.empty())
            throw std::invalid_argument{"browser TSF queue cannot remove an unkeyed row"};
        const auto field_count = reader.read<std::uint32_t>();
        if (field_count > reader.remaining() / 5)
            throw std::invalid_argument{"browser TSF row buffer is truncated"};
        auto supplied = std::vector<std::uint8_t>(schema.field_count());
        auto fields = std::vector<literal::TimeSeriesLiteral>{};
        fields.reserve(field_count);
        for (auto field_position = std::uint32_t{}; field_position != field_count; ++field_position) {
            const auto field_index = reader.read<std::uint32_t>();
            if (field_index >= schema.field_count())
                throw std::invalid_argument{"browser TSF row names an unknown field"};
            if (supplied[field_index] != 0)
                throw std::invalid_argument{"browser TSF row contains a duplicate field"};
            if (removal && std::ranges::find(layout.key_fields, field_index) == layout.key_fields.end())
                throw std::invalid_argument{"browser TSF removal may contain only key fields"};
            supplied[field_index] = 1;
            const auto present = reader.read<std::uint8_t>();
            if (present > 1) throw std::invalid_argument{"browser TSF cell validity is invalid"};
            const auto &field = schema.field(field_index);
            auto field_name = builder.scalar(
                ScalarValue<>{ScalarValue<symbol>{field.name, memory}, memory});
            auto cell = visit_browser_cell_type(*field.type, [&]<typename Cell>(std::type_identity<Cell>) {
                return read_literal_cell<Cell>(reader, present != 0, builder, memory);
            });
            fields.push_back(builder.pair(field_name, cell));
        }
        for (const auto key_index : layout.key_fields)
            if (supplied[key_index] == 0)
                throw std::invalid_argument{"browser TSF row omits a required key field"};
        auto row = builder.sequence(std::move(fields));
        changes.push_back(removal ? builder.tagged(literal::REMOVE, row) : row);
    }
    reader.finish();
    return builder.sequence(std::move(changes));
}

struct FrameTickRows : frame::FrameTickVisitor {
    struct Row {
        frame::FrameTickOperation operation;
        frame::row_id_t id;
    };
    struct Cell {
        std::uint32_t row_index;
        frame::FrameTickCell value;
    };

    explicit FrameTickRows(std::size_t field_count) : cells_by_field(field_count) {}

    void remappings(std::span<const frame::RowIdRemapping> values) override {
        row_id_remappings.assign(values.begin(), values.end());
    }
    void changed_columns(std::span<const std::uint32_t> values) override {
        changed_column_indices.assign(values.begin(), values.end());
    }
    void row(frame::FrameTickOperation operation, frame::row_id_t id,
             std::span<const frame::FrameTickCell> cells) override {
        if (rows.size() >= std::numeric_limits<std::uint32_t>::max())
            throw std::length_error{"browser frame tick exceeds the wire format"};
        const auto row_index = static_cast<std::uint32_t>(rows.size());
        rows.push_back({operation, id});
        if (operation == frame::FrameTickOperation::remove) return;
        if (cells.size() != cells_by_field.size())
            throw std::invalid_argument{"browser frame tick row does not match its schema"};
        for (auto field_index = std::size_t{}; field_index != cells.size(); ++field_index) {
            if (!std::holds_alternative<std::monostate>(cells[field_index]))
                cells_by_field[field_index].push_back({row_index, cells[field_index]});
        }
    }

    std::vector<frame::RowIdRemapping> row_id_remappings;
    std::vector<std::uint32_t> changed_column_indices;
    std::vector<Row> rows;
    std::vector<std::vector<Cell>> cells_by_field;
};

template <frame::cell_type T>
std::optional<frame::cell_value_t<T>> cell_value(const frame::FrameTickCell &cell) {
    if (std::holds_alternative<std::monostate>(cell)) return std::nullopt;
    return std::get<std::optional<frame::cell_value_t<T>>>(cell);
}

template <frame::cell_type T> void add_cell_size(std::size_t &size, const frame::FrameTickCell &cell) {
    add_size(size, encoded_cell_size<T>(cell_value<T>(cell)));
}

template <frame::cell_type T> void write_tick_cell(Writer &writer, const frame::FrameTickCell &cell) {
    write_cell<T>(writer, cell_value<T>(cell));
}

std::uint8_t tick_operation_code(frame::FrameTickOperation operation) {
    switch (operation) {
    case frame::FrameTickOperation::add: return 0;
    case frame::FrameTickOperation::tick: return 1;
    case frame::FrameTickOperation::remove: return 2;
    }
    throw std::invalid_argument{"browser frame tick operation is invalid"};
}

struct ColumnTickRows : frame::FrameTickVisitor {
    struct Row {
        frame::FrameTickOperation operation;
        frame::row_id_t id;
    };

    void remappings(std::span<const frame::RowIdRemapping> values) override {
        row_id_remappings.assign(values.begin(), values.end());
    }
    void row(frame::FrameTickOperation operation, frame::row_id_t id,
             std::span<const frame::FrameTickCell> cells) override {
        rows.push_back({operation, id});
        values.push_back(cells.empty() ? frame::FrameTickCell{} : cells.front());
    }

    std::vector<frame::RowIdRemapping> row_id_remappings;
    std::vector<Row> rows;
    std::vector<frame::FrameTickCell> values;
};

template <frame::cell_type T> BrowserValueHandle pack_column_series_tick(
    NativeTickReadContext &reader, const frame::ColumnSeriesType &type, BrowserValues &values) {
    auto capture_reader = reader.reader().fork();
    auto rows = ColumnTickRows{};
    frame::read_native_tick(capture_reader, type, rows);
    if (rows.rows.size() > std::numeric_limits<std::uint32_t>::max() ||
        rows.row_id_remappings.size() > std::numeric_limits<std::uint32_t>::max())
        throw std::length_error{"browser TSC tick exceeds the wire format"};
    auto value_size = std::size_t{};
    for (const auto &cell : rows.values) add_cell_size<T>(value_size, cell);
    auto capacity = std::size_t{12};
    add_product(capacity, rows.row_id_remappings.size(), 8);
    add_product(capacity, rows.rows.size(), 6);
    add_size(capacity, 7);
    add_size(capacity, value_size);
    auto output = values.reserve_bytes(capacity);
    auto release = util::scope_exit{[&]() noexcept { static_cast<void>(values.release(output.handle)); }};
    auto writer = Writer{output.bytes};
    writer.write(column_series_magic);
    writer.write(static_cast<std::uint32_t>(rows.rows.size()));
    writer.write(static_cast<std::uint32_t>(rows.row_id_remappings.size()));
    for (const auto [old_id, new_id] : rows.row_id_remappings) {
        writer.write(old_id);
        writer.write(new_id);
    }
    for (const auto &row : rows.rows) {
        writer.write(tick_operation_code(row.operation));
        writer.write(row.id);
    }
    for (auto index = std::size_t{}; index != rows.rows.size(); ++index) {
        const auto &row = rows.rows[index];
        writer.write(static_cast<std::uint8_t>(row.operation != frame::FrameTickOperation::remove &&
                                               cell_value<T>(rows.values[index]).has_value()));
    }
    writer.align(wire_alignment);
    for (const auto &cell : rows.values) write_tick_cell<T>(writer, cell);
    reader.reader().resume_from(capture_reader);
    const auto result = values.seal_bytes(output.handle, writer.size());
    release.release();
    return result;
}

BrowserValueHandle pack_frame_series_tick(NativeTickReadContext &reader, const frame::FrameSeriesType &type,
                                          BrowserValues &values) {
    const auto &schema = static_cast<const Schema &>(type.schema_type());
    auto capture_reader = reader.reader().fork();
    auto rows = FrameTickRows{schema.field_count()};
    frame::read_native_tick(capture_reader, type, rows);
    if (rows.rows.size() > std::numeric_limits<std::uint32_t>::max() ||
        rows.row_id_remappings.size() > std::numeric_limits<std::uint32_t>::max() ||
        rows.changed_column_indices.size() > std::numeric_limits<std::uint32_t>::max() ||
        schema.field_count() > std::numeric_limits<std::uint32_t>::max())
        throw std::length_error{"browser TSF tick exceeds the wire format"};
    auto payload_size = std::size_t{};
    auto metadata_size = std::size_t{20};
    add_product(metadata_size, rows.row_id_remappings.size(), 8);
    add_product(metadata_size, rows.changed_column_indices.size(), 4);
    add_product(metadata_size, rows.rows.size(), 5);
    for (const auto &column : rows.cells_by_field) {
        add_size(metadata_size, 11);
        add_product(metadata_size, column.size(), 5);
        if (column.size() > std::numeric_limits<std::uint32_t>::max())
            throw std::length_error{"browser TSF column tick exceeds the wire format"};
    }
    for (auto field_index = std::size_t{}; field_index != rows.cells_by_field.size(); ++field_index) {
        const auto &field = schema.field(field_index);
        visit_browser_cell_type(*field.type, [&]<typename Cell>(std::type_identity<Cell>) {
            for (const auto &entry : rows.cells_by_field[field_index])
                add_cell_size<Cell>(payload_size, entry.value);
        });
    }
    auto capacity = metadata_size;
    add_size(capacity, payload_size);
    auto output = values.reserve_bytes(capacity);
    auto release = util::scope_exit{[&]() noexcept { static_cast<void>(values.release(output.handle)); }};
    auto writer = Writer{output.bytes};
    writer.write(frame_series_magic);
    writer.write(static_cast<std::uint32_t>(rows.rows.size()));
    writer.write(static_cast<std::uint32_t>(rows.row_id_remappings.size()));
    writer.write(static_cast<std::uint32_t>(rows.changed_column_indices.size()));
    writer.write(static_cast<std::uint32_t>(schema.field_count()));
    for (const auto [old_id, new_id] : rows.row_id_remappings) {
        writer.write(old_id);
        writer.write(new_id);
    }
    for (const auto column : rows.changed_column_indices) writer.write(column);
    for (const auto &row : rows.rows) {
        writer.write(tick_operation_code(row.operation));
        writer.write(row.id);
    }
    for (auto field_index = std::size_t{}; field_index != rows.cells_by_field.size(); ++field_index) {
        const auto &column = rows.cells_by_field[field_index];
        writer.write(static_cast<std::uint32_t>(column.size()));
        for (const auto &entry : column) writer.write(entry.row_index);
        const auto &field = schema.field(field_index);
        visit_browser_cell_type(*field.type, [&]<typename Cell>(std::type_identity<Cell>) {
            for (const auto &entry : column)
                writer.write(static_cast<std::uint8_t>(cell_value<Cell>(entry.value).has_value()));
            writer.align(wire_alignment);
            for (const auto &entry : column) write_tick_cell<Cell>(writer, entry.value);
        });
    }
    reader.reader().resume_from(capture_reader);
    const auto result = values.seal_bytes(output.handle, writer.size());
    release.release();
    return result;
}

void describe_column(const ScalarType &type, BrowserTypeDescriptor &descriptor, BrowserTypes &types) {
    descriptor.category = BrowserTypeCategory::bytes;
    descriptor.codec_id = "hg.frame.column";
    descriptor.encoding_version = codec_version;
    const auto &cell_type = static_cast<const frame::ColumnType &>(type).cell_type();
    static_cast<void>(visit_browser_cell_type(cell_type, []<typename Cell>(std::type_identity<Cell>) {}));
    descriptor.children.push_back(types.describe(cell_type).id);
}

void describe_frame(const ScalarType &type, BrowserTypeDescriptor &descriptor, BrowserTypes &types) {
    const auto &schema = static_cast<const Schema &>(static_cast<const frame::FrameType &>(type).schema_type());
    descriptor.category = BrowserTypeCategory::bytes;
    descriptor.codec_id = "hg.frame.frame";
    descriptor.encoding_version = codec_version;
    for (const auto &field : schema.fields()) {
        if (field.optional) throw std::invalid_argument{"browser frame codec does not support optional fields"};
        const auto &cell_type = static_cast<const ScalarType &>(*field.type);
        static_cast<void>(visit_browser_cell_type(cell_type, []<typename Cell>(std::type_identity<Cell>) {}));
        descriptor.fields.push_back({std::string{field.name.text()}, types.describe(cell_type).id, false});
    }
}

void describe_column_series(const TimeSeriesType &type, BrowserTypeDescriptor &descriptor, BrowserTypes &types) {
    const auto &column = static_cast<const frame::ColumnSeriesType &>(type);
    static_cast<void>(visit_browser_cell_type(column.cell_type(), []<typename Cell>(std::type_identity<Cell>) {}));
    descriptor.category = BrowserTypeCategory::bytes;
    descriptor.time_series = true;
    descriptor.codec_id = "hg.frame.tsc";
    descriptor.encoding_version = codec_version;
    descriptor.children.push_back(types.describe(column.cell_type()).id);
}

void describe_frame_series(const TimeSeriesType &type, BrowserTypeDescriptor &descriptor, BrowserTypes &types) {
    const auto &series = static_cast<const frame::FrameSeriesType &>(type);
    const auto &schema = static_cast<const Schema &>(series.schema_type());
    const auto &layout = frame::details::native_frame_layout(schema);
    layout.require_flat("browser TSF description");
    descriptor.category = BrowserTypeCategory::bytes;
    descriptor.time_series = true;
    descriptor.codec_id = "hg.frame.tsf";
    descriptor.encoding_version = codec_version;
    for (auto index = std::size_t{}; index != schema.field_count(); ++index) {
        const auto &field = schema.field(index);
        if (field.optional) throw std::invalid_argument{"browser frame codec does not support optional fields"};
        const auto &cell_type = static_cast<const ScalarType &>(*field.type);
        static_cast<void>(visit_browser_cell_type(cell_type, []<typename Cell>(std::type_identity<Cell>) {}));
        descriptor.fields.push_back({std::string{field.name.text()}, types.describe(cell_type).id, false});
    }
    for (const auto index : layout.key_fields) descriptor.key_fields.push_back(static_cast<std::uint32_t>(index));
}

} // namespace

void register_codecs() {
    static const auto registered = [] {
        auto column = BrowserScalarOperations{};
        column.codec_id = "hg.frame.column";
        column.set_describe(describe_column);
        column.set_construct([](const ScalarRuntimeType &runtime, const BrowserPreparedValue &value,
                                BrowserValues &values, allocator &memory) {
            return unpack_column(runtime.type(), value, values, memory);
        });
        column.set_view([](Scalar<> value, BrowserValues &values) {
            const auto &type = static_cast<const frame::ColumnType &>(value.runtime_type().type());
            return visit_browser_cell_type(type.cell_type(), [&]<typename Cell>(std::type_identity<Cell>) {
                return pack_column(Scalar<frame::Column<Cell>>::from(value).value(), values);
            });
        });

        auto frame_operations = BrowserScalarOperations{};
        frame_operations.codec_id = "hg.frame.frame";
        frame_operations.set_describe(describe_frame);
        frame_operations.set_construct([](const ScalarRuntimeType &runtime, const BrowserPreparedValue &value,
                                          BrowserValues &values, allocator &memory) {
            return unpack_frame(static_cast<const frame::FrameType &>(runtime.type()), value, values, memory);
        });
        frame_operations.set_view([](Scalar<> value, BrowserValues &values) {
            const auto &runtime = static_cast<const frame::FrameScalarRuntimeType &>(value.runtime_type());
            return pack_frame(runtime.read_storage(details::scalar_data(value)), values);
        });

        auto column_series = BrowserTimeSeriesOperations{};
        column_series.codec_id = "hg.frame.tsc";
        column_series.set_describe(describe_column_series);
        column_series.set_construct([](const TimeSeriesType &type, const BrowserPreparedValue &value,
                                       BrowserLiteralBuilder &builder, BrowserValues &values, allocator &memory) {
            return construct_column_series(static_cast<const frame::ColumnSeriesType &>(type), value, builder,
                                            values, memory);
        });
        column_series.set_read([](NativeTickReadContext &reader, const TimeSeriesRuntimeType &type,
                                  BrowserValues &values) {
            const auto &series = static_cast<const frame::ColumnSeriesType &>(type.type());
            return visit_browser_cell_type(series.cell_type(), [&]<typename Cell>(std::type_identity<Cell>) {
                return pack_column_series_tick<Cell>(reader, series, values);
            });
        });

        auto frame_series = BrowserTimeSeriesOperations{};
        frame_series.codec_id = "hg.frame.tsf";
        frame_series.set_describe(describe_frame_series);
        frame_series.set_construct([](const TimeSeriesType &type, const BrowserPreparedValue &value,
                                      BrowserLiteralBuilder &builder, BrowserValues &values, allocator &memory) {
            return construct_frame_series(static_cast<const frame::FrameSeriesType &>(type), value,
                                          builder, values, memory);
        });
        frame_series.set_read([](NativeTickReadContext &reader, const TimeSeriesRuntimeType &type,
                                 BrowserValues &values) {
            return pack_frame_series_tick(reader, static_cast<const frame::FrameSeriesType &>(type.type()), values);
        });

        return browser_scalar_dispatch().add<frame::ColumnType>(std::move(column)) &&
               browser_scalar_dispatch().add<frame::FrameType>(std::move(frame_operations)) &&
               browser_time_series_dispatch().add<frame::ColumnSeriesType>(std::move(column_series)) &&
               browser_time_series_dispatch().add<frame::FrameSeriesType>(std::move(frame_series));
    }();
    if (!registered) throw std::logic_error{"browser frame codecs could not be registered"};
}

} // namespace hg::browser_frame
