#pragma once

#include <hg/frame/export.hpp>
#include <hg/frame/frame.hpp>
#include <hg/util/buffer.hpp>

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <variant>

namespace hg::frame {

enum class FrameTickOperation : std::uint8_t { add, tick, remove };

// monostate means the field was not changed. An empty optional means it changed to null.
using FrameTickCell = std::variant<std::monostate, std::optional<bool>, std::optional<i64>, std::optional<double>,
                                   std::optional<date_t>, std::optional<date_time_t>,
                                   std::optional<std::string_view>, std::optional<symbol>>;

class HG_FRAME_EXPORT FrameTickVisitor {
  public:
    virtual ~FrameTickVisitor() = default;
    virtual void remappings(std::span<const RowIdRemapping>) {}
    virtual void changed_columns(std::span<const std::uint32_t>) {}
    virtual void row(FrameTickOperation, row_id_t, std::span<const FrameTickCell>) = 0;
};

// Reads one native TSC or flat TSF payload after its root tick header was consumed. Cell string views borrow from the
// tick buffer and remain valid while its owner lives. `visitor` must finish using each row's cells before `row()`
// returns.
HG_FRAME_EXPORT void read_native_tick(util::buffer_reader &reader, const ColumnSeriesType &type,
                                      FrameTickVisitor &visitor);
HG_FRAME_EXPORT void read_native_tick(util::buffer_reader &reader, const FrameSeriesType &type,
                                      FrameTickVisitor &visitor);

} // namespace hg::frame
