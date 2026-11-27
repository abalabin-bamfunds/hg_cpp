#include <hg/graph/operator.hpp>

#include <hg/graph/context.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/details/normalized_wiring_arguments.hpp>
#include <hg/graph/details/variadic_wiring_record.hpp>
#include <hg/graph/details/wiring_materialisation.hpp>
#include <hg/graph/details/wiring_record.hpp>
#include <hg/graph/details/wiring_record_overlay.hpp>
#include <hg/graph/wiring_arguments.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/graph/wiring_error.hpp>
#include <hg/scalar/inference.hpp>
#include <hg/scalar/value.hpp>
#include <hg/time_series/tsb/details/wiring.hpp>
#include <hg/type/time_series_bundle_type.hpp>
#include <hg/type/time_series_value_type.hpp>
#include <hg/type/details/resolver_type_resolution_error.hpp>
#include <hg/type/type_resolution_error.hpp>

#include "operator_resolution_cache.hpp"

#include <algorithm>
#include <compare>
#include <exception>
#include <iterator>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <utility>

namespace hg {
namespace {

struct OverloadCandidate {
    const WiringTemplate *implementation;
    SignatureResolution resolution;
    std::vector<const Type *> argument_types;
    std::vector<std::optional<std::size_t>> supplied_argument_indices;
    std::vector<InputValidity> argument_validity;
    std::vector<unsigned char> argument_valid_items;
    std::vector<std::size_t> scalar_lifted_inputs;
    std::vector<std::size_t> literal_inputs;
    std::vector<const Variable *> observed_type_variables;
    std::vector<WiringArgumentFormMatch> argument_forms;
    double materialisation_cost;
    double binding_cost;
    std::shared_ptr<details::PreparedWiringTemplateCall> prepared_call;
};

WiringFailureStage failure_stage(TypeResolutionErrorCode code) noexcept {
    switch (code) {
    case TypeResolutionErrorCode::argument_count:
        return WiringFailureStage::argument_count;
    case TypeResolutionErrorCode::mismatch:
    case TypeResolutionErrorCode::ambiguous_constraint:
        return WiringFailureStage::type_match;
    case TypeResolutionErrorCode::unmapped_variable:
    case TypeResolutionErrorCode::invalid_type_map:
        return WiringFailureStage::resolver;
    }
    return WiringFailureStage::resolver;
}

std::partial_ordering compare_input_requirement_preference(const OverloadCandidate &left,
                                                           const OverloadCandidate &right,
                                                           std::size_t parameter_count) noexcept {
    auto left_better = false;
    auto right_better = false;
    for (auto index = std::size_t{}; index < parameter_count; ++index) {
        const auto &left_parameter = left.resolution.signature.parameters[index];
        const auto right_index = [&]() -> std::optional<std::size_t> {
            if (left.supplied_argument_indices[index] && !left_parameter.context) {
                for (auto right_index = std::size_t{}; right_index < right.supplied_argument_indices.size();
                     ++right_index) {
                    if (right.supplied_argument_indices[right_index] == left.supplied_argument_indices[index]) {
                        return right_index;
                    }
                }
                return std::nullopt;
            }

            const auto &right_parameters = right.resolution.signature.parameters;
            const auto named_parameter =
                std::ranges::find(right_parameters, left_parameter.name, &ResolvedParameter::name);
            if (named_parameter != right_parameters.end()) {
                return static_cast<std::size_t>(named_parameter - right_parameters.begin());
            }
            return index;
        }();
        if (!right_index) {
            continue;
        }
        const auto &right_parameter = right.resolution.signature.parameters[*right_index];
        if (left_parameter.type->is_scalar() && right_parameter.type->is_scalar()) {
            const auto left_requires_presence = !left_parameter.accepts_absent_scalar;
            const auto right_requires_presence = !right_parameter.accepts_absent_scalar;
            left_better |= left_requires_presence && !right_requires_presence;
            right_better |= right_requires_presence && !left_requires_presence;
            continue;
        }
        if (!left_parameter.type->is_time_series() || !right_parameter.type->is_time_series()) {
            continue;
        }
        const auto left_supports_valid_items = left_parameter.valid_items;
        const auto right_supports_valid_items = right_parameter.valid_items;
        if (left.argument_valid_items[index]) {
            left_better |= left_supports_valid_items && !right_supports_valid_items;
            right_better |= right_supports_valid_items && !left_supports_valid_items;
        } else {
            left_better |= !left_supports_valid_items && right_supports_valid_items;
            right_better |= !right_supports_valid_items && left_supports_valid_items;
        }
        if (left.argument_validity[index] == optional || right.argument_validity[*right_index] == optional) {
            continue;
        }

        const auto left_required = left_parameter.validity != optional;
        const auto right_required = right_parameter.validity != optional;
        left_better |= left_required && !right_required;
        right_better |= right_required && !left_required;
    }

    if (left_better == right_better) {
        return left_better ? std::partial_ordering::unordered : std::partial_ordering::equivalent;
    }
    return left_better ? std::partial_ordering::less : std::partial_ordering::greater;
}

std::partial_ordering compare_argument_form_preference(const OverloadCandidate &left,
                                                       const OverloadCandidate &right) {
    auto left_better = false;
    auto right_better = false;

    for (const auto index : left.scalar_lifted_inputs) {
        if (!std::ranges::contains(right.scalar_lifted_inputs, index)) {
            right_better = true;
        }
    }
    for (const auto index : right.scalar_lifted_inputs) {
        if (!std::ranges::contains(left.scalar_lifted_inputs, index)) {
            left_better = true;
        }
    }

    for (auto left_index = std::size_t{}; left_index < left.supplied_argument_indices.size(); ++left_index) {
        const auto supplied_index = left.supplied_argument_indices[left_index];
        if (!supplied_index || !std::ranges::contains(left.literal_inputs, *supplied_index)) {
            continue;
        }

        auto right_index = std::size_t{};
        while (right_index < right.supplied_argument_indices.size() &&
               right.supplied_argument_indices[right_index] != supplied_index) {
            ++right_index;
        }
        if (right_index == right.supplied_argument_indices.size()) {
            continue;
        }

        const auto &left_type = *left.resolution.signature.parameters[left_index].type;
        const auto &right_type = *right.resolution.signature.parameters[right_index].type;
        const auto *left_scalar = type_cast<ScalarType>(&left_type);
        const auto *right_scalar = type_cast<ScalarType>(&right_type);
        const auto *left_series = type_cast<TimeSeriesValueType>(&left_type);
        const auto *right_series = type_cast<TimeSeriesValueType>(&right_type);
        left_better |= left_scalar != nullptr && right_series != nullptr &&
                       left_scalar == &right_series->value_type();
        right_better |= right_scalar != nullptr && left_series != nullptr &&
                        right_scalar == &left_series->value_type();
    }

    if (left_better && right_better) {
        return std::partial_ordering::unordered;
    }
    if (left_better) {
        return std::partial_ordering::less;
    }
    if (right_better) {
        return std::partial_ordering::greater;
    }
    return std::partial_ordering::equivalent;
}

bool preferred(const OverloadCandidate &candidate, const OverloadCandidate &other) {
    const auto argument_form_preference = compare_argument_form_preference(candidate, other);
    if (argument_form_preference != std::partial_ordering::equivalent) {
        return argument_form_preference == std::partial_ordering::less;
    }

    const auto &candidate_signature = candidate.implementation->signature();
    const auto &other_signature = other.implementation->signature();
    const auto candidate_variadic = candidate_signature.has_variadic_parameters();
    const auto other_variadic = other_signature.has_variadic_parameters();
    if (candidate_variadic != other_variadic) {
        return !candidate_variadic;
    }
    if (candidate_variadic) {
        const auto candidate_fixed = *candidate_signature.first_variadic_parameter();
        const auto other_fixed = *other_signature.first_variadic_parameter();
        const auto shared_fixed = std::min(candidate_fixed, other_fixed);
        if (candidate_fixed == other_fixed) {
            const auto parameter_count = candidate_signature.parameter_count();
            const auto specificity = parameter_count == other_signature.parameter_count()
                                         ? details::compare_parameter_specificity(candidate_signature, other_signature,
                                                                                  candidate.argument_types,
                                                                                  other.argument_types, parameter_count)
                                         : std::partial_ordering::unordered;
            if (specificity != std::partial_ordering::equivalent) {
                return specificity == std::partial_ordering::less;
            }
            const auto shared_parameters = std::min(candidate.resolution.signature.parameters.size(),
                                                    other.resolution.signature.parameters.size());
            return compare_input_requirement_preference(candidate, other, shared_parameters) ==
                   std::partial_ordering::less;
        }

        const auto shared_specificity = details::compare_parameter_specificity(
            candidate_signature, other_signature, candidate.argument_types, other.argument_types, shared_fixed);
        const auto prefix_length =
            candidate_fixed > other_fixed ? std::partial_ordering::less : std::partial_ordering::greater;
        const auto preferences_agree =
            shared_specificity == std::partial_ordering::equivalent || shared_specificity == prefix_length;
        return preferences_agree && prefix_length == std::partial_ordering::less;
    }
    const auto shared_parameters = std::min(candidate.resolution.signature.parameters.size(),
                                            other.resolution.signature.parameters.size());
    const auto parameter_count = candidate_signature.parameter_count();
    const auto specificity = parameter_count == other_signature.parameter_count()
                                 ? details::compare_parameter_specificity(candidate_signature, other_signature,
                                                                         candidate.argument_types,
                                                                         other.argument_types, parameter_count)
                                 : std::partial_ordering::unordered;
    if (specificity != std::partial_ordering::equivalent) {
        return specificity == std::partial_ordering::less;
    }
    return compare_input_requirement_preference(candidate, other, shared_parameters) ==
           std::partial_ordering::less;
}

std::vector<util::symbol> current_path() {
    auto result = std::vector<util::symbol>{};
    for (auto *path = WiringContext::current().path(); path != nullptr; path = path->parent) {
        result.push_back(path->label);
    }
    std::ranges::reverse(result);
    return result;
}

WiringSignatureDiagnostic diagnostic_signature(const WiringTemplate &implementation) {
    auto parameters = std::vector<WiringParameterDiagnostic>{};
    parameters.reserve(implementation.signature().parameter_count());
    for (auto index = std::size_t{}; index < implementation.signature().parameter_count(); ++index) {
        const auto &parameter = implementation.signature().parameter(index);
        parameters.push_back({parameter.name, parameter.type, parameter.validity, parameter.valid_items});
    }

    return {implementation.signature().name(), std::move(parameters)};
}

WiringCandidateDiagnostic failure(const WiringTemplate &implementation, const TypeResolutionError &error) {
    return {
        .signature = diagnostic_signature(implementation),
        .stage = failure_stage(error.code()),
        .subject = error.subject(),
        .expected = error.expected(),
        .supplied = error.supplied(),
        .message = error.what(),
    };
}

WiringCandidateDiagnostic failure(const WiringTemplate &implementation, WiringFailureStage stage, std::string message) {
    return {
        .signature = diagnostic_signature(implementation),
        .stage = stage,
        .subject = std::nullopt,
        .expected = nullptr,
        .supplied = nullptr,
        .message = std::move(message),
    };
}

WiringCandidateDiagnostic matched_failure(const WiringTemplate &implementation, const ResolvedSignature &resolution,
                                          std::span<const WiringArgumentFormMatch> forms, double cost,
                                          WiringFailureStage stage, std::string message) {
    auto result = failure(implementation, stage, std::move(message));
    result.joint_materialisation_cost = cost;
    result.bindings.reserve(forms.size());
    const auto &signature = implementation.signature();
    for (const auto &form : forms) {
        const auto index = form.argument_index;
        const auto parameter_name = index < signature.parameter_count()
                                        ? signature.parameter(index).name
                                        : util::symbol{std::to_string(index)};
        auto offered_type = std::string{form.offered_type->format_name()};
        auto accepted_type = std::string{};
        if (index < resolution.parameters.size()) {
            accepted_type = resolution.parameters[index].type->format_name();
        }
        auto materialisation_type = std::string{};
        if (form.materialisation_target != nullptr) {
            materialisation_type = form.materialisation_target->format_name();
        }
        result.bindings.push_back({index, parameter_name, std::move(offered_type), std::move(accepted_type),
                                   std::move(materialisation_type), form.materialisation_cost});
    }
    return result;
}

WiringDiagnostic diagnostic(const Signature &prototype, std::vector<util::symbol> path,
                            std::span<const WiringArgument> supplied, std::vector<WiringCandidateDiagnostic> candidates,
                            bool ambiguous = false) {
    auto arguments = std::vector<WiringParameterDiagnostic>{};
    arguments.reserve(supplied.size());
    for (auto index = std::size_t{}; index < supplied.size(); ++index) {
        const auto name =
            supplied[index].name().value_or(index < prototype.parameter_count() ? prototype.parameter(index).name
                                                                                : util::symbol{std::to_string(index)});
        const auto validity = supplied[index].requires_optional() ? InputValidity::optional : InputValidity::required;
        auto argument = WiringParameterDiagnostic{name, &supplied[index].type(), validity,
                                                  supplied[index].annotations().valid_items};
        const auto append_form = [&](const Type &type, double cost, bool direct) {
            auto text = std::string{type.format_name()};
            argument.offered_forms.push_back({std::move(text), cost, direct});
        };
        if (!supplied[index].is_time_series()) {
            append_form(supplied[index].type(), 0.0, true);
        } else {
            const auto point = supplied[index].time_series();
            if (point.has_default_materialisation()) {
                append_form(supplied[index].type(), 0.0, true);
            }
            for (const auto &option : point.materialisation_options()) {
                append_form(*option.target_type, option.cost, false);
            }
        }
        arguments.push_back(std::move(argument));
    }

    return {prototype.name(), std::move(path), std::move(arguments), std::move(candidates), ambiguous};
}

using ArgumentKey = details::OperatorArgumentKey;

std::size_t source_group_index(std::vector<const details::WiringRecord *> &sources,
                               const details::WiringRecord *record) {
    const auto existing = std::ranges::find(sources, record);
    if (existing != sources.end()) {
        return static_cast<std::size_t>(existing - sources.begin());
    }
    sources.push_back(record);
    return sources.size() - 1;
}

bool append_argument_key(std::vector<ArgumentKey> &result,
                         std::vector<const details::WiringRecord *> &sources, const WiringArgument &argument) {
    if (argument.is_graph()) {
        const auto &graph = argument.graph();
        if (!graph.is_prepared()) {
            return false;
        }
        const auto &structures = graph.structures();
        const auto cacheable = std::visit(
            [](const auto &value) {
                using Value = std::remove_cvref_t<decltype(value)>;
                if constexpr (std::same_as<Value, details::GraphWiringStructure>) {
                    return value.cacheable();
                } else {
                    return !value.empty() &&
                           std::ranges::all_of(value, &details::GraphWiringStructure::cacheable);
                }
            },
            structures);
        if (!cacheable) {
            return false;
        }
        result.push_back({.type = nullptr,
                          .graph_structures = structures,
                          .present = true,
                          .name = argument.name(),
                          .requires_passive = argument.annotations().passive,
                          .variadic_capture_mode = argument.variadic_capture_mode()});
        return true;
    }

    auto options = std::vector<std::pair<const TimeSeriesType *, double>>{};
    auto has_default_materialisation = false;
    auto source_group = static_cast<std::size_t>(-1);
    if (argument.is_time_series()) {
        const auto point = argument.time_series();
        has_default_materialisation = point.has_default_materialisation();
        source_group = source_group_index(sources, point.record()->source_identity());
        for (const auto &option : point.materialisation_options()) {
            options.emplace_back(option.target_type, option.cost);
        }
    }
    result.push_back({.type = &argument.type(),
                      .concrete_scalar_type =
                          argument.is_scalar() && argument.present() &&
                                  ScalarInferenceDispatch::instance().has_source(argument.scalar_runtime_type())
                              ? &argument.concrete_type()
                              : nullptr,
                      .present = argument.present(),
                      .name = argument.name(),
                      .requires_optional = argument.requires_optional(),
                      .requires_valid_items = argument.annotations().valid_items,
                      .requires_passive = argument.annotations().passive,
                      .variadic_capture_mode = argument.variadic_capture_mode(),
                      .has_default_materialisation = has_default_materialisation,
                      .materialisation_options = std::move(options),
                      .source_group = source_group});

    if (!argument.is_time_series()) {
        return true;
    }

    const auto *record = details::variadic_wiring_record(argument.time_series());
    if (record == nullptr) {
        if (type_cast<TimeSeriesBundleType>(&argument.time_series().type().target_type()) == nullptr) {
            return true;
        }

        const auto original_arguments =
            details::time_series_bundle_variadic_wiring_operations().original_arguments(argument.time_series());
        if (!original_arguments) {
            return true;
        }
        for (const auto &original : *original_arguments) {
            if (!append_argument_key(result, sources, original)) {
                return false;
            }
        }
        return true;
    }

    for (const auto &item : record->argument_descriptors()) {
        result.push_back({.type = &item.type(),
                          .present = item.present(),
                          .name = item.name(),
                          .requires_optional = item.requires_optional(),
                          .requires_valid_items = item.annotations().valid_items,
                          .requires_passive = item.annotations().passive,
                          .variadic_capture_mode = item.variadic_mode()});
    }
    return true;
}

std::optional<std::vector<ArgumentKey>> argument_key(std::span<const WiringArgument> arguments) {
    if (std::ranges::any_of(arguments, &WiringArgument::is_literal)) {
        return std::nullopt;
    }

    auto result = std::vector<ArgumentKey>{};
    auto sources = std::vector<const details::WiringRecord *>{};
    result.reserve(arguments.size());

    for (const auto &argument : arguments) {
        if (!append_argument_key(result, sources, argument)) {
            return std::nullopt;
        }
    }

    return result;
}

std::optional<Scalar<>> scalar(std::span<const details::WiringArgumentDescriptor> arguments, std::size_t index) {
    if (index >= arguments.size()) {
        return std::nullopt;
    }

    const auto &argument = arguments[index];
    if (!argument.is_scalar() || !argument.present()) {
        return std::nullopt;
    }

    return argument.scalar();
}

using ScalarRead = details::OperatorScalarRead;

struct ScalarReads {
    const WiringTemplate *implementation{};
    bool cacheable{true};
    std::vector<ScalarRead> values;
};

struct OperatorResolutionAnalysis {
    details::OperatorResolutionResult resolution;
    ScalarReads scalar_reads;
};

void record_scalar_read(void *context, std::size_t index, Scalar<> value) {
    auto &reads = *static_cast<ScalarReads *>(context);
    if (!value.type().supports_equality() || !value.type().supports_hash()) {
        reads.cacheable = false;
        return;
    }

    if (std::ranges::any_of(reads.values, [&](const auto &read) {
            return read.implementation == reads.implementation && read.index == index;
        })) {
        return;
    }

    reads.values.push_back({reads.implementation, index, ScalarValue<>{value}});
}

} // namespace

OperatorWiringDefinition::OperatorWiringDefinition(Signature prototype,
                                                   std::span<const Variable *const> type_parameters)
    : prototype_{std::move(prototype)}, type_parameters_{type_parameters.begin(), type_parameters.end()} {}

OperatorWiringDefinition::~OperatorWiringDefinition() = default;

void OperatorWiringDefinition::add_overload(std::unique_ptr<WiringTemplate> implementation) {
    if (!prototype_.has_output() && implementation->signature().has_output()) {
        throw std::invalid_argument{"an outputless operator cannot have an output overload"};
    }
    overloads_.push_back(std::move(implementation));
}

template <typename CandidateRange>
auto OperatorWiringDefinition::analyze_overloads(
    GraphWiring &wiring, const Signature &prototype, std::span<const WiringArgument> arguments,
    const TypeMap *seed_type_map,
    const CandidateRange &candidates, bool record_reads) const {
    auto analysis = OperatorResolutionAnalysis{};
    auto &scalar_reads = analysis.scalar_reads;
    auto explicit_type_parameters = std::vector<const Variable *>{};
    if (seed_type_map != nullptr) {
        for (const auto *variable : type_parameters_) {
            if (seed_type_map->find(*variable) != nullptr) {
                explicit_type_parameters.push_back(variable);
            }
        }
    }

    const auto matches_prototype_parameter = [&](const Variable &variable, const ResolvedSignature &resolved,
                                                 const TypeMap *type_map) {
        const auto *mapped = type_map == nullptr ? nullptr : std::get_if<const Type *>(type_map->find(variable));
        const auto *variable_type = dynamic_cast<const Type *>(&variable);
        if (mapped == nullptr || *mapped == nullptr || variable_type == nullptr) {
            return false;
        }

        auto used = false;
        for (auto index = std::size_t{}; index < prototype_.parameter_count(); ++index) {
            if (prototype_.parameter(index).type != variable_type) {
                continue;
            }
            used = true;
            if (index >= resolved.parameters.size() || resolved.parameters[index].type != *mapped) {
                return false;
            }
        }
        return used;
    };

    auto applicable = std::vector<OverloadCandidate>{};
    auto failures = std::vector<WiringCandidateDiagnostic>{};
    applicable.reserve(std::ranges::size(candidates));
    failures.reserve(std::ranges::size(candidates));
    auto temporary_records = details::WiringRecordOverlay{wiring};

    for (auto variadic = false;; variadic = true) {
        for (const auto *implementation : candidates) {
            if (implementation->signature().has_variadic_parameters() != variadic) {
                continue;
            }

            auto candidate_type_map = std::optional<TypeMap>{};
            auto *candidate_seed_type_map = seed_type_map;
            if (implementation->configured_type_map() != nullptr) {
                try {
                    candidate_type_map.emplace(implementation->effective_type_map(seed_type_map));
                } catch (const TypeResolutionError &error) {
                    failures.push_back(failure(*implementation, error));
                    continue;
                }
                candidate_seed_type_map = &*candidate_type_map;
            }
            const auto &signature = implementation->signature();
            if (implementation->has_forwarded_signature() || signature.has_inference_callbacks()) {
                auto prepared = details::PreparedWiringTemplateCalls{};
                try {
                    prepared = implementation->prepare_calls(wiring, arguments, candidate_seed_type_map, &prototype);
                } catch (const TypeResolutionError &error) {
                    failures.push_back(failure(*implementation, error));
                    continue;
                } catch (const WiringError &error) {
                    const auto callback_failure = std::ranges::any_of(error.contexts(), [](const auto &context) {
                        return context.stage == WiringFailureStage::callback;
                    });
                    if (!callback_failure) {
                        failures.push_back(
                            failure(*implementation, WiringFailureStage::argument_count, error.what()));
                        continue;
                    }
                    failures.push_back(failure(*implementation, WiringFailureStage::callback, error.what()));
                    throw WiringError{diagnostic(prototype, current_path(), arguments, std::move(failures)),
                                      std::current_exception()};
                } catch (const std::exception &error) {
                    failures.push_back(failure(*implementation, WiringFailureStage::callback, error.what()));
                    throw WiringError{diagnostic(prototype, current_path(), arguments, std::move(failures)),
                                      std::current_exception()};
                } catch (...) {
                    failures.push_back(failure(*implementation, WiringFailureStage::callback,
                                               "non-standard exception"));
                    throw WiringError{diagnostic(prototype, current_path(), arguments, std::move(failures)),
                                      std::current_exception()};
                }
                if (prepared.calls.empty()) {
                    if (prepared.completion_error != nullptr) {
                        try {
                            std::rethrow_exception(prepared.completion_error);
                        } catch (const TypeResolutionError &error) {
                            failures.push_back(failure(*implementation, error));
                        } catch (const std::exception &error) {
                            failures.push_back(failure(*implementation, WiringFailureStage::callback, error.what()));
                            throw WiringError{diagnostic(prototype, current_path(), arguments, std::move(failures)),
                                              prepared.completion_error};
                        } catch (...) {
                            failures.push_back(failure(*implementation, WiringFailureStage::callback,
                                                       "non-standard exception"));
                            throw WiringError{diagnostic(prototype, current_path(), arguments, std::move(failures)),
                                              prepared.completion_error};
                        }
                    } else if (!prepared.rejection_message.empty()) {
                        failures.push_back(failure(*implementation, WiringFailureStage::requirement,
                                                   std::move(prepared.rejection_message)));
                    } else {
                        failures.push_back(failure(*implementation, WiringFailureStage::type_match,
                                                   "no forwarded target call satisfies the signature"));
                    }
                    continue;
                }

                for (auto &call : prepared.calls) {
                    const auto unused = std::ranges::find_if(explicit_type_parameters, [&](const auto *variable) {
                        return !std::ranges::contains(call.observed_type_variables, variable) &&
                               !matches_prototype_parameter(*variable, call.match.resolution.signature,
                                                            candidate_seed_type_map);
                    });
                    if (unused != explicit_type_parameters.end()) {
                        failures.push_back(failure(*implementation, TypeResolutionError{
                            TypeResolutionErrorCode::mismatch, (*unused)->name(),
                            "overload does not accept the explicit type argument"}));
                        continue;
                    }

                    auto prepared_call = std::make_shared<details::PreparedWiringTemplateCall>(std::move(call));
                    auto resolution = SignatureResolution{prepared_call->match.resolution.signature,
                                                          prepared_call->match.resolution.type_map.copy(),
                                                          prepared_call->match.resolution.infer_output};
                    applicable.push_back({implementation, std::move(resolution),
                                          std::move(prepared_call->argument_types),
                                          std::move(prepared_call->supplied_argument_indices),
                                          std::move(prepared_call->argument_validity),
                                          std::move(prepared_call->argument_valid_items),
                                          std::move(prepared_call->scalar_lifted_inputs),
                                          std::move(prepared_call->literal_inputs),
                                          std::move(prepared_call->observed_type_variables),
                                          std::move(prepared_call->match.argument_forms),
                                          prepared_call->match.materialisation_cost,
                                          prepared_call->binding_cost, std::move(prepared_call)});
                }
                continue;
            }

            auto preserved_inputs = std::vector<unsigned char>{};
            preserved_inputs.reserve(signature.parameter_count());
            for (auto index = std::size_t{}; index < signature.parameter_count(); ++index) {
                preserved_inputs.push_back(static_cast<unsigned char>(implementation->preserves_input_point(index)));
            }
            auto normalized = details::NormalizedWiringArguments{};
            try {
                temporary_records.clear();
                normalized = details::probe_wiring_arguments(signature, arguments, temporary_records, &prototype,
                                                              candidate_seed_type_map, &scalar_reads.cacheable);
            } catch (const std::exception &error) {
                failures.push_back(failure(*implementation, WiringFailureStage::argument_count, error.what()));
                continue;
            }

            auto argument_validity = std::vector<InputValidity>{};
            argument_validity.reserve(normalized.arguments.size());
            auto argument_valid_items = std::vector<unsigned char>{};
            argument_valid_items.reserve(normalized.arguments.size());
            for (const auto &argument : normalized.arguments) {
                argument_validity.push_back(argument.requires_optional() ? optional : required);
                argument_valid_items.push_back(static_cast<unsigned char>(argument.annotations().valid_items));
            }

            auto matches = std::vector<WiringSignatureMatch>{};
            try {
                matches = signature.match_wiring_arguments(normalized.arguments, candidate_seed_type_map);
            } catch (const TypeResolutionError &error) {
                failures.push_back(failure(*implementation, error));
                continue;
            }

            if (matches.empty()) {
                auto supplied_types = std::vector<const Type *>{};
                supplied_types.reserve(normalized.arguments.size());
                for (const auto &argument : normalized.arguments) {
                    if (!argument.is_time_series()) {
                        supplied_types.push_back(&argument.type());
                        continue;
                    }
                    const auto point = argument.time_series();
                    if (point.has_default_materialisation()) {
                        supplied_types.push_back(&argument.type());
                        continue;
                    }
                    const auto options = point.materialisation_options();
                    supplied_types.push_back(options.empty() ? &argument.type() : options.front().target_type);
                }
                try {
                    (void)signature.match_arguments(supplied_types, candidate_seed_type_map);
                    failures.push_back(failure(*implementation, WiringFailureStage::type_match,
                                               "no supplied form satisfies the signature"));
                } catch (const TypeResolutionError &error) {
                    failures.push_back(failure(*implementation, error));
                }
                continue;
            }

            for (auto &match : matches) {
                auto requirement = accept;
                auto requirement_exception = std::exception_ptr{};
                scalar_reads.implementation = implementation;
                const auto make_arguments = [&](const TypeMap &type_map) {
                    if (record_reads) {
                        return WiringArguments{signature, type_map, normalized.descriptors, &scalar_reads,
                                               &record_scalar_read};
                    }
                    return WiringArguments{signature, type_map, normalized.descriptors};
                };
                auto argument_context = make_arguments(match.type_map);
                auto completed = std::optional<ResolvedWiringSignatureMatch>{};
                auto observed_type_variables = std::vector<const Variable *>{};
                try {
                    completed.emplace(signature.complete_wiring_match(
                        std::move(match), argument_context, [&](const TypeMap &resolved_type_map) {
                            implementation->definition()->resolve_additional_types(resolved_type_map);
                            try {
                                requirement = implementation->definition()->check_requirements(
                                    make_arguments(resolved_type_map));
                            } catch (const details::ResolverTypeResolutionError &) {
                                throw;
                            } catch (...) {
                                requirement_exception = std::current_exception();
                            }
                        }, explicit_type_parameters.empty() ? nullptr : &observed_type_variables,
                        implementation->allows_output_inference()));
                } catch (const TypeResolutionError &error) {
                    failures.push_back(failure(*implementation, error));
                    continue;
                } catch (const std::exception &error) {
                    failures.push_back(failure(*implementation, WiringFailureStage::callback, error.what()));
                    throw WiringError{diagnostic(prototype, current_path(), arguments, std::move(failures)),
                                      std::current_exception()};
                } catch (...) {
                    failures.push_back(failure(*implementation, WiringFailureStage::callback,
                                               "non-standard exception"));
                    throw WiringError{diagnostic(prototype, current_path(), arguments, std::move(failures)),
                                      std::current_exception()};
                }

                if (requirement_exception != nullptr) {
                    try {
                        std::rethrow_exception(requirement_exception);
                    } catch (const std::exception &error) {
                        failures.push_back(matched_failure(*implementation, completed->resolution.signature,
                                                           completed->argument_forms,
                                                           completed->materialisation_cost,
                                                           WiringFailureStage::callback, error.what()));
                        throw WiringError{diagnostic(prototype, current_path(), arguments, std::move(failures)),
                                          requirement_exception};
                    } catch (...) {
                        failures.push_back(matched_failure(*implementation, completed->resolution.signature,
                                                           completed->argument_forms,
                                                           completed->materialisation_cost,
                                                           WiringFailureStage::callback,
                                                           "non-standard exception"));
                        throw WiringError{diagnostic(prototype, current_path(), arguments, std::move(failures)),
                                          requirement_exception};
                    }
                }

                if (!requirement.accepted()) {
                    failures.push_back(matched_failure(
                        *implementation, completed->resolution.signature, completed->argument_forms,
                        completed->materialisation_cost, WiringFailureStage::requirement,
                        requirement.message().empty() ? "requirement rejected the arguments"
                                                     : std::string{requirement.message()}));
                    continue;
                }

                const auto unused = std::ranges::find_if(explicit_type_parameters, [&](const auto *variable) {
                    return !std::ranges::contains(observed_type_variables, variable) &&
                           !matches_prototype_parameter(*variable, completed->resolution.signature,
                                                        candidate_seed_type_map);
                });
                if (unused != explicit_type_parameters.end()) {
                    failures.push_back(failure(*implementation, TypeResolutionError{
                        TypeResolutionErrorCode::mismatch, (*unused)->name(),
                        "overload does not accept the explicit type argument"}));
                    continue;
                }

                auto prepared_call = details::PreparedWiringCall{
                    std::move(*completed), std::span<const unsigned char>{preserved_inputs}};
                const auto binding_cost = prepared_call.binding_cost(normalized.arguments);
                auto candidate_types = std::vector<const Type *>{};
                candidate_types.reserve(normalized.arguments.size());
                for (auto index = std::size_t{}; index < normalized.arguments.size(); ++index) {
                    candidate_types.push_back(prepared_call.argument_type(index, normalized.arguments[index]));
                }
                auto scalar_lifted_inputs = std::vector<std::size_t>{};
                for (auto index = std::size_t{}; index < normalized.arguments.size(); ++index) {
                    if (normalized.arguments[index].is_scalar_lifted() &&
                        normalized.supplied_argument_indices[index]) {
                        scalar_lifted_inputs.push_back(*normalized.supplied_argument_indices[index]);
                    }
                }
                auto literal_inputs = std::vector<std::size_t>{};
                for (const auto supplied_index : normalized.supplied_argument_indices) {
                    if (supplied_index && arguments[*supplied_index].is_literal()) {
                        literal_inputs.push_back(*supplied_index);
                    }
                }
                applicable.push_back({implementation, std::move(prepared_call.resolution),
                                      std::move(candidate_types), normalized.supplied_argument_indices,
                                      argument_validity, argument_valid_items, std::move(scalar_lifted_inputs),
                                      std::move(literal_inputs), std::move(prepared_call.observed_type_variables),
                                      std::move(prepared_call.argument_forms),
                                      prepared_call.materialisation_cost, binding_cost, nullptr});
            }
        }

        if (!applicable.empty() || variadic) {
            break;
        }
    }

    const auto applicable_failure = [](const OverloadCandidate &candidate, std::string message) {
        return matched_failure(*candidate.implementation, candidate.resolution.signature, candidate.argument_forms,
                               candidate.materialisation_cost, WiringFailureStage::applicable, std::move(message));
    };
    const auto output_ambiguous = [&](const OverloadCandidate &candidate) {
        return std::ranges::any_of(applicable, [&](const auto &other) {
            const auto *candidate_output = candidate.resolution.signature.output;
            const auto *other_output = other.resolution.signature.output;
            return candidate.implementation == other.implementation &&
                   candidate_output != nullptr && other_output != nullptr && candidate_output != other_output;
        });
    };
    const auto same_concrete_binding = [&](const OverloadCandidate &left, const OverloadCandidate &right) {
        if (left.implementation != right.implementation ||
            left.resolution.signature.output != right.resolution.signature.output ||
            !left.implementation->same_binding_type_map(left.resolution.type_map, right.resolution.type_map)) {
            return false;
        }
        if (static_cast<bool>(left.prepared_call) != static_cast<bool>(right.prepared_call) ||
            (left.prepared_call != nullptr &&
             !details::same_prepared_wiring_template_binding(*left.prepared_call, *right.prepared_call))) {
            return false;
        }
        const auto &signature = left.implementation->signature();
        for (auto index = std::size_t{}; index < signature.parameter_count(); ++index) {
            if (left.implementation->preserves_input_point(index)) {
                continue;
            }
            if (left.resolution.signature.parameters[index].type !=
                    right.resolution.signature.parameters[index].type ||
                left.argument_forms[index].materialisation_target !=
                    right.argument_forms[index].materialisation_target) {
                return false;
            }
        }
        return true;
    };
    auto unique_applicable = std::vector<OverloadCandidate>{};
    unique_applicable.reserve(applicable.size());
    for (auto &candidate : applicable) {
        const auto existing = std::ranges::find_if(unique_applicable, [&](const auto &other) {
            return same_concrete_binding(candidate, other);
        });
        if (existing == unique_applicable.end()) {
            unique_applicable.push_back(std::move(candidate));
        } else if (candidate.binding_cost < existing->binding_cost) {
            *existing = std::move(candidate);
        }
    }
    applicable = std::move(unique_applicable);

    if (!applicable.empty()) {
        const auto lowest_cost =
            std::ranges::min_element(applicable, {}, &OverloadCandidate::binding_cost)->binding_cost;
        std::erase_if(applicable, [&](const auto &candidate) {
            return candidate.binding_cost != lowest_cost;
        });
    }

    if (std::ranges::any_of(applicable, output_ambiguous)) {
        failures.clear();
        for (const auto &candidate : applicable) {
            if (output_ambiguous(candidate)) {
                failures.push_back(
                    applicable_failure(candidate, "viable forms resolve to different semantic output types"));
            }
        }
        analysis.resolution.ambiguous = true;
        analysis.resolution.failures = std::move(failures);
    } else {

        OverloadCandidate *selected = nullptr;
        for (auto &candidate : applicable) {
            const auto least_generic = std::ranges::all_of(applicable, [&](const auto &other) {
                return &candidate == &other ||
                       preferred(candidate, other);
            });
            if (least_generic) {
                selected = &candidate;
                break;
            }
        }

        if (selected == nullptr) {
            analysis.resolution.ambiguous = !applicable.empty();
            if (analysis.resolution.ambiguous) {
                failures.clear();
                for (const auto &candidate : applicable) {
                    failures.push_back(applicable_failure(candidate, "applicable"));
                }
            }
            analysis.resolution.failures = std::move(failures);
        } else {
            auto selected_forms = selected->argument_forms |
                                  std::views::transform(&WiringArgumentFormMatch::materialisation_target) |
                                  std::ranges::to<std::vector>();
            auto preserved_inputs = std::vector<unsigned char>{};
            preserved_inputs.reserve(selected->implementation->signature().parameter_count());
            for (auto index = std::size_t{};
                 index < selected->implementation->signature().parameter_count(); ++index) {
                preserved_inputs.push_back(
                    static_cast<unsigned char>(selected->implementation->preserves_input_point(index)));
            }
            analysis.resolution.selected.emplace(details::OperatorResolutionMatch{
                selected->implementation,
                std::move(selected->resolution),
                std::move(selected_forms), std::move(selected->supplied_argument_indices),
                std::move(selected->argument_forms),
                std::move(preserved_inputs), std::move(selected->argument_types),
                std::move(selected->argument_validity), std::move(selected->argument_valid_items),
                std::move(selected->scalar_lifted_inputs), std::move(selected->literal_inputs),
                std::move(selected->observed_type_variables),
                selected->materialisation_cost, selected->binding_cost, selected->prepared_call});
            analysis.resolution.failures = std::move(failures);
        }
    }

    return analysis;
}

details::OperatorResolutionResult OperatorWiringDefinition::resolve_overloads(
    const WiringTemplate &caller, GraphWiring &wiring, std::span<const WiringArgument> arguments,
    const TypeMap *seed_type_map,
    std::span<const WiringTemplate *const> candidates) const {
    auto configured_type_map = std::optional<TypeMap>{};
    if (caller.configured_type_map() != nullptr || seed_type_map != nullptr) {
        configured_type_map.emplace(caller.effective_type_map(seed_type_map));
        seed_type_map = &*configured_type_map;
    }
    auto analysis = analyze_overloads(wiring, caller.signature(), arguments, seed_type_map, candidates, false);
    return std::move(analysis.resolution);
}

details::PreparedWiringTemplateCalls
OperatorWiringDefinition::prepare(const WiringTemplate &caller, GraphWiring &wiring,
                                  std::span<const WiringArgument> arguments, const TypeMap *seed_type_map,
                                  const Signature *) const {
    auto configured_type_map = std::optional<TypeMap>{};
    if (caller.configured_type_map() != nullptr || seed_type_map != nullptr) {
        configured_type_map.emplace(caller.effective_type_map(seed_type_map));
        seed_type_map = &*configured_type_map;
    }

    auto candidates = overloads_ | std::views::transform([](const auto &implementation) {
                         return implementation.get();
                     });
    auto analysis = analyze_overloads(wiring, caller.signature(), arguments, seed_type_map, candidates, false);
    auto result = details::PreparedWiringTemplateCalls{};
    if (!analysis.resolution.selected) {
        result.rejection_message = WiringError{diagnostic(caller.signature(), current_path(), arguments,
                                                          std::move(analysis.resolution.failures),
                                                          analysis.resolution.ambiguous)}.what();
        return result;
    }

    auto selected = std::move(*analysis.resolution.selected);
    auto resolved = std::make_shared<SignatureResolution>(SignatureResolution{
        selected.resolution.signature, selected.resolution.type_map.copy(), selected.resolution.infer_output});
    auto implementation = *selected.implementation;
    auto aliases = caller.signature();
    auto selected_forms = selected.argument_forms;
    auto commit = std::function<std::optional<WiringPoint>(GraphWiring &, std::span<const WiringArgument>,
                                                           util::symbol)>{};
    if (selected.prepared_call != nullptr) {
        auto target_call = selected.prepared_call;
        commit = [target_call](GraphWiring &target_wiring, std::span<const WiringArgument> supplied,
                               util::symbol path_name) {
            return target_call->commit(target_wiring, supplied, path_name);
        };
    } else {
        commit = [implementation, resolved, aliases = std::move(aliases),
                  selected_forms = std::move(selected_forms)](GraphWiring &target_wiring,
                                                              std::span<const WiringArgument> supplied,
                                                              util::symbol path_name) mutable {
            auto committed = details::normalize_wiring_arguments(implementation.signature(), supplied,
                                                                  target_wiring.allocation(), &aliases,
                                                                  &resolved->type_map);
            details::bind_materialisation_forms(target_wiring, implementation, committed.arguments, selected_forms);
            details::require_concrete_materialisation_forms(target_wiring, implementation, committed.arguments,
                                                            selected_forms);
            return target_wiring.invoke_resolved(implementation, SignatureResolution{
                                                                     resolved->signature,
                                                                     resolved->type_map.copy(),
                                                                     resolved->infer_output},
                                                 committed.arguments, committed.descriptors, path_name);
        };
    }

    auto prepared_call = details::PreparedWiringTemplateCall{};
    prepared_call.match = ResolvedWiringSignatureMatch{
        SignatureResolution{resolved->signature, resolved->type_map.copy(), resolved->infer_output},
        std::move(selected.argument_form_matches), selected.materialisation_cost};
    prepared_call.definition = selected.implementation->shared_definition();
    prepared_call.target_call = std::move(selected.prepared_call);
    prepared_call.preserved_inputs = std::move(selected.preserved_inputs);
    prepared_call.argument_types = std::move(selected.argument_types);
    prepared_call.supplied_argument_indices = std::move(selected.supplied_argument_indices);
    prepared_call.argument_validity = std::move(selected.argument_validity);
    prepared_call.argument_valid_items = std::move(selected.argument_valid_items);
    prepared_call.scalar_lifted_inputs = std::move(selected.scalar_lifted_inputs);
    prepared_call.literal_inputs = std::move(selected.literal_inputs);
    prepared_call.observed_type_variables = std::move(selected.observed_type_variables);
    prepared_call.binding_cost = selected.binding_cost;
    prepared_call.commit = std::move(commit);
    result.calls.push_back(std::move(prepared_call));
    return result;
}

Operator::Operator(Signature prototype, std::span<const Variable *const> type_parameters)
    : WiringTemplate{std::make_shared<OperatorWiringDefinition>(std::move(prototype), type_parameters)} {}

Operator::~Operator() = default;

std::optional<WiringPoint> OperatorWiringDefinition::invoke(const WiringTemplate &caller, GraphWiring &wiring,
                                                      std::span<const WiringArgument> arguments,
                                                      const TypeMap *seed_type_map) const {
    const auto cacheable = std::ranges::none_of(overloads_, [](const auto &implementation) {
        return implementation->has_forwarded_signature() || implementation->signature().has_inference_callbacks();
    });
    auto &cache = wiring.operator_resolution_cache(caller.shared_definition());
    if (cache.definition.get() != this || cache.overload_count != overloads_.size()) {
        cache.entries.clear();
        cache.definition = caller.shared_definition();
        cache.overload_count = overloads_.size();
    }

    auto configured_type_map = std::optional<TypeMap>{};
    if (caller.configured_type_map() != nullptr || seed_type_map != nullptr) {
        configured_type_map.emplace(caller.effective_type_map(seed_type_map));
        seed_type_map = &*configured_type_map;
    }
    const auto &prototype = caller.signature();
    auto cache_key = cacheable ? argument_key(arguments) : std::optional<std::vector<ArgumentKey>>{};
    if (cache_key) {
        auto sources = std::vector<const details::WiringRecord *>{};
        for (const auto &argument : arguments) {
            if (argument.is_time_series()) {
                (void)source_group_index(sources, argument.time_series().record()->source_identity());
            }
        }
        auto context_names = std::vector<util::symbol>{};
        auto context_cacheable = true;
        for (const auto &implementation : overloads_) {
            if (!context_cacheable) {
                break;
            }
            const auto &signature = implementation->signature();
            for (auto index = std::size_t{}; index < signature.parameter_count(); ++index) {
                if (!context_cacheable) {
                    break;
                }
                const auto &parameter = signature.parameter(index);
                if (!parameter.context || std::ranges::find(context_names, parameter.name) != context_names.end()) {
                    continue;
                }
                context_names.push_back(parameter.name);

                const auto explicit_argument = std::ranges::any_of(arguments, [&](const auto &argument) {
                    return argument.name() == std::optional{parameter.name} &&
                           argument.variadic_capture_mode() == details::VariadicMode::none;
                });
                const auto implicit =
                    explicit_argument ? std::optional<WiringArgument>{} : details::ContextScope::find(parameter.name);
                if (implicit) {
                    auto context_key = std::vector<ArgumentKey>{};
                    if (!append_argument_key(context_key, sources, *implicit)) {
                        context_cacheable = false;
                        break;
                    }
                    context_key.front().name = parameter.name;
                    cache_key->insert(cache_key->end(), std::make_move_iterator(context_key.begin()),
                                      std::make_move_iterator(context_key.end()));
                } else {
                    cache_key->push_back({.type = nullptr,
                                          .present = false,
                                          .name = parameter.name,
                                          .source_group = static_cast<std::size_t>(-1)});
                }
            }
        }
        if (!context_cacheable) {
            cache_key.reset();
        }
    }
    auto seed_key = std::optional<TypeMap>{};
    if (seed_type_map != nullptr) {
        seed_key.emplace(seed_type_map->copy());
    }

    if (cache_key) {
        auto temporary_records = details::WiringRecordOverlay{wiring};
        for (const auto &entry : cache.entries) {
            const auto seed_matches = entry.seed_type_map.has_value() == seed_key.has_value() &&
                                      (!seed_key || entry.seed_type_map->has_same_mappings(*seed_key));
            if (!seed_matches || !std::ranges::equal(entry.arguments, *cache_key)) {
                continue;
            }

            auto scalar_values_match = true;
            auto read_implementation = static_cast<const WiringTemplate *>(nullptr);
            auto probe = details::NormalizedWiringArguments{};
            for (const auto &read : entry.scalar_reads) {
                if (read.implementation != read_implementation) {
                    try {
                        probe = {};
                        temporary_records.clear();
                        probe = details::probe_wiring_arguments(read.implementation->signature(), arguments,
                                                                temporary_records, &prototype, seed_type_map);
                    } catch (const std::exception &) {
                        scalar_values_match = false;
                        break;
                    }
                    read_implementation = read.implementation;
                }

                const auto current = scalar(probe.descriptors, read.index);
                if (!current || !read.value.view().equals(*current)) {
                    scalar_values_match = false;
                    break;
                }
            }
            if (!scalar_values_match) {
                continue;
            }

            if (entry.argument_forms.size() != entry.implementation->signature().parameter_count()) {
                continue;
            }
            auto committed = details::NormalizedWiringArguments{};
            try {
                committed = details::normalize_wiring_arguments(entry.implementation->signature(), arguments,
                                                                wiring.allocation(), &prototype,
                                                                &entry.resolution.type_map);
            } catch (const std::exception &) {
                continue;
            }

            auto resolution = SignatureResolution{entry.resolution.signature, entry.resolution.type_map.copy(),
                                                  entry.resolution.infer_output};
            const auto &signature = entry.implementation->signature();
            details::bind_materialisation_forms(wiring, *entry.implementation, committed.arguments,
                                                entry.argument_forms);
            details::require_concrete_materialisation_forms(wiring, *entry.implementation, committed.arguments,
                                                            entry.argument_forms);
            return wiring.invoke_resolved(*entry.implementation, std::move(resolution), committed.arguments,
                                          committed.descriptors, prototype.name());
        }
    }

    auto candidates = overloads_ | std::views::transform([](const auto &implementation) {
                         return implementation.get();
                     });
    auto analysis = analyze_overloads(wiring, prototype, arguments, seed_type_map, candidates, true);
    auto &resolution = analysis.resolution;
    if (!resolution.selected) {
        throw WiringError{diagnostic(prototype, current_path(), arguments, std::move(resolution.failures),
                                     resolution.ambiguous)};
    }
    auto &selected = *resolution.selected;

    if (analysis.scalar_reads.cacheable && cache_key) {
        if (cache.entries.size() == details::OperatorResolutionCache::maximum_entries) {
            cache.entries.pop_front();
        }
        cache.entries.push_back({std::move(*cache_key), std::move(seed_key),
                                 std::move(analysis.scalar_reads.values),
                                 selected.implementation,
                                 {selected.resolution.signature, selected.resolution.type_map.copy(),
                                  selected.resolution.infer_output},
                                 selected.argument_forms});
    }

    if (selected.prepared_call != nullptr) {
        return selected.prepared_call->commit(wiring, arguments, prototype.name());
    }

    auto committed = details::normalize_wiring_arguments(selected.implementation->signature(), arguments,
                                                         wiring.allocation(), &prototype,
                                                         &selected.resolution.type_map);
    details::bind_materialisation_forms(wiring, *selected.implementation, committed.arguments,
                                        selected.argument_forms);
    details::require_concrete_materialisation_forms(wiring, *selected.implementation, committed.arguments,
                                                    selected.argument_forms);
    return wiring.invoke_resolved(*selected.implementation, std::move(selected.resolution), committed.arguments,
                                  committed.descriptors, prototype.name());
}

std::optional<WiringPoint> OperatorWiringDefinition::wire(const WiringTemplate &, GraphWiring &, ResolvedSignature,
                                                    const WiringArguments &,
                                                    std::span<const WiringArgument>) const {
    throw std::logic_error{"an operator must select an overload before wiring"};
}

} // namespace hg
