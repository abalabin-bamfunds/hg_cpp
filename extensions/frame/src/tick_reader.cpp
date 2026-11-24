#include <hg/frame/tick_reader.hpp>

#include <hg/frame/tsc.hpp>
#include <hg/time_series/native_tick_encoding.hpp>
#include <hg/time_series/tick_record.hpp>
#include <hg/type/schema.hpp>

#include "tick_codec.hpp"

#include <stdexcept>
#include <vector>

namespace hg::frame {
namespace {

using details::tick_codec::Cell;

FrameTickOperation frame_tick_operation(hg::details::TickOperation operation) {
    switch (operation) {
    case hg::details::TickOperation::add: return FrameTickOperation::add;
    case hg::details::TickOperation::tick: return FrameTickOperation::tick;
    case hg::details::TickOperation::remove: return FrameTickOperation::remove;
    default: throw std::invalid_argument{"invalid frame tick operation"};
    }
}

void read_column_tick(NativeTickReadContext &reader, const ColumnSeriesType &type, FrameTickVisitor &visitor) {
    static_cast<void>(reader.read_integer<std::uintptr_t>());
    auto remappings = details::tick_codec::read_row_id_remappings(reader.reader());
    visitor.remappings(remappings);
    auto owners = std::vector<ScalarValue<>>{};
    for (;;) {
        const auto header = hg::details::TickHeader::read(reader.reader());
        if (header.operation == hg::details::TickOperation::end) return;
        const auto id = reader.read_integer<row_id_t>();
        if (header.operation == hg::details::TickOperation::remove) {
            visitor.row(FrameTickOperation::remove, id, {});
            continue;
        }
        if (header.operation != hg::details::TickOperation::add &&
            header.operation != hg::details::TickOperation::tick)
            throw std::invalid_argument{"invalid TSC tick operation"};
        const auto cell = visit_cell_type(type.cell_type(), [&]<typename CellType>(std::type_identity<CellType>) {
            return Cell{details::tick_codec::read_encoded_cell<NativeTickReadContext, CellType>(reader, owners)};
        });
        visitor.row(frame_tick_operation(header.operation), id, std::span{&cell, std::size_t{1}});
        owners.clear();
    }
}

void read_frame_tick(NativeTickReadContext &reader, const FrameSeriesType &type, FrameTickVisitor &visitor) {
    const auto &expected_schema = static_cast<const Schema &>(type.schema_type());
    const auto &layout = details::native_frame_layout(expected_schema);
    layout.require_flat("native tick reading");
    const auto &schema = details::tick_codec::read_schema(reader.reader());
    if (std::addressof(schema) != std::addressof(expected_schema))
        throw std::invalid_argument{"frame tick schema does not match its time-series type"};
    static_cast<void>(reader.read_integer<std::uintptr_t>());
    auto remappings = details::tick_codec::read_row_id_remappings(reader.reader());
    visitor.remappings(remappings);
    auto changed_columns = details::tick_codec::read_changed_columns(reader.reader());
    visitor.changed_columns(changed_columns);
    for (;;) {
        const auto header = hg::details::TickHeader::read(reader.reader());
        if (header.operation == hg::details::TickOperation::end) return;
        auto change = details::tick_codec::read_encoded_change<NativeTickReadContext>(reader, schema, layout, header);
        visitor.row(frame_tick_operation(change.operation), change.id, change.cells);
    }
}

} // namespace

void read_native_tick(util::buffer_reader &reader, const ColumnSeriesType &type, FrameTickVisitor &visitor) {
    auto context = NativeTickReadContext{reader, false};
    read_column_tick(context, type, visitor);
}

void read_native_tick(util::buffer_reader &reader, const FrameSeriesType &type, FrameTickVisitor &visitor) {
    auto context = NativeTickReadContext{reader, false};
    read_frame_tick(context, type, visitor);
}

} // namespace hg::frame
