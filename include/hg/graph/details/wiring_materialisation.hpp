#pragma once

#include <hg/graph/wiring_argument.hpp>
#include <hg/type/signature.hpp>

#include <compare>
#include <cstddef>
#include <exception>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace hg {

class GraphWiring;
class WiringDefinition;
class WiringTemplate;

namespace details {

struct PreparedWiringCall : ResolvedWiringSignatureMatch {
    // Borrowed from the caller that retains it through candidate selection.
    std::span<const unsigned char> preserved_inputs;
    std::vector<const Variable *> observed_type_variables;

    const Type *argument_type(std::size_t index, const WiringArgument &argument) const noexcept;
    const TimeSeriesType *materialisation_target(std::size_t index) const noexcept;
    bool preserves_input_point(std::size_t index) const noexcept { return preserved_inputs[index] != 0; }
    bool same_concrete_binding(const PreparedWiringCall &other) const;
    double binding_cost(std::span<const WiringArgument> arguments,
                        bool include_reference_adaptation = true) const;
};

struct PreparedWiringTemplateCall {
    ResolvedWiringSignatureMatch match;
    std::shared_ptr<WiringDefinition> definition;
    std::shared_ptr<PreparedWiringTemplateCall> target_call;
    std::vector<const Variable *> observed_type_variables;
    std::vector<unsigned char> preserved_inputs;
    std::vector<const Type *> argument_types;
    std::vector<std::optional<std::size_t>> supplied_argument_indices;
    std::vector<InputValidity> argument_validity;
    std::vector<unsigned char> argument_valid_items;
    std::vector<std::size_t> scalar_lifted_inputs;
    std::vector<std::size_t> literal_inputs;
    double binding_cost{};
    std::function<std::optional<WiringPoint>(GraphWiring &, std::span<const WiringArgument>, util::symbol)> commit;
};

bool same_prepared_wiring_template_binding(const PreparedWiringTemplateCall &left,
                                           const PreparedWiringTemplateCall &right);

struct PreparedWiringTemplateCalls {
    std::vector<PreparedWiringTemplateCall> calls;
    std::exception_ptr completion_error;
    std::string rejection_message;
};

struct WiringCallPreparationResult {
    std::vector<PreparedWiringCall> calls;
    std::exception_ptr completion_error;
};

class WiringCallPreparation {
  public:
    WiringCallPreparation(const Signature &signature, std::span<const WiringArgument> arguments,
                          const TypeMap *seed_type_map = nullptr,
                          std::span<const TimeSeriesType *const> selected_forms = {});

    bool empty() const noexcept { return matches_.empty(); }
    WiringCallPreparationResult complete(std::span<const unsigned char> preserved_inputs,
                                         const WiringArguments &argument_context,
                                         const std::function<void(const TypeMap &)> &completion = {},
                                         bool allow_inferred_output = false);

  private:
    const Signature *signature_;
    std::vector<WiringSignatureMatch> matches_;
};
void bind_materialisation_forms(GraphWiring &wiring, const WiringTemplate &implementation,
                                std::span<WiringArgument> arguments,
                                std::span<const TimeSeriesType *const> selected_forms);
void require_concrete_materialisation_forms(GraphWiring &wiring, const WiringTemplate &implementation,
                                            std::span<const WiringArgument> arguments,
                                            std::span<const TimeSeriesType *const> selected_forms);

} // namespace details
} // namespace hg
