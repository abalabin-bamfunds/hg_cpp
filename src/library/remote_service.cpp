#include <hg/remote_service.hpp>

#include <hg/graph/details/normalized_wiring_arguments.hpp>
#include <hg/scalar/bundle/value.hpp>
#include <hg/scalar/format.hpp>
#include <hg/type/time_series_bundle_type.hpp>
#include <hg/type/time_series_dict_type.hpp>
#include <hg/util/to_vector_emplace.hpp>

#include <fmt/format.h>
#include <fmt/ranges.h>

#include <algorithm>
#include <ranges>
#include <stdexcept>
#include <string>
#include <tuple>

namespace hg::details {

namespace {

std::vector<ScalarValue<>> service_scalar_arguments(const Signature &service_signature,
                                                    std::span<const WiringArgument> supplied,
                                                    const TypeMap &type_map) {
    const auto parameters = service_signature.parameters();
    auto scalar_parameter_indices = std::vector<std::size_t>{};
    scalar_parameter_indices.reserve(parameters.size());
    for (auto index = std::size_t{}; index < parameters.size(); ++index) {
        if (!parameters[index].context && parameters[index].type->is_scalar()) {
            scalar_parameter_indices.push_back(index);
        }
    }

    const auto scalar_signature = service_signature.select_parameters(scalar_parameter_indices).without_output();
    auto memory = allocator{};
    auto normalized = normalize_wiring_arguments(scalar_signature, supplied, memory, nullptr, &type_map);
    (void)scalar_signature.resolve_wiring_arguments(normalized.arguments, normalized.descriptors, &type_map);

    return util::to_vector_emplace<ScalarValue<>>(
        normalized.arguments | std::views::transform([](const auto &argument) {
            return std::tuple{argument.scalar()};
        }));
}

} // namespace

struct RemoteServiceRegistry {
    std::vector<std::shared_ptr<RemoteServiceEntry>> entries;
    bool frozen{false};
};

std::shared_ptr<RemoteServiceEntry> make_remote_service_entry(
    util::symbol name, const Service &service, std::span<const WiringArgument> scalar_arguments) {
    auto type_map = service.effective_type_map();
    auto signature = service.signature().complete_resolution(type_map);
    auto request_inputs = service.implementation_request_inputs(signature);
    const auto *service_output = service.implementation_output_type(signature);
    auto request_fields = util::to_vector_emplace<SchemaField>(
        signature.time_series_parameters() | std::views::transform([](const auto &parameter) {
            return std::pair{parameter.name, parameter.type};
        }),
        signature.parameters.size());
    const auto &client_id_type = cpp_scalar_type<service_client_id_t>();
    if (request_inputs.empty() || service_output == nullptr) {
        throw std::invalid_argument{"remote service requires a request/reply service"};
    }
    auto scalar_arguments_in_order =
        service_scalar_arguments(service.signature(), scalar_arguments, type_map);
    const auto parameter_types = signature.parameters | std::views::transform([](const auto &parameter) {
                                     return fmt::format("{}: {}", parameter.name.text(),
                                                        parameter.type->format_qualified_name());
                                 });
    const auto scalar_values = scalar_arguments_in_order | std::views::transform([](const auto &argument) {
                                   return fmt::format("{} {}", argument.type().format_qualified_name(),
                                                      argument.view());
                               });
    const auto binding = symbol{fmt::format("{:?}({}) -> {} [{}]", name.text(),
                                             fmt::join(parameter_types, ", "),
                                             signature.output->format_qualified_name(),
                                             fmt::join(scalar_values, ", "))};

    auto entry = std::make_shared<RemoteServiceEntry>(service, std::move(type_map), std::move(signature), binding);
    entry->request_inputs = std::move(request_inputs);
    entry->service_output = service_output;
    const auto &request_bundle_type = TimeSeriesBundleType::from_fields(request_fields);
    entry->request_dictionary_type = &time_series_dictionary_type(
        client_id_type, request_bundle_type, TimeSeriesGuarantee::ordinary);

    entry->scalar_arguments = std::move(scalar_arguments_in_order);

    return entry;
}

void publish_remote_service(const std::shared_ptr<RemoteServiceRegistry> &registry, util::symbol name,
                           const Service &service, std::span<const WiringArgument> scalar_arguments) {
    if (registry->frozen) {
        throw std::invalid_argument{"publish() must be called before remote_service_handler()"};
    }
    auto entry = make_remote_service_entry(name, service, scalar_arguments);
    if (std::ranges::any_of(registry->entries, [&](const auto &other) {
            return other->binding == entry->binding;
        })) {
        throw std::invalid_argument{"remote service binding is already published"};
    }
    registry->entries.push_back(std::move(entry));
}

std::vector<std::shared_ptr<RemoteServiceEntry>>
freeze_remote_service_entries(const std::shared_ptr<RemoteServiceRegistry> &registry) {
    if (registry->entries.empty()) {
        throw std::invalid_argument{"remote_service_handler requires at least one published service"};
    }
    registry->frozen = true;
    return registry->entries;
}

Signature remote_proxy_signature(const RemoteServiceEntry &entry) {
    auto parameters = util::to_vector_emplace<Parameter>(
        entry.request_inputs | std::views::transform([](const auto &input) {
            return std::pair{*input.name, input.type};
        }),
        entry.request_inputs.size() + entry.signature.parameters.size());
    for (const auto &parameter : entry.signature.scalar_parameters()) {
        parameters.emplace_back(parameter.name, parameter.type);
    }

    return Signature{util::symbol{"remote_service_proxy"}, std::move(parameters), *entry.service_output};
}

ScalarValue<List<symbol>>
remote_service_bindings(std::span<const std::shared_ptr<RemoteServiceEntry>> entries) {
    auto bindings = std::vector<symbol>{};
    bindings.reserve(entries.size());
    for (const auto &entry : entries) {
        bindings.push_back(entry->binding);
    }
    return ScalarValue<List<symbol>>{bindings};
}

WiringPoint RemoteServiceEntry::wire_stub(WiringPoint selected_clients, WiringTemplate encoder,
                                          WiringTemplate decoder) const {
    using namespace hg::operators;

    decoder.configure_type_map(make_type_map(type<OUT> = *request_dictionary_type));

    auto scalar_arguments = util::to_vector_emplace<WiringArgument>(
        std::views::zip(signature.scalar_parameters(), this->scalar_arguments) |
            std::views::transform([](const auto &arguments) {
                const auto &[parameter, value] = arguments;
                return std::pair{parameter.name, value.view()};
            }),
        this->scalar_arguments.size());

    const auto typed_selected_clients =
        selected_clients.as<TSD<Tuple<i64, i64>, REF<TSB<ReceivedMessage>>>>();
    const auto client_ids =
        map(
            [this, scalar_arguments, decoder](wp<TSB<ReceivedMessage>> messages) {
                const auto serialised_requests = bundle<ReceivedMessage>(
                    "buffers"_n = drop(messages->buffers, i64{1}), "symbols"_n = messages->symbols);
                const auto requests = decoder(serialised_requests)
                                          ->as<TSD<service_client_id_t, TSB<REMOTE_SERVICE_NAMED>>>();
                return map(
                    [this, scalar_arguments](wp<TSB<REMOTE_SERVICE_NAMED>> values) {
                        const auto id = service_client_id();
                        auto arguments = scalar_arguments;
                        service.append_implementation_request_arguments(values, arguments);
                        service.client_requests(type_map, id, arguments);
                        return id;
                    },
                    requests);
            },
            typed_selected_clients)
            .as<TSD<Tuple<i64, i64>,
                     REF<TSD<service_client_id_t, TS<service_client_id_t, TimeSeriesGuarantee::const_>>>>>();

    return map(
        [this, scalar_arguments, encoder](
            wp<TSD<service_client_id_t, TS<service_client_id_t, TimeSeriesGuarantee::const_>>> client_ids) {
            return encoder(
                map(
                    [this, scalar_arguments](wp<TS<service_client_id_t, TimeSeriesGuarantee::const_>> id) -> wp<> {
                        return *service.client_replies(type_map, id, scalar_arguments);
                    },
                    client_ids))
                ->as<TSB<SerialisedMessage>>();
        },
        client_ids);
}

} // namespace hg::details

namespace hg {

RemoteServices::RemoteServices() : registry_{std::make_shared<details::RemoteServiceRegistry>()} {}

ScalarValue<List<symbol>> RemoteServices::bindings() const {
    return details::remote_service_bindings(registry_->entries);
}

} // namespace hg
