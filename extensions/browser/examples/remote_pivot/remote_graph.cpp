#include "inventory_rows.hpp"

#include <hg/browser/services.hpp>
#include <hg/browser/wasm.hpp>
#include <hg/browser_frame/register.hpp>
#include <hg/browser/remote_transport.hpp>
#include <hg/frame/pivot.hpp>
#include <hg/graph.hpp>
#include <hg/library/operators.hpp>
#include <hg/remote_service.hpp>
#include <hg/remote_transports.hpp>
#include <hg/service.hpp>
#include <hg/service_catalogue.hpp>

#include <chrono>

int main() {
    using namespace hg;
    using namespace hg::literals;

    browser_frame::register_codecs();

    auto transports = RemoteTransports{};
    auto options = browser::BrowserRemoteTransportOptions{};
    options.reconnect.initial_delay = std::chrono::milliseconds{50};
    options.reconnect.max_delay = std::chrono::milliseconds{300};
    browser::register_remote_transport(transports, options);

    auto catalogue = ServiceCatalogue{};
    transports.register_services(catalogue);
    auto endpoint = reference_service<auto()->TS<string>>{"remote_pivot_endpoint"};
    catalogue.register_impl(endpoint, browser::implementation(endpoint));

    auto application = graph([&] {
        const auto address = endpoint().as<TS<string>>();
        remote_service(catalogue, remote_pivot::inventory_stream, address, "public_inventory_stream", transports,
                       resend_requests);

        const auto inventory = remote_pivot::inventory_stream("subscribe"_n = operators::const_(true));
        const auto pivot = frame::pivot(
            inventory.as<frame::TSF<remote_pivot::InventoryRows>>(),
            frame::PivotSpecification{
                .rows = frame::pivot_rows({"warehouse", "category"}, {0, 1, 2}, "depth"),
                .measures = frame::pivot_measures(
                    "units"_n = operators::sum_(frame::col("units")),
                    "reserved"_n = operators::sum_(frame::col("reserved")),
                    "bins"_n = operators::len_(frame::col("id")),
                    "max_revision"_n = operators::max_(frame::col("revision")))});
        auto pivot_service = ReferenceService{
            Signature{util::symbol{"remote_pivot_result"}, {}, pivot.type()}};
        catalogue.register_impl(pivot_service, graph([pivot] { return pivot; }));
        static_cast<void>(browser::client(pivot_service));
    });
    browser::register_graph("remote_pivot", application, catalogue);
    return 0;
}
