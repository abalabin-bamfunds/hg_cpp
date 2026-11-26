#include <hg/graph/wiring_template.hpp>

#include <hg/graph/details/normalized_wiring_arguments.hpp>
#include <hg/graph/details/wiring_record.hpp>
#include <hg/graph/details/wiring_record_overlay.hpp>
#include <hg/graph/details/wiring_materialisation.hpp>
#include <hg/graph/wiring_arguments.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/graph/wiring_error.hpp>
#include <hg/type/details/resolver_type_resolution_error.hpp>
#include <hg/type/type_resolution_error.hpp>

#include <algorithm>
#include <exception>
#include <stdexcept>
#include <string>
#include <utility>

namespace hg {
namespace {

class SelectedMaterialisationForm final : public details::WiringRecord {
  public:
    SelectedMaterialisationForm(WiringPoint source, const TimeSeriesType &type)
        : WiringRecord{type}, source_{source} {}

    WiringPoint materialize(const TimeSeriesType &requested_type) const override {
        return source_.record()->wiring().materialize(source_, requested_type);
    }

    const details::WiringRecord *source_identity() const noexcept override {
        return source_.record()->source_identity();
    }

  private:
    WiringPoint source_;
};

std::vector<WiringArgument> forwarded_arguments(const Signature &public_signature,
                                                const Signature &target_signature,
                                                std::span<const WiringArgument> arguments) {
    auto forwarded = std::vector<WiringArgument>{};
    forwarded.reserve(arguments.size());
    const auto target_fixed_count =
        target_signature.first_variadic_parameter().value_or(target_signature.parameter_count());
    const auto public_fixed_count =
        public_signature.first_variadic_parameter().value_or(public_signature.parameter_count());
    const auto target_accepts_named = target_signature.variadic_parameter(details::VariadicMode::named).has_value();

    for (auto index = std::size_t{}; index < arguments.size(); ++index) {
        auto argument = WiringArgument::borrow(arguments[index]);
        if (index < target_fixed_count) {
            if (!target_signature.parameter(index).positional_only) {
                argument.set_name(target_signature.parameter(index).name);
            }
        } else if (target_accepts_named && index < public_fixed_count) {
            argument.set_variadic_name(public_signature.parameter(index).name, details::VariadicMode::named);
        }
        forwarded.push_back(std::move(argument));
    }
    return forwarded;
}

std::vector<const TimeSeriesType *> materialisation_forms(const ResolvedWiringSignatureMatch &match,
                                                         std::span<const unsigned char> preserved_inputs) {
    auto forms = std::vector<const TimeSeriesType *>{};
    forms.reserve(match.argument_forms.size());
    for (auto index = std::size_t{}; index < match.argument_forms.size(); ++index) {
        forms.push_back(preserved_inputs[index] == 0 ? match.argument_forms[index].materialisation_target : nullptr);
    }
    return forms;
}

std::exception_ptr signature_match_error(const Signature &signature, std::span<const WiringArgument> arguments,
                                         const TypeMap *seed_type_map) {
    auto supplied_types = std::vector<const Type *>{};
    supplied_types.reserve(arguments.size());
    for (const auto &argument : arguments) {
        supplied_types.push_back(&argument.type());
    }

    try {
        (void)signature.match_arguments(supplied_types, seed_type_map);
    } catch (const TypeResolutionError &) {
        return std::current_exception();
    }
    return {};
}

} // namespace

WiringTemplate::~WiringTemplate() = default;

std::optional<WiringPoint> WiringDefinition::invoke(const WiringTemplate &caller, GraphWiring &wiring,
                                                    std::span<const WiringArgument> arguments,
                                                    const TypeMap *seed_type_map) const {
    return caller.invoke_default(wiring, arguments, seed_type_map);
}

details::PreparedWiringTemplateCalls
WiringDefinition::prepare(const WiringTemplate &caller, GraphWiring &wiring,
                          std::span<const WiringArgument> arguments, const TypeMap *seed_type_map,
                          const Signature *parameter_aliases) const {
    return caller.prepare_default_calls(wiring, arguments, seed_type_map, parameter_aliases);
}

std::optional<WiringPoint> WiringTemplate::operator()(std::span<const WiringArgument> arguments) const & {
    return WiringContext::current().wiring().invoke(*this, arguments);
}

std::optional<WiringPoint> WiringTemplate::operator()(const TypeMap &type_map,
                                                      std::span<const WiringArgument> arguments) const & {
    return WiringContext::current().wiring().invoke(*this, arguments, &type_map);
}

TypeMap WiringTemplate::effective_type_map(const TypeMap *type_map) const {
    auto result = configuration_ == nullptr || configuration_->type_map == nullptr
                      ? TypeMap{}
                      : configuration_->type_map->copy();
    if (type_map != nullptr && !result.apply_compatible(type_map->copy())) {
        throw TypeResolutionError{TypeResolutionErrorCode::mismatch, signature().name(),
                                  "explicit type arguments conflict with the template configuration"};
    }
    return result;
}

void WiringTemplate::configure_type_map(TypeMap type_map) {
    auto combined = configuration_ == nullptr || configuration_->type_map == nullptr
                        ? TypeMap{}
                        : configuration_->type_map->copy();
    if (!combined.apply_compatible(std::move(type_map))) {
        throw TypeResolutionError{TypeResolutionErrorCode::mismatch, signature().name(),
                                  "explicit type arguments conflict with the template configuration"};
    }

    const auto &current_signature = configuration_ == nullptr ? definition_->signature() : configuration_->signature;
    auto effective_signature = current_signature.resolve(combined);
    auto stored_type_map = std::make_shared<const TypeMap>(std::move(combined));
    configuration_ = std::make_shared<const WiringConfiguration>(
        WiringConfiguration{std::move(effective_signature), std::move(stored_type_map),
                            configuration_ == nullptr ? nullptr : configuration_->forwarding});
}

std::shared_ptr<const WiringConfiguration> WiringTemplate::configuration_snapshot() const {
    if (configuration_ != nullptr) {
        return configuration_;
    }

    return std::make_shared<const WiringConfiguration>(
        WiringConfiguration{definition_->signature(), nullptr, nullptr});
}

void WiringTemplate::configure_forwarded_signature(Signature signature) {
    auto preceding = configuration_snapshot();
    auto type_map = preceding->type_map;
    if (type_map != nullptr) {
        signature = signature.resolve(*type_map);
    }
    configuration_ = std::make_shared<const WiringConfiguration>(
        WiringConfiguration{std::move(signature), std::move(type_map), std::move(preceding)});
}

std::optional<WiringPoint> WiringTemplate::wire(GraphWiring &wiring, ResolvedSignature signature,
                                                const WiringArguments &argument_view,
                                                std::span<const WiringArgument> arguments) const {
    return definition_->wire(*this, wiring, std::move(signature), argument_view, arguments);
}

std::optional<WiringPoint> WiringTemplate::invoke(GraphWiring &wiring,
                                                  std::span<const WiringArgument> arguments,
                                                  const TypeMap *seed_type_map) const {
    if (configuration_ != nullptr && configuration_->forwarding != nullptr) {
        return invoke_default(wiring, arguments, seed_type_map);
    }
    return definition_->invoke(*this, wiring, arguments, seed_type_map);
}

std::optional<WiringPoint> WiringTemplate::invoke_default(GraphWiring &wiring,
                                                          std::span<const WiringArgument> arguments,
                                                          const TypeMap *seed_type_map) const {
    auto prepared = prepare_calls(wiring, arguments, seed_type_map);
    if (prepared.calls.empty()) {
        if (prepared.completion_error != nullptr) {
            std::rethrow_exception(prepared.completion_error);
        }
        if (!prepared.rejection_message.empty()) {
            throw WiringError{std::move(prepared.rejection_message)};
        }
        throw WiringError{"no advertised wiring form resolves the wiring-template signature"};
    }

    auto resolved_output = static_cast<const TimeSeriesType *>(nullptr);
    for (const auto &candidate : prepared.calls) {
        const auto *candidate_output = candidate.match.resolution.signature.output;
        if (candidate_output == nullptr) {
            continue;
        }
        if (resolved_output != nullptr && resolved_output != candidate_output) {
            throw WiringError{"viable wiring forms resolve to different wiring-template output types"};
        }
        resolved_output = candidate_output;
    }

    auto unique_calls = std::vector<details::PreparedWiringTemplateCall>{};
    for (auto &candidate : prepared.calls) {
        const auto same_binding = [&](const auto &other) {
            return same_binding_type_map(candidate.match.resolution.type_map, other.match.resolution.type_map) &&
                   details::same_prepared_wiring_template_binding(candidate, other);
        };
        const auto existing = std::ranges::find_if(unique_calls, same_binding);
        if (existing == unique_calls.end()) {
            unique_calls.push_back(std::move(candidate));
        } else if (candidate.binding_cost < existing->binding_cost) {
            *existing = std::move(candidate);
        }
    }

    const auto lowest_cost = std::ranges::min_element(unique_calls, {}, &details::PreparedWiringTemplateCall::binding_cost)
                                 ->binding_cost;
    std::erase_if(unique_calls, [&](const auto &candidate) { return candidate.binding_cost != lowest_cost; });
    if (unique_calls.size() != 1) {
        throw WiringError{"equal-cost wiring forms resolve to distinct concrete bindings"};
    }
    return unique_calls.front().commit(wiring, arguments, signature().name());
}

details::PreparedWiringTemplateCalls
WiringTemplate::prepare_default_calls(GraphWiring &wiring, std::span<const WiringArgument> arguments,
                                      const TypeMap *seed_type_map, const Signature *parameter_aliases) const {
    return prepare_default_calls_impl(wiring, arguments, seed_type_map, parameter_aliases, true);
}

details::PreparedWiringTemplateCalls WiringTemplate::prepare_default_calls_impl(
    GraphWiring &wiring, std::span<const WiringArgument> arguments, const TypeMap *seed_type_map,
    const Signature *parameter_aliases, bool apply_inference,
    std::span<const TimeSeriesType *const> selected_forms) const {
    auto configured_type_map = std::optional<TypeMap>{};
    if (configuration_ != nullptr) {
        configured_type_map.emplace(effective_type_map(seed_type_map));
        seed_type_map = &*configured_type_map;
    }

    auto temporary_records = details::WiringRecordOverlay{wiring};
    auto probe = details::probe_wiring_arguments(signature(), arguments, temporary_records, parameter_aliases,
                                                  seed_type_map);
    const auto &declared_signature = signature();
    if (apply_inference && declared_signature.has_inference_callbacks()) {
        const auto provisional_matches = declared_signature.match_wiring_arguments(probe.arguments, seed_type_map);
        struct InferredMapping {
            TypeMap type_map;
            std::vector<const TimeSeriesType *> selected_forms;
            std::vector<const Variable *> observed_type_variables;
        };
        auto inferred_mappings = std::vector<InferredMapping>{};
        auto inference_error = std::exception_ptr{};
        for (const auto &match : provisional_matches) {
            try {
                auto match_selected_forms = std::vector<const TimeSeriesType *>{};
                match_selected_forms.reserve(match.argument_forms.size());
                for (const auto &form : match.argument_forms) {
                    match_selected_forms.push_back(form.materialisation_target);
                }
                auto provisional_type_map = match.type_map.copy();
                const auto argument_context =
                    WiringArguments{declared_signature, provisional_type_map, probe.descriptors};
                auto observed_type_variables = std::vector<const Variable *>{};
                auto overrides = declared_signature.apply_inference_callbacks(
                    provisional_type_map, argument_context, seed_type_map, &observed_type_variables);
                const auto existing = std::ranges::find_if(inferred_mappings, [&](const auto &mapping) {
                    return mapping.type_map.has_same_mappings(overrides) &&
                           mapping.selected_forms == match_selected_forms;
                });
                if (existing == inferred_mappings.end()) {
                    inferred_mappings.push_back(
                        {std::move(overrides), std::move(match_selected_forms), std::move(observed_type_variables)});
                    continue;
                }
                for (const auto *variable : observed_type_variables) {
                    if (!std::ranges::contains(existing->observed_type_variables, variable)) {
                        existing->observed_type_variables.push_back(variable);
                    }
                }
            } catch (const TypeResolutionError &) {
                if (inference_error == nullptr) {
                    inference_error = std::current_exception();
                }
            }
        }

        if (!inferred_mappings.empty() || inference_error != nullptr) {
            auto result = details::PreparedWiringTemplateCalls{};
            result.completion_error = std::move(inference_error);
            for (auto &mapping : inferred_mappings) {
                auto branch_type_map = seed_type_map == nullptr ? TypeMap{} : seed_type_map->copy();
                if (!branch_type_map.apply_compatible(std::move(mapping.type_map))) {
                    if (result.completion_error == nullptr) {
                        result.completion_error = std::make_exception_ptr(TypeResolutionError{
                            TypeResolutionErrorCode::mismatch, declared_signature.name(),
                            "inference callback conflicts with an explicit type mapping"});
                    }
                    continue;
                }
                try {
                    auto branch = prepare_default_calls_impl(wiring, arguments, &branch_type_map, parameter_aliases,
                                                            false, mapping.selected_forms);
                    for (auto &call : branch.calls) {
                        for (const auto *variable : mapping.observed_type_variables) {
                            if (!std::ranges::contains(call.observed_type_variables, variable)) {
                                call.observed_type_variables.push_back(variable);
                            }
                        }
                        result.calls.push_back(std::move(call));
                    }
                    if (result.completion_error == nullptr) {
                        result.completion_error = std::move(branch.completion_error);
                    }
                    if (result.rejection_message.empty()) {
                        result.rejection_message = std::move(branch.rejection_message);
                    }
                } catch (const TypeResolutionError &) {
                    if (result.completion_error == nullptr) {
                        result.completion_error = std::current_exception();
                    }
                } catch (const WiringError &) {
                    if (result.completion_error == nullptr) {
                        result.completion_error = std::current_exception();
                    }
                }
            }
            return result;
        }
    }

    auto preparation =
        details::WiringCallPreparation{declared_signature, probe.arguments, seed_type_map, selected_forms};
    if (preparation.empty()) {
        auto result = details::PreparedWiringTemplateCalls{};
        result.completion_error = signature_match_error(declared_signature, probe.arguments, seed_type_map);
        return result;
    }

    auto preserved_inputs = std::vector<unsigned char>{};
    preserved_inputs.reserve(probe.arguments.size());
    for (auto index = std::size_t{}; index < probe.arguments.size(); ++index) {
        preserved_inputs.push_back(static_cast<unsigned char>(preserves_input_point(index)));
    }

    auto initial_type_map = TypeMap{};
    auto argument_context = WiringArguments{declared_signature, initial_type_map, probe.descriptors};
    auto requirements = std::vector<RequirementResult>{};
    auto rejection_message = std::string{};
    const auto callback_context = WiringErrorContext{
        .stage = WiringFailureStage::callback,
        .path = WiringContext::current().path() == nullptr ? std::string{} : WiringContext::current().path()->text(),
        .operation = declared_signature.name()};
    auto completed = details::WiringCallPreparationResult{};
    try {
        completed = preparation.complete(preserved_inputs, argument_context, [&](const TypeMap &type_map) {
            definition_->resolve_additional_types(type_map);
            try {
                requirements.push_back(definition_->check_requirements(
                    WiringArguments{declared_signature, type_map, probe.descriptors}));
            } catch (const details::ResolverTypeResolutionError &) {
                throw;
            } catch (...) {
                throw WiringError::from_exception("wiring-template requirement callback failed", callback_context,
                                                  std::current_exception());
            }
        }, allows_output_inference());
    } catch (const TypeResolutionError &) {
        throw;
    } catch (const WiringError &error) {
        throw error.with_context(callback_context);
    } catch (...) {
        throw WiringError::from_exception("wiring-template requirement callback failed", callback_context,
                                          std::current_exception());
    }

    auto viable = details::PreparedWiringTemplateCalls{};
    viable.calls.reserve(completed.calls.size());
    auto target_template = *this;
    auto stored_aliases = parameter_aliases == nullptr ? std::optional<Signature>{}
                                                       : std::optional<Signature>{*parameter_aliases};
    for (auto index = std::size_t{}; index < completed.calls.size(); ++index) {
        if (index >= requirements.size() || !requirements[index].accepted()) {
            if (index < requirements.size() && rejection_message.empty()) {
                rejection_message = requirements[index].message().empty()
                                        ? "wiring-template requirement rejected the arguments"
                                        : std::string{requirements[index].message()};
            }
            continue;
        }

        auto prepared = std::move(completed.calls[index]);
        const auto binding_cost = prepared.binding_cost(probe.arguments);
        auto selected_forms = std::vector<const TimeSeriesType *>{};
        selected_forms.reserve(prepared.argument_forms.size());
        for (auto argument = std::size_t{}; argument < prepared.argument_forms.size(); ++argument) {
            selected_forms.push_back(prepared.materialisation_target(argument));
        }
        auto resolved = std::make_shared<SignatureResolution>(SignatureResolution{
            prepared.resolution.signature, prepared.resolution.type_map.copy(), prepared.resolution.infer_output});
        auto match = ResolvedWiringSignatureMatch{std::move(prepared.resolution), prepared.argument_forms,
                                                  prepared.materialisation_cost};
        auto commit = [target_template, resolved, selected_forms = std::move(selected_forms),
                       stored_aliases](GraphWiring &target_wiring, std::span<const WiringArgument> supplied,
                                       util::symbol path_name) mutable {
            auto committed = details::normalize_wiring_arguments(
                target_template.signature(), supplied, target_wiring.allocation(),
                stored_aliases.has_value() ? &*stored_aliases : nullptr, &resolved->type_map);
            details::bind_materialisation_forms(target_wiring, target_template, committed.arguments, selected_forms);
            return target_wiring.invoke_resolved(target_template, SignatureResolution{
                                                                     resolved->signature, resolved->type_map.copy(),
                                                                     resolved->infer_output},
                                                 committed.arguments, committed.descriptors,
                                                 path_name);
        };
        auto prepared_call = details::PreparedWiringTemplateCall{};
        prepared_call.match = std::move(match);
        prepared_call.definition = target_template.shared_definition();
        prepared_call.preserved_inputs = preserved_inputs;
        prepared_call.observed_type_variables = std::move(prepared.observed_type_variables);
        prepared_call.supplied_argument_indices = probe.supplied_argument_indices;
        for (auto argument = std::size_t{}; argument < probe.arguments.size(); ++argument) {
            prepared_call.argument_types.push_back(prepared_call.preserved_inputs[argument] != 0
                                                      ? &probe.arguments[argument].type()
                                                      : prepared_call.match.argument_forms[argument].offered_type);
            prepared_call.argument_validity.push_back(probe.arguments[argument].requires_optional() ? optional
                                                                                                    : required);
            prepared_call.argument_valid_items.push_back(
                static_cast<unsigned char>(probe.arguments[argument].annotations().valid_items));
            if (probe.arguments[argument].is_scalar_lifted() && probe.supplied_argument_indices[argument]) {
                prepared_call.scalar_lifted_inputs.push_back(*probe.supplied_argument_indices[argument]);
            }
        }
        for (const auto supplied_index : probe.supplied_argument_indices) {
            if (supplied_index && arguments[*supplied_index].is_literal()) {
                prepared_call.literal_inputs.push_back(*supplied_index);
            }
        }
        prepared_call.binding_cost = binding_cost;
        prepared_call.commit = std::move(commit);
        viable.calls.push_back(std::move(prepared_call));
    }
    viable.completion_error = completed.completion_error;
    viable.rejection_message = std::move(rejection_message);
    return viable;
}

details::PreparedWiringTemplateCalls
WiringTemplate::prepare_calls(GraphWiring &wiring, std::span<const WiringArgument> arguments,
                              const TypeMap *seed_type_map, const Signature *parameter_aliases) const {
    if (configuration_ == nullptr || configuration_->forwarding == nullptr) {
        return definition_->prepare(*this, wiring, arguments, seed_type_map, parameter_aliases);
    }

    auto configured_type_map = std::optional<TypeMap>{};
    if (configuration_->type_map != nullptr || seed_type_map != nullptr) {
        configured_type_map.emplace(effective_type_map(seed_type_map));
        seed_type_map = &*configured_type_map;
    }

    auto temporary_records = details::WiringRecordOverlay{wiring};
    auto normalized = details::probe_wiring_arguments(signature(), arguments, temporary_records,
                                                       parameter_aliases, seed_type_map);
    auto preserved_inputs = std::vector<unsigned char>{};
    preserved_inputs.reserve(normalized.arguments.size());
    for (auto index = std::size_t{}; index < normalized.arguments.size(); ++index) {
        preserved_inputs.push_back(static_cast<unsigned char>(preserves_input_point(index)));
    }

    auto initial_type_map = TypeMap{};
    auto preparation = details::WiringCallPreparation{signature(), normalized.arguments, seed_type_map};
    auto completed = preparation.complete(preserved_inputs,
                                          WiringArguments{signature(), initial_type_map, normalized.descriptors}, {},
                                          allows_output_inference());

    const auto &target_signature = configuration_->forwarding->signature;
    auto target = WiringTemplate{definition_};
    target.configuration_ = configuration_->forwarding;
    auto results = details::PreparedWiringTemplateCalls{};
    auto stored_aliases = parameter_aliases == nullptr ? std::optional<Signature>{}
                                                       : std::optional<Signature>{*parameter_aliases};
    auto public_template = *this;
    results.completion_error = completed.completion_error;
    if (completed.calls.empty()) {
        results.completion_error = signature_match_error(signature(), normalized.arguments, seed_type_map);
    }
    for (std::size_t index = 0; index < completed.calls.size(); ++index) {
        const auto &public_call = completed.calls[index];
        auto public_forms = materialisation_forms(public_call, preserved_inputs);
        auto public_arguments = normalized.arguments;
        for (auto argument = std::size_t{}; argument < public_arguments.size(); ++argument) {
            if (preserved_inputs[argument] != 0 || !public_arguments[argument].is_time_series() ||
                public_forms[argument] == nullptr) {
                continue;
            }
            auto selected = temporary_records.add(std::make_unique<SelectedMaterialisationForm>(
                public_arguments[argument].time_series(), *public_forms[argument]));
            public_arguments[argument].replace_time_series(selected);
            public_arguments[argument].set_resolution_type(*public_forms[argument]);
        }
        auto forwarded = forwarded_arguments(signature(), target_signature, public_arguments);
        auto target_calls = target.prepare_calls(wiring, forwarded, &public_call.resolution.type_map, nullptr);
        if (target_calls.calls.empty()) {
            if (results.completion_error == nullptr) {
                results.completion_error = target_calls.completion_error;
            }
            if (results.rejection_message.empty()) {
                results.rejection_message = std::move(target_calls.rejection_message);
            }
            continue;
        }
        for (auto &target_call : target_calls.calls) {
            const auto *public_output = public_call.resolution.signature.output;
            const auto *target_output = target_call.match.resolution.signature.output;
            const auto public_has_output = public_output != nullptr || public_call.resolution.infer_output;
            const auto target_has_output = target_output != nullptr || target_call.match.resolution.infer_output;
            if (public_has_output != target_has_output ||
                (public_output != nullptr && target_output != nullptr && !public_output->accepts(*target_output))) {
                if (results.rejection_message.empty()) {
                    results.rejection_message = "forwarded target output does not satisfy the public signature";
                }
                continue;
            }
            auto target_plan = std::make_shared<details::PreparedWiringTemplateCall>(std::move(target_call));
            auto resolved = std::make_shared<SignatureResolution>(SignatureResolution{
                public_call.resolution.signature, public_call.resolution.type_map.copy(),
                public_call.resolution.infer_output});
            auto public_match = ResolvedWiringSignatureMatch{SignatureResolution{
                                                                 public_call.resolution.signature,
                                                                 public_call.resolution.type_map.copy(),
                                                                 public_call.resolution.infer_output},
                                                             public_call.argument_forms,
                                                             public_call.materialisation_cost};
            auto public_infer_output = public_call.resolution.infer_output;
            auto commit = [public_template, target_plan, resolved, public_infer_output, stored_aliases, public_forms,
                           target_signature = target.signature()](GraphWiring &target_wiring,
                                                                  std::span<const WiringArgument> supplied,
                                                                  util::symbol path_name) mutable {
                auto committed_public = details::normalize_wiring_arguments(
                    public_template.signature(), supplied, target_wiring.allocation(),
                    stored_aliases.has_value() ? &*stored_aliases : nullptr, &resolved->type_map);
                details::bind_materialisation_forms(target_wiring, public_template, committed_public.arguments,
                                                    public_forms);
                auto remapped = forwarded_arguments(public_template.signature(), target_signature,
                                                    committed_public.arguments);
                auto result = target_plan->commit(target_wiring, remapped, path_name);
                return target_wiring.validate_resolved_result(
                    public_template,
                    SignatureResolution{resolved->signature, resolved->type_map.copy(), public_infer_output},
                    committed_public.descriptors, std::move(result));
            };
            auto prepared_call = details::PreparedWiringTemplateCall{};
            prepared_call.match = std::move(public_match);
            prepared_call.definition = public_template.shared_definition();
            prepared_call.target_call = target_plan;
            prepared_call.preserved_inputs = preserved_inputs;
            prepared_call.observed_type_variables = public_call.observed_type_variables;
            for (const auto *variable : target_plan->observed_type_variables) {
                if (!std::ranges::contains(prepared_call.observed_type_variables, variable)) {
                    prepared_call.observed_type_variables.push_back(variable);
                }
            }
            prepared_call.supplied_argument_indices = normalized.supplied_argument_indices;
            for (auto argument = std::size_t{}; argument < normalized.arguments.size(); ++argument) {
                prepared_call.argument_types.push_back(
                    prepared_call.preserved_inputs[argument] != 0
                        ? &normalized.arguments[argument].type()
                        : prepared_call.match.argument_forms[argument].offered_type);
                prepared_call.argument_validity.push_back(
                    normalized.arguments[argument].requires_optional() ? optional : required);
                prepared_call.argument_valid_items.push_back(
                    static_cast<unsigned char>(normalized.arguments[argument].annotations().valid_items));
                if (normalized.arguments[argument].is_scalar_lifted() &&
                    normalized.supplied_argument_indices[argument]) {
                    prepared_call.scalar_lifted_inputs.push_back(*normalized.supplied_argument_indices[argument]);
                }
            }
            for (const auto supplied_index : normalized.supplied_argument_indices) {
                if (supplied_index && arguments[*supplied_index].is_literal()) {
                    prepared_call.literal_inputs.push_back(*supplied_index);
                }
            }
            prepared_call.binding_cost =
                public_call.binding_cost(normalized.arguments, false) + target_plan->binding_cost;
            prepared_call.commit = std::move(commit);
            results.calls.push_back(std::move(prepared_call));
        }
        if (results.rejection_message.empty() && !target_calls.rejection_message.empty()) {
            results.rejection_message = std::move(target_calls.rejection_message);
        }
        if (results.completion_error == nullptr) {
            results.completion_error = target_calls.completion_error;
        }
    }
    return results;
}

} // namespace hg
