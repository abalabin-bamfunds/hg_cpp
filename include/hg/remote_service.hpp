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
#include <hg/service_catalogue.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/tsd/tsd_type.hpp>
#include <hg/time_series/tsl/tsl.hpp>
#include <hg/time_series/time_series_variable.hpp>
#include <hg/with_signature.hpp>

#include <array>
#include <concepts>
#include <cstddef>
#include <memory>
#include <span>
#include <stdexcept>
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

    [[nodiscard]] HG_LIBRARY_EXPORT WiringPoint wire_stub(WiringPoint selected_clients) const;
};

[[nodiscard]] HG_LIBRARY_EXPORT std::shared_ptr<RemoteServiceEntry>
make_remote_service_entry(util::symbol name, const Service &service,
                          std::span<const WiringArgument> scalar_arguments);

struct RemoteServiceRegistry;

HG_LIBRARY_EXPORT void publish_remote_service(const std::shared_ptr<RemoteServiceRegistry> &registry,
                                               util::symbol name, const Service &service,
                                               std::span<const WiringArgument> scalar_arguments);

[[nodiscard]] HG_LIBRARY_EXPORT std::vector<std::shared_ptr<RemoteServiceEntry>>
snapshot_remote_service_entries(const std::shared_ptr<RemoteServiceRegistry> &registry);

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

class RemoteServices {
  public:
    HG_LIBRARY_EXPORT RemoteServices();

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
};

namespace details {

inline auto make_remote_proxy(std::shared_ptr<RemoteServiceEntry> entry, util::symbol endpoint,
                              RemoteServiceOptions options) {
    using namespace hg::operators;

    return graph("name"_n = "remote_service_proxy",
                 [entry = std::move(entry), endpoint, options](
                     wp<TSB<REMOTE_SERVICE_NAMED>, var_kwargs> requests) {
                     auto request_arguments = std::vector<MapArgument>{};
                     request_arguments.reserve(entry->request_inputs.size() + 1);
                     for (const auto &input : entry->request_inputs) {
                         request_arguments.emplace_back(
                             WiringArgument{*input.name, requests[input.name->text()]});
                     }
                     request_arguments.emplace_back(WiringArgument{util::symbol{"__key_set_arg__"}, i64{0}});
                     const auto pack_request = graph([](wp<TSB<REMOTE_SERVICE_NAMED>, var_kwargs> request) {
                         return request;
                     });
                     const auto request_dictionary =
                         map(pack_request, std::span<const MapArgument>{request_arguments})
                             .as<TSD<service_client_id_t, TSB<REMOTE_SERVICE_NAMED>>>();

                     const auto ready = protocol::connection_ready(endpoint);
                     const auto id_source = graph([] {
                         return collect[type<TSS<service_client_id_t>>](service_client_id())
                             .template as<TSS<service_client_id_t>>();
                     });
                     const auto protocol_client_ids = nested(id_source, ready).as<TSS<service_client_id_t>>();

                     if (options.resend_requests) {
                         const auto send = graph(
                             [entry, endpoint](
                                 wp<TS<service_client_id_t, TimeSeriesGuarantee::const_>, "key"_n> id,
                                 wp<TSD<service_client_id_t, TSB<REMOTE_SERVICE_NAMED>>> values) {
                                 const auto outgoing = serialise(values);
                                 const auto initial = serialise(const_(entry->binding));
                                 protocol::protocol_client.client_requests(
                                     id, outgoing, endpoint, "initial"_n = initial);
                             });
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
                                     [](wp<TSB<REMOTE_SERVICE_NAMED>> request,
                                        wp<TS<date_time_t>> request_time,
                                        wp<TS<date_time_t>> started,
                                        wp<TS<bool>> first_connection) {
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

struct RemoteServiceHandlerState {
    ScalarValue<List<symbol>> bindings;
    std::vector<std::shared_ptr<RemoteServiceEntry>> entries;
};

inline auto make_remote_service_handler(const std::shared_ptr<RemoteServiceRegistry> &registry) {
    using namespace hg::operators;

    const auto entries = snapshot_remote_service_entries(registry);

    const auto state = std::make_shared<const RemoteServiceHandlerState>(
        RemoteServiceHandlerState{remote_service_bindings(entries), entries});

    auto processor = graph("name"_n = "remote_service_handler",
                           [state](wp<TSD<i64, TSD<i64, TSB<ReceivedMessage>>>> clients) {
                               const auto identify_client = graph(
                                   [state](wp<TSB<ReceivedMessage>> messages) {
                                       const auto first = bundle<ReceivedMessage>(
                                           "buffers"_n = take(messages->buffers, i64{1}),
                                           "symbols"_n = messages->symbols);
                                       const auto identity = deserialise[type<OUT> = type<TS<symbol>>](first);
                                       const auto ordinal = index_of(const_(state->bindings.view()), identity);
                                       return freeze(valid(identity), ordinal);
                                   });
                               const auto protocol_clients = collapse_keys(clients);
                               const auto ordinals = map(identify_client, protocol_clients);
                               const auto groups = partition(protocol_clients, ordinals);
                               auto replies = std::vector<WiringPoint>{};
                               replies.reserve(state->entries.size());
                               for (auto index = std::size_t{}; index < state->entries.size(); ++index) {
                                   replies.push_back(state->entries[index]->wire_stub(
                                       getitem(groups, static_cast<i64>(index))));
                               }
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

} // namespace hg
