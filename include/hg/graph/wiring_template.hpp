#pragma once

#include <hg/graph/requirement.hpp>
#include <hg/graph/details/wiring_materialisation.hpp>
#include <hg/graph/wiring_arguments.hpp>
#include <hg/graph/wiring_point.hpp>
#include <hg/type/signature.hpp>

#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace hg {

class WiringArguments;
class WiringTemplate;
class GraphWiring;

namespace details {
template <typename Target, typename... Parameters> class TypeParameterizedWiring;
class WiringArgumentDescriptor;
}

class WiringDefinition {
  public:
    virtual ~WiringDefinition() = default;

    virtual const Signature &signature() const = 0;
    virtual RequirementResult check_requirements(const WiringArguments &) const { return accept; }
    virtual bool preserves_input_point(std::size_t) const noexcept { return false; }
    virtual bool allows_output_inference() const noexcept { return false; }
    virtual bool same_binding_type_map(const TypeMap &left, const TypeMap &right) const {
        return left.has_same_mappings(right);
    }
    virtual void resolve_additional_types(const TypeMap &) const {}
    virtual std::optional<util::symbol> label(const ResolvedSignature &,
                                              std::span<const WiringArgument>) const {
        return std::nullopt;
    }
    [[nodiscard]] virtual std::optional<WiringPoint>
    wire(const WiringTemplate &caller, GraphWiring &wiring, ResolvedSignature signature,
         const WiringArguments &argument_view, std::span<const WiringArgument> arguments) const = 0;
    [[nodiscard]] virtual std::optional<WiringPoint> invoke(const WiringTemplate &caller, GraphWiring &wiring,
                                                            std::span<const WiringArgument> arguments,
                                                            const TypeMap *seed_type_map) const;
    [[nodiscard]] virtual details::PreparedWiringTemplateCalls
    prepare(const WiringTemplate &caller, GraphWiring &wiring, std::span<const WiringArgument> arguments,
            const TypeMap *seed_type_map, const Signature *parameter_aliases) const;
};

struct WiringConfiguration {
    Signature signature;
    std::shared_ptr<const TypeMap> type_map;
    std::shared_ptr<const WiringConfiguration> forwarding;
};

class WiringTemplate {
  public:
    explicit WiringTemplate(std::shared_ptr<WiringDefinition> definition)
        : definition_{std::move(definition)} {}

    virtual ~WiringTemplate();

    const Signature &signature() const {
        return configuration_ == nullptr ? definition_->signature() : configuration_->signature;
    }

    const WiringDefinition *definition() const noexcept { return definition_.get(); }
    const std::shared_ptr<WiringDefinition> &shared_definition() const noexcept { return definition_; }

    const TypeMap *configured_type_map() const noexcept {
        return configuration_ == nullptr ? nullptr : configuration_->type_map.get();
    }

    bool has_forwarded_signature() const noexcept {
        return configuration_ != nullptr && configuration_->forwarding != nullptr;
    }

    // Engine API. Returns configured bindings combined with one wiring-call mapping.
    [[nodiscard]] TypeMap effective_type_map(const TypeMap *type_map = nullptr) const;

    // Engine API. Replace or extend this handle's immutable type configuration.
    void configure_type_map(TypeMap type_map);

    // Configure a public signature that forwards through the current configuration.
    void configure_forwarded_signature(Signature signature);

    // Assign a template-instance name without changing a shared declared signature.
    // Call before wiring the template.
    void set_name(util::symbol name) {
        auto current = configuration_snapshot();
        auto configuration = std::make_shared<WiringConfiguration>(*current);
        configuration->signature = configuration->signature.with_name(name);
        configuration_ = std::move(configuration);
    }

    bool preserves_input_point(std::size_t index) const noexcept {
        if (configuration_ != nullptr && configuration_->forwarding != nullptr) {
            const auto &target_signature = configuration_->forwarding->signature;
            const auto target_fixed_count =
                target_signature.first_variadic_parameter().value_or(target_signature.parameter_count());
            const auto target_index = index < target_fixed_count ? index : target_fixed_count;
            if (target_index >= target_signature.parameter_count()) {
                return false;
            }
            auto target = WiringTemplate{definition_};
            target.configuration_ = configuration_->forwarding;
            return target.preserves_input_point(target_index);
        }
        return definition_->preserves_input_point(index);
    }
    bool allows_output_inference() const noexcept {
        return definition_->allows_output_inference();
    }
    // Binding equivalence retains type mappings consumed by this template.
    bool same_binding_type_map(const TypeMap &left, const TypeMap &right) const {
        return definition_->same_binding_type_map(left, right);
    }
    [[nodiscard]] std::optional<WiringPoint> invoke(GraphWiring &wiring,
                                                    std::span<const WiringArgument> arguments,
                                                    const TypeMap *seed_type_map = nullptr) const;
    [[nodiscard]] std::optional<WiringPoint> invoke_default(GraphWiring &wiring,
                                                            std::span<const WiringArgument> arguments,
                                                            const TypeMap *seed_type_map = nullptr) const;
    [[nodiscard]] details::PreparedWiringTemplateCalls
    prepare_default_calls(GraphWiring &wiring, std::span<const WiringArgument> arguments,
                          const TypeMap *seed_type_map, const Signature *parameter_aliases) const;
    [[nodiscard]] details::PreparedWiringTemplateCalls
    prepare_calls(GraphWiring &wiring, std::span<const WiringArgument> arguments, const TypeMap *seed_type_map,
                  const Signature *parameter_aliases = nullptr) const;
    [[nodiscard]] std::optional<WiringPoint>
    wire(GraphWiring &wiring, ResolvedSignature signature, const WiringArguments &argument_view,
         std::span<const WiringArgument> arguments) const;

    template <typename... Arguments>
        requires(details::graph_code_argument<Arguments> && ...)
    std::optional<WiringPoint> operator()(Arguments &&...arguments) const & {
        auto values = details::make_wiring_arguments(std::forward<Arguments>(arguments)...);

        return (*this)(std::span<const WiringArgument>{values});
    }

    std::optional<WiringPoint> operator()(std::span<const WiringPoint> arguments) const & {
        auto values = std::vector<WiringArgument>{};
        values.reserve(arguments.size());

        for (const auto argument : arguments) {
            values.emplace_back(argument);
        }

        return (*this)(std::span<const WiringArgument>{values});
    }

    std::optional<WiringPoint> operator()(std::span<const WiringArgument> arguments) const &;

    template <typename... Arguments>
        requires(details::graph_code_argument<Arguments> && ...)
    std::optional<WiringPoint> operator()(const TypeMap &type_map, Arguments &&...arguments) const & {
        auto values = details::make_wiring_arguments(std::forward<Arguments>(arguments)...);

        return (*this)(type_map, std::span<const WiringArgument>{values});
    }

    std::optional<WiringPoint> operator()(const TypeMap &type_map, std::span<const WiringPoint> arguments) const & {
        auto values = std::vector<WiringArgument>{};
        values.reserve(arguments.size());

        for (const auto argument : arguments) {
            values.emplace_back(argument);
        }

        return (*this)(type_map, std::span<const WiringArgument>{values});
    }

    std::optional<WiringPoint> operator()(const TypeMap &type_map,
                                          std::span<const WiringArgument> arguments) const &;

  private:
    [[nodiscard]] details::PreparedWiringTemplateCalls
    prepare_default_calls_impl(GraphWiring &wiring, std::span<const WiringArgument> arguments,
                               const TypeMap *seed_type_map, const Signature *parameter_aliases,
                               bool apply_inference,
                               std::span<const TimeSeriesType *const> selected_forms = {}) const;
    [[nodiscard]] std::shared_ptr<const WiringConfiguration> configuration_snapshot() const;

    std::shared_ptr<WiringDefinition> definition_;
    std::shared_ptr<const WiringConfiguration> configuration_;
};

} // namespace hg
