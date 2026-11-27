#pragma once

#include <hg/browser/export.hpp>
#include <hg/graph/service.hpp>
#include <hg/graph/wiring_argument.hpp>
#include <hg/graph/wiring_template.hpp>
#include <hg/service_catalogue.hpp>

#include <optional>
#include <span>
#include <string>
#include <utility>

namespace hg::browser {

// Builds a service implementation whose request and result ports are owned by the browser boundary.
HG_BROWSER_EXPORT WiringTemplate implementation(const ServiceDefinition &service);

// Wires one ordinary service client. Time-series arguments use browser queues and service results use browser sinks.
HG_BROWSER_EXPORT std::optional<WiringPoint> client(const ServiceDefinition &service,
                                                    std::span<const WiringArgument> scalar_arguments);

template <typename... Arguments>
    requires (details::graph_code_argument<Arguments> && ...)
std::optional<WiringPoint> client(const ServiceDefinition &service, Arguments &&...arguments) {
    const auto values = details::make_wiring_arguments(std::forward<Arguments>(arguments)...);
    return client(service, std::span<const WiringArgument>{values});
}

// Compiles an application once and registers factories that create independent hosts for the compiled graph.
HG_BROWSER_EXPORT void register_graph(std::string name, const WiringTemplate &application,
                                      const ServiceCatalogue &catalogue);

} // namespace hg::browser
