#pragma once

#include <hg/graph/service.hpp>
#include <hg/graph/type_mapping.hpp>
#include <hg/feedback.hpp>
#include <hg/library/export.hpp>
#include <hg/library/operators.hpp>
#include <hg/library/details/wiring_point_operators.hpp>
#include <hg/map.hpp>
#include <hg/nested.hpp>
#include <hg/protocol.hpp>
#include <hg/remote_service_discovery.hpp>
#include <hg/remote_transports.hpp>
#include <hg/service_catalogue.hpp>
#include <hg/switch_argument.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/tsd/tsd_type.hpp>
#include <hg/time_series/tsl/tsl.hpp>
#include <hg/time_series/time_series_variable.hpp>
#include <hg/util/to_vector_emplace.hpp>
#include <hg/with_signature.hpp>

#include <array>
#include <concepts>
#include <cstddef>
#include <memory>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace hg::details {

using namespace hg::literals;

template <template <typename, auto...> typename Field>
using REMOTE_SERVICE_NAMED = BundleSchemaVariableDeclaration<"REMOTE_SERVICE_NAMED", Field>;

struct RemoteServiceEntry {
    Service service;
    TypeMap type_map;
    ResolvedSignature signature;
    std::vector<ServiceImplementationRequestInput> request_inputs;
    const TimeSeriesType *service_output{};
    const TimeSeriesType *request_dictionary_type{};
    symbol binding;
    std::vector<ScalarValue<>> scalar_arguments;

    RemoteServiceEntry(const Service &service, TypeMap type_map, ResolvedSignature signature,
                       symbol binding)
        : service{service}, type_map{std::move(type_map)}, signature{std::move(signature)},
          binding{std::move(binding)} {}

    auto request_columns(wp<TSB<REMOTE_SERVICE_NAMED>, var_kwargs> requests) const {
        const auto fields = util::to_vector_emplace<WiringArgument>(
            request_inputs | std::views::transform([&](const auto &input) {
                return std::pair{*input.name, requests[input.name->text()]};
            }));
        return bundle(std::span<const WiringArgument>{fields});
    }

    [[nodiscard]] HG_LIBRARY_EXPORT WiringPoint
    wire_stub(WiringPoint selected_clients, WiringTemplate encoder = operators::serialise,
              WiringTemplate decoder = operators::deserialise) const;
};

[[nodiscard]] HG_LIBRARY_EXPORT std::shared_ptr<RemoteServiceEntry>
make_remote_service_entry(util::symbol name, const Service &service,
                          std::span<const WiringArgument> scalar_arguments);

struct RemoteServiceRegistry;

HG_LIBRARY_EXPORT void publish_remote_service(const std::shared_ptr<RemoteServiceRegistry> &registry,
                                               util::symbol name, const Service &service,
                                               std::span<const WiringArgument> scalar_arguments);

[[nodiscard]] HG_LIBRARY_EXPORT std::vector<std::shared_ptr<RemoteServiceEntry>>
freeze_remote_service_entries(const std::shared_ptr<RemoteServiceRegistry> &registry);

[[nodiscard]] HG_LIBRARY_EXPORT Signature remote_proxy_signature(const RemoteServiceEntry &entry);

[[nodiscard]] HG_LIBRARY_EXPORT ScalarValue<List<symbol>>
remote_service_bindings(std::span<const std::shared_ptr<RemoteServiceEntry>> entries);

} // namespace hg::details

namespace hg {

namespace details {

struct RetainRemoteReplies {};
struct ResendRemoteRequests {};

struct RemoteServiceOptions {
    bool retain_replies{};
    bool resend_requests{};
};

template <typename T>
inline constexpr bool remote_service_option =
    std::same_as<std::remove_cvref_t<T>, RetainRemoteReplies> ||
    std::same_as<std::remove_cvref_t<T>, ResendRemoteRequests>;

template <typename Argument> auto remote_service_filter_tuple(Argument &&argument) {
    if constexpr (remote_service_option<Argument>) {
        return std::tuple<>{};
    } else {
        return std::forward_as_tuple(std::forward<Argument>(argument));
    }
}

template <typename... Arguments> auto remote_service_filters(Arguments &&...arguments) {
    return std::tuple_cat(remote_service_filter_tuple(std::forward<Arguments>(arguments))...);
}

template <typename... Arguments> constexpr RemoteServiceOptions remote_service_options() {
    return {.retain_replies = (std::same_as<std::remove_cvref_t<Arguments>, RetainRemoteReplies> || ...),
            .resend_requests = (std::same_as<std::remove_cvref_t<Arguments>, ResendRemoteRequests> || ...)};
}

} // namespace details

inline constexpr auto retain_replies = details::RetainRemoteReplies{};
inline constexpr auto resend_requests = details::ResendRemoteRequests{};

template <typename... Arguments>
    requires(details::graph_code_argument<Arguments> && ...)
symbol remote_service_identity(std::string_view public_name, const Service &service,
                              Arguments &&...scalar_arguments) {
    auto values = std::array<WiringArgument, sizeof...(Arguments)>{
        WiringArgument{std::forward<Arguments>(scalar_arguments)}...};
    return details::make_remote_service_entry(util::symbol{public_name}, service, values)->binding;
}

class RemoteServices {
  public:
    HG_LIBRARY_EXPORT RemoteServices();

    // Returns the published service identities without freezing further publication.
    HG_LIBRARY_EXPORT ScalarValue<List<symbol>> bindings() const;

    template <typename... Arguments>
        requires(details::graph_code_argument<Arguments> && ...)
    void publish(std::string_view name, const Service &service, Arguments &&...arguments) {
        auto values = std::array<WiringArgument, sizeof...(Arguments)>{
            WiringArgument{std::forward<Arguments>(arguments)}...};
        details::publish_remote_service(registry_, util::symbol{name}, service, values);
    }

  private:
    std::shared_ptr<details::RemoteServiceRegistry> registry_;

    friend auto remote_service_handler(const RemoteServices &published);
    friend auto remote_service_handler(const RemoteServices &published, const RemoteTransports &transports,
                                       util::symbol scheme);
};

namespace details {

inline auto make_remote_proxy(std::shared_ptr<RemoteServiceEntry> entry, util::symbol endpoint,
                              RemoteServiceOptions options) {
    using namespace hg::operators;

    return graph("name"_n = "remote_service_proxy",
                 [entry = std::move(entry), endpoint, options](
                     wp<TSB<REMOTE_SERVICE_NAMED>, var_kwargs> requests) {
                     const auto request_dictionary = combine(entry->request_columns(requests))
                                                         .as<TSD<service_client_id_t,
                                                                 TSB<REMOTE_SERVICE_NAMED>>>();

                     const auto ready = protocol::connection_ready(endpoint);
                     const auto id_source = graph([] {
                         return collect[type<TSS<service_client_id_t>>](service_client_id())
                             .template as<TSS<service_client_id_t>>();
                     });
                     const auto protocol_client_ids = nested(id_source, ready).as<TSS<service_client_id_t>>();

                     if (options.resend_requests) {
                         const auto send = [entry, endpoint](auto id, auto values) {
                             const auto outgoing = serialise(values);
                             const auto initial = serialise(const_(entry->binding));
                             protocol::protocol_client.client_requests(
                                 id, outgoing, endpoint, "initial"_n = initial);
                         };
                         map(send, protocol_client_ids, pass_through(request_dictionary),
                             "__key_arg__"_n = 0);
                     } else {
                         const auto request_times =
                             map(last_modified_time, request_dictionary)
                                 .as<TSD<service_client_id_t, TS<date_time_t>>>();
                         const auto connection_count = count(if_true(ready));
                         const auto send = graph(
                             [entry, endpoint](
                                 wp<TS<service_client_id_t, TimeSeriesGuarantee::const_>, "key"_n> id,
                                 wp<TSD<service_client_id_t, TSB<REMOTE_SERVICE_NAMED>>> values,
                                 wp<TSD<service_client_id_t, TS<date_time_t>>> times,
                                 wp<TS<i64>> connection_count) {
                                 const auto started = last_modified_time(id).as<TS<date_time_t>>();
                                 const auto first_connection = (connection_count == i64{1}).as<TS<bool>>();
                                 const auto select_request = graph(
                                     [](wp<TSB<REMOTE_SERVICE_NAMED>> request, wp<TS<date_time_t>> request_time,
                                        wp<TS<date_time_t>> started, wp<TS<bool>> first_connection) {
                                         const auto active = until_true(first_connection || request_time >= started);
                                         const auto selected = if_(active, request).template as<TSB<if_result>>();
                                         return selected->true_value.template as<TSB<REMOTE_SERVICE_NAMED>>();
                                     });
                                 const auto active_requests =
                                     map(select_request, values, times, pass_through(started),
                                         pass_through(first_connection), "__valid_items__"_n = true)
                                         .template as<TSD<service_client_id_t, TSB<REMOTE_SERVICE_NAMED>>>();
                                 const auto outgoing = serialise(active_requests);
                                 const auto initial = serialise(const_(entry->binding));
                                 protocol::protocol_client.client_requests(
                                     id, outgoing, endpoint, "initial"_n = initial);
                             });
                         map(send, protocol_client_ids, pass_through(request_dictionary),
                             pass_through(request_times), pass_through(connection_count),
                             "__key_arg__"_n = 0);
                     }

                     const auto receive = graph<OUT>(
                         [entry, endpoint](wp<TS<service_client_id_t, TimeSeriesGuarantee::const_>, "key"_n> id) {
                             const auto incoming = protocol::protocol_client.client_replies(id, endpoint);
                             return deserialise[type<OUT> = *entry->service_output](incoming)
                                 .template as<OUT>();
                         });
                     if (!options.retain_replies) {
                         const auto decoded = map(receive, protocol_client_ids, "__key_arg__"_n = 0);
                         return getitem(decoded, min_(protocol_client_ids));
                     }

                     auto retained_ids = feedback<TSS<service_client_id_t>>();
                     wp<TSS<service_client_id_t>> retained = retained_ids;
                     const auto receive_ids = opt(protocol_client_ids) | opt(retained);
                     const auto decoded = map(receive, receive_ids, "__key_arg__"_n = 0,
                                              "__valid_items__"_n = true);
                     const auto replies_by_client = flip_keys(decoded);
                     const auto select_connection = graph(
                         [](wp<TSD<service_client_id_t, REF<OUT>>, valid_items> candidates) {
                             return max_(keys_(candidates));
                         });
                     const auto selected_connections = map(select_connection, replies_by_client,
                                                            "__valid_items__"_n = true);
                     const auto selected_replies =
                         map(getitem, replies_by_client, selected_connections, "__key_set_arg__"_n = 1,
                             "__valid_items__"_n = true);
                     const auto active_connections = getitem(selected_connections, keys_(request_dictionary));
                     retained_ids = keys_(flip(active_connections));
                     return selected_replies;
                 });
}

inline auto make_remote_proxy(std::shared_ptr<RemoteServiceEntry> entry, RemoteTransports transports,
                              RemoteServiceOptions options) {
    using namespace hg::operators;

    auto schemes = transports.schemes();
    auto encode_cases = std::vector<SwitchCaseArgument>{};
    auto decode_cases = std::vector<SwitchCaseArgument>{};
    encode_cases.reserve(schemes.size() + 1);
    decode_cases.reserve(schemes.size() + 1);

    for (const auto scheme : schemes) {
        auto key = WiringArgument{std::string{scheme.text()}};
        encode_cases.emplace_back(key, transports.encoder_for(scheme));
        auto decoder = transports.decoder_for(scheme);
        decoder.configure_type_map(make_type_map(type<OUT> = *entry->service_output));
        decode_cases.emplace_back(std::move(key), std::move(decoder));
    }

    encode_cases.emplace_back(DEFAULT, graph<TS_T>([](wp<TS_T>) {
        return nothing[type<TSB<SerialisedMessage>>]().as<TSB<SerialisedMessage>>();
    }));

    decode_cases.emplace_back(DEFAULT, graph<OUT>([output_type = entry->service_output](wp<TSB<ReceivedMessage>>) {
        return nothing[type<TS_T> = *output_type]().as<OUT>();
    })[type<OUT> = *entry->service_output]);

    return graph(
        "name"_n = "remote_service_proxy",
        [entry = std::move(entry), transports = std::move(transports), options,
         encode_cases = std::move(encode_cases), decode_cases = std::move(decode_cases)](
            wp<TS<string>> address, wp<TSB<REMOTE_SERVICE_NAMED>, var_kwargs> requests) {
            const auto request_dictionary = combine(entry->request_columns(requests))
                                                .as<TSD<service_client_id_t,
                                                        TSB<REMOTE_SERVICE_NAMED>>>();

            const auto connection_id = service_client_id();
            transports.connection.client_requests(connection_id, address);
            const auto session = transports.connection.client_replies(connection_id).as<TSB<ConnectionSession>>();
            const auto session_id = session->id;
            const auto session_address = session->address;
            const auto session_ids = convert[type<TSS<service_client_id_t>>](session_id)
                                         .as<TSS<service_client_id_t>>();
            const auto make_protocol_client_id = graph([] { return service_client_id(); });
            const auto protocol_ids_by_session =
                map(make_protocol_client_id, "__keys__"_n = session_ids)
                    .as<TSD<service_client_id_t, TS<service_client_id_t>>>();
            const auto session_ids_by_protocol = flip(protocol_ids_by_session);
            const auto protocol_ids = keys_(session_ids_by_protocol).as<TSS<service_client_id_t>>();
            const auto protocol_addresses =
                map(take, protocol_ids, pass_through(session_address))
                    .as<TSD<service_client_id_t, TS<string>>>();
            const auto request_times =
                map(last_modified_time, request_dictionary).as<TSD<service_client_id_t, TS<date_time_t>>>();
            const auto connection_count = count(sample(session_id, const_(true)));

            const auto scheme_of = graph([](wp<TS<string>> value) {
                return getitem(split[type<TS<List<string>>>](value, ":", i64{1}), i64{0});
            });

            const auto send = graph(
                [protocol_client = transports.protocol_client, options, entry, scheme_of, encode_cases](
                    wp<TS<service_client_id_t, TimeSeriesGuarantee::const_>, "key"_n> id,
                    wp<TSD<service_client_id_t, TSB<REMOTE_SERVICE_NAMED>>> values,
                    wp<TSD<service_client_id_t, TS<date_time_t>>> times,
                    wp<TS<i64>> connection_count, wp<TS<string>> address) {
                    const auto started = last_modified_time(id).as<TS<date_time_t>>();
                    auto active_requests = values;
                    if (!options.resend_requests) {
                        const auto first_connection = connection_count == i64{1};
                        const auto select_request = graph([](wp<TSB<REMOTE_SERVICE_NAMED>> request,
                                                             wp<TS<date_time_t>> request_time,
                                                             wp<TS<date_time_t>> started,
                                                             wp<TS<bool>> first_connection) {
                            const auto active = until_true(first_connection || request_time >= started);
                            const auto selected = if_(active, request).template as<TSB<if_result>>();
                            return selected->true_value.template as<TSB<REMOTE_SERVICE_NAMED>>();
                        });
                        active_requests =
                            map(select_request, values, times, pass_through(started), pass_through(first_connection),
                                "__valid_items__"_n = true)
                                .template as<TSD<service_client_id_t, TSB<REMOTE_SERVICE_NAMED>>>();
                    }

                    const auto scheme = scheme_of(address);
                    const auto outgoing_arguments = std::array{WiringArgument{active_requests}};
                    const auto outgoing = switch_(static_cast<WiringPoint>(scheme),
                                                 std::span<const SwitchCaseArgument>{encode_cases},
                                                 std::span<const WiringArgument>{outgoing_arguments});
                    const auto initial_value = const_(entry->binding);
                    const auto initial_arguments = std::array{WiringArgument{initial_value}};
                    const auto initial = switch_(static_cast<WiringPoint>(scheme),
                                                 std::span<const SwitchCaseArgument>{encode_cases},
                                                 std::span<const WiringArgument>{initial_arguments});
                    protocol_client.client_requests(id, outgoing, address, "initial"_n = initial);
                });
            map(send, protocol_ids, pass_through(request_dictionary), pass_through(request_times),
                pass_through(connection_count), protocol_addresses, "__key_arg__"_n = 0);

            const auto receive = graph<OUT>(
                [protocol_client = transports.protocol_client, scheme_of, decode_cases](
                    wp<TS<service_client_id_t, TimeSeriesGuarantee::const_>, "key"_n> id,
                    wp<TSD<service_client_id_t, TS<string>>> addresses) {
                    const auto address = take(getitem(addresses, id));
                    const auto incoming = protocol_client.client_replies(id);
                    const auto scheme = scheme_of(address);
                    const auto arguments = std::array{WiringArgument{incoming}};
                    return switch_(static_cast<WiringPoint>(scheme),
                                   std::span<const SwitchCaseArgument>{decode_cases},
                                   std::span<const WiringArgument>{arguments})
                        .template as<OUT>();
                });

            if (!options.retain_replies) {
                const auto decoded = map(receive, protocol_ids, pass_through(protocol_addresses),
                                         "__key_arg__"_n = 0);
                return getitem(decoded, min_(protocol_ids));
            }

            auto retained_ids = feedback<TSS<service_client_id_t>>();
            const auto receive_ids = opt(protocol_ids) | opt(static_cast<WiringPoint>(retained_ids));
            const auto decoded = map(receive, receive_ids, pass_through(protocol_addresses),
                                     "__key_arg__"_n = 0, "__valid_items__"_n = true);
            const auto replies_by_client = flip_keys(decoded);
            const auto select_connection = graph(
                [](wp<TSD<service_client_id_t, REF<OUT>>, valid_items> candidates) { return max_(keys_(candidates)); });
            const auto selected_connections = map(select_connection, replies_by_client, "__valid_items__"_n = true);
            const auto selected_replies = map(getitem, replies_by_client, selected_connections,
                                              "__key_set_arg__"_n = 1, "__valid_items__"_n = true);
            const auto active_connections = getitem(selected_connections, keys_(request_dictionary));
            retained_ids = keys_(flip(active_connections));
            return selected_replies;
        });
}

struct RemoteServiceHandlerState {
    ScalarValue<List<symbol>> bindings;
    std::vector<std::shared_ptr<RemoteServiceEntry>> entries;
};

inline auto make_remote_service_handler(const std::shared_ptr<RemoteServiceRegistry> &registry,
                                        WiringTemplate encoder = operators::serialise,
                                        WiringTemplate decoder = operators::deserialise) {
    using namespace hg::operators;

    const auto entries = freeze_remote_service_entries(registry);

    const auto state = std::make_shared<const RemoteServiceHandlerState>(
        RemoteServiceHandlerState{remote_service_bindings(entries), entries});

    auto identity_decoder = decoder;
    identity_decoder.configure_type_map(make_type_map(type<OUT> = type<TS<symbol>>));

    auto processor = graph("name"_n = "remote_service_handler",
                           [state, encoder = std::move(encoder), decoder = std::move(decoder),
                            identity_decoder = std::move(identity_decoder)](
                               wp<TSD<i64, TSD<i64, TSB<ReceivedMessage>>>> clients) {
                               const auto identify_client = graph(
                                   [state, identity_decoder](wp<TSB<ReceivedMessage>> messages) {
                                       const auto first = bundle<ReceivedMessage>(
                                           "buffers"_n = take(messages->buffers, i64{1}),
                                           "symbols"_n = messages->symbols);
                                       const auto identity = identity_decoder(first).value();
                                       const auto ordinal = index_of(const_(state->bindings.view()), identity);
                                       return freeze(valid(identity), ordinal);
                                   });
                               const auto protocol_clients = collapse_keys(clients);
                               const auto ordinals = map(identify_client, protocol_clients);
                               const auto groups = partition(protocol_clients, ordinals);
                               const auto replies = util::to_vector_emplace<WiringPoint>(
                                   std::views::iota(std::size_t{}, state->entries.size()) |
                                   std::views::transform([&](auto index) {
                                       const auto selected_clients = getitem(groups, static_cast<i64>(index));
                                       return std::tuple{state->entries[index]->wire_stub(
                                           selected_clients, encoder, decoder)};
                                   }));
                               return uncollapse_keys(merge("values"_n = tsl(std::span<const WiringPoint>{replies}),
                                                            "disjoint"_n = true))
                                   .as<TSD<i64, TSD<i64, TSB<SerialisedMessage>>>>();
                           });

    return processor;
}

} // namespace details

[[nodiscard]] inline auto remote_service_handler(const RemoteServices &published) {
    return details::make_remote_service_handler(published.registry_);
}

[[nodiscard]] inline auto remote_service_handler(const RemoteServices &published, const RemoteTransports &transports,
                                                 util::symbol scheme) {
    return details::make_remote_service_handler(
        published.registry_, transports.encoder_for(scheme), transports.decoder_for(scheme));
}

template <typename... Arguments>
    requires((details::graph_code_argument<Arguments> || details::remote_service_option<Arguments>) && ...)
void remote_service(ServiceCatalogue &catalogue, const Service &service, std::string_view destination,
                    std::string_view public_name, Arguments &&...arguments) {
    auto options = details::remote_service_options<Arguments...>();
    auto filters = details::remote_service_filters(arguments...);
    std::apply([&](auto &...filter_arguments) {
        auto values = std::array<WiringArgument, sizeof...(filter_arguments)>{WiringArgument{filter_arguments}...};
        auto entry = details::make_remote_service_entry(util::symbol{public_name}, service, values);
        auto implementation = with_signature(
            details::make_remote_proxy(entry, util::symbol{destination}, options),
            details::remote_proxy_signature(*entry));
        catalogue.register_impl(service, implementation, filter_arguments...);
    }, filters);
}

namespace details {

template <typename AddressFactory, typename... Arguments>
    requires((graph_code_argument<Arguments> || remote_service_option<Arguments>) && ...)
void register_remote_service(ServiceCatalogue &catalogue, const Service &service,
                             AddressFactory address_factory, std::string_view public_name,
                             const RemoteTransports &transports, Arguments &&...arguments) {
    auto options = details::remote_service_options<Arguments...>();
    auto filters = details::remote_service_filters(arguments...);
    std::apply([&](auto &...filter_arguments) {
        auto values = std::array<WiringArgument, sizeof...(filter_arguments)>{WiringArgument{filter_arguments}...};
        auto entry = details::make_remote_service_entry(util::symbol{public_name}, service, values);
        auto proxy = details::make_remote_proxy(entry, transports, options);
        auto implementation = graph([proxy = std::move(proxy), address_factory = std::move(address_factory)](
                                        wp<TSB<details::REMOTE_SERVICE_NAMED>, var_kwargs> requests) {
            return proxy(address_factory(), requests);
        });
        auto signed_implementation = with_signature(std::move(implementation), details::remote_proxy_signature(*entry));
        catalogue.register_impl(service, std::move(signed_implementation), filter_arguments...);
    }, filters);
}

} // namespace details

template <typename... Arguments>
    requires((details::graph_code_argument<Arguments> || details::remote_service_option<Arguments>) && ...)
void remote_service(ServiceCatalogue &catalogue, const Service &service, wp<TS<string>> address,
                    std::string_view public_name, RemoteTransports transports,
                    Arguments &&...arguments) {
    details::register_remote_service(catalogue, service, [address] { return address; }, public_name, transports,
                                     std::forward<Arguments>(arguments)...);
}

template <typename... Arguments>
    requires((details::graph_code_argument<Arguments> || details::remote_service_option<Arguments>) && ...)
void remote_service(ServiceCatalogue &catalogue, const Service &service, std::string_view address,
                    std::string_view public_name, RemoteTransports transports,
                    Arguments &&...arguments) {
    details::register_remote_service(
        catalogue, service, [address = std::string{address}] { return operators::const_(address); },
        public_name, transports, std::forward<Arguments>(arguments)...);
}

template <typename... Arguments>
    requires((details::graph_code_argument<Arguments> || details::remote_service_option<Arguments>) && ...)
void remote_service(ServiceCatalogue &catalogue, const Service &service, std::string_view public_name,
                    RemoteTransports transports, Arguments &&...arguments) {
    auto filters = details::remote_service_filters(arguments...);
    const auto identity = std::apply(
        [&](auto &...filter_arguments) {
            return remote_service_identity(public_name, service, filter_arguments...);
        },
        filters);
    details::register_remote_service(catalogue, service,
                                    [identity] { return discover_service(operators::const_(identity)); },
                                    public_name, transports, std::forward<Arguments>(arguments)...);
}

// Registers directory client implementations in a graph's service catalogue.
inline void register_remote_directory(ServiceCatalogue &catalogue, wp<TS<string>> directory_address,
                                      RemoteTransports transports) {
    remote_service(catalogue, discover_service, directory_address, "discover_service", transports, resend_requests);
    remote_service(catalogue, register_services, directory_address, "register_services", std::move(transports),
                   resend_requests);
}

inline void register_remote_directory(ServiceCatalogue &catalogue, std::string_view directory_address,
                                      RemoteTransports transports) {
    remote_service(catalogue, discover_service, directory_address, "discover_service", transports, resend_requests);
    remote_service(catalogue, register_services, directory_address, "register_services", std::move(transports),
                   resend_requests);
}

// Publishes the identities declared before this call at the supplied listener address.
inline auto advertise_services(const RemoteServices &published, wp<TS<string>> advertised_address) {
    using namespace hg::literals;
    using namespace hg::operators;

    const auto identities = convert[type<TSS<symbol, TimeSeriesGuarantee::const_>>](const_(published.bindings()))
                                .as<TSS<symbol, TimeSeriesGuarantee::const_>>();
    const auto addresses = map([](wp<TS<string>> address) { return address; }, advertised_address,
                                "__keys__"_n = identities);
    const auto selected = if_(valid(advertised_address), addresses).as<TSB<if_result>>();
    const auto registration = getattr(selected, symbol{"true_value"}).as<TSD<symbol, TS<string>>>();
    return register_services("addresses"_n = registration);
}

inline auto advertise_services(const RemoteServices &published, std::string_view advertised_address) {
    return advertise_services(published, operators::const_(std::string{advertised_address}).as<TS<string>>());
}

} // namespace hg
