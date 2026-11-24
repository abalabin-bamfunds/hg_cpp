#pragma once

#include <hg/graph/wiring_template.hpp>
#include <hg/library/export.hpp>
#include <hg/service.hpp>
#include <hg/time_series/tsd/tsd_type.hpp>

namespace hg {

extern HG_LIBRARY_EXPORT const service<auto(TS<symbol>) -> TS<string>> discover_service;

// Selects each requested identity from addresses and follows the selected time series.
[[nodiscard]] HG_LIBRARY_EXPORT WiringTemplate
remote_service_discovery_impl(wp<TSD<symbol, TS<string>>> addresses);

} // namespace hg
