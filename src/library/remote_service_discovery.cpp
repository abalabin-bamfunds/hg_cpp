#include <hg/remote_service_discovery.hpp>

#include <hg/library/operators.hpp>

namespace hg {

const service<auto(TS<symbol>) -> TS<string>> discover_service{"discover_service", {"identity"}};
const service<auto(TSD<symbol, TS<string>>) -> TS<bool>> register_services{"register_services", {"addresses"}};

WiringTemplate remote_service_discovery_impl(wp<TSD<symbol, TS<string>>> addresses) {
    using namespace hg::literals;
    using namespace hg::operators;

    return graph([addresses](wp<TSD<service_client_id_t, TS<symbol>>, "identity"_n> identities) {
        return map(getitem, pass_through(addresses), identities);
    });
}

WiringTemplate remote_service_directory_impl() {
    using namespace hg::literals;
    using namespace hg::operators;

    return graph([] {
        const auto registration_requests = register_services.implementation_requests();
        const auto registrations = getattr(registration_requests, util::symbol{"addresses"});
        const auto publishers_by_identity =
            flip_keys(registrations).as<TSD<symbol, TSD<service_client_id_t, REF<TS<string>>>>>();
        const auto selected_addresses =
            map([](wp<TSD<service_client_id_t, TS<string>>> publishers) {
                    return race(values(publishers)).as<TS<string>>();
                },
                publishers_by_identity, "__valid_items__"_n = true)
                .as<TSD<symbol, TS<string>>>();

        const auto discovery_requests = discover_service.implementation_requests();
        const auto identities = getattr(discovery_requests, util::symbol{"identity"});
        const auto replies = map(getitem, pass_through(selected_addresses), identities);
        discover_service.implementation_replies(replies);

        const auto registration_ids = keys_(registrations).as<TSS<service_client_id_t>>();
        const auto acknowledgements = map([] { return const_(true); }, "__keys__"_n = registration_ids);
        register_services.implementation_replies(acknowledgements);
    });
}

} // namespace hg
