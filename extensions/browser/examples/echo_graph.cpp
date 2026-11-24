#include <hg/browser/adaptor_definition.hpp>
#include <hg/browser/wasm.hpp>

#include <hg/graph/compiled_graph.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/scalar/builtins.hpp>
#include <hg/time_series/time_series_type.hpp>

#include <memory>
#include <vector>

namespace {

std::unique_ptr<hg::browser::GraphHost> make_echo_graph(hg::browser::BrowserLimits limits) {
    auto wiring = hg::GraphWiring{};
    auto inputs = hg::browser::AdaptorDefinition{hg::util::symbol{"inputs"}, hg::util::symbol{"demo.inputs"}};
    auto outputs = hg::browser::AdaptorDefinition{hg::util::symbol{"outputs"}, hg::util::symbol{"demo.outputs"}};
    {
        auto context = hg::WiringContext{wiring};
        const auto number = inputs.queue(hg::util::symbol{"number"}, hg::TS<hg::i64>::type());
        const auto bytes = inputs.queue(hg::util::symbol{"bytes"}, hg::TS<hg::bytes>::type());
        outputs.sink(hg::util::symbol{"number"}, number);
        outputs.sink(hg::util::symbol{"bytes"}, bytes);
    }
    wiring.finalize();

    auto graph = std::make_shared<hg::CompiledGraph>(wiring);
    auto descriptions = std::vector<std::shared_ptr<const hg::browser::AdaptorDescription>>{};
    descriptions.push_back(inputs.freeze(wiring, 0));
    descriptions.push_back(outputs.freeze(wiring, 2));
    return std::make_unique<hg::browser::GraphHost>(std::move(graph), std::move(descriptions), limits);
}

const auto registered = [] {
    hg::browser::register_graph_factory("echo", &make_echo_graph);
    return true;
}();

} // namespace

int main() { return registered ? 0 : 1; }
