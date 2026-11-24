#pragma once

#include <hg/graph/details/nested_binding_identity.hpp>
#include <hg/graph/type_mapping.hpp>
#include <hg/graph/wiring_argument.hpp>
#include <hg/graph/wiring_template.hpp>
#include <hg/util/symbol.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace hg {

using service_client_id_t = std::int64_t;

namespace details {
struct ServiceInstance;
class RequestReplyServiceWiringDefinition;
}

class ServiceDefinition;

struct ServiceImplementationRequestInput {
    std::optional<util::symbol> name;
    const TimeSeriesType *type;
};

class ServiceWiringDefinition : public WiringDefinition {
  public:
    explicit ServiceWiringDefinition(Signature signature);
    ~ServiceWiringDefinition() override;

    const Signature &signature() const final { return signature_; }

    virtual bool implementation_requests_required() const noexcept = 0;
    virtual std::vector<ServiceImplementationRequestInput>
    implementation_request_inputs(const ResolvedSignature &signature) const = 0;
    virtual const TimeSeriesType *implementation_output_type(const ResolvedSignature &signature) const = 0;
    virtual std::vector<std::size_t> lifted_scalar_parameters(const Signature &) const { return {}; }
    virtual WiringPoint wire_implementation_requests(GraphWiring &wiring, const ResolvedSignature &signature,
                                                     details::NestedBindingIdentity identity,
                                                     bool bind_clients) const = 0;
    virtual void append_implementation_request_arguments(WiringPoint requests,
                                                         std::vector<WiringArgument> &arguments) const = 0;

    [[nodiscard]] std::optional<WiringPoint> wire(const WiringTemplate &caller, GraphWiring &wiring,
                                                  ResolvedSignature signature, const WiringArguments &argument_view,
                                                  std::span<const WiringArgument> arguments) const final;

    void validate_resolved_signature(const ResolvedSignature &signature) const;

  private:
    virtual std::optional<WiringPoint> wire_client(const ServiceDefinition &caller, GraphWiring &wiring,
                                                   ResolvedSignature signature,
                                                   const TypeMap &type_map,
                                                   std::span<const WiringArgument> arguments) const = 0;

    Signature signature_;
};

class ServiceDefinition : public WiringTemplate {
  public:
    explicit ServiceDefinition(std::shared_ptr<ServiceWiringDefinition> definition)
        : WiringTemplate{std::move(definition)} {}
    explicit ServiceDefinition(const WiringTemplate &wiring_template);

    const ServiceWiringDefinition &service_definition() const noexcept {
        return static_cast<const ServiceWiringDefinition &>(*definition());
    }

    WiringPoint implementation_requests(const TypeMap &type_map,
                                        std::span<const WiringArgument> scalar_arguments) const;
    WiringPoint implementation_requests_for_catch_all(const TypeMap &type_map, util::symbol lifted_scalar,
                                                      std::span<const WiringArgument> scalar_arguments) const;
    void implementation_replies(const TypeMap &type_map, WiringPoint replies,
                                std::span<const WiringArgument> scalar_arguments) const;
    void implementation_replies_for_catch_all(const TypeMap &type_map, WiringPoint replies,
                                               util::symbol lifted_scalar,
                                               std::span<const WiringArgument> scalar_arguments) const;

    bool implementation_requests_required() const noexcept {
        return service_definition().implementation_requests_required();
    }
    std::vector<ServiceImplementationRequestInput>
    implementation_request_inputs(const ResolvedSignature &signature) const {
        return service_definition().implementation_request_inputs(signature);
    }
    const TimeSeriesType *implementation_output_type(const ResolvedSignature &signature) const {
        return service_definition().implementation_output_type(signature);
    }
    std::vector<std::size_t> lifted_scalar_parameters(const Signature &implementation) const {
        return service_definition().lifted_scalar_parameters(implementation);
    }
    WiringPoint wire_implementation_requests(GraphWiring &wiring, const ResolvedSignature &signature,
                                             details::NestedBindingIdentity identity,
                                             bool bind_clients) const {
        return service_definition().wire_implementation_requests(wiring, signature, identity, bind_clients);
    }
    void append_implementation_request_arguments(WiringPoint requests,
                                                 std::vector<WiringArgument> &arguments) const {
        service_definition().append_implementation_request_arguments(requests, arguments);
    }
    void validate_resolved_signature(const ResolvedSignature &signature) const {
        service_definition().validate_resolved_signature(signature);
    }

};

class Service : public ServiceDefinition {
  public:
    static constexpr bool supports_implementation_requests = true;

    explicit Service(Signature signature);
    explicit Service(const ServiceDefinition &service);
    WiringPoint wire_catch_all_requests(GraphWiring &wiring, const ResolvedSignature &signature,
                                        details::NestedBindingIdentity identity,
                                        std::span<const std::size_t> lifted_parameters,
                                        bool bind_clients = true) const;
    void wire_forwarding_requests(GraphWiring &wiring, details::NestedBindingIdentity original_identity,
                                  details::NestedBindingIdentity catch_all_identity,
                                  std::span<const WiringArgument> lifted_scalars) const;
    void client_requests(const TypeMap &type_map, WiringPoint client_id,
                         std::span<const WiringArgument> arguments) const;
    std::optional<WiringPoint> client_replies(const TypeMap &type_map, WiringPoint client_id,
                                              std::span<const WiringArgument> scalar_arguments) const;
    void wire_client_requests(GraphWiring &wiring, details::ServiceInstance &instance,
                              std::span<const WiringArgument> arguments, WiringPoint client_id) const;
    std::optional<WiringPoint> wire_client_replies(GraphWiring &wiring, details::ServiceInstance &instance,
                                                   WiringPoint client_id) const;

  private:
    const details::RequestReplyServiceWiringDefinition &request_reply_definition() const;
};

class ReferenceService : public ServiceDefinition {
  public:
    static constexpr bool supports_implementation_requests = false;

    explicit ReferenceService(Signature signature);
};

class SubscriptionService : public ServiceDefinition {
  public:
    static constexpr bool supports_implementation_requests = true;

    explicit SubscriptionService(Signature signature);
};

} // namespace hg
