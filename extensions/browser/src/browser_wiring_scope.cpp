#include "browser_wiring_scope.hpp"

#include <hg/browser/wasm.hpp>
#include <hg/graph/compiled_graph.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/graph/wiring_template.hpp>

#include <stdexcept>
#include <utility>

namespace hg::browser::internal {

namespace {
thread_local BrowserWiringScope *active_scope{};
}

BrowserWiringScope::BrowserWiringScope(GraphWiring &wiring) : wiring_{&wiring} {
    if (active_scope != nullptr) {
        throw std::logic_error{"browser graph compilation scopes cannot be nested"};
    }
    active_scope = this;
}

BrowserWiringScope::~BrowserWiringScope() { active_scope = nullptr; }

BrowserWiringScope &BrowserWiringScope::current() {
    if (active_scope == nullptr) {
        throw std::logic_error{"browser service adaptors require browser graph compilation"};
    }
    return *active_scope;
}

AdaptorDefinition &BrowserWiringScope::make_adaptor(
    util::symbol contract, std::string role, std::vector<AdaptorScalarArgument> arguments) {
    auto &wiring = WiringContext::current().wiring();
    if (&wiring != wiring_ || !wiring.is_root()) {
        throw std::logic_error{"browser service adaptors must be declared in the root graph"};
    }
    auto key = util::symbol{std::string{"__hg_browser_service_"} + std::to_string(definitions_.size())};
    definitions_.push_back(std::make_unique<AdaptorDefinition>(key, contract, std::nullopt, std::move(role),
                                                               std::move(arguments)));
    return *definitions_.back();
}

std::vector<std::shared_ptr<const AdaptorDescription>> BrowserWiringScope::finish() {
    if (!wiring_->is_finalized()) {
        throw std::logic_error{"browser service adaptors can be collected only after graph finalization"};
    }
    auto next_port_id = std::uint32_t{};
    auto result = std::vector<std::shared_ptr<const AdaptorDescription>>{};
    result.reserve(definitions_.size());
    for (const auto &definition : definitions_) {
        auto description = definition->freeze(*wiring_, next_port_id);
        next_port_id += static_cast<std::uint32_t>(description->ports().size());
        result.push_back(std::move(description));
    }
    definitions_.clear();
    return result;
}

} // namespace hg::browser::internal

namespace hg::browser {

void register_graph(std::string name, const WiringTemplate &application, const ServiceCatalogue &catalogue) {
    if (name.empty()) {
        throw std::invalid_argument{"browser graph name must not be empty"};
    }
    auto wiring = GraphWiring{};
    auto scope = internal::BrowserWiringScope{wiring};
    {
        auto context = WiringContext{wiring};
        static_cast<void>(application.invoke(wiring, std::span<const WiringArgument>{}));
    }
    wiring.finalize(catalogue);
    auto adaptors = scope.finish();
    auto graph = std::make_shared<CompiledGraph>(wiring);
    register_graph_factory(std::move(name), [graph = std::move(graph), adaptors = std::move(adaptors)](
                                                 BrowserLimits limits) {
        return std::make_unique<GraphHost>(graph, adaptors, limits);
    });
}

} // namespace hg::browser
