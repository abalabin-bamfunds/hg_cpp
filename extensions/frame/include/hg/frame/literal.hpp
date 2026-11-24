#pragma once

#include <hg/frame/export.hpp>
#include <hg/literal/sentinel.hpp>
#include <hg/scalar/literal.hpp>
#include <hg/scalar/literal_operations.hpp>
#include <hg/time_series/literal_operations.hpp>
#include <hg/time_series/output_state.hpp>
#include <hg/time_series/time_series_runtime_type.hpp>

namespace hg::frame {

extern HG_FRAME_EXPORT const literal::Sentinel NULL_VALUE;
// Separates row changes from column-group membership changes, including changes on an empty frame.
extern HG_FRAME_EXPORT const literal::Sentinel GROUPED;

namespace details {
HG_FRAME_EXPORT void apply_series_literal(const literal::TimeSeriesLiteral &literal, OutputState &output);
} // namespace details

} // namespace hg::frame
