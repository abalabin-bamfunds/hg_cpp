#include <hg/browser/wasm.hpp>

#include <mutex>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace hg::browser {

namespace {

struct GraphFactories {
    std::mutex mutex;
    std::unordered_map<std::string, GraphHostFactory> factories;
};

GraphFactories &graph_factories() {
    static GraphFactories factories;
    return factories;
}

} // namespace

void register_graph_factory(std::string name, GraphHostFactory factory) {
    if (name.empty() || !factory) {
        throw std::invalid_argument{"browser graph factory requires a name and factory"};
    }
    auto &registry = graph_factories();
    const auto guard = std::lock_guard{registry.mutex};
    if (!registry.factories.emplace(std::move(name), std::move(factory)).second) {
        throw std::invalid_argument{"browser graph factory name is duplicated"};
    }
}

std::unique_ptr<GraphHost> make_graph_host(std::string_view name, BrowserLimits limits) {
    auto &registry = graph_factories();
    const auto factory = [&] {
        const auto guard = std::lock_guard{registry.mutex};
        const auto found = registry.factories.find(std::string{name});
        if (found == registry.factories.end()) {
            throw std::out_of_range{"browser graph factory name was not registered"};
        }
        return found->second;
    }();
    auto result = factory(limits);
    if (result == nullptr) {
        throw std::logic_error{"browser graph factory returned a null host"};
    }
    return result;
}

std::vector<std::string> graph_factory_names() {
    auto &registry = graph_factories();
    const auto guard = std::lock_guard{registry.mutex};
    auto result = std::vector<std::string>{};
    result.reserve(registry.factories.size());
    for (const auto &entry : registry.factories) {
        result.push_back(entry.first);
    }
    return result;
}

} // namespace hg::browser
