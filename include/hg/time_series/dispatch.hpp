#pragma once

#include <hg/time_series/time_series_runtime_type.hpp>
#include <hg/type/dispatch.hpp>
#include <hg/type/time_series_type.hpp>

namespace hg {

template <typename Operations>
class TimeSeriesDispatch : public TypeDispatch<TimeSeriesType, TimeSeriesRuntimeType, Operations> {
  public:
    using TypeDispatch<TimeSeriesType, TimeSeriesRuntimeType, Operations>::TypeDispatch;

    // Defined only for operation registries whose owning library exports a shared anchor.
    static TimeSeriesDispatch &instance() noexcept;
};

} // namespace hg
