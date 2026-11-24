#pragma once

#include <hg/time_series/time_series_runtime_type.hpp>
#include <hg/util/runtime_bunch.hpp>

#include <algorithm>
#include <cstddef>

namespace hg::details {

inline std::size_t contained_time_series_value_offset(const TimeSeriesRuntimeType &runtime_type) noexcept {
    const auto alignment = runtime_type.value_alignment();
    const auto remainder = sizeof(TimeSeriesState) % alignment;
    return remainder == 0 ? sizeof(TimeSeriesState) : sizeof(TimeSeriesState) + alignment - remainder;
}

inline util::runtime_item_layout contained_time_series_layout(const TimeSeriesRuntimeType &runtime_type) noexcept {
    const auto alignment = std::max(alignof(TimeSeriesState), runtime_type.value_alignment());
    const auto value_offset = contained_time_series_value_offset(runtime_type);
    const auto size = value_offset + runtime_type.value_size();
    const auto remainder = size % alignment;
    return {remainder == 0 ? size : size + alignment - remainder, alignment};
}

} // namespace hg::details
