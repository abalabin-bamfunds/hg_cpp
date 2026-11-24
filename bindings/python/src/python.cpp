#include <hg/graph/details/variadic_wiring_operations.hpp>
#include <hg/graph/details/variadic_wiring_record.hpp>
#include <hg/library/key_value.hpp>
#include <hg/library/operators.hpp>
#include <hg/node/runtime_signature_node_template.hpp>
#include <hg/operators.hpp>
#include <hg/evaluation_engine.hpp>
#include <hg/run_graph.hpp>
#include <hg/evaluation_profiler.hpp>
#include <hg/python/graph_definition.hpp>
#include <hg/python/gil.hpp>
#include <hg/python/module.hpp>
#include <hg/python/node_definition.hpp>
#include <hg/python/object.hpp>
#include <hg/python/schema.hpp>
#include <hg/python/scalar_conversion.hpp>
#include <hg/python/service.hpp>
#include <hg/python/service_catalogue.hpp>
#include <hg/python/wiring_point.hpp>
#include <hg/service.hpp>
#include <hg/service_feedback.hpp>
#include <hg/service_catalogue.hpp>
#include <hg/scalar/bundle/scalar_type.hpp>
#include <hg/scalar/bundle/value.hpp>
#include <hg/scalar/dict/scalar_type.hpp>
#include <hg/scalar/list/scalar_type.hpp>
#include <hg/scalar/runtime_type.hpp>
#include <hg/scalar/set/scalar_type.hpp>
#include <hg/scalar/tuple/scalar_type.hpp>
#include <hg/time_series/tsb/details/wiring.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/tsl/details/wiring.hpp>
#include <hg/type/size_variable.hpp>
#include <hg/type/time_series_bundle_type.hpp>
#include <hg/type/time_series_dict_type.hpp>
#include <hg/type/time_series_guarantee.hpp>
#include <hg/type/time_series_list_type.hpp>
#include <hg/type/time_series_reference_type.hpp>
#include <hg/type/time_series_set_type.hpp>
#include <hg/type/time_series_value_type.hpp>
#include <hg/type/type_resolution_error.hpp>
#include <hg/type/type_registry.hpp>
#include <hg/type/type.hpp>
#include <hg/type/type_variable.hpp>
#include <hg/type/variable_registry.hpp>
#include <hg/util/scope_exit.hpp>
#include <hg/version.hpp>

#include "delta.hpp"
#include "graph_run_input.hpp"
#include "graph_run_output.hpp"
#include "dict_view.hpp"
#include "higher_order.hpp"
#include "operator_binding.hpp"
#include "python_queue.hpp"
#include "python_wiring_error.hpp"
#include "python_context.hpp"
#include "type_descriptor.hpp"
#include "wiring_argument.hpp"

#include <nanobind/stl/optional.h>
#include <hg/python/chrono.hpp>
#include <nanobind/stl/pair.h>
#include <nanobind/stl/string.h>
#include <nanobind/stl/string_view.h>
#include <nanobind/stl/tuple.h>
#include <nanobind/stl/vector.h>

#include <Python.h>

#include <algorithm>
#include <cstdint>
#include <exception>
#include <limits>
#include <memory_resource>
#include <ranges>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace nb = nanobind;
using namespace nanobind::literals;

namespace hg::python {
namespace {

PeriodicCallback python_periodic_callback() {
    return PeriodicCallback{
        .callback = [] {
            auto acquire_gil = nb::gil_scoped_acquire{};
            if (PyErr_CheckSignals() != 0) {
                nb::raise_python_error();
            }
            Object::drain_deferred_releases();
        },
    };
}

using PythonParameter = std::tuple<std::string, TypeDescriptor, std::string>;

std::pair<const Schema *, const Schema &>
resolve_python_schema_template(const Schema *scalar_template, const Schema &time_series_template,
                               std::span<const TypeDescriptor> arguments) {
    const auto &identity_schema = scalar_template != nullptr ? *scalar_template : time_series_template;
    const auto *identity = std::get_if<TemplateSchemaIdentity>(&identity_schema.identity());
    if (identity == nullptr || arguments.size() != identity->arguments.size()) {
        throw nb::type_error("Python schema type argument count does not match the declaration");
    }

    if (scalar_template != nullptr) {
        const auto *time_series_identity = std::get_if<TemplateSchemaIdentity>(&time_series_template.identity());
        if (time_series_identity == nullptr || *identity != *time_series_identity) {
            throw nb::type_error("Python schema projections do not share one template declaration");
        }
    }

    auto type_map = TypeMap{};
    for (auto index = std::size_t{}; index < arguments.size(); ++index) {
        const auto &argument = arguments[index];
        if (argument.accepts_absent_scalar() || argument.accepts_time_series_value() || argument.minimum_guarantee() ||
            argument.valid_items() || argument.context()) {
            throw nb::type_error("Python schema type arguments cannot include annotation modifiers");
        }

        const auto *parameter = identity->arguments[index];
        if (!parameter->match(argument.type(), type_map)) {
            const auto *variable = dynamic_cast<const Variable *>(parameter);
            const auto parameter_name = variable == nullptr ? std::to_string(index + 1)
                                                            : std::string{variable->name().text()};
            throw nb::type_error(("Python schema type argument for '" + parameter_name +
                                  "' is incompatible with its declared constraints")
                                     .c_str());
        }
    }

    return {scalar_template == nullptr ? nullptr : &scalar_template->resolve(type_map),
            time_series_template.resolve(type_map)};
}

class PythonServiceDefinition {
  public:
    PythonServiceDefinition(std::unique_ptr<ServiceDefinition> service,
                            std::shared_ptr<const PythonNodeDefinition::SignatureDefinition> signature)
        : owned_service_{std::move(service)}, service_{owned_service_.get()}, signature_{std::move(signature)} {}

    const ServiceDefinition &service() const noexcept { return *service_; }
    const PythonNodeDefinition::SignatureDefinition &signature() const noexcept { return *signature_; }

    void bind_native_service(const ServiceDefinition &service) {
        if (service_ == &service) return;
        if (!owned_service_) {
            throw std::invalid_argument{"a Python service declaration is already bound to a different native service"};
        }

        const auto same_family =
            (dynamic_cast<const ReferenceService *>(service_) != nullptr &&
             dynamic_cast<const ReferenceService *>(&service) != nullptr) ||
            (dynamic_cast<const Service *>(service_) != nullptr && dynamic_cast<const Service *>(&service) != nullptr) ||
            (dynamic_cast<const SubscriptionService *>(service_) != nullptr &&
             dynamic_cast<const SubscriptionService *>(&service) != nullptr);
        if (!same_family) {
            throw std::invalid_argument{"a Python service declaration does not match the native service family"};
        }

        const auto &python_signature = signature_->signature;
        const auto &native_signature = service.default_signature();
        if (python_signature.parameter_count() != native_signature.parameter_count()) {
            throw std::invalid_argument{"a Python service declaration does not match the native service signature"};
        }
        for (auto index = std::size_t{}; index < python_signature.parameter_count(); ++index) {
            const auto &python_parameter = python_signature.parameter(index);
            const auto &native_parameter = native_signature.parameter(index);
            if (python_parameter.name != native_parameter.name || python_parameter.type != native_parameter.type) {
                throw std::invalid_argument{"a Python service declaration does not match the native service signature"};
            }
        }
        if (python_signature.output() != native_signature.output()) {
            throw std::invalid_argument{"a Python service declaration does not match the native service signature"};
        }

        owned_service_.reset();
        service_ = &service;
    }

    nb::object wire(nb::sequence arguments) const {
        details::activate_contexts();
        auto &wiring = WiringContext::current().wiring();
        auto temporary_memory = std::pmr::unsynchronized_pool_resource{};
        auto memory = allocator{temporary_memory};
        auto wiring_arguments = service_arguments(arguments, memory);

        const auto result = service_->operator()(std::span<const WiringArgument>{wiring_arguments});
        if (!result) {
            return nb::none();
        }
        return nb::cast(PythonWiringPoint{*result, PythonWiringScope::current()});
    }

    void client_requests(nb::handle client_id, nb::sequence arguments) const {
        details::activate_contexts();
        auto *service = dynamic_cast<const Service *>(service_);
        if (service == nullptr) {
            throw std::invalid_argument{"split client wiring requires a request/reply service"};
        }

        auto &wiring = WiringContext::current().wiring();
        const auto id = nb::cast<const PythonWiringPoint &>(client_id).get(wiring);
        auto temporary_memory = std::pmr::unsynchronized_pool_resource{};
        auto memory = allocator{temporary_memory};
        auto wiring_arguments = service_arguments(arguments, memory);
        service->client_requests(TypeMap{}, id, wiring_arguments);
    }

    nb::object client_replies(nb::handle client_id, nb::sequence arguments) const {
        details::activate_contexts();
        auto *service = dynamic_cast<const Service *>(service_);
        if (service == nullptr) {
            throw std::invalid_argument{"split client wiring requires a request/reply service"};
        }

        auto &wiring = WiringContext::current().wiring();
        const auto id = nb::cast<const PythonWiringPoint &>(client_id).get(wiring);
        auto temporary_memory = std::pmr::unsynchronized_pool_resource{};
        auto memory = allocator{temporary_memory};
        auto wiring_arguments = service_arguments(arguments, memory, true);
        const auto result = service->client_replies(TypeMap{}, id, wiring_arguments);
        if (!result) return nb::none();
        return nb::cast(PythonWiringPoint{*result, PythonWiringScope::current()});
    }

    nb::object implementation_requests(nb::sequence positional, nb::dict named) const {
        details::activate_contexts();
        auto memory_resource = std::pmr::unsynchronized_pool_resource{};
        auto memory = allocator{memory_resource};
        auto arguments = implementation_arguments(positional, named, memory);
        const auto requests = service_->implementation_requests(TypeMap{}, arguments);
        return nb::cast(PythonWiringPoint{requests, PythonWiringScope::current()});
    }

    void implementation_replies(nb::handle reply, nb::sequence positional, nb::dict named) const {
        details::activate_contexts();
        if (!nb::isinstance<PythonWiringPoint>(reply)) {
            throw std::invalid_argument{"a Python service reply requires a time-series wiring point"};
        }

        auto memory_resource = std::pmr::unsynchronized_pool_resource{};
        auto memory = allocator{memory_resource};
        auto arguments = implementation_arguments(positional, named, memory);
        const auto output = nb::cast<const PythonWiringPoint &>(reply).get(WiringContext::current().wiring());
        service_->implementation_replies(TypeMap{}, output, arguments);
    }

  private:
    std::vector<WiringArgument> service_arguments(nb::sequence arguments, allocator &memory,
                                                 bool scalar_parameters_only = false) const {
        auto &wiring = WiringContext::current().wiring();
        const auto &service_signature = signature_->signature;
        auto parameter_count = std::size_t{};
        for (auto index = std::size_t{}; index < service_signature.parameter_count(); ++index) {
            const auto &parameter = service_signature.parameter(index);
            if (!scalar_parameters_only || parameter.type->is_scalar()) {
                ++parameter_count;
            }
        }
        if (nb::len(arguments) != parameter_count) {
            throw std::invalid_argument{"the Python service received the wrong number of arguments"};
        }

        auto wiring_arguments = std::vector<WiringArgument>{};
        wiring_arguments.reserve(parameter_count);
        auto argument_index = std::size_t{};
        for (auto index = std::size_t{}; index < service_signature.parameter_count(); ++index) {
            const auto &parameter_type = *signature_->wiring_parameter_types[index];
            if (scalar_parameters_only && !parameter_type.is_scalar()) {
                continue;
            }
            if (parameter_type.is_scalar()) {
                wiring_arguments.push_back(
                    details::wiring_argument(parameter_type, arguments[argument_index++], memory, wiring));
                continue;
            }
            if (!nb::isinstance<PythonWiringPoint>(arguments[argument_index])) {
                throw std::invalid_argument{"Python service time-series arguments require wiring points"};
            }
            wiring_arguments.push_back(
                nb::cast<const PythonWiringPoint &>(arguments[argument_index++]).argument(wiring));
        }
        return wiring_arguments;
    }

    std::vector<WiringArgument> implementation_arguments(nb::sequence positional, nb::dict named,
                                                         allocator &memory) const {
        auto &wiring = WiringContext::current().wiring();
        auto arguments = std::vector<WiringArgument>{};
        arguments.reserve(nb::len(positional) + nb::len(named));
        for (auto index = std::size_t{}; index < nb::len(positional); ++index) {
            arguments.push_back(details::wiring_argument(positional[index], memory, wiring));
        }
        for (const auto [name, value] : named) {
            auto argument = WiringArgument{util::symbol{nb::cast<std::string>(name)},
                                           details::wiring_argument(value, memory, wiring)};
            argument.match_fixed_parameter_by_name();
            arguments.push_back(std::move(argument));
        }
        return arguments;
    }

    std::unique_ptr<ServiceDefinition> owned_service_;
    const ServiceDefinition *service_;
    std::shared_ptr<const PythonNodeDefinition::SignatureDefinition> signature_;
};

class PythonFeedbackGraphAdapter final : public WiringTemplate,
                                         public hg::details::TypeParameterizedWiring<PythonFeedbackGraphAdapter> {
  public:
    using result_type = wp<hg::details::SERVICE_FEEDBACK_OUTPUT>;

    explicit PythonFeedbackGraphAdapter(std::shared_ptr<const PythonGraphDefinition> implementation)
        : implementation_{std::move(implementation)} {}

    const Signature &default_signature() const override { return implementation_->signature(); }

  private:
    std::optional<WiringPoint> wire(GraphWiring &wiring, ResolvedSignature, const WiringArguments &arguments,
                                    std::span<const WiringArgument> supplied) const override {
        return wiring.invoke(*implementation_, supplied, &arguments.type_map());
    }

    std::shared_ptr<const PythonGraphDefinition> implementation_;
};

class PythonFeedbackServiceImplementation {
  public:
    PythonFeedbackServiceImplementation(const ServiceDefinition &service,
                                        std::shared_ptr<const PythonGraphDefinition> implementation) {
        if (!implementation->signature().has_output()) {
            throw std::invalid_argument{"a feedback service implementation must have an output"};
        }

        auto adapter = PythonFeedbackGraphAdapter{std::move(implementation)};
        auto definition = hg::feedback_service_implementation(service, adapter);
        graph_ = std::make_shared<const decltype(definition)>(std::move(definition));
    }

    const std::shared_ptr<const WiringTemplate> &graph() const noexcept { return graph_; }

  private:
    std::shared_ptr<const WiringTemplate> graph_;
};

class PythonMultiserviceRegistration {
  public:
    explicit PythonMultiserviceRegistration(ServiceCatalogue::MultiserviceRegistration registration)
        : registration_{std::move(registration)} {}

    void register_impl(const PythonServiceDefinition &service, std::span<const WiringArgument> filters) {
        registration_.register_impl(service.service(), filters);
    }

  private:
    ServiceCatalogue::MultiserviceRegistration registration_;
};

class PythonServiceCatalogue {
  public:
    void register_impl(const PythonServiceDefinition &service, const PythonGraphDefinition &implementation,
                       nb::handle service_owner, nb::handle implementation_owner, nb::sequence positional,
                       nb::dict named) {
        register_impl(service, std::make_shared<const PythonGraphDefinition>(implementation), service_owner,
                      implementation_owner, positional, named);
    }

    void register_impl(const PythonServiceDefinition &service, std::shared_ptr<const WiringTemplate> graph,
                       nb::handle service_owner, nb::handle implementation_owner, nb::sequence positional,
                       nb::dict named) {
        details::activate_contexts();
        auto temporary_memory = std::pmr::unsynchronized_pool_resource{};
        auto memory = allocator{temporary_memory};
        auto arguments = std::vector<WiringArgument>{};
        arguments.reserve(nb::len(positional) + nb::len(named));
        for (auto index = std::size_t{}; index < nb::len(positional); ++index) {
            arguments.push_back(registration_argument(positional[index], memory));
        }
        for (const auto [name, value] : named) {
            arguments.push_back(registration_argument(value, memory, util::symbol{nb::cast<std::string>(name)}));
        }

        keep_alive_.emplace_back(service_owner);
        keep_alive_.emplace_back(implementation_owner);
        catalogue_.register_impl(service.service(), std::move(graph), arguments);
    }

    PythonMultiserviceRegistration register_multiservice(const PythonGraphDefinition &implementation,
                                                         nb::handle implementation_owner,
                                                         nb::sequence positional, nb::dict named) {
        details::activate_contexts();
        keep_alive_.reserve(keep_alive_.size() + 1);
        auto temporary_memory = std::pmr::unsynchronized_pool_resource{};
        auto memory = allocator{temporary_memory};
        auto arguments = std::vector<WiringArgument>{};
        arguments.reserve(nb::len(positional) + nb::len(named));
        for (auto index = std::size_t{}; index < nb::len(positional); ++index) {
            arguments.push_back(registration_argument(positional[index], memory));
        }
        for (const auto [name, value] : named) {
            arguments.push_back(registration_argument(value, memory, util::symbol{nb::cast<std::string>(name)}));
        }

        auto graph = std::make_shared<PythonGraphDefinition>(implementation);
        auto registration = catalogue_.register_multiservice(std::move(graph), arguments);
        keep_alive_.emplace_back(implementation_owner);
        return PythonMultiserviceRegistration{std::move(registration)};
    }

    void register_multiservice_impl(PythonMultiserviceRegistration &registration,
                                    const PythonServiceDefinition &service, nb::handle service_owner,
                                    nb::dict named) {
        details::activate_contexts();
        keep_alive_.reserve(keep_alive_.size() + 1);
        auto temporary_memory = std::pmr::unsynchronized_pool_resource{};
        auto memory = allocator{temporary_memory};
        auto filters = std::vector<WiringArgument>{};
        filters.reserve(nb::len(named));
        for (const auto [name, value] : named) {
            filters.push_back(registration_argument(value, memory, util::symbol{nb::cast<std::string>(name)}));
        }

        registration.register_impl(service, filters);
        keep_alive_.emplace_back(service_owner);
    }

    ServiceCatalogue &catalogue() noexcept { return catalogue_; }
    const ServiceCatalogue &catalogue() const noexcept { return catalogue_; }

  private:
    WiringArgument registration_argument(nb::handle value, allocator &memory,
                                         std::optional<util::symbol> name = std::nullopt) {
        if (nb::isinstance<PythonWiringPoint>(value)) {
            auto wiring_argument =
                nb::cast<const PythonWiringPoint &>(value).argument(WiringContext::current().wiring());
            auto argument = name ? WiringArgument{*name, std::move(wiring_argument)} : std::move(wiring_argument);
            if (name) {
                argument.match_fixed_parameter_by_name();
            }
            return argument;
        }
        if (value.is_none()) {
            throw std::invalid_argument{"None is not a service implementation argument"};
        }

        auto scalar = scalar_conversions().from_python(value, memory);
        auto argument = name ? WiringArgument{*name, std::move(scalar)} : WiringArgument{std::move(scalar)};
        if (name) {
            argument.match_fixed_parameter_by_name();
        }
        return argument;
    }

    std::vector<Object> keep_alive_;
    ServiceCatalogue catalogue_;
};

std::unique_ptr<TimeSeriesType> generic_time_series_type(const TimeSeriesType &type, GuaranteeParameter guarantee) {
    if (const auto *value = type_cast<TimeSeriesValueType>(&type)) {
        return std::make_unique<GenericTimeSeriesValueType>(value->value_type(), guarantee);
    }
    if (const auto *reference = type_cast<TimeSeriesReferenceType>(&type)) {
        return std::make_unique<GenericTimeSeriesReferenceType>(reference->target_type(), guarantee);
    }
    if (const auto *set = type_cast<TimeSeriesSetType>(&type)) {
        return std::make_unique<GenericTimeSeriesSetType>(set->item_type(), guarantee);
    }
    if (const auto *list = type_cast<TimeSeriesListType>(&type)) {
        return std::make_unique<GenericTimeSeriesListType>(list->item_type(), list->size(), guarantee);
    }
    if (const auto *dictionary = type_cast<TimeSeriesDictionaryType>(&type)) {
        return std::make_unique<GenericTimeSeriesDictionaryType>(dictionary->key_type(), dictionary->value_type(),
                                                                 dictionary->key_set_type(), guarantee);
    }
    if (const auto *bundle = type_cast<TimeSeriesBundleType>(&type)) {
        return std::make_unique<GenericTimeSeriesBundleType>(bundle->schema_type(), guarantee);
    }

    throw std::invalid_argument{"a Python definition uses an unsupported time-series type"};
}

std::shared_ptr<const PythonNodeDefinition::SignatureDefinition>
make_signature(std::string_view name, const std::vector<PythonParameter> &parameters,
               const std::optional<TypeDescriptor> &output,
               const std::optional<std::vector<std::size_t>> &active_parameters = std::nullopt,
               const std::optional<std::vector<std::size_t>> &valid_parameters = std::nullopt,
               const std::vector<std::size_t> &all_valid_parameters = {},
               bool infer_time_series_guarantees = true) {
    auto resolved_parameters = std::vector<Parameter>{};
    resolved_parameters.reserve(parameters.size());
    auto wiring_parameter_types = std::vector<const Type *>{};
    wiring_parameter_types.reserve(parameters.size());
    for (const auto &[parameter_name, parameter_type, variadic] : parameters) {
        const Type *type = &parameter_type.type();
        const Type *wiring_type = type;
        if (parameter_type.accepts_time_series_value()) {
            const auto *scalar = type_cast<ScalarType>(type);
            if (scalar == nullptr || !variadic.empty()) {
                throw std::invalid_argument{"a Python @node input requires a scalar annotation"};
            }

            const auto &guarantee = VariableRegistry::instance().register_owned(
                std::make_unique<GuaranteeVariable>(util::symbol{parameter_name}));
            const auto &time_series = TypeRegistry::instance().register_owned(
                std::make_unique<GenericTimeSeriesValueType>(*scalar, guarantee));
            const auto &input_type = TypeRegistry::instance().register_owned(std::make_unique<TypeVariableType<Type>>(
                util::symbol{parameter_name}, std::vector<const Type *>{scalar, &time_series}));
            type = &input_type;
            wiring_type = scalar;
        }
        if (infer_time_series_guarantees) {
            if (const auto *time_series = type_cast<TimeSeriesType>(type);
            time_series != nullptr && variadic.empty() &&
                dynamic_cast<const TypeVariableType<TimeSeriesType> *>(time_series) == nullptr) {
                const auto &guarantee = VariableRegistry::instance().register_owned(
                    std::make_unique<GuaranteeVariable>(util::symbol{parameter_name},
                                                        parameter_type.minimum_guarantee()));
                type = &TypeRegistry::instance().register_owned(generic_time_series_type(*time_series, guarantee));
            }
        }

        auto parameter = Parameter{util::symbol{parameter_name}, type};
        parameter.accepts_absent_scalar = parameter_type.accepts_absent_scalar();
        parameter.context = parameter_type.context();
        if (parameter.context && (!type->is_time_series() || !variadic.empty())) {
            throw std::invalid_argument{"a Python context input requires a non-variadic TS[...] annotation"};
        }
        if (parameter_type.valid_items()) {
            if (type_cast<TimeSeriesDictionaryType>(type) == nullptr) {
                throw std::invalid_argument{"hgraph.valid_items requires a TSD input annotation"};
            }
            parameter.valid_items = true;
        }
        if (parameter_type.accepts_time_series_value() && parameter_type.accepts_absent_scalar()) {
            parameter.validity = optional;
        }
        const auto index = resolved_parameters.size();
        if (active_parameters) {
            parameter.activity = std::ranges::find(*active_parameters, index) != active_parameters->end() ? active
                                                                                                          : passive;
        }
        if (valid_parameters) {
            parameter.validity = std::ranges::find(*valid_parameters, index) != valid_parameters->end()
                                     ? InputValidity::required
                                     : InputValidity::optional;
        }
        if (std::ranges::find(all_valid_parameters, index) != all_valid_parameters.end()) {
            parameter.validity = InputValidity::all_valid;
        }
        if (!variadic.empty()) {
            auto mode = hg::details::VariadicMode::none;
            if (variadic == "positional") {
                mode = hg::details::VariadicMode::positional;
            } else if (variadic == "named") {
                mode = hg::details::VariadicMode::named;
            } else {
                throw std::invalid_argument{"a Python variadic parameter has an invalid mode"};
            }

            const auto *time_series = type_cast<TimeSeriesType>(type);
            if (time_series == nullptr) {
                throw std::invalid_argument{"a Python variadic parameter requires a time-series collection"};
            }

            if (type_cast<TimeSeriesListType>(time_series) != nullptr) {
                parameter.variadic_operations = &hg::details::time_series_list_variadic_wiring_operations();
            } else if (type_cast<TimeSeriesBundleType>(time_series) != nullptr) {
                parameter.variadic_operations = &hg::details::time_series_bundle_variadic_wiring_operations();
            } else {
                throw std::invalid_argument{"a Python variadic parameter requires a TSL or TSB annotation"};
            }
            parameter.variadic_mode = mode;
            parameter.variadic_operations->validate_parameter(*time_series, mode);
        }
        resolved_parameters.push_back(parameter);
        wiring_parameter_types.push_back(wiring_type);
    }

    auto signature = [&]() -> Signature {
        if (!output) {
            return {util::symbol{name}, std::move(resolved_parameters)};
        }
        const auto *time_series_type = type_cast<TimeSeriesType>(&output->type());
        if (time_series_type == nullptr) {
            throw std::invalid_argument{"a Python definition output annotation must be a time-series type"};
        }
        return {util::symbol{name}, std::move(resolved_parameters), *time_series_type};
    }();

    return std::make_shared<const PythonNodeDefinition::SignatureDefinition>(std::move(wiring_parameter_types),
                                                                              std::move(signature));
}

PythonServiceDefinition make_service(std::string name, std::string kind,
                                     const std::vector<PythonParameter> &parameters,
                                     const std::optional<TypeDescriptor> &output) {
    auto signature = make_signature(name, parameters, output, std::nullopt, std::nullopt, {}, false);
    auto service = [&]() -> std::unique_ptr<ServiceDefinition> {
        if (kind == "reference") {
            return std::make_unique<ReferenceService>(signature->signature);
        }
        if (kind == "request_reply") {
            return std::make_unique<Service>(signature->signature);
        }
        if (kind == "subscription") {
            return std::make_unique<SubscriptionService>(signature->signature);
        }
        throw std::invalid_argument{"unknown Python service kind"};
    }();
    return {std::move(service), std::move(signature)};
}

nb::object wire_graph(const PythonGraphDefinition &definition, nb::sequence fixed_values,
                      nb::sequence positional_values, nb::dict named_values);

nb::object run_graph(const PythonGraphDefinition &definition, nb::sequence fixed_values,
                     nb::sequence positional_values, nb::dict named_values,
                     PythonServiceCatalogue *service_catalogue, EvaluationProfiler::Recorder *recorder,
                     EvaluationEngine engine, std::optional<EvaluationTime> start_time,
                     std::optional<std::stop_token> stop_token, std::optional<EvaluationTime> stop_time,
                     std::optional<EvaluationTime::duration> run_time, bool capture_output) {
    Object::drain_deferred_releases();
    auto drain_on_exit = util::scope_exit{[]() noexcept {
        if (Py_IsInitialized() && GilScope::is_held()) {
            Object::drain_deferred_releases();
        }
    }};

    auto inputs = details::GraphRunInputs{definition.signature(), definition.wiring_parameter_types(), fixed_values,
                                          positional_values, named_values};
    const auto &signature = definition.signature();
    auto run = [&]() -> std::optional<WiringPoint> {
        auto acquire_gil = nb::gil_scoped_acquire{};
        auto &wiring = WiringContext::current().wiring();
        auto scope = PythonWiringScope{wiring};
        auto fixed_values = inputs.fixed_values();
        auto positional_values = inputs.positional_values();
        auto output = wire_graph(definition, nb::cast<nb::sequence>(fixed_values),
                                 nb::cast<nb::sequence>(positional_values), inputs.named_values());
        if (output.is_none()) {
            return std::nullopt;
        }
        return nb::cast<const PythonWiringPoint &>(output).get(wiring);
    };

    try {
        const auto options = hg::GraphRunOptions{
            .services = service_catalogue != nullptr ? &service_catalogue->catalogue() : nullptr,
            .recorder = recorder != nullptr ? std::optional<EvaluationProfiler::Recorder>{*recorder} : std::nullopt,
            .engine = engine,
            .capture_output = capture_output,
            .start_time = start_time,
            .stop_time = stop_time,
            .run_time = run_time,
            .stop_token = stop_token.value_or(std::stop_token{}),
            .periodic_callback = python_periodic_callback(),
        };
        auto results = [&] {
            auto release_gil = nb::gil_scoped_release{};
            return hg::run_graph(run, options);
        }();
        if (!capture_output || !signature.has_output()) {
            return nb::none();
        }
        return details::GraphRunOutputs{results}.to_python(inputs.input_length());
    } catch (const WiringError &error) {
        details::rethrow_python_error(error);
    }
}

nb::dict profiler_stats(EvaluationProfilerStats stats) {
    auto result = nb::dict{};
    result["evaluations"] = stats.evaluations;
    result["checkpoint_ticks"] = stats.checkpoint_ticks;
    return result;
}

nb::dict profiler_cycle_stats(EvaluationProfilerCycleStats stats) {
    auto result = nb::dict{};
    result["cycles"] = stats.cycles;
    result["total_nanoseconds"] = stats.total_nanoseconds;
    result["min_nanoseconds"] = stats.min_nanoseconds;
    result["max_nanoseconds"] = stats.max_nanoseconds;
    return result;
}

nb::dict profiler_graph(const EvaluationProfilerGraph &graph) {
    auto result = nb::dict{};
    result["graph_id"] = graph.graph_id.value;
    result["parent_graph_id"] = graph.parent_graph_id.value;
    result["owner_node_index"] = graph.owner_node_index;
    result["node_count"] = graph.node_count;
    result["evaluations"] = graph.totals.evaluations;
    result["checkpoint_ticks"] = graph.totals.checkpoint_ticks;
    result["active"] = graph.active;
    if (graph.label) {
        result["label"] = scalar_conversions().to_python(graph.label->view());
    } else {
        result["label"] = nb::none();
    }
    if (graph.last_updated) {
        result["last_updated"] = nb::cast(*graph.last_updated);
    } else {
        result["last_updated"] = nb::none();
    }
    return result;
}

nb::dict profiler_node_period(EvaluationProfilerNodePeriod period) {
    auto result = nb::dict{};
    result["node_index"] = period.node_index;
    result["evaluations"] = period.totals.evaluations;
    result["checkpoint_ticks"] = period.totals.checkpoint_ticks;
    return result;
}

nb::dict profiler_outer_period(EvaluationProfilerCyclePeriod period) {
    auto result = nb::dict{};
    result["start"] = nb::cast(period.start);
    result["timing"] = profiler_cycle_stats(period.timing);
    return result;
}

nb::object wire_node(const PythonNodeDefinition &definition, nb::sequence fixed_values, nb::sequence positional_values,
                     nb::dict named_values) {
    details::activate_contexts();
    auto &wiring = WiringContext::current().wiring();
    auto temporary_memory = std::pmr::unsynchronized_pool_resource{};
    auto memory = allocator{temporary_memory};
    auto arguments = details::wiring_arguments(definition.signature(), fixed_values, positional_values, named_values,
                                               memory, wiring, definition.wiring_parameter_types());

    const auto scope = PythonWiringScope::current();
    auto *node_template = scope->node_template(definition.identity());
    if (node_template == nullptr) {
        auto retained =
            std::make_unique<RuntimeSignatureNodeTemplate<PythonNodeDefinition>>(definition.retain_function());
        node_template = &wiring.own_node_template(std::move(retained));
        scope->add_node_template(definition.identity(), *node_template);
    }

    try {
        const auto result =
            static_cast<const WiringTemplate &>(*node_template)(std::span<const WiringArgument>{arguments});
        return result ? nb::cast(PythonWiringPoint{*result, PythonWiringScope::current()}) : nb::none();
    } catch (nb::python_error &) {
        throw;
    } catch (const TypeResolutionError &error) {
        auto message = std::string{"cannot wire Python node: "} + error.what() + " for argument '" +
                       std::string{error.subject().text()} + "'";
        if (error.expected() != nullptr && error.supplied() != nullptr) {
            message += " (expected ";
            error.expected()->format_name(message);
            message += ", received ";
            error.supplied()->format_name(message);
            message += ')';
        }
        throw std::invalid_argument{std::move(message)};
    } catch (const std::exception &error) {
        throw std::invalid_argument{std::string{"cannot wire Python node: "} + error.what()};
    }
}

nb::object wire_graph(const PythonGraphDefinition &definition, nb::sequence fixed_values,
                      nb::sequence positional_values, nb::dict named_values) {
    details::activate_contexts();
    auto &wiring = WiringContext::current().wiring();
    auto temporary_memory = std::pmr::unsynchronized_pool_resource{};
    auto memory = allocator{temporary_memory};
    auto arguments = details::wiring_arguments(definition.signature(), fixed_values, positional_values, named_values,
                                               memory, wiring, definition.wiring_parameter_types());

    try {
        const auto result = static_cast<const WiringTemplate &>(definition)(std::span<const WiringArgument>{arguments});
        return result ? nb::cast(PythonWiringPoint{*result, PythonWiringScope::current()}) : nb::none();
    } catch (nb::python_error &) {
        throw;
    } catch (const TypeResolutionError &error) {
        auto message = std::string{"cannot wire Python graph: "} + error.what() + " for argument '" +
                       std::string{error.subject().text()} + "'";
        if (error.expected() != nullptr && error.supplied() != nullptr) {
            message += " (expected ";
            error.expected()->format_name(message);
            message += ", received ";
            error.supplied()->format_name(message);
            message += ')';
        }
        throw std::invalid_argument{std::move(message)};
    } catch (const WiringError &error) {
        if (details::has_python_error(error)) {
            details::rethrow_python_error(error);
        }
        throw std::invalid_argument{std::string{"cannot wire Python graph: "} + error.what()};
    } catch (const std::exception &error) {
        throw std::invalid_argument{std::string{"cannot wire Python graph: "} + error.what()};
    }
}

} // namespace

ServiceCatalogue &service_catalogue(nb::handle catalogue) {
    return nb::cast<PythonServiceCatalogue &>(catalogue).catalogue();
}

void export_service(nb::handle python_service, const ServiceDefinition &service) {
    if (!nb::hasattr(python_service, "_native_definition")) {
        throw std::invalid_argument{"native service registration requires a Python service declaration"};
    }
    const auto definition = nb::getattr(python_service, "_native_definition");
    if (!nb::isinstance<PythonServiceDefinition>(definition)) {
        throw std::invalid_argument{"native service registration requires a Python service declaration"};
    }
    nb::cast<PythonServiceDefinition &>(definition).bind_native_service(service);
}

const ServiceDefinition &service_definition(nb::handle python_service) {
    if (!nb::hasattr(python_service, "_native_definition")) {
        throw std::invalid_argument{"native service wiring requires a Python service declaration"};
    }
    const auto definition = nb::getattr(python_service, "_native_definition");
    if (!nb::isinstance<PythonServiceDefinition>(definition)) {
        throw std::invalid_argument{"native service wiring requires a Python service declaration"};
    }
    return nb::cast<const PythonServiceDefinition &>(definition).service();
}

void export_schema(nb::handle python_type, const Schema &time_series_schema, const Schema *scalar_schema) {
    if (!PyType_Check(python_type.ptr())) {
        throw std::invalid_argument{"a native schema registration requires a Python type"};
    }

    const auto hgraph_package = nb::module_::import_("hgraph");
    const auto class_dict = nb::getattr(python_type, "__dict__");
    const auto get_class_attribute = nb::getattr(class_dict, "get");
    const auto time_series_binding = get_class_attribute("_native_time_series_schema", nb::none());
    const auto scalar_binding = get_class_attribute("_native_schema", nb::none());
    const auto check_binding = [](nb::handle binding, const Schema &schema) {
        if (binding.is_none()) {
            return;
        }
        if (!nb::isinstance<TypeDescriptor>(binding) ||
            nb::cast<const TypeDescriptor &>(binding).schema() != &schema) {
            throw std::invalid_argument{"a Python class already has a different native schema binding"};
        }
    };
    check_binding(time_series_binding, time_series_schema);
    if (scalar_schema != nullptr) {
        check_binding(scalar_binding, *scalar_schema);
    }
    const auto *effective_scalar_schema = scalar_schema;
    const ScalarType *native_bundle_type = nullptr;
    if (effective_scalar_schema == nullptr && !scalar_binding.is_none() &&
        nb::isinstance<TypeDescriptor>(scalar_binding)) {
        effective_scalar_schema = nb::cast<const TypeDescriptor &>(scalar_binding).schema();
    }

    if (scalar_schema != nullptr) {
        native_bundle_type = &scalar_conversions().add_python_schema(python_type, *scalar_schema);
        if (scalar_binding.is_none()) {
            nb::setattr(python_type, "_native_schema", nb::cast(TypeDescriptor{*scalar_schema}));
        }
    }
    if (time_series_binding.is_none()) {
        nb::setattr(python_type, "_native_time_series_schema", nb::cast(TypeDescriptor{time_series_schema}));
    }

    const auto &metadata_schema = effective_scalar_schema != nullptr ? *effective_scalar_schema : time_series_schema;
    auto field_names = nb::list{};
    auto optional_fields = nb::dict{};
    auto bundle_compatible = effective_scalar_schema != nullptr;
    for (const auto &field : metadata_schema.fields()) {
        const auto field_name = field.name.text();
        const auto name = nb::str{field_name.data(), field_name.size()};
        field_names.append(name);
        optional_fields[name] = nb::bool_{field.optional};
        bundle_compatible = bundle_compatible && field.type->is_scalar();
    }
    const auto field_name_tuple = nb::tuple{field_names};
    nb::setattr(python_type, "_schema_field_names", field_name_tuple);
    nb::setattr(python_type, "_schema_optional_fields", optional_fields);
    nb::setattr(python_type, "_bundle_compatible", nb::bool_{bundle_compatible});

    if (bundle_compatible && effective_scalar_schema != nullptr &&
        PyMapping_HasKeyString(class_dict.ptr(), "_native_bundle_type") == 0) {
        if (native_bundle_type == nullptr) {
            native_bundle_type = &scalar_conversions().add_python_schema(python_type, *effective_scalar_schema);
        }
        nb::setattr(python_type, "_native_bundle_type", nb::cast(TypeDescriptor{*native_bundle_type}));
    }

    if (effective_scalar_schema != nullptr && PyMapping_HasKeyString(class_dict.ptr(), "__init__") == 0) {
        const auto schema_constructor = hgraph_package.attr("_schema_constructor");
        nb::setattr(python_type, "__init__", schema_constructor(field_name_tuple, optional_fields));
    }

    const auto *time_series_identity = std::get_if<TemplateSchemaIdentity>(&time_series_schema.identity());
    if (effective_scalar_schema == nullptr && time_series_identity != nullptr && !time_series_schema.is_resolved()) {
        hgraph_package.attr("_register_native_schema_template")(python_type, time_series_identity->arguments.size());
    }
}

const Type &details::python_type_argument(nb::handle value) {
    if (nb::isinstance<TypeDescriptor>(value)) {
        return nb::cast<const TypeDescriptor &>(value).type();
    }
    return scalar_conversions().type_from_python(value);
}

void bind_core(nb::module_ &module) {
    if (!nb::register_module(module)) {
        nb::raise_python_error();
    }

    bind_bytes_exporter(module);
    details::register_python_object_operators();

    nb::enum_<TimeSeriesGuarantee>(module, "_TimeSeriesGuarantee")
        .value("ordinary", TimeSeriesGuarantee::ordinary)
        .value("deduplicated", TimeSeriesGuarantee::deduplicated)
        .value("final", TimeSeriesGuarantee::final)
        .value("const_", TimeSeriesGuarantee::const_);

    nb::enum_<EvaluationEngine>(module, "EvaluationEngine")
        .value("simulation", EvaluationEngine::simulation)
        .value("realtime", EvaluationEngine::realtime);

    nb::class_<std::stop_token>(module, "StopToken")
        .def(nb::init<>())
        .def("stop_requested", &std::stop_token::stop_requested);

    nb::class_<std::stop_source>(module, "StopSource")
        .def(nb::init<>())
        .def("get_token", &std::stop_source::get_token)
        .def("request_stop", &std::stop_source::request_stop)
        .def("stop_requested", &std::stop_source::stop_requested);

    module.def("version", [] { return std::string{hg::version()}; });
    nb::class_<PythonServiceDefinition>(module, "_PythonServiceDefinition");
    nb::class_<PythonFeedbackServiceImplementation>(module, "_PythonFeedbackServiceImplementation");
    nb::class_<PythonServiceCatalogue>(module, "_ServiceCatalogue").def(nb::init<>());
    nb::class_<PythonMultiserviceRegistration>(module, "_MultiserviceRegistration");
    module.def("_scalar_type",
               [](nb::handle value) { return TypeDescriptor{scalar_conversions().type_from_python(value)}; });
    module.def("_scalar_variable_type", [](std::string name, const std::vector<TypeDescriptor> &alternatives) {
        auto scalar_alternatives = std::vector<const ScalarType *>{};
        scalar_alternatives.reserve(alternatives.size());
        for (const auto &alternative : alternatives) {
            const auto *scalar = type_cast<ScalarType>(&alternative.type());
            if (scalar == nullptr) {
                throw std::invalid_argument{"a scalar TypeVar requires scalar bounds or constraints"};
            }
            scalar_alternatives.push_back(scalar);
        }

        const auto &variable = TypeRegistry::instance().register_owned(
            std::make_unique<TypeVariableType<ScalarType>>(util::symbol{name}, std::move(scalar_alternatives)));
        return TypeDescriptor{variable};
    });
    module.def("_time_series_variable_type", [](std::string name) {
        const auto &variable = TypeRegistry::instance().register_owned(
            std::make_unique<TypeVariableType<TimeSeriesType>>(util::symbol{name}));
        return TypeDescriptor{variable};
    });
    module.def("_dict_scalar_type", [](const TypeDescriptor &key_value, const TypeDescriptor &mapped_value) {
        const auto *key = type_cast<ScalarType>(&key_value.type());
        const auto *mapped = type_cast<ScalarType>(&mapped_value.type());
        if (key == nullptr || mapped == nullptr) {
            throw std::invalid_argument{"dict[K, V] requires scalar key and value annotations"};
        }
        return TypeDescriptor{dict_scalar_type(*key, *mapped)};
    });
    module.def("_list_scalar_type", [](const TypeDescriptor &item_value) {
        if (item_value.accepts_absent_scalar()) {
            throw std::invalid_argument{"Optional[...] cannot be used as a list item type"};
        }
        const auto *item = type_cast<ScalarType>(&item_value.type());
        if (item == nullptr) {
            throw std::invalid_argument{"list[T] requires a scalar item annotation"};
        }
        if (item->is_resolved()) {
            return TypeDescriptor{list_scalar_type(*item)};
        }
        const auto &type = TypeRegistry::instance().register_owned(std::make_unique<GenericListScalarType>(*item));
        return TypeDescriptor{type};
    });
    module.def("_set_scalar_type", [](const TypeDescriptor &item_value) {
        if (item_value.accepts_absent_scalar()) {
            throw std::invalid_argument{"Optional[...] cannot be used as a set item type"};
        }
        const auto *item = type_cast<ScalarType>(&item_value.type());
        if (item == nullptr) {
            throw std::invalid_argument{"frozenset[T] requires a scalar item annotation"};
        }
        if (item->is_resolved()) {
            return TypeDescriptor{set_scalar_type(*item)};
        }
        const auto &type = TypeRegistry::instance().register_owned(std::make_unique<GenericSetScalarType>(*item));
        return TypeDescriptor{type};
    });
    module.def("_tuple_scalar_type", [](std::vector<TypeDescriptor> item_values) {
        auto item_types = std::vector<const ScalarType *>{};
        item_types.reserve(item_values.size());
        auto is_resolved = true;
        for (const auto &item_value : item_values) {
            if (item_value.accepts_absent_scalar()) {
                throw std::invalid_argument{"fixed tuple annotations do not support optional items"};
            }
            const auto *item = type_cast<ScalarType>(&item_value.type());
            if (item == nullptr) {
                throw std::invalid_argument{"fixed tuple annotations require scalar item annotations"};
            }
            item_types.push_back(item);
            is_resolved = is_resolved && item->is_resolved();
        }
        if (is_resolved) {
            return TypeDescriptor{tuple_scalar_type(item_types)};
        }
        const auto &type = TypeRegistry::instance().register_owned(std::make_unique<GenericTupleScalarType>(
            std::move(item_types)));
        return TypeDescriptor{type};
    });
    module.def("_time_series_type", [](const TypeDescriptor &value) {
        if (value.accepts_absent_scalar()) {
            throw std::invalid_argument{"Optional[...] cannot be used inside TS[...]"};
        }
        const auto *scalar = type_cast<ScalarType>(&value.type());
        if (scalar == nullptr) {
            throw std::invalid_argument{"TS[...] requires a scalar annotation"};
        }
        if (scalar->is_resolved()) {
            return TypeDescriptor{time_series_value_type(*scalar, TimeSeriesGuarantee::ordinary)};
        }
        const auto &type = TypeRegistry::instance().register_owned(
            std::make_unique<GenericTimeSeriesValueType>(*scalar, TimeSeriesGuarantee::ordinary));
        return TypeDescriptor{type};
    });
    module.def("_reference_type", [](const TypeDescriptor &value) {
        const auto *target = type_cast<TimeSeriesType>(&value.type());
        if (target == nullptr) {
            throw std::invalid_argument{"REF[...] requires a time-series annotation"};
        }
        if (target->is_resolved()) {
            return TypeDescriptor{time_series_reference_type(*target, TimeSeriesGuarantee::ordinary)};
        }
        return TypeDescriptor{generic_time_series_reference_type(*target, TimeSeriesGuarantee::ordinary)};
    });
    module.def("_with_time_series_guarantee", [](const TypeDescriptor &value, TimeSeriesGuarantee guarantee) {
        if (!value.type().is_time_series()) {
            throw std::invalid_argument{"a time-series guarantee requires a time-series annotation"};
        }

        const auto *time_series = type_cast<TimeSeriesType>(&value.type());
        const auto minimum = value.minimum_guarantee()
                                 ? strongest(*value.minimum_guarantee(), guarantee)
                                 : guarantee;
        const auto &annotated_type = time_series->is_resolved()
                                         ? time_series->with_guarantee(minimum)
                                         : TypeRegistry::instance().register_owned(
                                               generic_time_series_type(*time_series, minimum));
        return TypeDescriptor{annotated_type, value.accepts_absent_scalar(), minimum, value.valid_items(),
                              value.context()};
    });
    module.def("_with_valid_items", [](const TypeDescriptor &value) {
        if (type_cast<TimeSeriesDictionaryType>(&value.type()) == nullptr) {
            throw std::invalid_argument{"hgraph.valid_items requires a TSD input annotation"};
        }
        return TypeDescriptor{value.type(), value.accepts_absent_scalar(), value.minimum_guarantee(), true,
                              value.context()};
    });
    module.def("_with_context_input", [](const TypeDescriptor &value) {
        if (!value.type().is_time_series()) {
            throw std::invalid_argument{"hgraph.CONTEXT requires a TS[...] annotation"};
        }
        return TypeDescriptor{value.type(), value.accepts_absent_scalar(), value.minimum_guarantee(),
                              value.valid_items(), true};
    });
    module.def("_time_series_set_type", [](const TypeDescriptor &value) {
        const auto *item = type_cast<ScalarType>(&value.type());
        if (item == nullptr) {
            throw std::invalid_argument{"TSS[...] requires a scalar annotation"};
        }
        if (item->is_resolved()) {
            return TypeDescriptor{time_series_set_type(*item, TimeSeriesGuarantee::ordinary)};
        }
        const auto &type = TypeRegistry::instance().register_owned(
            std::make_unique<GenericTimeSeriesSetType>(*item, TimeSeriesGuarantee::ordinary));
        return TypeDescriptor{type};
    });
    module.def("_time_series_list_type", [](const TypeDescriptor &value, std::size_t size) {
        const auto *item = type_cast<TimeSeriesType>(&value.type());
        if (item == nullptr) {
            throw std::invalid_argument{"TSL[...] requires a time-series item annotation"};
        }
        if (item->is_resolved()) {
            return TypeDescriptor{time_series_list_type(*item, size, TimeSeriesGuarantee::ordinary)};
        }
        const auto &type = TypeRegistry::instance().register_owned(
            std::make_unique<GenericTimeSeriesListType>(*item, size, TimeSeriesGuarantee::ordinary));
        return TypeDescriptor{type};
    });
    module.def("_variadic_time_series_list_type", [](const TypeDescriptor &value) {
        const auto *item = type_cast<TimeSeriesType>(&value.type());
        if (item == nullptr) {
            throw std::invalid_argument{"TSL[..., SIZE] requires a time-series item annotation"};
        }
        const auto &size = VariableRegistry::instance().register_owned(
            std::make_unique<SizeVariable>(util::symbol{"SIZE"}));
        const auto &type = TypeRegistry::instance().register_owned(
            std::make_unique<GenericTimeSeriesListType>(*item, size, TimeSeriesGuarantee::ordinary));
        return TypeDescriptor{type};
    });
    module.def("_time_series_dict_type", [](const TypeDescriptor &key_value, const TypeDescriptor &item_value) {
        const auto *key = type_cast<ScalarType>(&key_value.type());
        const auto *item = type_cast<TimeSeriesType>(&item_value.type());
        if (key == nullptr || item == nullptr) {
            throw std::invalid_argument{"TSD[...] requires a scalar key and a time-series item annotation"};
        }
        if (key->is_resolved() && item->is_resolved()) {
            return TypeDescriptor{time_series_dictionary_type(*key, *item, TimeSeriesGuarantee::ordinary)};
        }

        const auto &key_set = key->is_resolved()
                                  ? time_series_set_type(*key, TimeSeriesGuarantee::ordinary)
                                  : static_cast<const TimeSeriesSetType &>(TypeRegistry::instance().register_owned(
                                        std::make_unique<GenericTimeSeriesSetType>(*key,
                                                                                   TimeSeriesGuarantee::ordinary)));
        const auto &type = TypeRegistry::instance().register_owned(std::make_unique<GenericTimeSeriesDictionaryType>(
            *key, *item, key_set, TimeSeriesGuarantee::ordinary));
        return TypeDescriptor{type};
    });
    module.def("_make_schema", [](std::string name, std::string qualified_name,
                                   std::optional<TypeDescriptor> base_scalar,
                                   std::optional<TypeDescriptor> base_time_series,
                                   const std::vector<std::pair<std::string, nb::object>> &fields,
                                   const std::vector<TypeDescriptor> &template_arguments) {
        const auto *scalar_base = base_scalar ? base_scalar->schema() : nullptr;
        const auto *time_series_base = base_time_series ? base_time_series->schema() : nullptr;
        if ((base_scalar && scalar_base == nullptr) || (base_time_series && time_series_base == nullptr)) {
            throw std::invalid_argument{"a Python schema base must be a schema declaration"};
        }

        const auto declaration_id = new_runtime_schema_id();
        auto identity = SchemaIdentity{declaration_id};
        if (!template_arguments.empty()) {
            auto arguments = std::vector<const Type *>{};
            arguments.reserve(template_arguments.size());
            for (const auto &argument : template_arguments) {
                arguments.push_back(&argument.type());
            }
            identity = TemplateSchemaIdentity{declaration_id, std::move(arguments)};
        }
        const auto name_symbol = util::symbol{name};
        const auto qualified_name_symbol = util::symbol{qualified_name};
        auto registration = SchemaRegistration{};
        const auto has_recursive_field = std::ranges::any_of(fields, [](const auto &field) {
            return !nb::isinstance<TypeDescriptor>(field.second);
        });
        auto scalar_schema = static_cast<Schema *>(nullptr);
        auto time_series_schema = static_cast<Schema *>(nullptr);
        if (has_recursive_field) {
            scalar_schema = &registration.reserve_schema(name_symbol, identity, scalar_base, {}, qualified_name_symbol);
            time_series_schema = &registration.reserve_schema(name_symbol, identity, time_series_base, {},
                                                               qualified_name_symbol);
        }
        auto recursive_scalar = static_cast<const ScalarType *>(nullptr);
        if (has_recursive_field) {
            recursive_scalar = &hierarchical_scalar_type(*scalar_schema);
        }

        auto scalar_fields = std::vector<SchemaField>{};
        auto time_series_fields = std::vector<SchemaField>{};
        scalar_fields.reserve(fields.size());
        time_series_fields.reserve(fields.size());
        for (const auto &[field_name, field_value] : fields) {
            if (!nb::isinstance<TypeDescriptor>(field_value)) {
                if (recursive_scalar == nullptr || (field_value.ptr() != Py_None && field_value.ptr() != Py_Ellipsis)) {
                    throw std::invalid_argument{"a recursive Python schema field must be the schema itself"};
                }
                const auto optional = field_value.ptr() == Py_None;
                scalar_fields.push_back({util::symbol{field_name}, recursive_scalar, optional});
                const auto &projected_type = registration.register_owned(
                    std::make_unique<GenericTimeSeriesValueType>(*recursive_scalar, TimeSeriesGuarantee::ordinary));
                time_series_fields.push_back({util::symbol{field_name}, &projected_type, false});
                continue;
            }
            const auto &field_type = nb::cast<const TypeDescriptor &>(field_value);
            const auto *scalar = type_cast<ScalarType>(&field_type.type());
            const auto *time_series = type_cast<TimeSeriesType>(&field_type.type());
            if (scalar != nullptr) {
                scalar_fields.push_back({util::symbol{field_name}, scalar, field_type.accepts_absent_scalar()});
                const auto &projected_type = scalar->is_resolved()
                                                 ? static_cast<const Type &>(time_series_value_type(
                                                       *scalar, TimeSeriesGuarantee::ordinary))
                                                 : static_cast<const Type &>(TypeRegistry::instance().register_owned(
                                                       std::make_unique<GenericTimeSeriesValueType>(
                                                           *scalar, TimeSeriesGuarantee::ordinary)));
                time_series_fields.push_back({util::symbol{field_name}, &projected_type, false});
                continue;
            }
            if (time_series == nullptr || field_type.accepts_absent_scalar()) {
                throw std::invalid_argument{"a Python schema field must be a scalar or time-series type"};
            }
            scalar_fields.push_back({util::symbol{field_name}, time_series, false});
            time_series_fields.push_back({util::symbol{field_name}, time_series, false});
        }

        if (has_recursive_field) {
            scalar_schema->finalize(scalar_fields);
            time_series_schema->finalize(time_series_fields);
            registration.commit();
        } else {
            const auto &final_scalar_schema = schema(name_symbol, identity, scalar_base, scalar_fields, {},
                                                     qualified_name_symbol);
            const auto &final_time_series_schema = schema(name_symbol, identity, time_series_base, time_series_fields,
                                                          {}, qualified_name_symbol);
            registration.commit();
            return std::pair{TypeDescriptor{final_scalar_schema}, TypeDescriptor{final_time_series_schema}};
        }
        return std::pair{TypeDescriptor{*scalar_schema}, TypeDescriptor{*time_series_schema}};
    });
    module.def("_register_python_schema", [](nb::handle python_type, const TypeDescriptor &schema_type) {
        const auto *schema = schema_type.schema();
        if (schema == nullptr) {
            throw std::invalid_argument{"Bundle[...] requires a schema declaration"};
        }
        return TypeDescriptor{scalar_conversions().add_python_schema(python_type, *schema)};
    });
    module.def("_register_python_schema_template", [](nb::handle python_type, const TypeDescriptor &scalar_type,
                                                       const TypeDescriptor &time_series_type) {
        const auto *scalar_schema = scalar_type.schema();
        const auto *time_series_schema = time_series_type.schema();
        if (scalar_schema == nullptr || time_series_schema == nullptr) {
            throw std::invalid_argument{"a Python schema template requires scalar and time-series schemas"};
        }
        scalar_conversions().add_python_schema_template(python_type, *scalar_schema, *time_series_schema);
    });
    module.def("_specialize_python_schema", [](nb::handle origin, const std::vector<TypeDescriptor> &arguments) {
        const auto scalar_type = nb::getattr(origin, "_native_schema", nb::none());
        const auto time_series_type = nb::getattr(origin, "_native_time_series_schema");
        if ((!scalar_type.is_none() && !nb::isinstance<TypeDescriptor>(scalar_type)) ||
            !nb::isinstance<TypeDescriptor>(time_series_type)) {
            throw nb::type_error("generic schema specialization requires an exported schema origin");
        }

        const auto *scalar_template =
            scalar_type.is_none() ? nullptr : nb::cast<const TypeDescriptor &>(scalar_type).schema();
        const auto *time_series_template = nb::cast<const TypeDescriptor &>(time_series_type).schema();
        if ((scalar_template == nullptr && !scalar_type.is_none()) || time_series_template == nullptr) {
            throw nb::type_error("generic schema specialization requires schema descriptors");
        }

        const auto [scalar_schema, time_series_schema] =
            resolve_python_schema_template(scalar_template, *time_series_template, arguments);
        const auto hgraph = nb::module_::import_("hgraph");
        return hgraph.attr("_make_schema_specialization")(
            origin, scalar_schema == nullptr ? nb::none() : nb::cast(TypeDescriptor{*scalar_schema}),
            TypeDescriptor{time_series_schema});
    });
    module.def("_register_key_value_schema", [](nb::handle python_type) {
        const auto &bundle = static_cast<const TimeSeriesBundleType &>(TSB<operators::key_value>::type());
        export_schema(python_type, bundle.schema());
    });
    module.def("_register_if_result_schema", [](nb::handle python_type) {
        const auto &bundle = static_cast<const TimeSeriesBundleType &>(TSB<operators::if_result>::type());
        export_schema(python_type, bundle.schema());
    });
    module.def("_bundle_scalar_type", [](const TypeDescriptor &schema_type) {
        const auto *schema = schema_type.schema();
        if (schema == nullptr) {
            throw std::invalid_argument{"Bundle[...] requires a schema declaration"};
        }
        if (!schema->is_resolved()) {
            const auto &type = TypeRegistry::instance().register_owned(
                std::make_unique<GenericHierarchicalScalarType>(*schema));
            return TypeDescriptor{type};
        }
        return TypeDescriptor{hierarchical_scalar_type(*schema)};
    });
    module.def("_time_series_bundle_type", [](const TypeDescriptor &value) {
        const auto *schema = value.schema();
        if (schema == nullptr) {
            throw std::invalid_argument{"TSB[...] requires a @schema declaration"};
        }
        if (schema->is_resolved()) {
            return TypeDescriptor{time_series_bundle_type(*schema, TimeSeriesGuarantee::ordinary)};
        }
        const auto &type = TypeRegistry::instance().register_owned(
            std::make_unique<GenericTimeSeriesBundleType>(*schema, TimeSeriesGuarantee::ordinary));
        return TypeDescriptor{type};
    });
    module.def("_variadic_time_series_bundle_type", [] {
        const auto &schema = TypeRegistry::instance().register_owned(
            std::make_unique<TypeVariableType<SchemaType>>(util::symbol{"TS_SCHEMA"}));
        const auto &type = TypeRegistry::instance().register_owned(
            std::make_unique<GenericTimeSeriesBundleType>(schema, TimeSeriesGuarantee::ordinary));
        return TypeDescriptor{type};
    });
    module.def("_optional_type", [](const TypeDescriptor &value) {
        if (value.type().is_time_series() || !value.type().is_scalar()) {
            throw std::invalid_argument{"Optional[...] currently applies only to scalar node inputs"};
        }
        return TypeDescriptor{value.type(), true};
    });
    module.def("_node_input_type", [](const TypeDescriptor &value) {
        if (type_cast<ScalarType>(&value.type()) == nullptr) {
            throw std::invalid_argument{"Python @node inputs require scalar annotations"};
        }
        return TypeDescriptor{value, true};
    });
    module.def("_make_node", [](std::string name, const std::vector<PythonParameter> &parameters,
                                std::optional<TypeDescriptor> output, std::optional<nb::object> evaluation,
                                std::optional<nb::object> start, std::optional<nb::object> stop,
                                std::optional<nb::object> invalidation,
                                bool schedule_on_start, bool pass_time_series_values,
                                const std::vector<std::pair<std::string, std::size_t>> &evaluation_arguments,
                                const std::vector<std::pair<std::string, std::size_t>> &start_arguments,
                                const std::vector<std::pair<std::string, std::size_t>> &stop_arguments,
                                const std::vector<std::pair<std::string, std::size_t>> &invalidation_arguments,
                                std::optional<nb::object> state_factory, bool generator, QueueMode queue_mode,
                                std::optional<std::vector<std::size_t>> active_parameters,
                                std::optional<std::vector<std::size_t>> valid_parameters,
                                std::vector<std::size_t> all_valid_parameters) {
        const auto callback = [](const std::optional<nb::object> &function,
                                 const std::vector<std::pair<std::string, std::size_t>> &arguments) {
            auto result = PythonNodeDefinition::CallbackDefinition{};
            if (function.has_value() && !function->is_none()) {
                result.function = *function;
            }
            for (const auto &[name, index] : arguments) {
                if (index > std::numeric_limits<std::uint32_t>::max()) {
                    throw std::invalid_argument{"Python node callback input index exceeds the compiled input limit"};
                }
                auto parameter = PythonNodeDefinition::CallbackParameter{};
                if (name == "input") {
                    parameter = PythonNodeDefinition::CallbackParameter::input;
                } else if (name == "output") {
                    parameter = PythonNodeDefinition::CallbackParameter::output;
                } else if (name == "evaluation_clock") {
                    parameter = PythonNodeDefinition::CallbackParameter::evaluation_clock;
                } else if (name == "scheduler") {
                    parameter = PythonNodeDefinition::CallbackParameter::scheduler;
                } else if (name == "state") {
                    parameter = PythonNodeDefinition::CallbackParameter::state;
                } else if (name == "queue") {
                    parameter = PythonNodeDefinition::CallbackParameter::queue;
                } else {
                    throw std::invalid_argument{"invalid Python node callback parameter"};
                }
                result.arguments.push_back({parameter, static_cast<std::uint32_t>(index)});
            }
            return result;
        };
        return PythonNodeDefinition{
            make_signature(name, parameters, output, active_parameters, valid_parameters, all_valid_parameters),
            schedule_on_start, pass_time_series_values,
            callback(evaluation, evaluation_arguments), callback(start, start_arguments),
            callback(stop, stop_arguments), callback(invalidation, invalidation_arguments),
            state_factory.value_or(nb::none()), generator, queue_mode};
    });
    module.def("_make_graph", [](std::string name, const std::vector<PythonParameter> &parameters,
                                 std::optional<TypeDescriptor> output, nb::handle function,
                                 bool lift_scalar_output) {
        return PythonGraphDefinition{make_signature(name, parameters, output), function, lift_scalar_output};
    });
    module.def("_make_operator", [](const PythonGraphDefinition &prototype,
                                    const std::vector<TypeDescriptor> &type_parameters) {
        auto variables = std::vector<const Variable *>{};
        auto types = std::vector<const Type *>{};
        variables.reserve(type_parameters.size());
        types.reserve(type_parameters.size());
        for (const auto &parameter : type_parameters) {
            const auto *variable = dynamic_cast<const Variable *>(&parameter.type());
            if (variable == nullptr) {
                throw std::invalid_argument{"operator type parameters must be Python TypeVars"};
            }
            variables.push_back(variable);
            types.push_back(&parameter.type());
        }
        auto operation = std::make_shared<Operator>(prototype.default_signature(), variables);
        return details::PythonOperator{std::move(operation), types};
    });
    module.def("_make_service", &make_service, "name"_a, "kind"_a, "parameters"_a, "output"_a);
    module.def("_make_service_catalogue", [] { return PythonServiceCatalogue{}; });
    module.def("_wire_service", [](const PythonServiceDefinition &definition, nb::sequence arguments) {
        return definition.wire(arguments);
    });
    module.def("_service_client_id", [] {
        return nb::cast(PythonWiringPoint{static_cast<WiringPoint>(service_client_id()),
                                          PythonWiringScope::current()});
    });
    module.def("_service_client_requests",
               [](const PythonServiceDefinition &definition, nb::handle client_id, nb::sequence arguments) {
                   definition.client_requests(client_id, arguments);
               });
    module.def("_service_client_replies",
               [](const PythonServiceDefinition &definition, nb::handle client_id, nb::sequence arguments) {
                   return definition.client_replies(client_id, arguments);
               });
    module.def("_service_implementation_requests",
               [](const PythonServiceDefinition &definition, nb::sequence positional, nb::dict named) {
                   return definition.implementation_requests(positional, named);
               });
    module.def("_service_implementation_replies",
               [](const PythonServiceDefinition &definition, nb::handle reply, nb::sequence positional,
                  nb::dict named) { definition.implementation_replies(reply, positional, named); });
    module.def("_feedback_service_implementation", [](const PythonServiceDefinition &service,
                                                       const PythonGraphDefinition &implementation) {
        return PythonFeedbackServiceImplementation{
            service.service(), std::make_shared<const PythonGraphDefinition>(implementation)};
    });
    module.def("_register_service_impl",
               [](PythonServiceCatalogue &catalogue, nb::handle service, nb::handle implementation,
                  nb::sequence positional, nb::dict named) {
                   const auto &service_definition =
                       nb::cast<const PythonServiceDefinition &>(nb::getattr(service, "_native_definition"));
                   const auto graph = nb::getattr(implementation, "_native_definition");
                   if (nb::isinstance<PythonGraphDefinition>(graph)) {
                       catalogue.register_impl(service_definition, nb::cast<const PythonGraphDefinition &>(graph),
                                               service, implementation, positional, named);
                       return;
                   }
                   if (nb::isinstance<PythonFeedbackServiceImplementation>(graph)) {
                       const auto &definition = nb::cast<const PythonFeedbackServiceImplementation &>(graph);
                       catalogue.register_impl(service_definition, definition.graph(), service,
                                               implementation, positional, named);
                       return;
                   }
                   throw std::invalid_argument{"register_impl expects a Python graph or feedback implementation"};
               });
    module.def("_register_multiservice",
               [](PythonServiceCatalogue &catalogue, nb::handle implementation, nb::sequence positional,
                  nb::dict named) {
                   const auto &graph_definition =
                       nb::cast<const PythonGraphDefinition &>(nb::getattr(implementation, "_native_definition"));
                   return catalogue.register_multiservice(graph_definition, implementation, positional, named);
               });
    module.def("_register_multiservice_impl",
               [](PythonServiceCatalogue &catalogue, PythonMultiserviceRegistration &registration,
                  nb::handle service, nb::dict named) {
                   const auto &service_definition =
                       nb::cast<const PythonServiceDefinition &>(nb::getattr(service, "_native_definition"));
                   catalogue.register_multiservice_impl(registration, service_definition, service, named);
               });
    module.def("_wire_node", &wire_node);
    module.def("_wire_graph", &wire_graph);
    module.def("_specialize_graph", [](const PythonGraphDefinition &definition, nb::sequence input_types) {
        auto resolved_input_types = std::vector<const Type *>{};
        resolved_input_types.reserve(nb::len(input_types));
        for (auto index = std::size_t{}; index < nb::len(input_types); ++index) {
            const auto &type = details::python_type_argument(input_types[index]);
            if (!type.is_resolved()) {
                throw std::invalid_argument{"graph specialization requires fully resolved input types"};
            }
            resolved_input_types.push_back(&type);
        }

        try {
            return definition.specialize(resolved_input_types);
        } catch (const TypeResolutionError &error) {
            throw std::invalid_argument{std::string{"cannot specialize Python graph: "} + error.what()};
        }
    });
    nb::class_<EvaluationProfiler::Recorder>(module, "EvaluationProfilerRecorder");

    nb::class_<EvaluationProfiler>(module, "EvaluationProfiler")
        .def(nb::new_([](std::chrono::microseconds node_period, std::size_t retained_node_periods,
                         std::chrono::microseconds outer_period, std::size_t retained_outer_periods) {
                 auto config = EvaluationProfilerConfig{};
                 config.node_period = node_period;
                 config.retained_node_periods = retained_node_periods;
                 config.outer_period = outer_period;
                 config.retained_outer_periods = retained_outer_periods;
                 return new EvaluationProfiler(config);
             }),
             "node_period"_a = std::chrono::minutes{1}, "retained_node_periods"_a = 30,
             "outer_period"_a = std::chrono::seconds{1}, "retained_outer_periods"_a = 24 * 60 * 60)
        .def("recorder", &EvaluationProfiler::recorder, nb::keep_alive<0, 1>())
        .def("root_graph_id", [](const EvaluationProfiler &profiler) -> nb::object {
            const auto id = profiler.root_graph_id();
            if (!id) {
                return nb::none();
            }
            return nb::int_(id->value);
        })
        .def("graph_ids", [](const EvaluationProfiler &profiler) {
            auto result = nb::list{};
            for (const auto id : profiler.graph_ids()) {
                result.append(id.value);
            }
            return result;
        })
        .def("graph", [](const EvaluationProfiler &profiler, std::uint64_t graph_id) -> nb::object {
            const auto *value = profiler.graph(GraphInstanceId{graph_id});
            if (value == nullptr) {
                return nb::none();
            }
            return profiler_graph(*value);
        })
        .def("node_period_starts", [](const EvaluationProfiler &profiler) {
            auto result = nb::list{};
            for (const auto start : profiler.node_period_starts()) {
                result.append(nb::cast(start));
            }
            return result;
        })
        .def("node_periods", [](const EvaluationProfiler &profiler, std::uint64_t graph_id,
                                 EvaluationTime period_start) {
            auto result = nb::list{};
            for (const auto period : profiler.node_periods(GraphInstanceId{graph_id}, period_start)) {
                result.append(profiler_node_period(period));
            }
            return result;
        })
        .def("graph_period", [](const EvaluationProfiler &profiler, std::uint64_t graph_id,
                                EvaluationTime period_start) -> nb::object {
            const auto stats = profiler.graph_period(GraphInstanceId{graph_id}, period_start);
            if (!stats) {
                return nb::none();
            }
            return profiler_stats(*stats);
        })
        .def("node_period", [](const EvaluationProfiler &profiler, std::uint64_t graph_id,
                               std::uint32_t node_index, EvaluationTime period_start) -> nb::object {
            const auto stats = profiler.node_period(GraphInstanceId{graph_id}, node_index, period_start);
            if (!stats) {
                return nb::none();
            }
            return profiler_stats(*stats);
        })
        .def("outer_totals", [](const EvaluationProfiler &profiler) {
            return profiler_cycle_stats(profiler.outer_totals());
        })
        .def("outer_periods", [](const EvaluationProfiler &profiler) {
            auto result = nb::list{};
            for (const auto period : profiler.outer_periods()) {
                result.append(profiler_outer_period(period));
            }
            return result;
        })
        .def("outer_period", [](const EvaluationProfiler &profiler, EvaluationTime period_start) -> nb::object {
            const auto stats = profiler.outer_period(period_start);
            if (!stats) {
                return nb::none();
            }
            return profiler_cycle_stats(*stats);
        }, "period_start"_a)
        .def("report", &EvaluationProfiler::report, "recent_outer_periods"_a = 10);

    module.def("_run_graph", &run_graph, "definition"_a, "fixed_values"_a, "positional_values"_a,
               "named_values"_a,
               "catalogue"_a = nullptr, "recorder"_a = nullptr, "engine"_a = EvaluationEngine::simulation,
               "start_time"_a = std::nullopt, "stop_token"_a = std::nullopt,
               "stop_time"_a = std::nullopt, "run_time"_a = std::nullopt, "capture_output"_a = true);
    module.def("_register_delta_types", &details::register_delta_types);
    module.def("_scalar_conversions_address", [] { return reinterpret_cast<std::uintptr_t>(&scalar_conversions()); });
    module.def("_register_symbol_type", [](nb::handle python_type) {
        return scalar_conversions().add_python_type(python_type, symbol_type());
    });

    details::bind_operators(module);
    const auto add_operator = details::PythonOperator{operators::add};
    const auto sub_operator = details::PythonOperator{operators::sub};
    const auto mul_operator = details::PythonOperator{operators::mul};
    const auto div_operator = details::PythonOperator{operators::div};
    const auto divmod_operator = details::PythonOperator{operators::divmod};
    const auto floordiv_operator = details::PythonOperator{operators::floordiv};
    const auto mod_operator = details::PythonOperator{operators::mod};
    const auto pow_operator = details::PythonOperator{operators::pow};
    const auto round_operator = details::PythonOperator{operators::round};
    const auto pos_operator = details::PythonOperator{operators::pos};
    const auto neg_operator = details::PythonOperator{operators::neg};
    const auto abs_operator = details::PythonOperator{operators::abs};
    const auto invert_operator = details::PythonOperator{operators::invert};
    const auto eq_operator = details::PythonOperator{operators::eq};
    const auto ne_operator = details::PythonOperator{operators::ne};
    const auto lt_operator = details::PythonOperator{operators::lt};
    const auto le_operator = details::PythonOperator{operators::le};
    const auto gt_operator = details::PythonOperator{operators::gt};
    const auto ge_operator = details::PythonOperator{operators::ge};
    const auto bit_or_operator = details::PythonOperator{operators::bit_or};
    const auto bit_and_operator = details::PythonOperator{operators::bit_and};
    const auto bit_xor_operator = details::PythonOperator{operators::bit_xor};
    const auto lshift_operator = details::PythonOperator{operators::lshift};
    const auto rshift_operator = details::PythonOperator{operators::rshift};

    nb::class_<TypeDescriptor>(module, "_Type")
        .def("__eq__", [](const TypeDescriptor &left, const TypeDescriptor &right) { return left == right; },
             nb::is_operator())
        .def("__hash__", &TypeDescriptor::hash)
        .def_prop_ro("is_resolved", &TypeDescriptor::is_resolved)
        .def_prop_ro("is_time_series", [](const TypeDescriptor &value) { return value.type().is_time_series(); })
        .def_prop_ro("qualified_name", [](const TypeDescriptor &value) {
            if (value.schema() == nullptr) {
                throw nb::type_error("this type does not describe a schema");
            }
            return std::string{value.schema()->qualified_name().text()};
        })
        .def_prop_ro("declaration_qualified_name", [](const TypeDescriptor &value) {
            if (value.schema() == nullptr) {
                throw nb::type_error("this type does not describe a schema");
            }
            return std::string{value.schema()->declaration_qualified_name().text()};
        })
        .def_prop_ro("valid_items", &TypeDescriptor::valid_items)
        .def_prop_ro("context", &TypeDescriptor::context)
        .def_prop_ro("accepts_time_series_value", &TypeDescriptor::accepts_time_series_value)
        .def_prop_ro("accepts_absent_scalar", &TypeDescriptor::accepts_absent_scalar);
    nb::class_<PythonWiringPoint>(module, "WiringPoint")
        .def_prop_ro("has_output", &PythonWiringPoint::has_output)
        .def_prop_ro("type_name",
                     [](const PythonWiringPoint &point) {
                         auto result = std::string{};
                         point.type().format_name(result);
                         return result;
                     })
        .def("__bool__", [](const PythonWiringPoint &) -> bool {
            throw nb::type_error("A wiring point has no Python truth value; use 'has_output' for output presence.");
        })
        .def("_as_optional", &PythonWiringPoint::as_optional)
        .def("_as_valid_items", &PythonWiringPoint::as_valid_items)
        .def("__enter__", [](nb::object self) {
            details::enter_context(self);
            return self;
        })
        .def("__exit__", [](nb::object self, nb::object, nb::object, nb::object) {
            details::exit_context(self);
            return false;
        }, "exc_type"_a.none(), "exc_value"_a.none(), "traceback"_a.none())
        .def("__getitem__", &details::getitem)
        .def("__getattr__", [](const PythonWiringPoint &self, std::string_view name) {
            auto *operation = details::find_wiring_method(name, self.type());
            if (operation == nullptr) {
                const auto message = "'WiringPoint' object has no attribute '" + std::string{name} + "'";
                throw nb::attribute_error(message.c_str());
            }

            const auto bound_operator = details::PythonOperator{*operation};
            const auto receiver = nb::cast(self);
            return nb::cpp_function([bound_operator, receiver](nb::args positional, nb::kwargs named) {
                return bound_operator.call_with_receiver(receiver, positional, named);
            });
        })
        .def(
            "__add__",
            [add_operator](const PythonWiringPoint &self, nb::handle other) {
                return add_operator.call(nb::cast(self), other);
            },
            nb::is_operator())
        .def("__radd__",
             [add_operator](const PythonWiringPoint &self, nb::handle other) {
                 return add_operator.call(other, nb::cast(self));
             },
             nb::is_operator())
        .def("__sub__",
             [sub_operator](const PythonWiringPoint &self, nb::handle other) {
                 return sub_operator.call(nb::cast(self), other);
             },
             nb::is_operator())
        .def("__or__",
             [bit_or_operator](const PythonWiringPoint &self, nb::handle other) {
                 return bit_or_operator.call(nb::cast(self), other);
             },
             nb::is_operator())
        .def("__ror__",
             [bit_or_operator](const PythonWiringPoint &self, nb::handle other) {
                 return bit_or_operator.call(other, nb::cast(self));
             },
             nb::is_operator())
        .def("__and__",
             [bit_and_operator](const PythonWiringPoint &self, nb::handle other) {
                 return bit_and_operator.call(nb::cast(self), other);
             },
             nb::is_operator())
        .def("__rand__",
             [bit_and_operator](const PythonWiringPoint &self, nb::handle other) {
                 return bit_and_operator.call(other, nb::cast(self));
             },
             nb::is_operator())
        .def("__xor__",
             [bit_xor_operator](const PythonWiringPoint &self, nb::handle other) {
                 return bit_xor_operator.call(nb::cast(self), other);
             },
             nb::is_operator())
        .def("__rxor__",
             [bit_xor_operator](const PythonWiringPoint &self, nb::handle other) {
                 return bit_xor_operator.call(other, nb::cast(self));
             },
             nb::is_operator())
        .def("__rsub__",
             [sub_operator](const PythonWiringPoint &self, nb::handle other) {
                 return sub_operator.call(other, nb::cast(self));
             },
             nb::is_operator())
        .def("__mul__",
             [mul_operator](const PythonWiringPoint &self, nb::handle other) {
                 return mul_operator.call(nb::cast(self), other);
             },
             nb::is_operator())
        .def("__rmul__",
             [mul_operator](const PythonWiringPoint &self, nb::handle other) {
                 return mul_operator.call(other, nb::cast(self));
             },
             nb::is_operator())
        .def("__truediv__",
             [div_operator](const PythonWiringPoint &self, nb::handle other) {
                 return div_operator.call(nb::cast(self), other);
             },
             nb::is_operator())
        .def("__rtruediv__",
             [div_operator](const PythonWiringPoint &self, nb::handle other) {
                 return div_operator.call(other, nb::cast(self));
             },
             nb::is_operator())
        .def("__floordiv__",
             [floordiv_operator](const PythonWiringPoint &self, nb::handle other) {
                 return floordiv_operator.call(nb::cast(self), other);
             },
             nb::is_operator())
        .def("__rfloordiv__",
             [floordiv_operator](const PythonWiringPoint &self, nb::handle other) {
                 return floordiv_operator.call(other, nb::cast(self));
             },
             nb::is_operator())
        .def("__mod__",
             [mod_operator](const PythonWiringPoint &self, nb::handle other) {
                 return mod_operator.call(nb::cast(self), other);
             },
             nb::is_operator())
        .def("__rmod__",
             [mod_operator](const PythonWiringPoint &self, nb::handle other) {
                 return mod_operator.call(other, nb::cast(self));
             },
             nb::is_operator())
        .def("__divmod__",
             [divmod_operator](const PythonWiringPoint &self, nb::handle other) {
                 return divmod_operator.call(nb::cast(self), other);
             },
             nb::is_operator())
        .def("__rdivmod__",
             [divmod_operator](const PythonWiringPoint &self, nb::handle other) {
                 return divmod_operator.call(other, nb::cast(self));
             },
             nb::is_operator())
        .def("__lshift__",
             [lshift_operator](const PythonWiringPoint &self, nb::handle other) {
                 return lshift_operator.call(nb::cast(self), other);
             },
             nb::is_operator())
        .def("__rlshift__",
             [lshift_operator](const PythonWiringPoint &self, nb::handle other) {
                 return lshift_operator.call(other, nb::cast(self));
             },
             nb::is_operator())
        .def("__rshift__",
             [rshift_operator](const PythonWiringPoint &self, nb::handle other) {
                 return rshift_operator.call(nb::cast(self), other);
             },
             nb::is_operator())
        .def("__rrshift__",
             [rshift_operator](const PythonWiringPoint &self, nb::handle other) {
                 return rshift_operator.call(other, nb::cast(self));
             },
             nb::is_operator())
        .def("__pow__",
             [pow_operator](const PythonWiringPoint &self, nb::handle other) {
                 return pow_operator.call(nb::cast(self), other);
             },
             nb::is_operator())
        .def("__rpow__",
             [pow_operator](const PythonWiringPoint &self, nb::handle other) {
                 return pow_operator.call(other, nb::cast(self));
             },
             nb::is_operator())
        .def("__pos__", [pos_operator](const PythonWiringPoint &self) { return pos_operator.call(nb::cast(self)); },
             nb::is_operator())
        .def("__neg__", [neg_operator](const PythonWiringPoint &self) { return neg_operator.call(nb::cast(self)); },
             nb::is_operator())
        .def("__invert__",
             [invert_operator](const PythonWiringPoint &self) { return invert_operator.call(nb::cast(self)); },
             nb::is_operator())
        .def("__abs__", [abs_operator](const PythonWiringPoint &self) { return abs_operator.call(nb::cast(self)); },
             nb::is_operator())
        .def("__round__",
             [round_operator](const PythonWiringPoint &self, nb::object ndigits) {
                 if (ndigits.is_none()) {
                     return round_operator.call(nb::cast(self));
                 }
                 return round_operator.call(nb::cast(self), ndigits);
             },
             "ndigits"_a = nb::none(), nb::is_operator())
        .def("__eq__",
             [eq_operator](const PythonWiringPoint &self, nb::handle other) {
                 return eq_operator.call(nb::cast(self), other);
             },
             nb::is_operator())
        .def("__ne__",
             [ne_operator](const PythonWiringPoint &self, nb::handle other) {
                 return ne_operator.call(nb::cast(self), other);
             },
             nb::is_operator())
        .def("__lt__",
             [lt_operator](const PythonWiringPoint &self, nb::handle other) {
                 return lt_operator.call(nb::cast(self), other);
             },
             nb::is_operator())
        .def("__le__",
             [le_operator](const PythonWiringPoint &self, nb::handle other) {
                 return le_operator.call(nb::cast(self), other);
             },
             nb::is_operator())
        .def("__gt__",
             [gt_operator](const PythonWiringPoint &self, nb::handle other) {
                 return gt_operator.call(nb::cast(self), other);
             },
             nb::is_operator())
        .def("__ge__",
             [ge_operator](const PythonWiringPoint &self, nb::handle other) {
                 return ge_operator.call(nb::cast(self), other);
             },
             nb::is_operator());
    nb::class_<InputView>(module, "InputView")
        .def_prop_ro("valid", &InputView::valid)
        .def_prop_ro("modified", &InputView::modified)
        .def_prop_ro("last_modified_time", &InputView::last_modified_time);
    nb::class_<TSInput, InputView>(module, "TSInput")
        .def_prop_ro("value", &TSInput::value)
        .def_prop_ro("delta_value", &TSInput::delta_value);
    nb::class_<TSSInput, InputView>(module, "TSSInput")
        .def_prop_ro("value", &TSSInput::value)
        .def_prop_ro("delta_value", &TSSInput::delta_value)
        .def("__len__", &TSSInput::size)
        .def("__contains__", &TSSInput::contains)
        .def("__iter__", &TSSInput::iter)
        .def("added", &TSSInput::added)
        .def("removed", &TSSInput::removed)
        .def("was_added", &TSSInput::was_added)
        .def("was_removed", &TSSInput::was_removed);
    nb::class_<TSLInput, InputView>(module, "TSLInput")
        .def_prop_ro("value", &TSLInput::value)
        .def_prop_ro("delta_value", &TSLInput::delta_value)
        .def("__len__", &TSLInput::size)
        .def("__getitem__", &TSLInput::getitem)
        .def("__iter__", &TSLInput::iter)
        .def("keys", &TSLInput::keys)
        .def("values", &TSLInput::values)
        .def("items", &TSLInput::items)
        .def("modified_keys", &TSLInput::modified_keys)
        .def("modified_values", &TSLInput::modified_values)
        .def("modified_items", &TSLInput::modified_items)
        .def("valid_keys", &TSLInput::valid_keys)
        .def("valid_values", &TSLInput::valid_values)
        .def("valid_items", &TSLInput::valid_items);
    nb::class_<TSBInput, InputView>(module, "TSBInput")
        .def_prop_ro("value", &TSBInput::value)
        .def_prop_ro("delta_value", &TSBInput::delta_value)
        .def("__len__", &TSBInput::size)
        .def("__getitem__", &TSBInput::getitem)
        .def("__getattr__", &TSBInput::getattr)
        .def("keys", &TSBInput::keys)
        .def("values", &TSBInput::values)
        .def("items", &TSBInput::items)
        .def("modified_keys", &TSBInput::modified_keys)
        .def("modified_values", &TSBInput::modified_values)
        .def("modified_items", &TSBInput::modified_items)
        .def("valid_keys", &TSBInput::valid_keys)
        .def("valid_values", &TSBInput::valid_values)
        .def("valid_items", &TSBInput::valid_items);
    nb::class_<TSDInput, InputView>(module, "TSDInput")
        .def_prop_ro("value", &TSDInput::value)
        .def_prop_ro("delta_value", &TSDInput::delta_value)
        .def("__len__", &TSDInput::size)
        .def("__getitem__", &TSDInput::getitem)
        .def("__contains__", &TSDInput::contains)
        .def("__iter__", &TSDInput::iter)
        .def("get", &TSDInput::get, "key"_a, "default"_a = nb::none())
        .def_prop_ro("key_set", &TSDInput::key_set)
        .def("keys", &TSDInput::keys)
        .def("values", &TSDInput::values)
        .def("items", &TSDInput::items)
        .def("added_keys", &TSDInput::added_keys)
        .def("added_values", &TSDInput::added_values)
        .def("added_items", &TSDInput::added_items)
        .def("updated_keys", &TSDInput::updated_keys)
        .def("updated_values", &TSDInput::updated_values)
        .def("updated_items", &TSDInput::updated_items)
        .def("removed_keys", &TSDInput::removed_keys)
        .def("removed_values", &TSDInput::removed_values)
        .def("removed_items", &TSDInput::removed_items)
        .def("modified_keys", &TSDInput::modified_keys)
        .def("modified_values", &TSDInput::modified_values)
        .def("modified_items", &TSDInput::modified_items)
        .def("valid_keys", &TSDInput::valid_keys)
        .def("valid_values", &TSDInput::valid_values)
        .def("valid_items", &TSDInput::valid_items);
    nb::class_<REFInput, InputView>(module, "REFInput")
        .def_prop_ro("value", &REFInput::value)
        .def_prop_ro("delta_value", &REFInput::delta_value);
    bind_input_iterators(module);
    bind_node_injectables(module);
    bind_python_queue(module);
    bind_dict_view(module);
    nb::class_<ReferenceValue>(module, "ReferenceValue").def_prop_ro("valid", &ReferenceValue::valid);
    nb::class_<PythonNodeDefinition>(module, "_PythonNodeDefinition");
    nb::class_<PythonGraphDefinition>(module, "_PythonGraphDefinition");

    details::bind_higher_order(module);
}

} // namespace hg::python
