#include <hg/graph/service.hpp>
#include <hg/service.hpp>

#include <hg/graph/details/nested_binding_identity.hpp>
#include <hg/graph/details/node_scheduler.hpp>
#include <hg/graph/details/service_binding_section.hpp>
#include <hg/graph/details/multiservice_ports.hpp>
#include <hg/graph/details/service_instance_registry.hpp>
#include <hg/graph/details/wiring_record.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/operator.hpp>
#include <hg/graph/runtime_graph.hpp>
#include <hg/graph/wiring_argument.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/graph/wiring_arguments.hpp>
#include <hg/graph/wiring_error.hpp>
#include <hg/graph/wiring_template.hpp>
#include <hg/node.hpp>
#include <hg/node/details/output_factory.hpp>
#include <hg/node/node_invocation.hpp>
#include <hg/node/runtime_signature_node_template.hpp>
#include <hg/operators.hpp>
#include <hg/scalar/details/allocation_context.hpp>
#include <hg/scalar/opaque.hpp>
#include <hg/scalar/value.hpp>
#include <hg/time_series/time_series_variable.hpp>
#include <hg/time_series/tsb/tsb_output.hpp>
#include <hg/time_series/tsd/tsd_output.hpp>
#include <hg/type/time_series_bundle_type.hpp>
#include <hg/type/time_series_dict_type.hpp>
#include <hg/type/time_series_reference_type.hpp>
#include <hg/type/time_series_set_type.hpp>
#include <hg/type/time_series_value_type.hpp>
#include <hg/util/occupancy_index.hpp>
#include <hg/util/scope_exit.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace hg {
namespace details {

class ServiceRequestBinding;

struct alignas(Scalar<>) ServiceRequestForwardingData {
    ServiceRequestBinding *target;
    std::size_t scalar_count;

    Scalar<> *scalars() noexcept { return reinterpret_cast<Scalar<> *>(this + 1); }
    const Scalar<> *scalars() const noexcept { return reinterpret_cast<const Scalar<> *>(this + 1); }
};

class ServiceRequestBinding {
  public:
    static ServiceRequestBinding &at(EvaluationContext &context, std::size_t binding_index) {
        const auto *section =
            static_cast<const ServiceBindingSection *>(context.find_section(&service_binding_section_type));
        assert(section != nullptr && binding_index < section->bindings.size());
        return *section->bindings[binding_index];
    }

    void initialize(const EvaluationContext &context, const TimeSeriesRuntimeType &runtime_type) noexcept {
        provider_ = NodeScheduler{context};
        runtime_type_ = &runtime_type;
    }

    void forward_to(ServiceRequestBinding &target, std::span<const Scalar<>> scalars, allocator memory) {
        stop_forwarding(memory);
        const auto allocation_size = sizeof(ServiceRequestForwardingData) + scalars.size_bytes();
        auto *forwarding = static_cast<ServiceRequestForwardingData *>(
            memory.allocate_bytes(allocation_size, alignof(ServiceRequestForwardingData)));
        std::construct_at(forwarding, ServiceRequestForwardingData{&target, scalars.size()});
        auto release = util::scope_exit{[&]() noexcept {
            std::destroy_at(forwarding);
            memory.deallocate_bytes(forwarding, allocation_size, alignof(ServiceRequestForwardingData));
        }};
        std::uninitialized_copy(scalars.begin(), scalars.end(), forwarding->scalars());
        forwarding_data_ = forwarding;
        release.release();
    }

    void stop_forwarding(allocator memory) noexcept {
        if (forwarding_data_ != nullptr) {
            const auto allocation_size =
                sizeof(ServiceRequestForwardingData) + forwarding_data_->scalar_count * sizeof(Scalar<>);
            std::destroy_n(forwarding_data_->scalars(), forwarding_data_->scalar_count);
            std::destroy_at(forwarding_data_);
            memory.deallocate_bytes(forwarding_data_, allocation_size, alignof(ServiceRequestForwardingData));
        }
        forwarding_data_ = nullptr;
    }

    template <typename TimeSeries, typename Function>
    void modify(EvaluationContext &caller_context, Function &&function) {
        assert(provider_ && runtime_type_ != nullptr);

        auto &graph = provider_.runtime_graph();
        const auto node_index = provider_.node_index();
        auto runtime_node = graph.node(node_index);
        const auto *inputs = &caller_context.runtime_graph() == &graph ? caller_context.runtime_graph_inputs()
                                                                       : nullptr;
        auto provider_context = provider_.node_context(caller_context, inputs);
        auto *scalar_allocation_pool = current_scalar_allocation_pool();
        assert(scalar_allocation_pool != nullptr);
        const auto allocation_context = ScalarAllocationContext{graph.allocation(), *scalar_allocation_pool, &graph, node_index};
        auto output = output_factory::make<Out<TimeSeries>>(runtime_node.output_last_updated(),
                                                            runtime_node.output_value(), *runtime_type_,
                                                            provider_context);

        if (std::invoke(std::forward<Function>(function), output)) {
            provider_.schedule();
        }
    }

    template <typename Function>
    void modify_service(EvaluationContext &context, service_client_id_t id, bool active, Function &&function) {
        if (forwarding_data_ == nullptr) {
            modify<TSB<SCHEMA>>(context, std::forward<Function>(function));
            return;
        }

        forwarding_data_->target->modify<TSB<SCHEMA>>(context, [&](auto &output) {
            auto changed = std::invoke(function, output);
            const auto key = Scalar<>::from<service_client_id_t>(id);
            const auto original_field_count = output.size() - forwarding_data_->scalar_count;
            for (auto index = std::size_t{}; index < forwarding_data_->scalar_count; ++index) {
                output[original_field_count + index].visit(
                    [&](Out<TSD<SCALAR, TS_T>> *dictionary) {
                        if (!active) {
                            changed |= dictionary->erase(key);
                            return;
                        }
                        auto item = (*dictionary)[key];
                        item.visit(
                            [&](Out<TS<SCALAR>> *value) {
                                if (!value->valid()) {
                                    value->set_value(forwarding_data_->scalars()[index]);
                                    changed = true;
                                }
                            },
                            ddv::noop);
                    },
                    ddv::noop);
            }
            return changed;
        });
    }

  private:
    NodeScheduler provider_;
    const TimeSeriesRuntimeType *runtime_type_{};
    ServiceRequestForwardingData *forwarding_data_{};
};

} // namespace details

namespace {

using SERVICE_KEY = ScalarVariable<"SERVICE_KEY", EqualityComparable, Hashable>;
using SERVICE_REQUESTS = TimeSeriesVariable<"SERVICE_REQUESTS">;

struct SubscriptionRequestClientState {
    details::ServiceRequestBinding *requests{};
    item_id_t key_id{key_set_item_id};
};

struct SubscriptionRequestClient {
    In<TS<SERVICE_KEY, TimeSeriesGuarantee::final>> key;
    Scalar<Opaque<std::size_t>> binding_index;
    State<SubscriptionRequestClientState> state;

    static constexpr bool deduplicate_wiring = false;

    void start(EvaluationContext *context) const {
        state->requests = &details::ServiceRequestBinding::at(*context, binding_index.value());
    }

    void evaluate(EvaluationContext *context) const {
        assert(key.valid());
        assert(state->key_id == key_set_item_id);

        const auto value = key.value_view();
        state->requests->modify<TSD<SERVICE_KEY, TS<std::int64_t>>>(*context, [&](auto &output) {
            auto count = output[value];
            count.set(count.valid() ? count.value() + 1 : 1);
            state->key_id = output.item_id(value);
            return true;
        });
    }

    void on_invalidation(EvaluationContext *context) const { withdraw(*context); }

    void stop(EvaluationContext *context) const noexcept { withdraw(*context); }

  private:
    void withdraw(EvaluationContext &context) const {
        if (state->key_id == key_set_item_id) {
            return;
        }

        state->requests->modify<TSD<SERVICE_KEY, TS<std::int64_t>>>(context, [&](auto &output) {
            const auto old_key = output.key(state->key_id);
            auto count = output[old_key];
            assert(count.valid());
            const auto count_value = count.value();
            assert(count_value > 0);
            if (count_value == 1) {
                output.erase(old_key);
            } else {
                count.set(count_value - 1);
            }

            state->key_id = key_set_item_id;
            return true;
        });
    }

};

struct ServiceRequestProvider {
    static constexpr bool deduplicate_wiring = false;

    State<details::ServiceRequestBinding> binding;
    Out<SERVICE_REQUESTS> output;

    void start(EvaluationContext *context) const {
        binding->initialize(*context, output.runtime_type());
        output.visit(
            [](Out<TSD<SCALAR, TS_T>> *requests) { requests->clear(); },
            [](Out<TSB<SCHEMA>> *requests) {
                for (auto index = std::size_t{}; index < requests->size(); ++index) {
                    (*requests)[index].visit([](Out<TSD<SCALAR, TS_T>> *field) { field->clear(); }, ddv::noop);
                }
            },
            ddv::noop);
    }

    void evaluate() const {}
};

using SERVICE_ARGUMENT = TimeSeriesVariable<"SERVICE_ARGUMENT">;

struct ServiceClientIdSource {
    Out<TS<service_client_id_t, TimeSeriesGuarantee::const_>> output;

    static constexpr bool deduplicate_wiring = false;

    void start() const {
        static auto next = std::atomic<service_client_id_t>{1};
        output.set(next.fetch_add(1, std::memory_order_relaxed));
    }
};

const auto subscription_request_client = node<SubscriptionRequestClient>();
const auto service_request_provider = node<ServiceRequestProvider>();
const auto service_client_id_source = node<ServiceClientIdSource>();

struct ServiceRequestClientState {
    details::ServiceRequestBinding *requests{};
    service_client_id_t id{};
    bool active{};
};

class ServiceRequestClient {
  public:
    using compiled_data_type = std::size_t;
    using state_type = ServiceRequestClientState;
    static constexpr bool deduplicate_wiring = false;

    ServiceRequestClient(const ResolvedSignature &service_signature, std::size_t binding_index)
        : signature_{make_signature(service_signature)}, binding_index_{binding_index} {}

    const Signature &signature() const noexcept { return signature_; }
    NodeTemplateIdentity definition_identity() const {
        static constexpr unsigned char identity{};
        return NodeTemplateIdentity::persistent(&identity);
    }

    compiled_data_type compile(const ResolvedSignature &, allocator &) const noexcept { return binding_index_; }

    static void start(NodeInvocation<compiled_data_type, state_type> invocation) {
        invocation.state().requests =
            &details::ServiceRequestBinding::at(invocation.context(), invocation.compiled_data());
    }

    static void evaluate(NodeInvocation<compiled_data_type, state_type> invocation) {
        auto &state = invocation.state();
        const auto client_id = invocation.input<In<TS<service_client_id_t, TimeSeriesGuarantee::const_>>>(0);
        state.id = client_id.value();
        const auto parameter_count = (invocation.parameter_count() - 1) / 2;
        auto any_valid = false;
        for (auto input_index = std::size_t{}; input_index < parameter_count; ++input_index) {
            any_valid |= invocation.input<In<SERVICE_ARGUMENT>>(1 + input_index * 2).valid();
        }

        if (!any_valid && !state.active) {
            return;
        }

        update_requests(invocation, any_valid);
        state.active = any_valid;
    }

    static void stop(NodeInvocation<compiled_data_type, state_type> invocation) noexcept {
        auto &state = invocation.state();
        if (state.requests != nullptr && state.active) {
            update_requests(invocation, false);
            state.active = false;
        }
    }

  private:
    static void update_requests(NodeInvocation<compiled_data_type, state_type> invocation, bool active) {
        auto &state = invocation.state();
        const auto client_id = ScalarValue<service_client_id_t>{state.id};
        state.requests->modify_service(invocation.context(), state.id, active, [&](auto &requests) {
            const auto parameter_count = (invocation.parameter_count() - 1) / 2;
            auto changed = false;
            for (auto parameter = std::size_t{}; parameter < parameter_count; ++parameter) {
                requests[parameter].visit(
                    [&](Out<TSD<SCALAR, TS_T>> *dictionary) {
                        const auto key = Scalar<SCALAR>::from(client_id);
                        if (!active) {
                            changed |= dictionary->erase(key);
                            return;
                        }

                        const auto reference =
                            invocation.input<In<REF<SERVICE_ARGUMENT>>>(1 + parameter * 2 + 1).value();
                        if (!reference && dictionary->item_id(key) == util::occupancy_index::npos) {
                            changed = true;
                        }
                        auto item = (*dictionary)[key];
                        item.visit(
                            [&](Out<REF<TS_T>> *output) {
                                if (!reference) {
                                    if (output->valid()) {
                                        output->invalidate();
                                        changed = true;
                                    }
                                    return;
                                }

                                if (!output->valid() || output->value() != reference) {
                                    output->set_value(reference);
                                    changed = true;
                                }
                            },
                            ddv::noop);
                    },
                    ddv::noop);
            }
            return changed;
        });
    }

    static Signature make_signature(const ResolvedSignature &service_signature) {
        auto parameters = std::vector<Parameter>{};
        parameters.push_back({util::symbol{"client_id"},
                              &TS<service_client_id_t, TimeSeriesGuarantee::const_>::type()});
        auto time_series_index = std::size_t{};
        for (const auto &parameter : service_signature.parameters) {
            if (!parameter.type->is_time_series()) {
                continue;
            }

            const auto &time_series_type = static_cast<const TimeSeriesType &>(*parameter.type);
            parameters.push_back({parameter.name, &time_series_type, active, optional});
            const auto &reference_type = time_series_reference_type(time_series_type, TimeSeriesGuarantee::ordinary);
            const auto name = util::symbol{"reference_" + std::to_string(time_series_index++)};
            parameters.push_back({name, &reference_type, active, optional});
        }

        return Signature{util::symbol{"service_client_requests"}, std::move(parameters)};
    }

    Signature signature_;
    std::size_t binding_index_;
};

class ForwardingServiceRequestProvider {
  public:
    using compiled_data_type = std::size_t;
    using state_type = details::ServiceRequestBinding;
    static constexpr bool deduplicate_wiring = false;

    ForwardingServiceRequestProvider(std::span<const WiringArgument> scalars, std::size_t target_binding)
        : signature_{make_signature(scalars)}, target_binding_{target_binding} {}

    const Signature &signature() const noexcept { return signature_; }
    compiled_data_type compile(const ResolvedSignature &, allocator &) const noexcept { return target_binding_; }

    static void start(NodeInvocation<compiled_data_type, state_type> invocation) {
        auto scalars = std::vector<Scalar<>>{};
        scalars.reserve(invocation.parameter_count());
        for (auto index = std::size_t{}; index < invocation.parameter_count(); ++index) {
            scalars.push_back(invocation.scalar(index).value());
        }
        invocation.state().forward_to(
            details::ServiceRequestBinding::at(invocation.context(), invocation.compiled_data()), scalars,
            invocation.context().runtime_graph().allocation());
    }

    static void destroy_state(NodeInvocation<compiled_data_type, state_type> invocation) noexcept {
        invocation.state().stop_forwarding(invocation.context().runtime_graph().allocation());
    }

  private:
    static Signature make_signature(std::span<const WiringArgument> scalars) {
        auto parameters = std::vector<Parameter>{};
        parameters.reserve(scalars.size());
        for (const auto &scalar : scalars) {
            parameters.push_back({*scalar.name(), &scalar.type()});
        }
        return Signature{util::symbol{"service_request_forwarder"}, std::move(parameters)};
    }

    Signature signature_;
    std::size_t target_binding_;
};

} // namespace

class ClientRequestsWiring final : public WiringDefinition {
  public:
    ClientRequestsWiring(const Service &service, WiringPoint client_id)
        : service_{service}, client_id_{client_id}, signature_{service.signature().without_output()} {}

    const Signature &signature() const final { return signature_; }

    std::optional<WiringPoint> wire(const WiringTemplate &, GraphWiring &wiring, ResolvedSignature signature,
                                    const WiringArguments &argument_view,
                                    std::span<const WiringArgument> arguments) const final {
        if (const auto *output = service_.signature().output()) {
            signature.output = type_cast<TimeSeriesType>(&output->resolve(argument_view.type_map()));
        }
        service_.validate_resolved_signature(signature);

        auto &instance = wiring.root_service_instances().find_or_create(
            service_, std::move(signature), argument_view.type_map(), arguments, WiringContext::current().path());
        service_.wire_client_requests(wiring, instance, arguments, client_id_);
        return std::nullopt;
    }

  private:
    Service service_;
    WiringPoint client_id_;
    Signature signature_;
};

class ClientRepliesWiring final : public WiringDefinition {
  public:
    ClientRepliesWiring(const Service &service, WiringPoint client_id)
        : service_{service}, client_id_{client_id}, signature_{make_signature(service.signature())} {}

    const Signature &signature() const final { return signature_; }

    std::optional<WiringPoint> wire(const WiringTemplate &, GraphWiring &wiring, ResolvedSignature,
                                    const WiringArguments &argument_view,
                                    std::span<const WiringArgument> arguments) const final {
        auto type_map = argument_view.type_map().copy();
        auto resolved_service_signature = service_.signature().complete_resolution(type_map);
        service_.validate_resolved_signature(resolved_service_signature);
        if (resolved_service_signature.output == nullptr) {
            return std::nullopt;
        }

        auto scalar_arguments = std::vector<ScalarValue<>>{};
        scalar_arguments.reserve(arguments.size());
        auto argument_index = std::size_t{};
        for (const auto &parameter : resolved_service_signature.parameters) {
            const auto *scalar_type = type_cast<ScalarType>(parameter.type);
            if (scalar_type == nullptr) {
                continue;
            }
            if (!scalar_type->supports_equality()) {
                throw WiringError{"service scalar parameters must support equality"};
            }
            scalar_arguments.emplace_back(arguments[argument_index++].scalar());
        }

        auto &instance = wiring.root_service_instances().find_or_create(
            service_, std::move(resolved_service_signature), type_map, std::move(scalar_arguments),
            WiringContext::current().path());
        instance.has_client = true;
        return service_.wire_client_replies(wiring, instance, client_id_);
    }

  private:
    static Signature make_signature(const Signature &service_signature) {
        auto scalar_parameter_indices = std::vector<std::size_t>{};
        for (std::size_t index = 0; index < service_signature.parameter_count(); ++index) {
            if (service_signature.parameter(index).type->is_scalar()) {
                scalar_parameter_indices.push_back(index);
            }
        }
        return service_signature.select_parameters(scalar_parameter_indices);
    }

    Service service_;
    WiringPoint client_id_;
    Signature signature_;
};

namespace details {

class RequestReplyServiceWiringDefinition final : public ServiceWiringDefinition {
  public:
    explicit RequestReplyServiceWiringDefinition(Signature signature);

    bool implementation_requests_required() const noexcept override { return true; }
    std::vector<ServiceImplementationRequestInput>
    implementation_request_inputs(const ResolvedSignature &signature) const override;
    const TimeSeriesType *implementation_output_type(const ResolvedSignature &signature) const override;
    std::vector<std::size_t> lifted_scalar_parameters(const Signature &implementation) const override;
    WiringPoint wire_implementation_requests(GraphWiring &wiring, const ResolvedSignature &signature,
                                             NestedBindingIdentity identity, bool bind_clients) const override;
    void append_implementation_request_arguments(WiringPoint requests,
                                                 std::vector<WiringArgument> &arguments) const override;
    [[nodiscard]] std::optional<WiringPoint> wire_client(const ServiceDefinition &caller, GraphWiring &wiring,
                                                         ResolvedSignature signature, const TypeMap &type_map,
                                                         std::span<const WiringArgument> arguments) const override;

    WiringPoint wire_catch_all_requests(GraphWiring &wiring, const ResolvedSignature &signature,
                                        NestedBindingIdentity identity,
                                        std::span<const std::size_t> lifted_parameters,
                                        bool bind_clients = true) const;
    void wire_forwarding_requests(GraphWiring &wiring, NestedBindingIdentity original_identity,
                                  NestedBindingIdentity catch_all_identity,
                                  std::span<const WiringArgument> lifted_scalars) const;
};

class ReferenceServiceWiringDefinition final : public ServiceWiringDefinition {
  public:
    explicit ReferenceServiceWiringDefinition(Signature signature);

    bool implementation_requests_required() const noexcept override { return false; }
    std::vector<ServiceImplementationRequestInput>
    implementation_request_inputs(const ResolvedSignature &) const override { return {}; }
    const TimeSeriesType *implementation_output_type(const ResolvedSignature &signature) const override {
        return signature.output;
    }
    WiringPoint wire_implementation_requests(GraphWiring &, const ResolvedSignature &, NestedBindingIdentity,
                                             bool) const override;
    void append_implementation_request_arguments(WiringPoint,
                                                 std::vector<WiringArgument> &) const override {}
    [[nodiscard]] std::optional<WiringPoint> wire_client(const ServiceDefinition &caller, GraphWiring &wiring,
                                                         ResolvedSignature signature, const TypeMap &type_map,
                                                         std::span<const WiringArgument> arguments) const override;
};

class SubscriptionServiceWiringDefinition final : public ServiceWiringDefinition {
  public:
    explicit SubscriptionServiceWiringDefinition(Signature signature);

    bool implementation_requests_required() const noexcept override { return true; }
    std::vector<ServiceImplementationRequestInput>
    implementation_request_inputs(const ResolvedSignature &signature) const override;
    const TimeSeriesType *implementation_output_type(const ResolvedSignature &signature) const override;
    WiringPoint wire_implementation_requests(GraphWiring &wiring, const ResolvedSignature &signature,
                                             NestedBindingIdentity identity, bool bind_clients) const override;
    void append_implementation_request_arguments(WiringPoint requests,
                                                 std::vector<WiringArgument> &arguments) const override;
    [[nodiscard]] std::optional<WiringPoint> wire_client(const ServiceDefinition &caller, GraphWiring &wiring,
                                                         ResolvedSignature signature, const TypeMap &type_map,
                                                         std::span<const WiringArgument> arguments) const override;
};

} // namespace details

ServiceWiringDefinition::ServiceWiringDefinition(Signature signature) : signature_{std::move(signature)} {
    auto scalar_parameters_started = false;
    for (auto index = std::size_t{}; index < signature_.parameter_count(); ++index) {
        const auto &type = *signature_.parameter(index).type;
        if (type.is_scalar()) {
            scalar_parameters_started = true;
            continue;
        }
        if (!type.is_time_series()) {
            throw std::invalid_argument{"a service parameter must be a time series or scalar"};
        }
        if (scalar_parameters_started) {
            throw std::invalid_argument{"a service time series parameter cannot follow a scalar parameter"};
        }
        if (static_cast<const TimeSeriesType &>(type).contains_reference()) {
            throw std::invalid_argument{"service signatures cannot contain reference types"};
        }
    }
    if (signature_.output() != nullptr && signature_.output()->contains_reference()) {
        throw std::invalid_argument{"service signatures cannot contain reference types"};
    }
}

ServiceWiringDefinition::~ServiceWiringDefinition() = default;

ServiceDefinition::ServiceDefinition(const WiringTemplate &wiring_template) : WiringTemplate{wiring_template} {
    if (dynamic_cast<const ServiceWiringDefinition *>(definition()) == nullptr) {
        throw std::invalid_argument{"the wiring template does not contain a service definition"};
    }
}

WiringPoint ServiceDefinition::implementation_requests(const TypeMap &type_map,
                                                       std::span<const WiringArgument> scalar_arguments) const {
    if (!implementation_requests_required()) {
        throw WiringError{"reference services do not have request time series"};
    }
    return WiringContext::current().multiservice_ports().requests(*this, effective_type_map(&type_map),
                                                                  scalar_arguments, std::nullopt);
}

WiringPoint ServiceDefinition::implementation_requests_for_catch_all(
    const TypeMap &type_map, util::symbol lifted_scalar, std::span<const WiringArgument> scalar_arguments) const {
    if (!implementation_requests_required()) {
        throw WiringError{"reference services do not have request time series"};
    }
    return WiringContext::current().multiservice_ports().requests(*this, effective_type_map(&type_map),
                                                                  scalar_arguments, lifted_scalar);
}

void ServiceDefinition::implementation_replies(const TypeMap &type_map, WiringPoint replies,
                                               std::span<const WiringArgument> scalar_arguments) const {
    if (!signature().has_output()) {
        throw WiringError{"an outputless service cannot be assigned replies"};
    }
    WiringContext::current().multiservice_ports().replies(*this, effective_type_map(&type_map), replies,
                                                          scalar_arguments, std::nullopt);
}

void ServiceDefinition::implementation_replies_for_catch_all(
    const TypeMap &type_map, WiringPoint replies, util::symbol lifted_scalar,
    std::span<const WiringArgument> scalar_arguments) const {
    if (!signature().has_output()) {
        throw WiringError{"an outputless service cannot be assigned replies"};
    }
    WiringContext::current().multiservice_ports().replies(*this, effective_type_map(&type_map), replies,
                                                          scalar_arguments, lifted_scalar);
}

std::optional<WiringPoint> ServiceWiringDefinition::wire(const WiringTemplate &caller, GraphWiring &wiring,
                                                         ResolvedSignature signature,
                                                         const WiringArguments &argument_view,
                                                         std::span<const WiringArgument> arguments) const {
    validate_resolved_signature(signature);

    return wire_client(ServiceDefinition{caller}, wiring, std::move(signature),
                       argument_view.type_map(), arguments);
}

void ServiceWiringDefinition::validate_resolved_signature(const ResolvedSignature &signature) const {
    for (const auto &parameter : signature.parameters) {
        if (const auto *time_series = type_cast<TimeSeriesType>(parameter.type);
            time_series != nullptr && time_series->contains_reference()) {
            throw WiringError{"service signatures cannot contain reference types"};
        }
    }
    if (signature.output != nullptr && signature.output->contains_reference()) {
        throw WiringError{"service signatures cannot contain reference types"};
    }
}

details::RequestReplyServiceWiringDefinition::RequestReplyServiceWiringDefinition(Signature signature)
    : ServiceWiringDefinition{std::move(signature)} {
    auto has_time_series_parameter = false;
    for (auto index = std::size_t{}; index < this->signature().parameter_count(); ++index) {
        has_time_series_parameter |= this->signature().parameter(index).type->is_time_series();
    }
    if (!has_time_series_parameter) {
        throw std::invalid_argument{"a service requires at least one time series parameter"};
    }
}

Service::Service(Signature signature)
    : ServiceDefinition{std::make_shared<details::RequestReplyServiceWiringDefinition>(std::move(signature))} {}

Service::Service(const ServiceDefinition &service) : ServiceDefinition{service} {
    if (dynamic_cast<const details::RequestReplyServiceWiringDefinition *>(definition()) == nullptr) {
        throw std::invalid_argument{"the service definition is not a request/reply service"};
    }
}

const details::RequestReplyServiceWiringDefinition &Service::request_reply_definition() const {
    return static_cast<const details::RequestReplyServiceWiringDefinition &>(service_definition());
}

WiringPoint Service::wire_catch_all_requests(GraphWiring &wiring, const ResolvedSignature &signature,
                                             details::NestedBindingIdentity identity,
                                             std::span<const std::size_t> lifted_parameters,
                                             bool bind_clients) const {
    return request_reply_definition().wire_catch_all_requests(wiring, signature, identity, lifted_parameters,
                                                              bind_clients);
}

void Service::wire_forwarding_requests(GraphWiring &wiring, details::NestedBindingIdentity original_identity,
                                       details::NestedBindingIdentity catch_all_identity,
                                       std::span<const WiringArgument> lifted_scalars) const {
    request_reply_definition().wire_forwarding_requests(wiring, original_identity, catch_all_identity,
                                                        lifted_scalars);
}

std::vector<ServiceImplementationRequestInput>
details::RequestReplyServiceWiringDefinition::implementation_request_inputs(const ResolvedSignature &signature) const {
    auto inputs = std::vector<ServiceImplementationRequestInput>{};
    const auto &client_id_type = cpp_scalar_type<service_client_id_t>();
    for (const auto &parameter : signature.parameters) {
        if (const auto *type = type_cast<TimeSeriesType>(parameter.type)) {
            inputs.push_back({parameter.name,
                              &time_series_dictionary_type(
                                  client_id_type, type->with_guarantee_limit(TimeSeriesGuarantee::ordinary),
                                  TimeSeriesGuarantee::ordinary)});
        }
    }
    return inputs;
}

const TimeSeriesType *details::RequestReplyServiceWiringDefinition::implementation_output_type(
    const ResolvedSignature &signature) const {
    return signature.output == nullptr
               ? nullptr
               : &time_series_dictionary_type(cpp_scalar_type<service_client_id_t>(), *signature.output,
                                              TimeSeriesGuarantee::ordinary);
}

std::vector<std::size_t>
details::RequestReplyServiceWiringDefinition::lifted_scalar_parameters(const Signature &implementation) const {
    auto result = std::vector<std::size_t>{};
    for (auto parameter_index = std::size_t{}; parameter_index < signature().parameter_count(); ++parameter_index) {
        const auto &parameter = signature().parameter(parameter_index);
        if (!parameter.type->is_scalar()) {
            continue;
        }

        for (auto input_index = std::size_t{}; input_index < implementation.parameter_count(); ++input_index) {
            const auto &input = implementation.parameter(input_index);
            if (input.name != parameter.name) {
                continue;
            }
            const auto *dictionary = type_cast<TimeSeriesDictionaryType>(input.type);
            const auto *value = dictionary == nullptr
                                    ? nullptr
                                    : type_cast<TimeSeriesValueType>(&dictionary->value_type());
            if (value != nullptr &&
                dictionary->key_type().accepts(cpp_scalar_type<service_client_id_t>()) &&
                value->guarantee().value() == TimeSeriesGuarantee::final) {
                result.push_back(parameter_index);
            }
            break;
        }
    }
    return result;
}

WiringPoint details::RequestReplyServiceWiringDefinition::wire_implementation_requests(
    GraphWiring &wiring, const ResolvedSignature &signature, details::NestedBindingIdentity identity,
    bool bind_clients) const {
    return wire_catch_all_requests(wiring, signature, identity, {}, bind_clients);
}

WiringPoint details::RequestReplyServiceWiringDefinition::wire_catch_all_requests(
    GraphWiring &wiring, const ResolvedSignature &signature, details::NestedBindingIdentity identity,
    std::span<const std::size_t> lifted_parameters, bool bind_clients) const {
    const auto &client_id_type = cpp_scalar_type<service_client_id_t>();
    auto fields = std::vector<SchemaField>{};
    for (const auto &parameter : signature.parameters) {
        if (!parameter.type->is_time_series()) {
            continue;
        }

        const auto &value_type = static_cast<const TimeSeriesType &>(*parameter.type);
        const auto &reference_type = time_series_reference_type(value_type, TimeSeriesGuarantee::ordinary);
        const auto &request_type =
            time_series_dictionary_type(client_id_type, reference_type, TimeSeriesGuarantee::ordinary);
        fields.push_back({parameter.name, &request_type});
    }
    for (const auto parameter_index : lifted_parameters) {
        const auto &parameter = signature.parameters[parameter_index];
        const auto &scalar_type = static_cast<const ScalarType &>(*parameter.type);
        const auto &value_type = time_series_value_type(scalar_type, TimeSeriesGuarantee::final);
        const auto &field_type = time_series_dictionary_type(client_id_type, value_type,
                                                             TimeSeriesGuarantee::ordinary);
        fields.push_back({parameter.name, &field_type});
    }

    const auto &request_type = TimeSeriesBundleType::from_fields(fields);
    auto type_map = TypeMap{};
    type_map.set(details::TimeSeriesVariableInstance<SERVICE_REQUESTS>::get(), &request_type);
    const auto output = static_cast<WiringPoint>(service_request_provider(type_map));
    if (bind_clients) {
        wiring.provide_service_binding(identity, output);
    }
    return output;
}

void details::RequestReplyServiceWiringDefinition::wire_forwarding_requests(
    GraphWiring &wiring, details::NestedBindingIdentity original_identity,
    details::NestedBindingIdentity catch_all_identity, std::span<const WiringArgument> lifted_scalars) const {
    const auto target_binding = wiring.require_service_binding(
        catch_all_identity, GraphWiring::ServiceBindingOrdering::provider_after_consumers);
    const auto provider = RuntimeSignatureNodeTemplate<ForwardingServiceRequestProvider>{
        ForwardingServiceRequestProvider{lifted_scalars, target_binding}};
    const auto call = wiring.invoke_node(provider, lifted_scalars);
    wiring.register_service_binding_consumer(catch_all_identity, call.identity);
    wiring.provide_service_binding(original_identity, call.identity);
}

void details::RequestReplyServiceWiringDefinition::append_implementation_request_arguments(
    WiringPoint requests, std::vector<WiringArgument> &arguments) const {
    details::append_wiring_arguments(arguments, kwargs(requests));
}

void Service::client_requests(const TypeMap &type_map, WiringPoint client_id,
                              std::span<const WiringArgument> arguments) const {
    const auto wiring = WiringTemplate{std::make_shared<ClientRequestsWiring>(*this, client_id)};
    (void)wiring(effective_type_map(&type_map), arguments);
}

std::optional<WiringPoint> Service::client_replies(const TypeMap &type_map, WiringPoint client_id,
                                                   std::span<const WiringArgument> scalar_arguments) const {
    const auto wiring = WiringTemplate{std::make_shared<ClientRepliesWiring>(*this, client_id)};
    return wiring(effective_type_map(&type_map), scalar_arguments);
}

void Service::wire_client_requests(GraphWiring &wiring, details::ServiceInstance &instance,
                                   std::span<const WiringArgument> arguments, WiringPoint client_id) const {
    const auto identity = details::NestedBindingIdentity::object(&instance);
    const auto binding_index =
        wiring.require_service_binding(identity, GraphWiring::ServiceBindingOrdering::provider_after_consumers);
    auto client_arguments = std::vector<WiringArgument>{};
    client_arguments.reserve(1 + 2 * instance.signature.parameters.size());
    client_arguments.emplace_back(client_id);
    for (auto index = std::size_t{}; index < instance.signature.parameters.size(); ++index) {
        if (!instance.signature.parameters[index].type->is_time_series()) {
            continue;
        }

        const auto &input = arguments[index].time_series();
        client_arguments.emplace_back(input);
        client_arguments.emplace_back(input);
    }

    const auto client_template = RuntimeSignatureNodeTemplate<ServiceRequestClient>{
        ServiceRequestClient{instance.signature, binding_index}};
    const auto client_call = wiring.invoke_node(client_template, client_arguments);
    wiring.register_service_binding_consumer(identity, client_call.identity);
}

std::optional<WiringPoint> Service::wire_client_replies(GraphWiring &wiring, details::ServiceInstance &instance,
                                                        WiringPoint client_id) const {
    const auto &required_client_id_type = TS<service_client_id_t, TimeSeriesGuarantee::const_>::type();
    if (!required_client_id_type.accepts(client_id.type())) {
        auto actual_type = std::string{};
        client_id.type().format_name(actual_type);
        throw WiringError{"a service client ID must be TS<service_client_id_t, const_>, got " + actual_type};
    }

    if (instance.signature.output == nullptr) {
        return std::nullopt;
    }

    const auto identity = details::NestedBindingIdentity::object(&instance);
    const auto &response_type = *implementation_output_type(instance.signature);
    const auto response = wiring.require_inherited_time_series(identity, instance.signature.name, response_type);
    return operators::getitem(response, client_id);
}

std::optional<WiringPoint> details::RequestReplyServiceWiringDefinition::wire_client(
    const ServiceDefinition &caller, GraphWiring &wiring, ResolvedSignature signature, const TypeMap &type_map,
    std::span<const WiringArgument> arguments) const {
    auto &instance = wiring.root_service_instances().find_or_create(caller, signature, type_map, arguments,
                                                                    WiringContext::current().path());
    const auto client_id = service_client_id();
    const auto service = Service{caller};
    service.wire_client_requests(wiring, instance, arguments, client_id);
    return service.wire_client_replies(wiring, instance, client_id);
}

wp<TS<service_client_id_t, TimeSeriesGuarantee::const_>> service_client_id() {
    return service_client_id_source();
}

details::ReferenceServiceWiringDefinition::ReferenceServiceWiringDefinition(Signature signature)
    : ServiceWiringDefinition{std::move(signature)} {
    auto has_time_series_parameter = false;
    for (auto index = std::size_t{}; index < this->signature().parameter_count(); ++index) {
        has_time_series_parameter |= this->signature().parameter(index).type->is_time_series();
    }
    if (has_time_series_parameter || !this->signature().has_output()) {
        throw std::invalid_argument{"a reference service requires a source-like signature"};
    }
}

ReferenceService::ReferenceService(Signature signature)
    : ServiceDefinition{std::make_shared<details::ReferenceServiceWiringDefinition>(std::move(signature))} {}

WiringPoint details::ReferenceServiceWiringDefinition::wire_implementation_requests(
    GraphWiring &, const ResolvedSignature &, details::NestedBindingIdentity, bool) const {
    throw WiringError{"reference services do not have request time series"};
}

std::optional<WiringPoint> details::ReferenceServiceWiringDefinition::wire_client(
    const ServiceDefinition &caller, GraphWiring &wiring, ResolvedSignature signature, const TypeMap &type_map,
    std::span<const WiringArgument> arguments) const {
    return wiring.require_service(caller, std::move(signature), type_map, arguments);
}

details::SubscriptionServiceWiringDefinition::SubscriptionServiceWiringDefinition(Signature signature)
    : ServiceWiringDefinition{std::move(signature)} {
    const auto *key_type = this->signature().parameter_count() != 0
                               ? type_cast<TimeSeriesValueType>(this->signature().parameter(0).type)
                               : nullptr;
    auto time_series_parameters = std::size_t{};
    for (auto index = std::size_t{}; index < this->signature().parameter_count(); ++index) {
        time_series_parameters += this->signature().parameter(index).type->is_time_series();
    }
    if (time_series_parameters != 1 || key_type == nullptr || !this->signature().has_output()) {
        throw std::invalid_argument{"a subscription service requires one time series value parameter and an output"};
    }

    auto declared_guarantee = key_type->guarantee().value();
    if (!declared_guarantee) {
        const auto *variable = key_type->guarantee().variable();
        if (variable != nullptr) {
            declared_guarantee = variable->minimum();
        }
    }
    if (!declared_guarantee || !satisfies(*declared_guarantee, TimeSeriesGuarantee::final)) {
        throw std::invalid_argument{"a subscription service key must have a final guarantee"};
    }
}

SubscriptionService::SubscriptionService(Signature signature)
    : ServiceDefinition{std::make_shared<details::SubscriptionServiceWiringDefinition>(std::move(signature))} {}

std::vector<ServiceImplementationRequestInput>
details::SubscriptionServiceWiringDefinition::implementation_request_inputs(const ResolvedSignature &signature) const {
    const auto &key_type = static_cast<const TimeSeriesValueType &>(*signature.parameters[0].type);
    return {{std::nullopt, &time_series_set_type(key_type.value_type(), TimeSeriesGuarantee::ordinary)}};
}

const TimeSeriesType *details::SubscriptionServiceWiringDefinition::implementation_output_type(
    const ResolvedSignature &signature) const {
    if (signature.output == nullptr) {
        return nullptr;
    }
    const auto &key_type = static_cast<const TimeSeriesValueType &>(*signature.parameters[0].type);
    return &time_series_dictionary_type(key_type.value_type(), *signature.output, TimeSeriesGuarantee::ordinary);
}

WiringPoint details::SubscriptionServiceWiringDefinition::wire_implementation_requests(
    GraphWiring &wiring, const ResolvedSignature &signature, details::NestedBindingIdentity identity,
    bool bind_clients) const {
    const auto &key_type = static_cast<const TimeSeriesValueType &>(*signature.parameters[0].type);
    const auto &request_type = time_series_dictionary_type(key_type.value_type(), TS<std::int64_t>::type(),
                                                          TimeSeriesGuarantee::ordinary);
    auto type_map = TypeMap{};
    type_map.set(details::TimeSeriesVariableInstance<SERVICE_REQUESTS>::get(), &request_type);
    const auto output = static_cast<WiringPoint>(service_request_provider(type_map));
    if (bind_clients) {
        wiring.provide_service_binding(identity, output);
    }

    const auto &type = static_cast<const TimeSeriesDictionaryType &>(output.type());
    return output.record()->wiring().output_item(output, key_set_item_id, type.key_set_type());
}

void details::SubscriptionServiceWiringDefinition::append_implementation_request_arguments(
    WiringPoint requests, std::vector<WiringArgument> &arguments) const {
    arguments.emplace_back(requests);
}

std::optional<WiringPoint> details::SubscriptionServiceWiringDefinition::wire_client(
    const ServiceDefinition &caller, GraphWiring &wiring, ResolvedSignature signature, const TypeMap &type_map,
    std::span<const WiringArgument> arguments) const {
    const auto *key_type = type_cast<TimeSeriesValueType>(signature.parameters[0].type);
    if (key_type == nullptr || !key_type->value_type().supports_hash() ||
        !key_type->value_type().supports_equality()) {
        throw WiringError{"subscription service keys must support hashing and equality"};
    }

    auto &instance = wiring.root_service_instances().find_or_create(caller, signature, type_map, arguments,
                                                                    WiringContext::current().path());
    const auto identity = details::NestedBindingIdentity::object(&instance);
    const auto binding_index =
        wiring.require_service_binding(identity, GraphWiring::ServiceBindingOrdering::provider_after_consumers);
    const auto request_binding = ScalarValue<Opaque<std::size_t>>{binding_index};
    const auto request =
        std::array{WiringArgument{arguments[0].time_series()}, WiringArgument{request_binding}};
    const auto request_call = wiring.invoke_node(subscription_request_client, request);
    wiring.register_service_binding_consumer(identity, request_call.identity);

    const auto &response_type = *implementation_output_type(signature);
    const auto response = wiring.require_inherited_time_series(identity, signature.name, response_type);
    return operators::getitem(response, arguments[0].time_series());
}

details::ServiceInstance &details::ServiceInstanceRegistry::find_or_create(const ServiceDefinition &service,
                                                                            ResolvedSignature signature,
                                                                            const TypeMap &type_map,
                                                                            std::span<const WiringArgument> arguments,
                                                                            const WiringPath *call_path) {
    auto scalars = std::vector<ScalarValue<>>{};
    for (auto index = std::size_t{}; index < signature.parameters.size(); ++index) {
        const auto *scalar_type = type_cast<ScalarType>(signature.parameters[index].type);
        if (scalar_type == nullptr) {
            continue;
        }
        if (!scalar_type->supports_equality()) {
            throw WiringError{"service scalar parameters must support equality"};
        }

        scalars.emplace_back(arguments[index].scalar());
    }

    auto &instance = find_or_create(service, std::move(signature), type_map, std::move(scalars), call_path);
    instance.has_client = true;
    return instance;
}

details::ServiceInstance &details::ServiceInstanceRegistry::find_or_create(const ServiceDefinition &service,
                                                                            ResolvedSignature signature,
                                                                            const TypeMap &type_map,
                                                                            std::vector<ScalarValue<>> scalars,
                                                                            const WiringPath *call_path) {
    const auto call_context = WiringErrorContext{.stage = WiringFailureStage::requirement,
                                                .path = call_path == nullptr ? std::string{} : call_path->text(),
                                                .operation = signature.name};
    const auto active_contexts =
        details::WiringDiagnosticContext::current(WiringContext::current().wiring());
    auto call_contexts = std::vector<WiringErrorContext>{active_contexts.begin(), active_contexts.end()};
    if (std::ranges::find(call_contexts, call_context) == call_contexts.end()) {
        call_contexts.push_back(call_context);
    }

    const auto same_scalars = [&](const auto &instance) {
        if (instance.scalar_arguments.size() != scalars.size()) {
            return false;
        }
        for (auto index = std::size_t{}; index < scalars.size(); ++index) {
            if (&instance.scalar_arguments[index].type() != &scalars[index].type() ||
                !instance.scalar_arguments[index].equals(scalars[index])) {
                return false;
            }
        }
        return true;
    };

    const auto existing = std::ranges::find_if(instances_, [&](const auto &instance) {
        return instance->service.definition() == service.definition() &&
               same_resolved_signature(instance->signature, signature) &&
               same_scalars(*instance);
    });
    if (existing != instances_.end()) {
        auto &instance = **existing;
        for (const auto &context : call_contexts) {
            if (std::ranges::find(instance.call_contexts, context) == instance.call_contexts.end()) {
                instance.call_contexts.push_back(context);
            }
        }
        return instance;
    }

    auto instance =
        std::make_unique<ServiceInstance>(service, std::move(signature), type_map.copy(), std::move(scalars), false,
                                          false, false, false);
    instance->call_contexts = std::move(call_contexts);
    auto &result = *instance;
    instances_.push_back(std::move(instance));
    return result;
}

details::ServiceInstanceRegistry &GraphWiring::root_service_instances() {
    if (parent_ != nullptr) {
        return parent_->root_service_instances();
    }
    if (!service_instances_) {
        service_instances_ = std::make_unique<details::ServiceInstanceRegistry>();
    }
    return *service_instances_;
}

std::optional<WiringPoint> GraphWiring::require_service(const ServiceDefinition &service,
                                                        ResolvedSignature signature,
                                                        const TypeMap &type_map,
                                                        std::span<const WiringArgument> arguments) {
    auto &instance = root_service_instances().find_or_create(service, std::move(signature), type_map, arguments,
                                                             WiringContext::current().path());
    if (instance.signature.output == nullptr) {
        return std::nullopt;
    }

    return require_inherited_time_series(details::NestedBindingIdentity::object(&instance), instance.signature.name,
                                         *instance.signature.output);
}

} // namespace hg
