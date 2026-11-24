#pragma once

#include <hg/time_series/ref/ref_input_sample.hpp>
#include <hg/time_series/tsw/tsw_runtime_type.hpp>

namespace hg::details {

ReferenceSample *create_sampled_time_series_window(const TimeSeriesType &type, ResolvedTimeSeries previous,
                                                    ResolvedTimeSeries current, EvaluationTime evaluation_time,
                                                    allocator &memory);

} // namespace hg::details
