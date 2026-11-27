#include <hg/browser/adaptor_definition.hpp>
#include <hg/browser/remote_transport.hpp>
#include <hg/browser/wasm.hpp>
#include <hg/graph/compiled_graph.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/remote_service.hpp>
#include <hg/remote_transports.hpp>
#include <hg/scalar/builtins.hpp>
#include <hg/service.hpp>
#include <hg/service_catalogue.hpp>

#include <chrono>
#include <memory>
#include <vector>

namespace {

using namespace hg;
using namespace hg::literals;

const auto echo = service<auto(TS<i64>) -> TS<i64>>{"browser_remote_echo", {"value"}};
const auto echo_bytes = service<auto(TS<bytes>) -> TS<bytes>>{"browser_remote_bytes", {"value"}};

struct RemoteGraphDefinition {
    std::shared_ptr<const CompiledGraph> graph;
    std::vector<std::shared_ptr<const browser::AdaptorDescription>> adaptors;
};

const RemoteGraphDefinition &remote_graph_definition() {
    static const auto definition = [] {
        auto transports = RemoteTransports{};
        auto options = browser::BrowserRemoteTransportOptions{};
        options.reconnect.initial_delay = std::chrono::milliseconds{2};
        options.reconnect.max_delay = std::chrono::milliseconds{20};
        browser::register_remote_transport(transports, options);

        auto catalogue = ServiceCatalogue{};
        transports.register_services(catalogue);

        auto wiring = GraphWiring{};
        auto input = browser::AdaptorDefinition{util::symbol{"in"}, util::symbol{"browser_remote.test"}};
        auto output = browser::AdaptorDefinition{util::symbol{"out"}, util::symbol{"browser_remote.test"}};
        {
            auto context = WiringContext{wiring};
            const auto address = input.queue(util::symbol{"address"}, TS<string>::type());
            remote_service(catalogue, echo, address, "public_echo", transports, resend_requests);
            remote_service(catalogue, echo_bytes, address, "public_bytes", transports);
            const auto request = input.queue(util::symbol{"request"}, TS<i64>::type());
            const auto first_reply = echo("value"_n = request);
            output.sink(util::symbol{"first_reply"}, first_reply);
            output.sink(util::symbol{"reply"}, echo("value"_n = first_reply));
            const auto payload = input.queue(util::symbol{"payload"}, TS<bytes>::type());
            output.sink(util::symbol{"payload"}, echo_bytes("value"_n = echo_bytes("value"_n = payload)));
        }
        wiring.finalize(catalogue);

        auto graph = std::make_shared<CompiledGraph>(wiring);
        auto adaptors = std::vector<std::shared_ptr<const browser::AdaptorDescription>>{
            input.freeze(wiring, 0), output.freeze(wiring, 100)};
        return RemoteGraphDefinition{std::move(graph), std::move(adaptors)};
    }();
    return definition;
}

std::unique_ptr<browser::GraphHost> make_remote_graph(browser::BrowserLimits limits) {
    const auto &definition = remote_graph_definition();
    return std::make_unique<browser::GraphHost>(definition.graph, definition.adaptors, limits);
}

const auto registered = [] {
    browser::register_graph_factory("remote_integration", &make_remote_graph);
    return true;
}();

} // namespace

int main() { return registered ? 0 : 1; }
