#pragma once

#include <hg/frame/frame.hpp>
#include <hg/frame/tick_reader.hpp>
#include <hg/time_series/tick_serializer.hpp>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <variant>
#include <vector>

namespace hg::frame::details::tick_codec {

using Cell = FrameTickCell;

struct FrameChange {
    hg::details::TickOperation operation;
    row_id_t id{};
    std::vector<KeyValue> key;
    std::vector<Cell> cells;
    std::vector<ScalarValue<>> owners{};
};

template <typename Context, std::integral T> T read_integer(Context &reader) {
    if constexpr (std::same_as<Context, WireTickReadContext>)
        reader.next_field();
    return reader.template read_integer<T>();
}

template <typename Context, cell_type T>
std::optional<cell_value_t<T>> read_encoded_cell(Context &reader, std::vector<ScalarValue<>> &owners) {
    if (read_integer<Context, std::uint8_t>(reader) == 0)
        return std::nullopt;

    if constexpr (std::same_as<Context, WireTickReadContext>)
        reader.next_field();
    auto result = std::optional<cell_value_t<T>>{};
    reader.template visit_scalar<T>([&](auto value, auto *owned) {
        result.emplace(value.value());
        if constexpr (std::same_as<T, string>) {
            if (owned != nullptr)
                owners.emplace_back(std::move(*owned));
        }
    });
    return result;
}

template <typename Context> Cell read_encoded_cell(Context &reader, const ScalarType &type,
                                                   std::vector<ScalarValue<>> &owners) {
    if (std::addressof(type) == std::addressof(cpp_scalar_type<bool>()))
        return read_encoded_cell<Context, bool>(reader, owners);
    if (std::addressof(type) == std::addressof(cpp_scalar_type<i64>()))
        return read_encoded_cell<Context, i64>(reader, owners);
    if (std::addressof(type) == std::addressof(cpp_scalar_type<double>()))
        return read_encoded_cell<Context, double>(reader, owners);
    if (std::addressof(type) == std::addressof(cpp_scalar_type<date_t>()))
        return read_encoded_cell<Context, date_t>(reader, owners);
    if (std::addressof(type) == std::addressof(cpp_scalar_type<date_time_t>()))
        return read_encoded_cell<Context, date_time_t>(reader, owners);
    if (std::addressof(type) == std::addressof(cpp_scalar_type<string>()))
        return read_encoded_cell<Context, string>(reader, owners);
    if (std::addressof(type) == std::addressof(cpp_scalar_type<symbol>()))
        return read_encoded_cell<Context, symbol>(reader, owners);
    throw std::invalid_argument{"frame tick payload has an unsupported cell type"};
}

template <typename Context>
FrameChange read_encoded_change(Context &reader, const hg::Schema &schema, const NativeFrameLayout &layout,
                                hg::details::TickHeader header) {
    auto change = FrameChange{header.operation, read_integer<Context, row_id_t>(reader), {},
                              std::vector<Cell>(schema.field_count()), {}};
    if (header.operation == hg::details::TickOperation::remove)
        return change;

    for (const auto index : layout.key_fields) {
        if (header.operation == hg::details::TickOperation::add) {
            change.cells[index] = read_encoded_cell(reader, *layout.fields[index].cell_type, change.owners);
        } else {
            auto ignored_owners = std::vector<ScalarValue<>>{};
            static_cast<void>(read_encoded_cell(reader, *layout.fields[index].cell_type, ignored_owners));
        }
    }

    if (header.operation == hg::details::TickOperation::add) {
        for (auto index = std::size_t{}; index != schema.field_count(); ++index) {
            if (std::ranges::find(layout.key_fields, index) == layout.key_fields.end())
                change.cells[index] = read_encoded_cell(reader, *layout.fields[index].cell_type, change.owners);
        }
        return change;
    }

    if (header.operation != hg::details::TickOperation::tick)
        throw std::invalid_argument{"invalid frame tick operation"};

    const auto field_count = read_integer<Context, std::uint32_t>(reader);
    for (auto count = std::uint32_t{}; count != field_count; ++count) {
        const auto index = read_integer<Context, std::uint32_t>(reader);
        if (index >= schema.field_count())
            throw std::invalid_argument{"frame tick update names an unknown column"};
        change.cells[index] = read_encoded_cell(reader, *layout.fields[index].cell_type, change.owners);
    }
    return change;
}

template <cell_type T> std::optional<cell_value_t<T>> read_cell(util::buffer_reader &reader) {
    if (reader.read_raw<std::uint8_t>() == 0)
        return std::nullopt;
    if constexpr (std::same_as<T, string>) {
        const auto value = scalar_cast<string>(reader.peek<ScalarValue<>>().view()).value();
        reader.consume<ScalarValue<>>();
        return value;
    } else {
        return reader.read_raw<cell_value_t<T>>();
    }
}

inline Cell read_frame_cell(util::buffer_reader &reader, const ScalarType &type) {
    if (std::addressof(type) == std::addressof(cpp_scalar_type<bool>()))
        return read_cell<bool>(reader);
    if (std::addressof(type) == std::addressof(cpp_scalar_type<i64>()))
        return read_cell<i64>(reader);
    if (std::addressof(type) == std::addressof(cpp_scalar_type<double>()))
        return read_cell<double>(reader);
    if (std::addressof(type) == std::addressof(cpp_scalar_type<date_t>()))
        return read_cell<date_t>(reader);
    if (std::addressof(type) == std::addressof(cpp_scalar_type<date_time_t>()))
        return read_cell<date_time_t>(reader);
    if (std::addressof(type) == std::addressof(cpp_scalar_type<string>()))
        return read_cell<string>(reader);
    if (std::addressof(type) == std::addressof(cpp_scalar_type<symbol>()))
        return read_cell<symbol>(reader);
    throw std::invalid_argument{"frame tick payload has an unsupported cell type"};
}

inline void discard_cell(util::buffer_reader &reader, const ScalarType &type) {
    if (reader.read_raw<std::uint8_t>() == 0)
        return;
    if (std::addressof(type) == std::addressof(cpp_scalar_type<bool>())) {
        static_cast<void>(reader.read_raw<bool>());
        return;
    }
    if (std::addressof(type) == std::addressof(cpp_scalar_type<i64>())) {
        static_cast<void>(reader.read_raw<i64>());
        return;
    }
    if (std::addressof(type) == std::addressof(cpp_scalar_type<double>())) {
        static_cast<void>(reader.read_raw<double>());
        return;
    }
    if (std::addressof(type) == std::addressof(cpp_scalar_type<date_t>())) {
        static_cast<void>(reader.read_raw<date_t>());
        return;
    }
    if (std::addressof(type) == std::addressof(cpp_scalar_type<date_time_t>())) {
        static_cast<void>(reader.read_raw<date_time_t>());
        return;
    }
    if (std::addressof(type) == std::addressof(cpp_scalar_type<string>())) {
        reader.skip<ScalarValue<>>();
        return;
    }
    if (std::addressof(type) == std::addressof(cpp_scalar_type<symbol>())) {
        static_cast<void>(reader.read_raw<symbol>());
        return;
    }
    throw std::invalid_argument{"frame tick payload has an unsupported cell type"};
}

template <cell_type T>
void project_cell(const std::optional<cell_value_t<T>> &cell, ScalarBufferProjectionContext &projection) {
    projection.write_bytes(sizeof(std::uint8_t));
    if (!cell)
        return;
    if constexpr (std::same_as<T, string>)
        projection.template emplace<ScalarValue<>>();
    else
        projection.write_bytes(sizeof(cell_value_t<T>));
}

template <cell_type T>
void write_cell(const std::optional<cell_value_t<T>> &cell, ScalarBufferWriteContext &writer, allocator &memory) {
    const auto present = static_cast<std::uint8_t>(cell.has_value());
    writer.write_bytes(std::as_bytes(std::span{&present, std::size_t{1}}));
    if (!cell)
        return;
    if constexpr (std::same_as<T, string>) {
        writer.emplace<ScalarValue<>>(ScalarValue<string>{*cell, memory});
    } else {
        writer.write_bytes(std::as_bytes(std::span{std::addressof(*cell), std::size_t{1}}));
    }
}

inline std::vector<RowIdRemapping> read_row_id_remappings(util::buffer_reader &reader) {
    const auto count = reader.read_raw<std::uint32_t>();
    auto result = std::vector<RowIdRemapping>{};
    result.reserve(count);
    for (auto index = std::uint32_t{}; index != count; ++index) {
        const auto old_id = reader.read_raw<row_id_t>();
        const auto new_id = reader.read_raw<row_id_t>();
        result.push_back({old_id, new_id});
    }
    return result;
}

inline void skip_row_id_remappings(util::buffer_reader &reader) {
    const auto count = reader.read_raw<std::uint32_t>();
    for (auto index = std::uint32_t{}; index != count; ++index) {
        static_cast<void>(reader.read_raw<row_id_t>());
        static_cast<void>(reader.read_raw<row_id_t>());
    }
}

// Remove obsolete rows before applying this simultaneous change of source IDs.
inline void remap_copied_rows(util::hash_dictionary<row_id_t, row_id_t> &rows,
                              std::span<const RowIdRemapping> mappings, allocator memory) {
    auto destinations = std::vector<row_id_t>{};
    destinations.reserve(mappings.size());
    for (const auto [old_id, new_id] : mappings) {
        destinations.push_back(rows.at(old_id));
        rows.erase(old_id, memory.memory_resource());
    }
    for (auto index = std::size_t{}; index != mappings.size(); ++index)
        rows.try_emplace(mappings[index].new_id, memory.memory_resource(), destinations[index]);
}

inline const hg::Schema &read_schema(util::buffer_reader &reader) {
    return *reader.read_raw<const hg::Schema *>();
}

inline std::vector<std::uint32_t> read_changed_columns(util::buffer_reader &reader) {
    const auto count = reader.read_raw<std::uint32_t>();
    auto columns = std::vector<std::uint32_t>{};
    columns.reserve(count);
    for (auto position = std::uint32_t{}; position != count; ++position) {
        columns.push_back(reader.read_raw<std::uint32_t>());
    }
    return columns;
}

inline void skip_changed_columns(util::buffer_reader &reader) {
    const auto count = reader.read_raw<std::uint32_t>();
    for (auto position = std::uint32_t{}; position != count; ++position)
        static_cast<void>(reader.read_raw<std::uint32_t>());
}

inline Cell cell_from_key(const KeyValue &key, const ScalarType &type) {
    if (std::holds_alternative<std::monostate>(key)) {
        if (std::addressof(type) == std::addressof(cpp_scalar_type<i64>()))
            return std::optional<i64>{};
        if (std::addressof(type) == std::addressof(cpp_scalar_type<date_t>()))
            return std::optional<date_t>{};
        if (std::addressof(type) == std::addressof(cpp_scalar_type<date_time_t>()))
            return std::optional<date_time_t>{};
        if (std::addressof(type) == std::addressof(cpp_scalar_type<string>()))
            return std::optional<std::string_view>{};
        if (std::addressof(type) == std::addressof(cpp_scalar_type<symbol>()))
            return std::optional<symbol>{};
    }
    return std::visit(
        [](const auto &value) -> Cell {
            using Value = std::remove_cvref_t<decltype(value)>;
            if constexpr (std::same_as<Value, std::monostate>)
                return std::monostate{};
            else if constexpr (std::same_as<Value, i64>)
                return std::optional<i64>{value};
            else if constexpr (std::same_as<Value, date_t>)
                return std::optional<date_t>{value};
            else if constexpr (std::same_as<Value, date_time_t>)
                return std::optional<date_time_t>{value};
            else if constexpr (std::same_as<Value, symbol>)
                return std::optional<symbol>{value};
            else
                return std::optional<std::string_view>{value.view().value()};
        },
        key);
}

inline void read_key(util::buffer_reader &reader, const NativeFrameLayout &layout, std::vector<KeyValue> &key) {
    key.reserve(layout.key_fields.size());
    for (const auto index : layout.key_fields) {
        const auto &type = *layout.fields[index].cell_type;
        if (std::addressof(type) == std::addressof(cpp_scalar_type<string>())) {
            if (reader.read_raw<std::uint8_t>() == 0) {
                key.emplace_back(std::monostate{});
                continue;
            }
            const auto value = scalar_cast<string>(reader.peek<ScalarValue<>>().view());
            key.emplace_back(ScalarValue<string>{value});
            reader.consume<ScalarValue<>>();
            continue;
        }
        if (std::addressof(type) == std::addressof(cpp_scalar_type<i64>())) {
            const auto value = read_cell<i64>(reader);
            key.emplace_back(value ? KeyValue{*value} : KeyValue{std::monostate{}});
            continue;
        }
        if (std::addressof(type) == std::addressof(cpp_scalar_type<date_t>())) {
            const auto value = read_cell<date_t>(reader);
            key.emplace_back(value ? KeyValue{*value} : KeyValue{std::monostate{}});
            continue;
        }
        if (std::addressof(type) == std::addressof(cpp_scalar_type<date_time_t>())) {
            const auto value = read_cell<date_time_t>(reader);
            key.emplace_back(value ? KeyValue{*value} : KeyValue{std::monostate{}});
            continue;
        }
        if (std::addressof(type) == std::addressof(cpp_scalar_type<symbol>())) {
            const auto value = read_cell<symbol>(reader);
            key.emplace_back(value ? KeyValue{*value} : KeyValue{std::monostate{}});
            continue;
        }
        throw std::invalid_argument{"frame key has an unsupported cell type"};
    }
}

inline FrameChange read_change(util::buffer_reader &reader, const hg::Schema &schema,
                               const NativeFrameLayout &layout, hg::details::TickHeader header) {
    auto change = FrameChange{header.operation, reader.read_raw<row_id_t>(), {},
                              std::vector<Cell>(schema.field_count())};
    if (header.operation != hg::details::TickOperation::remove)
        read_key(reader, layout, change.key);

    if (header.operation == hg::details::TickOperation::add) {
        for (auto key_position = std::size_t{}; key_position != layout.key_fields.size(); ++key_position) {
            const auto index = layout.key_fields[key_position];
            change.cells[index] = cell_from_key(change.key[key_position], *layout.fields[index].cell_type);
        }
        for (auto index = std::size_t{}; index != schema.field_count(); ++index) {
            if (std::ranges::find(layout.key_fields, index) == layout.key_fields.end())
                change.cells[index] = read_frame_cell(reader, *layout.fields[index].cell_type);
        }
        return change;
    }

    if (header.operation != hg::details::TickOperation::tick)
        return change;

    const auto field_count = reader.read_raw<std::uint32_t>();
    for (auto count = std::uint32_t{}; count != field_count; ++count) {
        const auto index = reader.read_raw<std::uint32_t>();
        change.cells[index] = read_frame_cell(reader, *layout.fields[index].cell_type);
    }
    return change;
}

} // namespace hg::frame::details::tick_codec
