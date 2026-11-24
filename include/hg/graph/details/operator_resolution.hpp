#pragma once

#include <hg/graph/wiring_error.hpp>
#include <hg/graph/wiring_template.hpp>

#include <optional>
#include <vector>

namespace hg::details {

struct OperatorResolutionMatch {
    const WiringTemplate *implementation;
    SignatureResolution resolution;
    std::vector<const TimeSeriesType *> argument_forms;
    std::vector<std::optional<std::size_t>> supplied_argument_indices;
    std::vector<WiringArgumentFormMatch> argument_form_matches;
    std::vector<unsigned char> preserved_inputs;
    std::vector<const Type *> argument_types;
    std::vector<InputValidity> argument_validity;
    std::vector<unsigned char> argument_valid_items;
    std::vector<std::size_t> scalar_lifted_inputs;
    std::vector<std::size_t> literal_inputs;
    std::vector<const Variable *> observed_type_variables;
    double materialisation_cost{};
    double binding_cost{};
    std::shared_ptr<PreparedWiringTemplateCall> prepared_call;
};

struct OperatorResolutionResult {
    std::optional<OperatorResolutionMatch> selected;
    std::vector<WiringCandidateDiagnostic> failures;
    bool ambiguous{};
};

} // namespace hg::details
