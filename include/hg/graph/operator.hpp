#pragma once

#include <hg/graph/details/operator_resolution.hpp>
#include <hg/graph/wiring_template.hpp>

#include <concepts>
#include <memory>
#include <type_traits>
#include <utility>
#include <vector>

namespace hg {

class OperatorWiringDefinition : public WiringDefinition {
  public:
    explicit OperatorWiringDefinition(Signature prototype, std::span<const Variable *const> type_parameters = {});
    ~OperatorWiringDefinition() override;

    const Signature &signature() const final { return prototype_; }

    void add_overload(std::unique_ptr<WiringTemplate> implementation);

    details::OperatorResolutionResult resolve_overloads(
        const WiringTemplate &caller, GraphWiring &wiring, std::span<const WiringArgument> arguments,
        const TypeMap *seed_type_map, std::span<const WiringTemplate *const> candidates) const;

    [[nodiscard]] std::optional<WiringPoint> invoke(const WiringTemplate &caller, GraphWiring &wiring,
                                                    std::span<const WiringArgument> arguments,
                                                    const TypeMap *seed_type_map) const final;
    [[nodiscard]] details::PreparedWiringTemplateCalls
    prepare(const WiringTemplate &caller, GraphWiring &wiring, std::span<const WiringArgument> arguments,
            const TypeMap *seed_type_map, const Signature *parameter_aliases) const final;
    [[nodiscard]] std::optional<WiringPoint>
    wire(const WiringTemplate &, GraphWiring &, ResolvedSignature, const WiringArguments &,
         std::span<const WiringArgument>) const final;

  private:
    template <typename CandidateRange>
    auto analyze_overloads(GraphWiring &wiring, const Signature &prototype,
                           std::span<const WiringArgument> arguments,
                           const TypeMap *seed_type_map, const CandidateRange &candidates,
                           bool record_scalar_reads) const;

    Signature prototype_;
    std::vector<const Variable *> type_parameters_;
    std::vector<std::unique_ptr<WiringTemplate>> overloads_;
};

class Operator : public WiringTemplate {
  public:
    explicit Operator(Signature prototype, std::span<const Variable *const> type_parameters = {});
    ~Operator() override;

    virtual details::WiringAnnotations result_annotations(std::span<const WiringArgument>) const noexcept {
        return {};
    }

    template <typename Implementation>
        requires std::derived_from<std::remove_cvref_t<Implementation>, WiringTemplate>
    std::remove_cvref_t<Implementation> &overload(Implementation &&implementation) {
        using Stored = std::remove_cvref_t<Implementation>;
        auto stored = std::make_unique<Stored>(std::forward<Implementation>(implementation));
        auto &result = *stored;
        operator_definition().add_overload(std::move(stored));
        return result;
    }

    // Resolve borrowed candidates without caching or wiring. The selected implementation pointer remains borrowed.
    details::OperatorResolutionResult resolve_overloads(
        GraphWiring &wiring, std::span<const WiringArgument> arguments, const TypeMap *seed_type_map,
        std::span<const WiringTemplate *const> candidates) const {
        return operator_definition().resolve_overloads(*this, wiring, arguments, seed_type_map, candidates);
    }

    OperatorWiringDefinition &operator_definition() noexcept {
        return static_cast<OperatorWiringDefinition &>(*shared_definition());
    }
    const OperatorWiringDefinition &operator_definition() const noexcept {
        return static_cast<const OperatorWiringDefinition &>(*shared_definition());
    }

};

} // namespace hg
