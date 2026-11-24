#pragma once

#include <hg/browser/export.hpp>
#include <hg/browser/graph_host.hpp>

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace hg::browser {

using GraphHostFactory = std::function<std::unique_ptr<GraphHost>(BrowserLimits)>;

HG_BROWSER_EXPORT void register_graph_factory(std::string name, GraphHostFactory factory);
HG_BROWSER_EXPORT std::unique_ptr<GraphHost> make_graph_host(std::string_view name, BrowserLimits limits = {});
HG_BROWSER_EXPORT std::vector<std::string> graph_factory_names();

} // namespace hg::browser
