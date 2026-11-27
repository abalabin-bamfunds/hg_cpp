#include <hg/browser/adaptor_definition.hpp>
#include <hg/browser/services.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/graph/wiring_arguments.hpp>
#include <hg/library/operators.hpp>
#include <hg/map.hpp>
#include <hg/operators.hpp>
#include <hg/time_series/schema_variable.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/tss/tss_type.hpp>
#include <hg/type/time_series_variable.hpp>
#include <hg/with_signature.hpp>

#include "browser_wiring_scope.hpp"

#include <algorithm>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

namespace hg::browser {

namespace {

template <template <typename, auto...> typename Field>
using BROWSER_SERVICE_POSITIONAL = BundleSchemaVariableDeclaration<"BROWSER_SERVICE_POSITIONAL", Field>;

template <template <typename, auto...> typename Field>
using BROWSER_SERVICE_NAMED = BundleSchemaVariableDeclaration<"BROWSER_SERVICE_NAMED", Field>;

template <template <typename, auto...> typename Field>
using BROWSER_CLIENT_NAMED = BundleSchemaVariableDeclaration<"BROWSER_CLIENT_NAMED", Field>;

using BROWSER_SERVICE_RESULT = TimeSeriesVariable<"BROWSER_SERVICE_RESULT">;
using BROWSER_CLIENT_RESULT = TimeSeriesVariable<"BROWSER_CLIENT_RESULT">;

} // namespace

WiringTemplate implementation(const ServiceDefinition &service) {
    auto make_graph = [&]<bool HasOutput>() {
        using Result = std::conditional_t<HasOutput, wp<BROWSER_SERVICE_RESULT>, void>;
        return graph([service](const WiringArguments &call,
                              wp<TSB<BROWSER_SERVICE_POSITIONAL>, var_args> positional,
                              wp<TSB<BROWSER_SERVICE_NAMED>, var_kwargs> named) -> Result {
            auto type_map = service.effective_type_map(&call.type_map());
            const auto service_signature = service.signature().complete_resolution(type_map);
            const auto request_inputs = service.implementation_request_inputs(service_signature);
            auto service_inputs = service_signature.time_series_parameters();

            auto scalar_arguments = std::vector<AdaptorScalarArgument>{};
            const auto positional_request_count = std::ranges::count_if(request_inputs, [](const auto &request) {
                return !request.name;
            });
            // The catalogue appends scalar arguments after positional requests.
            auto scalar_index = static_cast<std::size_t>(positional_request_count);
            for (const auto &parameter : service_signature.scalar_parameters()) {
                const auto argument = positional[scalar_index++];
                scalar_arguments.push_back({parameter.name, ScalarValue<>{argument.scalar()}});
            }

            auto &adaptor = internal::BrowserWiringScope::current().make_adaptor(
                service_signature.name, "implementation", std::move(scalar_arguments));
            auto service_input = service_inputs.begin();
            auto positional_request_index = std::size_t{};
            for (const auto &request : request_inputs) {
                const auto port_name = request.name.value_or(service_input->name);
                const auto argument = request.name ? named[request.name->text()]
                                                   : positional[positional_request_index++];
                adaptor.sink(port_name, argument.time_series(), *request.type);
                ++service_input;
            }

            if constexpr (HasOutput) {
                const auto *result_type = service.implementation_output_type(service_signature);
                return wp<BROWSER_SERVICE_RESULT>{adaptor.queue(util::symbol{"result"}, *result_type)};
            }
        });
    };

    if (service.signature().has_output()) {
        return make_graph.template operator()<true>();
    }
    return make_graph.template operator()<false>();
}

std::optional<WiringPoint> client(const ServiceDefinition &service,
                                  std::span<const WiringArgument> scalar_arguments) {
    auto &wiring = WiringContext::current().wiring();
    if (!wiring.is_root()) {
        throw std::logic_error{"browser service clients must be declared in the root graph"};
    }

    auto scalar_parameter_indices = std::vector<std::size_t>{};
    for (auto index = std::size_t{}; index != service.signature().parameter_count(); ++index) {
        if (service.signature().parameter(index).type->is_scalar()) {
            scalar_parameter_indices.push_back(index);
        }
    }
    const auto scalar_signature = service.signature().select_parameters(scalar_parameter_indices);

    auto make_graph = [&]<bool HasOutput>() {
        using Result = std::conditional_t<HasOutput, wp<BROWSER_CLIENT_RESULT>, void>;
        auto code = [service](const WiringArguments &call,
                              wp<TSB<BROWSER_CLIENT_NAMED>, var_kwargs> named) -> Result {
            auto type_map = service.effective_type_map(&call.type_map());
            const auto service_signature = service.signature().complete_resolution(type_map);
            auto service_inputs = service_signature.time_series_parameters();
            const auto request_inputs = service.implementation_request_inputs(service_signature);

            auto adaptor_arguments = std::vector<AdaptorScalarArgument>{};
            for (const auto &parameter : service_signature.scalar_parameters()) {
                const auto argument = named[parameter.name.text()];
                adaptor_arguments.push_back({parameter.name, ScalarValue<>{argument.scalar()}});
            }

            const auto *subscription_requests = request_inputs.size() == 1
                                                    ? type_cast<TimeSeriesSetType>(request_inputs.front().type)
                                                    : nullptr;
            auto &adaptor = internal::BrowserWiringScope::current().make_adaptor(
                service_signature.name, "client", std::move(adaptor_arguments));

            if constexpr (HasOutput) {
                if (subscription_requests != nullptr) {
                    const auto key_parameter = service_inputs.begin();
                    const auto &key_type = static_cast<const TimeSeriesType &>(*key_parameter->type);
                    const auto key = adaptor.queue(
                        key_parameter->name, key_type.with_guarantee_limit(TimeSeriesGuarantee::ordinary));
                    const auto keys = operators::convert[type<operators::CONVERT_RESULT> = *subscription_requests](key);
                    auto mapped_service = service;
                    mapped_service.configure_type_map(type_map.copy());
                    auto map_arguments = std::vector<MapArgument>{};
                    auto key_argument = WiringArgument{keys};
                    key_argument.set_name(util::symbol{"__keys__"});
                    map_arguments.emplace_back(std::move(key_argument));
                    for (const auto &parameter : service_signature.scalar_parameters()) {
                        map_arguments.emplace_back(named[parameter.name.text()]);
                    }
                    const auto replies = map(mapped_service, std::span<const MapArgument>{map_arguments});
                    auto output = replies[key];
                    adaptor.sink(util::symbol{"result"}, output);
                    return wp<BROWSER_CLIENT_RESULT>{static_cast<WiringPoint>(output)};
                }
            }

            auto request_fields = std::vector<WiringArgument>{};
            for (const auto &parameter : service_signature.time_series_parameters()) {
                const auto &parameter_type = static_cast<const TimeSeriesType &>(*parameter.type);
                auto argument = WiringArgument{adaptor.queue(parameter.name, parameter_type)};
                argument.set_name(parameter.name);
                request_fields.emplace_back(std::move(argument));
            }

            auto requests = bundle(request_fields);

            if constexpr (HasOutput) {
                const auto output = service(type_map, kwargs(requests), kwargs(named));
                adaptor.sink(util::symbol{"result"}, *output);
                return wp<BROWSER_CLIENT_RESULT>{*output};
            } else {
                service(type_map, kwargs(requests), kwargs(named));
            }
        };

        auto graph_template = graph(std::move(code));
        return with_signature(std::move(graph_template), scalar_signature);
    };

    if (service.signature().has_output()) {
        auto graph_template = make_graph.template operator()<true>();
        return static_cast<const WiringTemplate &>(graph_template)(service.effective_type_map(), scalar_arguments);
    }
    auto graph_template = make_graph.template operator()<false>();
    return static_cast<const WiringTemplate &>(graph_template)(service.effective_type_map(), scalar_arguments);
}

} // namespace hg::browser
