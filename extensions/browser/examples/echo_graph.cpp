#include <hg/browser/services.hpp>
#include <hg/browser/wasm.hpp>
#include <hg/graph.hpp>
#include <hg/service.hpp>
#include <hg/service_catalogue.hpp>

int main() {
    using namespace hg;

    auto number = service<auto(TS<i64>)->TS<i64>>{"demo_number", {"number"}};
    auto bytes = service<auto(TS<hg::bytes>)->TS<hg::bytes>>{"demo_bytes", {"bytes"}};
    auto catalogue = ServiceCatalogue{};
    catalogue.register_impl(number, browser::implementation(number));
    catalogue.register_impl(bytes, browser::implementation(bytes));

    auto application = graph([&] {
        static_cast<void>(browser::client(number));
        static_cast<void>(browser::client(bytes));
    });
    browser::register_graph("echo", application, catalogue);
    return 0;
}
