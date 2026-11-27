#include <hg/graph/graph_wiring.hpp>

#include <hg/graph/context.hpp>
#include <hg/graph/details/normalized_wiring_arguments.hpp>
#include <hg/graph/details/wiring_materialisation.hpp>
#include <hg/graph/details/wiring_record.hpp>
#include <hg/graph/wiring_arguments.hpp>
#include <hg/graph/wiring_error.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/node/node_template.hpp>
#include <hg/type/time_series_reference_type.hpp>
#include <hg/type/type_variable.hpp>
#include <hg/type/type_resolution_error.hpp>
#include <hg/util/scope_exit.hpp>

#include "wiring_storage.hpp"

#include <algorithm>
#include <cmath>
#include <exception>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <utility>

namespace hg {
namespace details {

const Type *PreparedWiringCall::argument_type(std::size_t index, const WiringArgument &argument) const noexcept {
    if (preserves_input_point(index)) {
        return &argument.type();
    }
    return argument_forms[index].offered_type;
}

const TimeSeriesType *PreparedWiringCall::materialisation_target(std::size_t index) const noexcept {
    if (preserves_input_point(index)) {
        return nullptr;
    }
    return argument_forms[index].materialisation_target;
}

bool PreparedWiringCall::same_concrete_binding(const PreparedWiringCall &other) const {
    for (auto index = std::size_t{}; index < argument_forms.size(); ++index) {
        if (preserves_input_point(index)) {
            continue;
        }
        if (resolution.signature.parameters[index].type != other.resolution.signature.parameters[index].type ||
            argument_forms[index].materialisation_target != other.argument_forms[index].materialisation_target) {
            return false;
        }
    }
    return true;
}

bool same_prepared_wiring_template_binding(const PreparedWiringTemplateCall &left,
                                           const PreparedWiringTemplateCall &right) {
    if (left.definition.get() != right.definition.get() ||
        static_cast<bool>(left.target_call) != static_cast<bool>(right.target_call) ||
        (left.target_call != nullptr &&
         !same_prepared_wiring_template_binding(*left.target_call, *right.target_call)) ||
        left.match.resolution.signature.output != right.match.resolution.signature.output ||
        left.match.argument_forms.size() != right.match.argument_forms.size() ||
        left.preserved_inputs != right.preserved_inputs ||
        (left.definition != nullptr && !left.definition->same_binding_type_map(
                                           left.match.resolution.type_map,
                                           right.match.resolution.type_map))) {
        return false;
    }
    for (auto index = std::size_t{}; index < left.match.argument_forms.size(); ++index) {
        if (left.preserved_inputs[index] != 0) {
            continue;
        }
        if (left.match.resolution.signature.parameters[index].type !=
                right.match.resolution.signature.parameters[index].type ||
            left.match.argument_forms[index].materialisation_target !=
                right.match.argument_forms[index].materialisation_target) {
            return false;
        }
    }
    return true;
}

double PreparedWiringCall::binding_cost(std::span<const WiringArgument> arguments,
                                        bool include_reference_adaptation) const {
    // Reference adaptation costs are charged once per input binding.
    constexpr auto top_level_reference_adaptation_cost = 1.0;
    constexpr auto contained_reference_adaptation_cost = 2.0;

    auto bindings = std::vector<std::pair<const WiringRecord *, const TimeSeriesType *>>{};
    auto total = 0.0;
    for (auto index = std::size_t{}; index < argument_forms.size(); ++index) {
        if (preserves_input_point(index)) {
            continue;
        }

        const auto &form = argument_forms[index];
        if (form.materialisation_target != nullptr) {
            const auto point = arguments[index].time_series();
            const auto binding = std::pair{point.record()->source_identity(), form.materialisation_target};
            if (std::ranges::find(bindings, binding) == bindings.end()) {
                bindings.push_back(binding);
                total += form.materialisation_cost;
            }
        }

        const auto *parameter = type_cast<TimeSeriesType>(resolution.signature.parameters[index].type);
        const auto *offered = type_cast<TimeSeriesType>(form.offered_type);
        if (!include_reference_adaptation || parameter == nullptr || offered == nullptr) {
            continue;
        }

        const auto *parameter_reference = type_cast<TimeSeriesReferenceType>(parameter);
        const auto *offered_reference = type_cast<TimeSeriesReferenceType>(offered);
        if ((parameter_reference == nullptr) != (offered_reference == nullptr)) {
            total += top_level_reference_adaptation_cost;
        }

        const auto &parameter_target = parameter_reference == nullptr ? *parameter : parameter_reference->target_type();
        const auto &offered_target = offered_reference == nullptr ? *offered : offered_reference->target_type();
        if (parameter_target.requires_reference_representation_for(offered_target)) {
            total += contained_reference_adaptation_cost;
        }
    }
    return total;
}

WiringCallPreparation::WiringCallPreparation(const Signature &signature,
                                             std::span<const WiringArgument> arguments,
                                             const TypeMap *seed_type_map,
                                             std::span<const TimeSeriesType *const> selected_forms)
    : signature_{&signature}, matches_{signature.match_wiring_arguments(arguments, seed_type_map)} {
    if (selected_forms.empty()) {
        return;
    }

    std::erase_if(matches_, [&](const auto &match) {
        return !std::ranges::equal(match.argument_forms, selected_forms,
                                   [](const auto &form, const auto *selected) {
                                       return form.materialisation_target == selected;
                                   });
    });
}

WiringCallPreparationResult WiringCallPreparation::complete(
    std::span<const unsigned char> preserved_inputs, const WiringArguments &argument_context,
    const std::function<void(const TypeMap &)> &completion, bool allow_inferred_output) {
    auto result = WiringCallPreparationResult{};
    auto matches = std::move(matches_);
    result.calls.reserve(matches.size());
    for (auto &match : matches) {
        try {
            auto observed_type_variables = std::vector<const Variable *>{};
            auto resolved = signature_->complete_wiring_match(std::move(match), argument_context, completion,
                                                              &observed_type_variables, allow_inferred_output);
            result.calls.push_back({std::move(resolved), preserved_inputs, std::move(observed_type_variables)});
        } catch (const TypeResolutionError &) {
            if (result.completion_error == nullptr) {
                result.completion_error = std::current_exception();
            }
        }
    }
    return result;
}

void bind_materialisation_forms(GraphWiring &wiring, const WiringTemplate &implementation,
                                std::span<WiringArgument> arguments,
                                std::span<const TimeSeriesType *const> selected_forms) {
    for (auto index = std::size_t{}; index < arguments.size(); ++index) {
        auto &argument = arguments[index];
        if (!argument.is_time_series() || implementation.preserves_input_point(index)) {
            continue;
        }

        if (const auto *selected_type = selected_forms[index]; selected_type != nullptr) {
            const auto selected = wiring.materialisation_form(argument.time_series(), *selected_type);
            argument.replace_time_series(selected);
            argument.set_resolution_type(*selected_type);
        }
    }
}

void require_concrete_materialisation_forms(GraphWiring &wiring, const WiringTemplate &implementation,
                                            std::span<const WiringArgument> arguments,
                                            std::span<const TimeSeriesType *const> selected_forms) {
    const auto &signature = implementation.signature();
    const auto *path = WiringContext::current().path();
    for (auto index = std::size_t{}; index < arguments.size(); ++index) {
        if (!arguments[index].is_time_series() || implementation.preserves_input_point(index) ||
            selected_forms[index] == nullptr) {
            continue;
        }
        wiring.require_materialisation(
            arguments[index].time_series(), *selected_forms[index],
            {.path = path == nullptr ? std::string{} : path->text(),
             .consumer = signature.name(),
             .parameter = signature.parameter(index).name});
    }
}

} // namespace details
namespace {

WiringErrorContext request_context(const WiringRequestOrigin &origin, const TimeSeriesType *requested_type) {
    auto requested_text = std::string{};
    if (requested_type != nullptr) {
        requested_text = requested_type->format_name();
    }
    return {.stage = WiringFailureStage::requirement,
            .path = origin.path,
            .operation = origin.consumer,
            .parameter = origin.parameter,
            .requested_type = std::move(requested_text)};
}

WiringErrorContext dependency_context(const details::MaterialisationDependency &dependency) {
    auto requested_text = std::string{};
    if (dependency.target_type != nullptr) {
        requested_text = dependency.target_type->format_name();
    }
    return {.stage = WiringFailureStage::requirement,
            .path = dependency.path,
            .operation = dependency.operation,
            .parameter = dependency.parameter,
            .item = dependency.item,
            .requested_type = std::move(requested_text)};
}

class DeferredWiringRecord final : public details::WiringRecord {
  public:
    DeferredWiringRecord(const TimeSeriesType &semantic_type, std::span<const WiringArgument> arguments)
        : WiringRecord{semantic_type}, arguments_{arguments.begin(), arguments.end()},
          context_{details::ContextSnapshot::capture()}, path_{WiringContext::current().path()},
          multiservice_ports_{WiringContext::current().multiservice_ports_if_available()} {
        const auto diagnostic_contexts = details::WiringDiagnosticContext::current(WiringContext::current().wiring());
        diagnostic_contexts_.assign(diagnostic_contexts.begin(), diagnostic_contexts.end());
    }

    bool has_default_materialisation() const noexcept override { return false; }
    bool materialisation_ready_impl() const noexcept override {
        return std::ranges::all_of(arguments_, [](const WiringArgument &argument) {
            return !argument.is_time_series() || argument.time_series().record()->materialisation_ready();
        });
    }

    void add_materialisation_option(const TimeSeriesType &target_type, double cost, Signature input_signature,
                                    WiringMaterialisationBuilder builder) const override {
        if (options_frozen_) {
            throw WiringError{"materialisation options are fixed after inspection or expansion"};
        }
        if (!target_type.is_resolved()) {
            throw WiringError{"a materialisation option requires a resolved target type"};
        }
        if (!std::isfinite(cost) || cost < 0.0) {
            throw WiringError{"a materialisation option cost must be finite and nonnegative"};
        }
        if (!builder) {
            throw WiringError{"a materialisation option requires a builder"};
        }
        const auto existing = std::ranges::find(options_, &target_type,
                                                [](const auto &option) { return option.target_type; });
        if (existing != options_.end()) {
            throw WiringError{"a wiring point already has an option for this target type"};
        }

        if (input_signature.has_output()) {
            throw WiringError{"a materialisation input signature cannot declare an output"};
        }

        options_.push_back({&target_type, cost, std::move(input_signature), std::move(builder)});
    }

    std::vector<WiringMaterialisationOption> materialisation_options() const override {
        options_frozen_ = true;
        return options_ | std::views::transform([](const auto &option) {
                   return WiringMaterialisationOption{option.target_type, option.cost, &option.input_signature};
               }) |
               std::ranges::to<std::vector>();
    }

    std::optional<WiringErrorContext> materialisation_context(const TimeSeriesType &target_type) const override {
        const auto option = std::ranges::find(options_, &target_type,
                                              [](const auto &candidate) { return candidate.target_type; });
        if (option == options_.end()) {
            return std::nullopt;
        }
        auto requested_text = std::string{target_type.format_name()};
        return WiringErrorContext{.stage = WiringFailureStage::callback,
                                  .path = path_ == nullptr ? std::string{} : path_->text(),
                                  .operation = option->input_signature.name(),
                                  .requested_type = std::move(requested_text)};
    }

    details::MaterialisationPreparation prepare_materialisation(const TimeSeriesType &target_type) const override {
        options_frozen_ = true;
        auto context = context_.activate();
        auto wiring_context = std::optional<WiringContext>{};
        if (path_ != nullptr && multiservice_ports_ != nullptr) {
            wiring_context.emplace(wiring(), *path_, *multiservice_ports_);
        } else if (path_ != nullptr) {
            wiring_context.emplace(wiring(), *path_);
        } else if (multiservice_ports_ != nullptr) {
            wiring_context.emplace(wiring(), *multiservice_ports_);
        } else {
            wiring_context.emplace(wiring());
        }

        const auto option = std::ranges::find(options_, &target_type,
                                              [](const auto &candidate) { return candidate.target_type; });
        if (option == options_.end()) {
            throw WiringError{"a wiring point has no materialisation option for the requested target type"};
        }

        auto preparation = details::MaterialisationPreparation{};
        auto normalized = details::normalize_wiring_arguments(option->input_signature, arguments_,
                                                              wiring().allocation(), &option->input_signature);
        auto call_preparation = details::WiringCallPreparation{option->input_signature, normalized.arguments};
        if (call_preparation.empty()) {
            throw WiringError{"a materialisation option's input signature does not match its retained arguments"};
        }
        auto preserved_inputs = std::vector<unsigned char>(normalized.arguments.size());
        for (auto index = std::size_t{}; index < preserved_inputs.size(); ++index) {
            preserved_inputs[index] = static_cast<unsigned char>(option->input_signature.is_union_parameter(index));
        }

        auto type_map = TypeMap{};
        auto argument_context = WiringArguments{option->input_signature, type_map, normalized.descriptors};
        auto prepared = call_preparation.complete(preserved_inputs, argument_context);
        if (prepared.calls.empty()) {
            auto completion_error = std::string{};
            try {
                std::rethrow_exception(prepared.completion_error);
            } catch (const TypeResolutionError &error) {
                completion_error = error.what();
            }
            throw WiringError{"materialisation inputs cannot resolve: " + completion_error};
        }

        auto best_cost = prepared.calls.front().binding_cost(normalized.arguments);
        for (std::size_t index = 1; index < prepared.calls.size(); ++index) {
            best_cost = std::min(best_cost, prepared.calls[index].binding_cost(normalized.arguments));
        }
        auto best = std::optional<std::size_t>{};
        for (std::size_t index = 0; index < prepared.calls.size(); ++index) {
            if (prepared.calls[index].binding_cost(normalized.arguments) != best_cost) {
                continue;
            }
            if (best && !prepared.calls[*best].same_concrete_binding(prepared.calls[index])) {
                throw WiringError{"a materialisation option's input signature has ambiguous concrete forms"};
            }
            best = index;
        }

        for (auto index = std::size_t{}; index < normalized.arguments.size(); ++index) {
            auto &argument = normalized.arguments[index];
            if (&argument.type() != &auto_resolve_type()) {
                continue;
            }

            const auto &resolved_type = *prepared.calls[*best].resolution.signature.parameters[index].type;
            argument = WiringArgument::type_argument(static_cast<const TypeScalarType &>(resolved_type).type());
        }

        preparation.input_targets.resize(normalized.arguments.size());
        for (std::size_t index = 0; index < normalized.arguments.size(); ++index) {
            if (prepared.calls[*best].preserves_input_point(index)) {
                continue;
            }
            const auto &argument = normalized.arguments[index];
            const auto *input_target = prepared.calls[*best].materialisation_target(index);
            if (input_target != nullptr && !argument.is_time_series()) {
                throw WiringError{"a materialisation form requires a time series argument"};
            }
            preparation.input_targets[index] = input_target;
            if (!argument.is_time_series()) {
                continue;
            }
            const auto *input = type_cast<TimeSeriesType>(
                prepared.calls[*best].resolution.signature.parameters[index].type);
            if (input == nullptr) {
                continue;
            }
            preparation.dependencies.push_back(
                {argument.time_series(), input_target == nullptr ? input : input_target,
                 option->input_signature.name(), path_ == nullptr ? std::string{} : path_->text(),
                 option->input_signature.parameter(index).name, std::nullopt});
        }
        preparation.arguments = std::move(normalized.arguments);
        return preparation;
    }

    WiringPoint expand_materialisation(const TimeSeriesType &target_type,
                                       std::span<const WiringArgument> arguments,
                                       std::span<const TimeSeriesType *const> input_targets) const override {
        auto diagnostics = details::WiringDiagnosticContext{wiring(), diagnostic_contexts_};
        options_frozen_ = true;
        const auto option = std::ranges::find(options_, &target_type,
                                              [](const auto &candidate) { return candidate.target_type; });
        if (option == options_.end()) {
            throw WiringError{"a wiring point has no materialisation option for the requested target type"};
        }

        if (input_targets.size() != arguments.size()) {
            throw WiringError{"prepared materialisation inputs do not match the callback signature"};
        }
        auto callback_arguments = std::vector<WiringArgument>{};
        callback_arguments.reserve(arguments.size());
        for (std::size_t index = 0; index < arguments.size(); ++index) {
            auto argument = WiringArgument::borrow(arguments[index]);
            if (input_targets[index] != nullptr) {
                const auto expanded = wiring().expand_materialisation(
                    argument.time_series(), *input_targets[index]);
                argument.replace_time_series(expanded);
                argument.set_resolution_type(expanded.type());
            }
            callback_arguments.push_back(std::move(argument));
        }

        auto context = context_.activate();
        const auto invoke_builder = [&] {
            try {
                return option->builder(callback_arguments);
            } catch (...) {
                const auto callback_context = *materialisation_context(target_type);
                throw WiringError::from_exception("materialisation builder callback failed",
                                                  std::move(callback_context), std::current_exception());
            }
        };
        if (path_ != nullptr && multiservice_ports_ != nullptr) {
            auto wiring_context = WiringContext{wiring(), *path_, *multiservice_ports_};
            return invoke_builder();
        }
        if (path_ != nullptr) {
            auto wiring_context = WiringContext{wiring(), *path_};
            return invoke_builder();
        }
        if (multiservice_ports_ != nullptr) {
            auto wiring_context = WiringContext{wiring(), *multiservice_ports_};
            return invoke_builder();
        }
        auto wiring_context = WiringContext{wiring()};
        return invoke_builder();
    }

    WiringPoint materialize(const TimeSeriesType &requested_type) const override {
        return wiring().expand_materialisation(point(*this), requested_type);
    }

  private:
    struct Option {
        const TimeSeriesType *target_type;
        double cost;
        Signature input_signature;
        WiringMaterialisationBuilder builder;
    };

    std::vector<WiringArgument> arguments_;
    details::ContextSnapshot context_;
    const WiringPath *path_;
    details::MultiservicePorts *multiservice_ports_;
    std::vector<WiringErrorContext> diagnostic_contexts_;
    mutable std::vector<Option> options_;
    mutable bool options_frozen_{};
};

} // namespace

WiringPoint GraphWiring::create_wp(const TimeSeriesType &semantic_type, std::span<const WiringArgument> arguments) {
    if (!semantic_type.is_resolved()) {
        throw WiringError{"a deferred wiring point requires a resolved semantic type"};
    }
    for (const auto &argument : arguments) {
        if (argument.is_time_series()) {
            const auto point = argument.time_series();
            if (&point.graph() != this) {
                throw WiringError{"a deferred wiring point argument belongs to another graph wiring"};
            }
            if (!point.record()->graph_owned()) {
                throw WiringError{"a deferred wiring point cannot retain a temporary overlay record"};
            }
        }
    }

    return register_record(std::make_unique<DeferredWiringRecord>(semantic_type, arguments));
}

void GraphWiring::add_materialisation_option(WiringPoint point, const TimeSeriesType &target_type, double cost,
                                             Signature input_signature, WiringMaterialisationBuilder builder) {
    ensure_open();
    if (!point.has_output() || &point.graph() != this || !point.record()->graph_owned()) {
        throw WiringError{"a materialisation option requires a wiring point from this graph wiring"};
    }

    point.record()->add_materialisation_option(target_type, cost, std::move(input_signature), std::move(builder));
}

std::vector<WiringMaterialisationOption> GraphWiring::materialisation_options(WiringPoint point) {
    if (!point.has_output() || &point.graph() != this) {
        throw WiringError{"materialisation options require a wiring point from this graph wiring"};
    }

    return point.record()->materialisation_options();
}

void GraphWiring::require_materialisation(WiringPoint point, const TimeSeriesType &target_type) {
    require_materialisation(point, target_type, {});
}

void GraphWiring::require_materialisation(WiringPoint point, const TimeSeriesType &target_type,
                                          WiringRequestOrigin origin) {
    if (!point.has_output() || &point.graph() != this || !point.record()->graph_owned()) {
        throw WiringError{"materialisation requirements need a wiring point from this graph wiring"};
    }
    if (!target_type.is_resolved()) {
        throw WiringError{"a materialisation requirement needs a resolved target type"};
    }
    ensure_open();

    struct OriginUpdate {
        std::size_t requirement;
        std::vector<WiringErrorContext> origins;
    };

    auto root_origin = std::vector<WiringErrorContext>{};
    const auto active_contexts = details::WiringDiagnosticContext::current(*this);
    root_origin.insert(root_origin.end(), active_contexts.begin(), active_contexts.end());
    root_origin.push_back(request_context(origin, &target_type));
    auto staged_requirements = std::vector<MaterialisationRequirement>{};
    auto staged_preparations = std::vector<PreparedMaterialisation>{};
    auto origin_updates = std::vector<OriginUpdate>{};
    auto staged_requirement_index = util::linear_hash_table{};
    auto staged_preparation_index = util::linear_hash_table{};
    auto release_staged_indexes = util::scope_exit{[&]() noexcept {
        staged_requirement_index.release(fixed_memory_);
        staged_preparation_index.release(fixed_memory_);
    }};

    const auto find_requirement = [&](const details::WiringRecord *record, const TimeSeriesType *type) {
        const auto *identity = record->source_identity();
        const auto hash = details::wiring_lookup_hash(identity, type);
        return materialisation_requirements_index_.find(hash, [&](auto position) {
            const auto &requirement = materialisation_requirements_[position];
            return requirement.record->source_identity() == identity && requirement.type == type;
        });
    };
    const auto find_staged_requirement = [&](const details::WiringRecord *record, const TimeSeriesType *type) {
        const auto *identity = record->source_identity();
        const auto hash = details::wiring_lookup_hash(identity, type);
        return staged_requirement_index.find(hash, [&](auto position) {
            const auto &requirement = staged_requirements[position];
            return requirement.record->source_identity() == identity && requirement.type == type;
        });
    };
    const auto find_preparation = [&](const details::WiringRecord *record, const TimeSeriesType *type) {
        const auto hash = details::wiring_lookup_hash(record, type);
        return prepared_materialisations_index_.find(hash, [&](auto position) {
            const auto &entry = prepared_materialisations_[position];
            return entry.record == record && entry.type == type;
        });
    };
    const auto find_staged_preparation = [&](const details::WiringRecord *record, const TimeSeriesType *type) {
        const auto hash = details::wiring_lookup_hash(record, type);
        return staged_preparation_index.find(hash, [&](auto position) {
            const auto &entry = staged_preparations[position];
            return entry.record == record && entry.type == type;
        });
    };
    const auto add_origins = [&](const details::WiringRecord *record, const TimeSeriesType *type,
                                 std::span<const WiringErrorContext> request_origins) {
        auto newly_known = std::vector<WiringErrorContext>{};
        const auto existing = find_requirement(record, type);
        if (existing) {
            const auto index = static_cast<std::size_t>(*existing);
            const auto &requirement = materialisation_requirements_[*existing];
            auto update = std::ranges::find(origin_updates, index, &OriginUpdate::requirement);
            if (update == origin_updates.end()) {
                origin_updates.push_back({index, {}});
                update = std::prev(origin_updates.end());
            }
            for (const auto &origin : request_origins) {
                const auto already_present =
                    std::ranges::find(requirement.origins, origin) != requirement.origins.end() ||
                    std::ranges::find(update->origins, origin) != update->origins.end();
                if (!already_present) {
                    update->origins.push_back(origin);
                    newly_known.push_back(origin);
                }
            }
            return newly_known;
        }

        auto staged = find_staged_requirement(record, type);
        if (!staged) {
            staged = static_cast<util::linear_hash_table::position_type>(staged_requirements.size());
            staged_requirements.push_back({record, type, {}});
            const auto hash = details::wiring_lookup_hash(record->source_identity(), type);
            staged_requirement_index.insert(hash, *staged, fixed_memory_);
        }
        auto &requirement = staged_requirements[*staged];
        for (const auto &origin : request_origins) {
            if (std::ranges::find(requirement.origins, origin) == requirement.origins.end()) {
                requirement.origins.push_back(origin);
                newly_known.push_back(origin);
            }
        }
        return newly_known;
    };

    const auto collect = [&](auto &&self, WiringPoint source, const TimeSeriesType &target,
                             std::vector<WiringErrorContext> request_origins) -> void {
        if (!source.has_output() || &source.graph() != this || !source.record()->graph_owned()) {
            throw WiringError::from_exception("a materialisation dependency must belong to this graph wiring",
                                              request_origins, {});
        }

        auto *record = source.record();
        if (const auto context = record->materialisation_context(target);
            context && std::ranges::find(request_origins, *context) == request_origins.end()) {
            request_origins.push_back(*context);
        }
        const auto existing_requirement = find_requirement(record, &target);
        if (existing_requirement) {
            record = materialisation_requirements_[*existing_requirement].record;
        } else {
            const auto staged_requirement = find_staged_requirement(record, &target);
            if (staged_requirement) {
                record = staged_requirements[*staged_requirement].record;
            }
        }
        auto new_origins = add_origins(record, &target, request_origins);
        if (new_origins.empty()) {
            return;
        }

        auto cached_preparation = find_preparation(record, &target);
        auto staged_preparation = find_staged_preparation(record, &target);
        if (!cached_preparation && !staged_preparation) {
            auto preparation = details::MaterialisationPreparation{};
            try {
                preparation = record->prepare_materialisation(target);
            } catch (...) {
                throw WiringError::from_exception("failed to prepare materialisation", request_origins,
                                                  std::current_exception());
            }
            cached_preparation = find_preparation(record, &target);
            if (!cached_preparation) {
                staged_preparation = static_cast<util::linear_hash_table::position_type>(staged_preparations.size());
                staged_preparations.push_back({record, &target, std::move(preparation.arguments),
                                               std::move(preparation.input_targets),
                                               std::move(preparation.dependencies)});
                const auto hash = details::wiring_lookup_hash(record, &target);
                staged_preparation_index.insert(hash, *staged_preparation, fixed_memory_);
            }
        }
        const auto &prepared = cached_preparation ? prepared_materialisations_[*cached_preparation]
                                                  : staged_preparations[*staged_preparation];
        const auto input_counts_match = prepared.arguments.size() == prepared.input_targets.size();
        if (!input_counts_match) {
            throw WiringError::from_exception(
                "prepared materialisation inputs do not match their target bindings", request_origins, {});
        }
        // Outer staging-vector moves preserve the dependency vector buffer.
        for (const auto &dependency : prepared.dependencies) {
            if (dependency.target_type == nullptr) {
                throw WiringError::from_exception("a materialisation dependency has no target type", request_origins,
                                                  {});
            }
            auto dependency_origin = new_origins;
            const auto context = dependency_context(dependency);
            if (std::ranges::find(dependency_origin, context) == dependency_origin.end()) {
                dependency_origin.push_back(context);
            }
            self(self, dependency.point, *dependency.target_type, std::move(dependency_origin));
        }
    };
    collect(collect, point, target_type, std::move(root_origin));

    const auto requirement_count = materialisation_requirements_.size();
    const auto preparation_count = prepared_materialisations_.size();
    details::reserve_wiring_capacity(materialisation_requirements_, requirement_count + staged_requirements.size());
    details::reserve_wiring_capacity(prepared_materialisations_,
                                     preparation_count + staged_preparations.size());
    for (auto &update : origin_updates) {
        auto &existing = materialisation_requirements_[update.requirement].origins;
        details::reserve_wiring_capacity(existing, existing.size() + update.origins.size());
    }
    auto indexed_requirements = std::size_t{};
    auto indexed_preparations = std::size_t{};
    auto rollback_indexes = util::scope_exit{[&]() noexcept {
        for (auto index = std::size_t{}; index < indexed_requirements; ++index) {
            const auto &requirement = staged_requirements[index];
            const auto position = static_cast<util::linear_hash_table::position_type>(requirement_count + index);
            const auto hash = details::wiring_lookup_hash(requirement.record->source_identity(), requirement.type);
            materialisation_requirements_index_.erase(hash, position, fixed_memory_);
        }
        for (auto index = std::size_t{}; index < indexed_preparations; ++index) {
            const auto &preparation = staged_preparations[index];
            const auto position = static_cast<util::linear_hash_table::position_type>(preparation_count + index);
            const auto hash = details::wiring_lookup_hash(preparation.record, preparation.type);
            prepared_materialisations_index_.erase(hash, position, fixed_memory_);
        }
    }};
    for (auto index = std::size_t{}; index < staged_requirements.size(); ++index) {
        const auto &requirement = staged_requirements[index];
        const auto position = static_cast<util::linear_hash_table::position_type>(requirement_count + index);
        const auto hash = details::wiring_lookup_hash(requirement.record->source_identity(), requirement.type);
        materialisation_requirements_index_.insert(hash, position, fixed_memory_);
        ++indexed_requirements;
    }
    for (auto index = std::size_t{}; index < staged_preparations.size(); ++index) {
        const auto &preparation = staged_preparations[index];
        const auto position = static_cast<util::linear_hash_table::position_type>(preparation_count + index);
        const auto hash = details::wiring_lookup_hash(preparation.record, preparation.type);
        prepared_materialisations_index_.insert(hash, position, fixed_memory_);
        ++indexed_preparations;
    }
    for (auto &update : origin_updates) {
        auto &existing = materialisation_requirements_[update.requirement].origins;
        existing.insert(existing.end(), std::make_move_iterator(update.origins.begin()),
                        std::make_move_iterator(update.origins.end()));
    }
    for (auto &requirement : staged_requirements) {
        materialisation_requirements_.push_back(std::move(requirement));
    }
    for (auto &preparation : staged_preparations) {
        prepared_materialisations_.push_back(std::move(preparation));
    }
    rollback_indexes.release();
}

bool GraphWiring::materialisation_required(WiringPoint point, const TimeSeriesType &target_type) const {
    if (!point.has_output() || &point.graph() != this || !point.record()->graph_owned()) {
        throw WiringError{"a materialisation query needs a wiring point from this graph wiring"};
    }
    if (!target_type.is_resolved()) {
        throw WiringError{"a materialisation query needs a resolved target type"};
    }

    const auto *identity = point.record()->source_identity();
    const auto hash = details::wiring_lookup_hash(identity, &target_type);
    return materialisation_requirements_index_.find(hash, [&](auto position) {
        const auto &entry = materialisation_requirements_[position];
        return entry.record->source_identity() == identity && entry.type == &target_type;
    }).has_value();
}

WiringPoint GraphWiring::expand_materialisation(WiringPoint point, const TimeSeriesType &target_type) {
    if (!point.has_output() || &point.graph() != this || !point.record()->graph_owned()) {
        throw WiringError{"materialisation expansion requires a wiring point from this graph wiring"};
    }
    if (!target_type.is_resolved()) {
        throw WiringError{"materialisation expansion requires a resolved target type"};
    }

    const auto *record = point.record();
    const auto existing = std::ranges::find_if(expanded_wiring_points_, [&](const auto &entry) {
        return entry.record == record && entry.type == &target_type;
    });
    if (existing != expanded_wiring_points_.end()) {
        auto result = details::WiringRecord::point(*existing->result);
        return point.is_passive() ? result.with_passive_activity() : result;
    }
    ensure_open();
    if (std::ranges::any_of(active_materialisation_expansions_, [&](const auto &request) {
            return request.record == record && request.type == &target_type;
        })) {
        throw WiringError{"materialisation expansion contains a dependency cycle"};
    }
    active_materialisation_expansions_.push_back({record, &target_type});
    auto remove_active_request =
        util::scope_exit{[&]() noexcept { active_materialisation_expansions_.pop_back(); }};

    auto requested_text = std::string{target_type.format_name()};
    auto expansion_context = record->materialisation_context(target_type).value_or(
        WiringErrorContext{.stage = WiringFailureStage::callback, .requested_type = std::move(requested_text)});
    auto diagnostic_context = details::WiringDiagnosticContext{*this, std::span{&expansion_context, std::size_t{1}}};
    const auto preparation_hash = details::wiring_lookup_hash(record, &target_type);
    auto preparation_position = prepared_materialisations_index_.find(preparation_hash, [&](auto position) {
        const auto &entry = prepared_materialisations_[position];
        return entry.record == record && entry.type == &target_type;
    });
    if (!preparation_position) {
        try {
            auto prepared = record->prepare_materialisation(target_type);
            if (prepared.arguments.size() != prepared.input_targets.size()) {
                throw WiringError{"prepared materialisation inputs do not match their target bindings"};
            }
            preparation_position = prepared_materialisations_index_.find(preparation_hash, [&](auto position) {
                const auto &entry = prepared_materialisations_[position];
                return entry.record == record && entry.type == &target_type;
            });
            if (!preparation_position) {
                details::reserve_wiring_capacity(prepared_materialisations_, prepared_materialisations_.size() + 1);
                const auto position = static_cast<util::linear_hash_table::position_type>(
                    prepared_materialisations_.size());
                prepared_materialisations_index_.insert(preparation_hash, position, fixed_memory_);
                prepared_materialisations_.push_back(
                    {record, &target_type, std::move(prepared.arguments), std::move(prepared.input_targets),
                     std::move(prepared.dependencies)});
                preparation_position = position;
            }
        } catch (...) {
            throw WiringError::from_exception("materialisation preparation failed", expansion_context,
                                              std::current_exception());
        }
    }

    auto result = WiringPoint{};
    try {
        const auto &preparation = prepared_materialisations_[*preparation_position];
        result = record->expand_materialisation(target_type, preparation.arguments, preparation.input_targets);
    } catch (...) {
        throw WiringError::from_exception("materialisation expansion failed", expansion_context,
                                          std::current_exception());
    }
    if (!result.has_output()) {
        throw WiringError{"materialisation expansion returned no point"}.with_context(expansion_context);
    }
    if (&result.graph() != this) {
        throw WiringError{"materialisation expansion returned a point from another graph wiring"}
            .with_context(expansion_context);
    }
    if (!result.record()->graph_owned()) {
        throw WiringError{"materialisation expansion returned a temporary overlay record"}
            .with_context(expansion_context);
    }
    if (!target_type.accepts(result.type())) {
        auto context = expansion_context;
        context.expected_type = target_type.format_name();
        context.actual_type = result.type().format_name();
        throw WiringError{"materialisation expansion returned an incompatible type"}.with_context(std::move(context));
    }

    expanded_wiring_points_.push_back({record, &target_type, result.record()});
    return point.is_passive() ? result.with_passive_activity() : result;
}

} // namespace hg
