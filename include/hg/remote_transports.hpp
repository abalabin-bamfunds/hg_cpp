#pragma once

#include <hg/graph/service.hpp>
#include <hg/graph/wiring_template.hpp>
#include <hg/library/export.hpp>
#include <hg/library/operators.hpp>
#include <hg/service.hpp>
#include <hg/service_catalogue.hpp>
#include <hg/time_series/tsb/tsb.hpp>

#include <memory>
#include <vector>

namespace hg {

template <template <typename, auto...> typename Field> struct ConnectionSession {
    Field<TS<string>> address;
    Field<TS<i64>> id;
};

template <template <typename, auto...> typename Field> struct RemoteTransportOutput {
    Field<TSD<string, TS<bool>>> connected;
    Field<TSD<string, TSD<service_client_id_t, TSB<operators::ReceivedMessage>>>> replies;
};

namespace details {
struct RemoteTransportRegistry;
}

class HG_LIBRARY_EXPORT RemoteTransports {
  public:
    using Connection = service<auto(TS<string>) -> TSB<ConnectionSession>>;
    using ProtocolClient = service<auto(TSB<operators::SerialisedMessage>, TS<string>,
                                        TSB<operators::SerialisedMessage>) -> TSB<operators::ReceivedMessage>>;

    RemoteTransports();

    const Connection connection;
    const ProtocolClient protocol_client;

    // Registers one transport graph and its graph-valued encoder and decoder for a URI scheme.
    void register_transport(util::symbol scheme, WiringTemplate connection_graph, WiringTemplate encoder,
                            WiringTemplate decoder);

    std::vector<util::symbol> schemes() const;
    [[nodiscard]] WiringTemplate encoder_for(util::symbol scheme) const;
    [[nodiscard]] WiringTemplate decoder_for(util::symbol scheme) const;

    // Registers the shared address and protocol services with the graph's service catalogue.
    void register_services(ServiceCatalogue &catalogue) const;

  private:
    std::shared_ptr<details::RemoteTransportRegistry> registry_;
};

} // namespace hg
