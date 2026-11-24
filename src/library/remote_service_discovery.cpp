#include <hg/remote_service_discovery.hpp>

#include <hg/library/operators.hpp>

namespace hg {

const service<auto(TS<symbol>) -> TS<string>> discover_service{"discover_service", {"identity"}};

WiringTemplate remote_service_discovery_impl(wp<TSD<symbol, TS<string>>> addresses) {
    using namespace hg::literals;
    using namespace hg::operators;

    return graph([addresses](wp<TSD<service_client_id_t, TS<symbol>>, "identity"_n> identities) {
        return map(getitem, pass_through(addresses), identities);
    });
}

} // namespace hg
