#pragma once

#include <hg/time_series/literal_operations.hpp>
#include <hg/time_series/queue_operations.hpp>
#include <hg/time_series/tick_operations.hpp>

namespace hg::frame::details {

TimeSeriesLiteralOperations column_series_literal_operations();
TimeSeriesTickOperations column_series_tick_replay_operations();
TimeSeriesQueueOperations column_series_queue_operations();

} // namespace hg::frame::details
