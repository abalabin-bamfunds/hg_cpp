#include <hg/type/signature.hpp>

#include <hg/graph/details/variadic_wiring_operations.hpp>
#include <hg/graph/details/wiring_argument_descriptor.hpp>
#include <hg/graph/details/wiring_record.hpp>
#include <hg/graph/graph_argument.hpp>
#include <hg/graph/wiring_arguments.hpp>
#include <hg/graph/wiring_parameter.hpp>
#include <hg/type/guarantee_variable.hpp>
#include <hg/type/size_variable.hpp>
#include <hg/type/details/resolver_type_resolution_error.hpp>
#include <hg/type/schema.hpp>
#include <hg/type/time_series_dict_type.hpp>
#include <hg/type/time_series_reference_type.hpp>
#include <hg/type/time_series_variable.hpp>
#include <hg/type/type_variable.hpp>
#include <hg/type/type_of.hpp>
#include <hg/util/scope_exit.hpp>

#include <algorithm>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace hg {
namespace {

template <typename Category>
std::optional<bool> variable_accepts(const Variable &variable, const TypeMapValue &mapping) {
    const auto *typed_variable = dynamic_cast<const TypeVariableType<Category> *>(&variable);
    if (typed_variable == nullptr) {
        return std::nullopt;
    }

    const auto *type = std::get_if<const Type *>(&mapping);
    if (type == nullptr || *type == nullptr) {
        return false;
    }

    return typed_variable->accepts(**type);
}

bool valid_resolver_mapping(const Variable &variable, const TypeMapValue &mapping) {
    if (const auto result = variable_accepts<Type>(variable, mapping)) {
        return *result;
    }
    if (const auto result = variable_accepts<ScalarType>(variable, mapping)) {
        return *result;
    }
    if (const auto result = variable_accepts<TimeSeriesType>(variable, mapping)) {
        return *result;
    }
    if (const auto result = variable_accepts<SchemaType>(variable, mapping)) {
        return *result;
    }
    if (const auto *guarantee = dynamic_cast<const GuaranteeVariable *>(&variable)) {
        const auto *value = std::get_if<TimeSeriesGuarantee>(&mapping);
        return value != nullptr && (!guarantee->minimum() || satisfies(*value, *guarantee->minimum()));
    }
    if (dynamic_cast<const SizeVariable *>(&variable) != nullptr) {
        return std::holds_alternative<Size>(mapping);
    }
    if (dynamic_cast<const WindowPeriodVariable *>(&variable) != nullptr) {
        const auto *period = std::get_if<WindowPeriod>(&mapping);
        return period != nullptr && period->is_resolved();
    }

    return false;
}

enum class ResolverState : unsigned char { pending, active };

struct ResolverContext {
    std::span<const VariableResolver> resolvers;
    const WiringArguments *arguments;
    std::vector<ResolverState> states;
};

const TypeMapValue *resolve_missing_mapping(void *context, TypeMap &type_map, const Variable &variable) {
    auto &resolution = *static_cast<ResolverContext *>(context);
    try {
        const auto found = std::ranges::find_if(resolution.resolvers, [&](const auto &resolver) {
            return resolver.variable == &variable && !resolver.inference;
        });
        if (found == resolution.resolvers.end()) {
            return nullptr;
        }

        const auto index = static_cast<std::size_t>(found - resolution.resolvers.begin());
        if (resolution.states[index] == ResolverState::active) {
            throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, variable.name(),
                                      "variable resolver dependency cycle"};
        }
        if (found->requires_arguments && resolution.arguments == nullptr) {
            throw TypeResolutionError{TypeResolutionErrorCode::unmapped_variable, variable.name(),
                                      "variable resolver requires wiring arguments"};
        }

        resolution.states[index] = ResolverState::active;
        auto restore_state = util::scope_exit{[&]() noexcept { resolution.states[index] = ResolverState::pending; }};
        auto arguments = resolution.arguments == nullptr
                             ? std::optional<WiringArguments>{}
                             : std::optional{resolution.arguments->with_type_map(type_map)};
        auto mapping = found->resolve(type_map, arguments ? &*arguments : nullptr);
        if (!valid_resolver_mapping(variable, mapping)) {
            throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, variable.name(),
                                      "variable resolver returned an incompatible value"};
        }

        type_map.set(variable, std::move(mapping));
        return type_map.find(variable);
    } catch (const details::ResolverTypeResolutionError &) {
        throw;
    } catch (const TypeResolutionError &error) {
        throw details::ResolverTypeResolutionError{error};
    }
}

struct SchemaRoleUse {
    bool ordinary_scalar{};
    bool schema_type{};
    bool scalar_schema{};
    bool time_series_schema{};
};

enum class SchemaRoleConflictKind { scalar_type_and_schema, scalar_schema_and_time_series_schema };

struct SchemaRoleConflict {
    const Variable *variable;
    SchemaRoleConflictKind kind;
};

class SchemaRoleChecker {
  public:
    void visit(const Type &type) {
        if (const auto *type_scalar = type_cast<TypeScalarType>(&type)) {
            const auto &target = type_scalar->type();
            if (dynamic_cast<const TypeVariableType<ScalarType> *>(&target) != nullptr ||
                dynamic_cast<const TypeVariableType<SchemaType> *>(&target) != nullptr) {
                return;
            }
            visit(target);
            return;
        }

        if (const auto *variable = dynamic_cast<const TypeVariableType<ScalarType> *>(&type)) {
            auto &use = uses_[variable];
            use.ordinary_scalar = true;
            if (use.schema_type || use.scalar_schema || use.time_series_schema) {
                conflict_ = SchemaRoleConflict{variable, SchemaRoleConflictKind::scalar_type_and_schema};
                return;
            }
        }
        if (const auto *variable = dynamic_cast<const TypeVariableType<SchemaType> *>(&type)) {
            const auto &identity = variable->schema_role_identity();
            auto &use = uses_[&identity];
            use.schema_type = true;
            if (use.ordinary_scalar) {
                conflict_ = SchemaRoleConflict{&identity, SchemaRoleConflictKind::scalar_type_and_schema};
                return;
            }
        }
        if (const auto *owner = dynamic_cast<const SchemaTypeOwner *>(&type)) {
            visit_owned_schema(owner->schema_type(), owner->schema_type_role());
        }
        if (conflict_ || !visited_.insert(&type).second) {
            return;
        }

        type.for_each_child_type(this, [](void *context, const Type &child) {
            static_cast<SchemaRoleChecker *>(context)->visit(child);
        });
    }

    std::optional<SchemaRoleConflict> conflict() const noexcept { return conflict_; }

  private:
    void visit_owned_schema(const SchemaType &schema, SchemaTypeRole role) {
        if (const auto *variable = dynamic_cast<const TypeVariableType<SchemaType> *>(&schema)) {
            const auto &identity = variable->schema_role_identity();
            auto &use = uses_[&identity];
            if (use.ordinary_scalar) {
                conflict_ = SchemaRoleConflict{&identity, SchemaRoleConflictKind::scalar_type_and_schema};
                return;
            }
            if ((role == SchemaTypeRole::scalar && use.time_series_schema) ||
                (role == SchemaTypeRole::time_series && use.scalar_schema)) {
                conflict_ = SchemaRoleConflict{&identity,
                                              SchemaRoleConflictKind::scalar_schema_and_time_series_schema};
                return;
            }
            if (role == SchemaTypeRole::scalar) {
                use.scalar_schema = true;
            } else {
                use.time_series_schema = true;
            }
        }
    }

    std::unordered_set<const Type *> visited_;
    std::unordered_map<const Variable *, SchemaRoleUse> uses_;
    std::optional<SchemaRoleConflict> conflict_;
};

std::optional<SchemaRoleConflict> schema_role_conflict(std::span<const Parameter> parameters,
                                                       const TimeSeriesType *output,
                                                       const TimeSeriesType *inferred_output = nullptr) {
    auto checker = SchemaRoleChecker{};
    for (const auto &parameter : parameters) {
        checker.visit(*parameter.type);
        if (const auto conflict = checker.conflict()) {
            return conflict;
        }
    }
    if (output != nullptr) {
        checker.visit(*output);
    }
    if (!checker.conflict() && inferred_output != nullptr) {
        checker.visit(*inferred_output);
    }
    return checker.conflict();
}

std::string schema_role_conflict_message(util::symbol signature_name, const SchemaRoleConflict &conflict) {
    if (conflict.kind == SchemaRoleConflictKind::scalar_type_and_schema) {
        return "type variable '" + std::string{conflict.variable->name().text()} +
               "' is used as both a scalar type and a schema type in signature '" +
               std::string{signature_name.text()} + "'";
    }
    return "schema variable '" + std::string{conflict.variable->name().text()} +
           "' is used as both a scalar schema and a time-series schema in signature '" +
           std::string{signature_name.text()} + "'";
}

} // namespace

bool same_resolved_signature(const ResolvedSignature &left, const ResolvedSignature &right) noexcept {
    if (left.output != right.output || left.parameters.size() != right.parameters.size()) {
        return false;
    }

    return std::ranges::equal(left.parameters, right.parameters,
                              [](const auto &left_parameter, const auto &right_parameter) {
                                  return left_parameter.type == right_parameter.type &&
                                         left_parameter.activity == right_parameter.activity &&
                                         left_parameter.valid_items == right_parameter.valid_items;
                              });
}

bool Signature::is_union_parameter(std::size_t index) const noexcept {
    const auto *variable = dynamic_cast<const TypeVariableType<Type> *>(parameters_[index].type);
    return variable != nullptr && !variable->alternatives().empty();
}

void Signature::validate_schema_roles() const {
    if (const auto conflict = schema_role_conflict(parameters_, output_)) {
        throw std::invalid_argument{schema_role_conflict_message(name_, *conflict)};
    }
}

Signature Signature::select_parameters(std::span<const std::size_t> indices) const {
    auto parameters = std::vector<Parameter>{};
    parameters.reserve(indices.size());
    auto selected_defaults = std::vector<std::shared_ptr<const WiringArgument>>{};
    if (!defaults_.empty()) {
        selected_defaults.reserve(indices.size());
    }
    auto selected = std::vector<bool>(parameters_.size());
    for (const auto index : indices) {
        if (index >= parameters_.size() || selected[index]) {
            throw std::invalid_argument{"a selected signature parameter index is invalid or repeated"};
        }
        selected[index] = true;
        parameters.push_back(parameters_[index]);
        if (!defaults_.empty()) {
            selected_defaults.push_back(defaults_[index]);
        }
    }

    auto result = output_ == nullptr ? Signature{name_, std::move(parameters), resolvers_}
                                     : Signature{name_, std::move(parameters), *output_, resolvers_};
    if (!defaults_.empty()) {
        result.defaults_ = std::move(selected_defaults);
    }
    return result;
}

Signature Signature::with_parameters(std::span<const WiringParameter> declarations) const {
    const auto expected_count = static_cast<std::size_t>(std::ranges::count_if(
        parameters_, [](const auto &parameter) { return !parameter.context; }));
    if (declarations.size() != expected_count) {
        throw std::invalid_argument{"a wiring parameter list requires one entry for every non-context parameter"};
    }

    auto result = *this;
    auto defaults = std::vector<std::shared_ptr<const WiringArgument>>{};
    auto has_defaults = false;
    auto declaration = declarations.begin();
    auto seen = std::vector<util::symbol>{};
    seen.reserve(declarations.size());
    for (auto index = std::size_t{}; index < result.parameters_.size(); ++index) {
        auto &parameter = result.parameters_[index];
        if (parameter.context) {
            continue;
        }

        const auto &entry = *declaration++;
        if (entry.name().text().empty()) {
            throw std::invalid_argument{"a wiring parameter name cannot be empty"};
        }
        if (std::ranges::find(seen, entry.name()) != seen.end()) {
            throw std::invalid_argument{"a wiring parameter name is repeated"};
        }
        seen.push_back(entry.name());
        if (parameter.name_is_explicit && parameter.name != entry.name()) {
            throw std::invalid_argument{"a wiring parameter name conflicts with its explicit input name"};
        }
        parameter.name = entry.name();
        parameter.name_is_explicit = true;
        parameter.positional_only = entry.is_positional_only();

        if (const auto &default_argument = entry.default_argument()) {
            if (parameter.variadic_mode != details::VariadicMode::none) {
                throw std::invalid_argument{"a variadic parameter cannot have a default"};
            }
            if (!default_argument->is_scalar()) {
                throw std::invalid_argument{"a wiring parameter default must be a scalar value"};
            }
            if (!has_defaults) {
                defaults.resize(result.parameters_.size());
                has_defaults = true;
            }
            defaults[index] = default_argument;
        }
    }

    for (const auto &parameter : result.parameters_) {
        if (parameter.context && std::ranges::find(seen, parameter.name) != seen.end()) {
            throw std::invalid_argument{"a wiring parameter name conflicts with a context parameter"};
        }
    }

    result.defaults_ = std::move(defaults);
    result.validate_schema_roles();
    return result;
}

Signature Signature::with_defaults(std::span<const WiringParameter> declarations) const {
    auto result = *this;
    auto defaults = std::vector<std::shared_ptr<const WiringArgument>>{};
    auto seen = std::vector<util::symbol>{};
    seen.reserve(declarations.size());
    for (const auto &entry : declarations) {
        if (!entry.default_argument()) {
            throw std::invalid_argument{"an aggregate default entry must provide a value"};
        }
        if (entry.name().text().empty()) {
            throw std::invalid_argument{"a wiring parameter name cannot be empty"};
        }
        if (std::ranges::find(seen, entry.name()) != seen.end()) {
            throw std::invalid_argument{"a wiring parameter has more than one default"};
        }
        seen.push_back(entry.name());

        const auto parameter = std::ranges::find(result.parameters_, entry.name(), &Parameter::name);
        if (parameter == result.parameters_.end()) {
            throw std::invalid_argument{"a wiring default names an unknown parameter"};
        }
        if (parameter->context || parameter->variadic_mode != details::VariadicMode::none) {
            throw std::invalid_argument{"a context or variadic parameter cannot have a wiring default"};
        }
        if (!entry.default_argument()->is_scalar()) {
            throw std::invalid_argument{"a wiring parameter default must be a scalar value"};
        }

        if (defaults.empty()) {
            defaults = std::vector<std::shared_ptr<const WiringArgument>>(result.parameters_.size());
        }
        const auto index = static_cast<std::size_t>(parameter - result.parameters_.begin());
        defaults[index] = entry.default_argument();
    }

    result.defaults_ = std::move(defaults);
    result.validate_schema_roles();
    return result;
}

const WiringArgument *Signature::default_argument(std::size_t index) const noexcept {
    if (defaults_.empty() || !defaults_[index]) {
        return nullptr;
    }
    return defaults_[index].get();
}

void Signature::validate_variadic_parameters() const {
    auto positional_seen = false;
    auto named_seen = false;
    auto variadic_seen = false;

    for (auto index = std::size_t{}; index < parameters_.size(); ++index) {
        if (parameters_[index].context && parameters_[index].positional_only) {
            throw std::invalid_argument{"a context parameter cannot be positional-only"};
        }

        const auto mode = parameters_[index].variadic_mode;
        if (mode == details::VariadicMode::none) {
            if (variadic_seen) {
                throw std::invalid_argument{"a fixed parameter cannot follow a variadic parameter"};
            }
            continue;
        }

        if (parameters_[index].positional_only) {
            throw std::invalid_argument{"a variadic parameter cannot be positional-only"};
        }

        variadic_seen = true;
        if (mode == details::VariadicMode::positional) {
            if (positional_seen) {
                throw std::invalid_argument{"a signature cannot have more than one var_args parameter"};
            }
            if (named_seen) {
                throw std::invalid_argument{"var_args cannot follow var_kwargs"};
            }
            positional_seen = true;
        } else {
            if (named_seen) {
                throw std::invalid_argument{"a signature cannot have more than one var_kwargs parameter"};
            }
            named_seen = true;
        }

        if (!parameters_[index].type->is_time_series() || parameters_[index].variadic_operations == nullptr) {
            throw std::invalid_argument{"parameter '" + std::string{parameters_[index].name.text()} +
                                        "' in signature '" + std::string{name_.text()} +
                                        "' does not support variadic wiring"};
        }
        parameters_[index].variadic_operations->validate_parameter(
            static_cast<const TimeSeriesType &>(*parameters_[index].type), mode);
    }
}

ResolvedSignature Signature::resolve(std::span<const Type *const> arguments) const {
    return std::move(resolve_with_type_map(arguments).signature);
}

Signature Signature::resolve(const TypeMap &type_map) const {
    auto mappings = type_map.with_identity_defaults();
    auto result = *this;
    for (auto &parameter : result.parameters_) {
        parameter.type = &parameter.type->resolve(mappings);
    }
    if (result.output_ != nullptr) {
        result.output_ = type_cast<TimeSeriesType>(&result.output_->resolve(mappings));
        if (result.output_ == nullptr) {
            throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, name_,
                                      "signature output did not resolve to a time series type"};
        }
    }
    result.validate_schema_roles();
    return result;
}

bool Signature::match(const Signature &supplied, TypeMap &type_map) const {
    if (parameters_.size() != supplied.parameters_.size() || (output_ == nullptr) != (supplied.output_ == nullptr)) {
        return false;
    }

    auto trial = type_map.overlay();
    for (auto index = std::size_t{}; index < parameters_.size(); ++index) {
        const auto &parameter = parameters_[index];
        const auto &supplied_parameter = supplied.parameters_[index];
        if (parameter.name != supplied_parameter.name || !parameter.type->match(*supplied_parameter.type, trial)) {
            return false;
        }
    }

    if (output_ != nullptr && !output_->match(*supplied.output_, trial)) {
        return false;
    }

    type_map.apply(std::move(trial));
    return true;
}

SignatureResolution Signature::resolve_seeded(std::span<const Type *const> arguments, TypeMap type_map) const {
    type_map = match_arguments(arguments, &type_map);
    auto signature = complete_resolution(type_map);

    return {std::move(signature), std::move(type_map)};
}

TypeMap Signature::match_arguments(std::span<const Type *const> arguments, const TypeMap *seed) const {
    if (arguments.size() != parameters_.size()) {
        throw TypeResolutionError{TypeResolutionErrorCode::argument_count, name_,
                                  "signature received the wrong number of arguments"};
    }

    auto type_map = seed == nullptr ? TypeMap{} : seed->copy();

    const auto mismatch = [&](std::size_t index, std::string message) -> void {
        const auto &parameter = parameters_[index];
        const auto expected = std::string{parameter.type->format_name()};
        const auto supplied = std::string{arguments[index]->format_name()};
        message += " in signature '" + std::string{name_.text()} + "' for parameter '" +
                   std::string{parameter.name.text()} + "': expected " + expected + ", supplied " + supplied;
        throw TypeResolutionError{TypeResolutionErrorCode::mismatch, parameter.name, std::move(message),
                                  parameter.type, arguments[index]};
    };

    auto unresolved = std::vector<std::size_t>{};
    auto absent_scalars = std::vector<std::size_t>{};
    unresolved.reserve(arguments.size());
    const auto resolve_if_constrained = [](const Type &type, const TypeMap &map) -> const Type * {
        try {
            return &type.resolve(map);
        } catch (const TypeResolutionError &error) {
            if (error.code() == TypeResolutionErrorCode::unmapped_variable) {
                return nullptr;
            }
            throw;
        }
    };

    for (std::size_t i = 0; i < arguments.size(); ++i) {
        const auto &declared_parameter = *parameters_[i].type;
        const auto *explicitly_resolved_parameter =
            seed == nullptr ? nullptr : resolve_if_constrained(declared_parameter, *seed);
        const auto &parameter = explicitly_resolved_parameter != nullptr &&
                                        explicitly_resolved_parameter->is_resolved()
                                    ? *explicitly_resolved_parameter
                                    : declared_parameter;
        if (arguments[i] == &auto_resolve_type()) {
            if (type_cast<TypeScalarType>(&parameter) == nullptr) {
                mismatch(i, "AUTO_RESOLVE requires a type[T] parameter");
            }
            continue;
        }
        if (arguments[i] == &untyped_absent_scalar_type()) {
            if (!parameters_[i].accepts_absent_scalar) {
                mismatch(i, "std::nullopt requires an optional scalar parameter");
            }
            if (type_cast<ScalarType>(&parameter) != nullptr) {
                continue;
            }
            const auto *promoted = dynamic_cast<const TypeVariableType<Type> *>(&parameter);
            if (promoted == nullptr || promoted->alternatives().empty()) {
                mismatch(i, "std::nullopt requires an optional scalar parameter");
            }
            if (const auto *resolved = resolve_if_constrained(parameter, type_map);
                resolved != nullptr) {
                if (type_cast<ScalarType>(resolved) == nullptr) {
                    mismatch(i, "std::nullopt does not match a resolved scalar parameter");
                }
                continue;
            }
            absent_scalars.push_back(i);
            continue;
        }
        if (!arguments[i]->is_resolved()) {
            unresolved.push_back(i);
            continue;
        }
        if (!parameter.match(*arguments[i], type_map)) {
            mismatch(i, "argument does not satisfy its generic type");
        }
    }

    while (!unresolved.empty()) {
        auto progress = false;
        for (auto position = unresolved.begin(); position != unresolved.end();) {
            const auto index = *position;
            const auto &declared_parameter = *parameters_[index].type;
            const auto *explicitly_resolved_parameter =
                seed == nullptr ? nullptr : resolve_if_constrained(declared_parameter, *seed);
            const auto &parameter = explicitly_resolved_parameter != nullptr &&
                                            explicitly_resolved_parameter->is_resolved()
                                        ? *explicitly_resolved_parameter
                                        : declared_parameter;
            const auto &argument = *arguments[index];
            auto trial = type_map.overlay();

            if (const auto *resolved_argument = resolve_if_constrained(argument, trial)) {
                if (!parameter.match(*resolved_argument, trial)) {
                    mismatch(index, "argument does not satisfy its generic type");
                }
            } else if (const auto *inferred_parameter = resolve_if_constrained(parameter, trial)) {
                if (!argument.match(*inferred_parameter, trial)) {
                    mismatch(index, "generic argument cannot satisfy the resolved parameter type");
                }
            } else {
                const auto *parameter_series = type_cast<TimeSeriesType>(&parameter);
                const auto *argument_series = type_cast<TimeSeriesType>(&argument);
                if (parameter_series == nullptr || argument_series == nullptr) {
                    ++position;
                    continue;
                }

                const auto *parameter_structure = static_cast<const TimeSeriesType *>(nullptr);
                try {
                    parameter_structure = &parameter_series->with_guarantee(TimeSeriesGuarantee::ordinary);
                } catch (const TypeResolutionError &error) {
                    if (error.code() != TypeResolutionErrorCode::invalid_type_map) {
                        throw;
                    }
                }

                if (parameter_structure != nullptr && parameter_structure->is_resolved()) {
                    if (!argument.match(*parameter_structure, trial)) {
                        mismatch(index, "generic argument cannot satisfy the parameter structure");
                    }
                } else if (const auto *argument_structure = resolve_if_constrained(argument, trial)) {
                    if (!parameter.match(*argument_structure, trial)) {
                        mismatch(index, "argument structure does not satisfy the generic parameter");
                    }
                } else {
                    ++position;
                    continue;
                }
            }

            if (const auto *resolved_argument = resolve_if_constrained(argument, trial)) {
                if (!parameter.match(*resolved_argument, trial)) {
                    mismatch(index, "generic argument does not satisfy the parameter type");
                }
            }

            const auto *inferred_parameter = resolve_if_constrained(parameter, trial);
            const auto *resolved_argument = resolve_if_constrained(argument, trial);
            if (inferred_parameter == nullptr || resolved_argument == nullptr ||
                !inferred_parameter->match(*resolved_argument, trial)) {
                mismatch(index, "generic argument does not resolve to the parameter type");
            }

            type_map.apply(std::move(trial));
            position = unresolved.erase(position);
            progress = true;
        }

        if (!progress) {
            mismatch(unresolved.front(), "argument and parameter leave their type variables unconstrained");
        }
    }

    for (const auto index : absent_scalars) {
        const auto &parameter = parameters_[index];
        if (const auto *resolved = resolve_if_constrained(*parameter.type, type_map); resolved != nullptr) {
            if (type_cast<ScalarType>(resolved) == nullptr) {
                mismatch(index, "std::nullopt does not match a resolved scalar parameter");
            }
            continue;
        }

        const auto &promoted = static_cast<const TypeVariableType<Type> &>(*parameter.type);
        auto *scalar = static_cast<const ScalarType *>(nullptr);
        for (const auto *alternative : promoted.alternatives()) {
            if (alternative->is_time_series()) {
                continue;
            }
            const auto *resolved = resolve_if_constrained(*alternative, type_map);
            const auto *candidate = resolved == nullptr ? nullptr : type_cast<ScalarType>(resolved);
            if (candidate == nullptr || !candidate->is_resolved()) {
                continue;
            }
            if (scalar != nullptr) {
                mismatch(index, "std::nullopt requires an optional scalar parameter with one resolved scalar type");
            }
            scalar = candidate;
        }

        if (scalar == nullptr) {
            mismatch(index, "std::nullopt requires an optional scalar parameter with one resolved scalar type");
        }

        auto trial = type_map.overlay();
        if (!parameter.type->match(*scalar, trial)) {
            mismatch(index, "std::nullopt does not select a scalar parameter alternative");
        }
        type_map.apply(std::move(trial));
    }

    if (seed != nullptr && !type_map.includes(*seed)) {
        throw TypeResolutionError{TypeResolutionErrorCode::mismatch, name_,
                                  "matched arguments conflict with an explicit type mapping"};
    }

    return type_map;
}

void Signature::validate_graph_constraints(std::span<const WiringArgument> arguments) const {
    for (auto index = std::size_t{}; index < arguments.size(); ++index) {
        const auto &parameter = parameters_[index];
        if (!parameter.graph_constraint) {
            continue;
        }
        if (!arguments[index].is_graph() || !parameter.graph_constraint->matches(arguments[index].graph())) {
            throw TypeResolutionError{TypeResolutionErrorCode::mismatch, parameter.name,
                                      "graph structure does not match the declared graph constraint",
                                      parameter.type, &arguments[index].type()};
        }
    }
}

SignatureResolution Signature::resolve_with_type_map(std::span<const Type *const> arguments) const {
    return resolve_seeded(arguments, TypeMap{});
}

SignatureResolution Signature::resolve_with_type_map(std::span<const Type *const> arguments,
                                                     const TypeMap &type_map) const {
    return resolve_seeded(arguments, type_map.copy());
}

SignatureResolution Signature::resolve_wiring_arguments(std::span<const WiringArgument> arguments,
                                                        std::span<const details::WiringArgumentDescriptor> descriptors,
                                                        const TypeMap *seed,
                                                        const std::function<void(const TypeMap &)> &completion) const {
    validate_wiring_arguments(arguments);

    auto argument_types = std::vector<const Type *>{};
    argument_types.reserve(arguments.size());
    for (const auto &argument : arguments) {
        argument_types.push_back(&argument.type());
    }

    auto type_map = match_arguments(argument_types, seed);
    validate_graph_constraints(arguments);
    auto wiring_arguments = WiringArguments{*this, type_map, descriptors};
    auto signature = complete_resolution(type_map, &wiring_arguments, completion);
    return {std::move(signature), std::move(type_map)};
}

std::vector<WiringSignatureMatch>
Signature::match_wiring_arguments(std::span<const WiringArgument> arguments, const TypeMap *seed) const {
    validate_wiring_arguments(arguments);
    if (arguments.size() != parameters_.size()) {
        throw TypeResolutionError{TypeResolutionErrorCode::argument_count, name_,
                                  "signature received the wrong number of arguments"};
    }
    auto forms = std::vector<std::vector<WiringArgumentFormMatch>>(arguments.size());
    for (auto index = std::size_t{}; index < arguments.size(); ++index) {
        const auto &argument = arguments[index];
        auto &argument_forms = forms[index];
        const auto has_point = argument.is_time_series();
        const auto point = has_point ? argument.time_series() : WiringPoint{};

        if (!has_point || point.has_default_materialisation()) {
            argument_forms.push_back({index, &argument.type(), nullptr, 0.0});
        }

        if (!has_point) {
            continue;
        }

        for (const auto &option : point.materialisation_options()) {
            argument_forms.push_back({index, option.target_type, option.target_type, option.cost});
        }

        if (argument_forms.empty()) {
            return {};
        }
    }

    auto matches = std::vector<WiringSignatureMatch>{};
    auto offered_types = std::vector<const Type *>(arguments.size());
    auto selected_forms = std::vector<WiringArgumentFormMatch>(arguments.size());
    const auto materialisation_cost = [&] {
        auto bindings = std::vector<std::pair<const details::WiringRecord *, const TimeSeriesType *>>{};
        auto total = 0.0;
        for (const auto &form : selected_forms) {
            if (form.materialisation_target == nullptr) {
                continue;
            }

            const auto point = arguments[form.argument_index].time_series();
            const auto binding = std::pair{point.record()->source_identity(), form.materialisation_target};
            if (std::ranges::find(bindings, binding) != bindings.end()) {
                continue;
            }

            bindings.push_back(binding);
            total += form.materialisation_cost;
        }
        return total;
    };
    const auto enumerate = [&](auto &&self, std::size_t index) -> void {
        if (index == arguments.size()) {
            try {
                auto candidate_mappings = match_arguments(offered_types, seed);
                for (const auto &form : selected_forms) {
                    const auto &argument = arguments[form.argument_index];
                    if (!argument.annotations().valid_items) {
                        continue;
                    }
                    const auto &resolved_type = form.offered_type->resolve(candidate_mappings);
                    const auto *time_series = type_cast<TimeSeriesType>(&resolved_type);
                    if (time_series == nullptr ||
                        type_cast<TimeSeriesDictionaryType>(&time_series->target_type()) == nullptr) {
                        const auto &parameter = parameters_[form.argument_index];
                        throw TypeResolutionError{TypeResolutionErrorCode::mismatch, parameter.name,
                                                  "a valid_items-qualified argument requires a TSD form",
                                                  parameter.type, form.offered_type};
                    }
                }
                matches.push_back({std::move(candidate_mappings), selected_forms, materialisation_cost()});
            } catch (const TypeResolutionError &error) {
                if (error.code() != TypeResolutionErrorCode::mismatch &&
                    error.code() != TypeResolutionErrorCode::ambiguous_constraint) {
                    throw;
                }
            }
            return;
        }

        for (const auto &form : forms[index]) {
            offered_types[index] = form.offered_type;
            selected_forms[index] = form;
            self(self, index + 1);
        }
    };
    enumerate(enumerate, 0);

    if (!matches.empty()) {
        validate_graph_constraints(arguments);
    }

    return matches;
}

void Signature::validate_wiring_arguments(std::span<const WiringArgument> arguments) const {
    if (arguments.size() != parameters_.size()) {
        throw TypeResolutionError{TypeResolutionErrorCode::argument_count, name_,
                                  "signature received the wrong number of wiring arguments"};
    }

    for (auto index = std::size_t{}; index < arguments.size(); ++index) {
        const auto &argument = arguments[index];
        const auto &parameter = parameters_[index];
        if (argument.requires_optional() && parameter.validity != optional) {
            throw TypeResolutionError{TypeResolutionErrorCode::mismatch, parameter.name,
                                      "an opt-qualified argument requires an optional input parameter",
                                      parameter.type, &argument.type()};
        }
        if (argument.annotations().valid_items && !parameter.valid_items) {
            throw TypeResolutionError{TypeResolutionErrorCode::mismatch, parameter.name,
                                      "a valid_items-qualified argument requires a valid_items input parameter",
                                      parameter.type, &argument.type()};
        }
        if (argument.is_scalar() && !argument.present() && !parameter.accepts_absent_scalar) {
            throw TypeResolutionError{TypeResolutionErrorCode::mismatch, parameter.name,
                                      "a required scalar parameter has no value", parameter.type, &argument.type()};
        }
    }
}

ResolvedWiringSignatureMatch Signature::complete_wiring_match(
    WiringSignatureMatch match, const WiringArguments &argument_context,
    const std::function<void(const TypeMap &)> &completion,
    std::vector<const Variable *> *observed_type_variables, bool allow_inferred_output) const {
    auto arguments = argument_context.with_type_map(match.type_map);
    auto infer_output = false;
    auto signature = complete_resolution_impl(match.type_map, &arguments, completion, observed_type_variables,
                                              allow_inferred_output ? &infer_output : nullptr);
    auto resolution = SignatureResolution{std::move(signature), std::move(match.type_map), infer_output};
    return {std::move(resolution), std::move(match.argument_forms), match.materialisation_cost};
}

ResolvedSignature Signature::complete_resolution(
    TypeMap &type_map, const WiringArguments *arguments,
    const std::function<void(const TypeMap &)> &completion,
    std::vector<const Variable *> *observed_type_variables) const {
    return complete_resolution_impl(type_map, arguments, completion, observed_type_variables, nullptr);
}

bool Signature::has_inference_callbacks() const noexcept {
    return std::ranges::any_of(resolvers_, &VariableResolver::inference);
}

TypeMap Signature::apply_inference_callbacks(TypeMap &type_map, const WiringArguments &arguments,
                                             const TypeMap *explicit_type_map,
                                             std::vector<const Variable *> *observed_type_variables) const {
    auto *previous_reads = type_map.observed_reads_;
    if (observed_type_variables != nullptr) {
        type_map.observed_reads_ = observed_type_variables;
    }
    auto restore_reads = util::scope_exit{[&]() noexcept { type_map.observed_reads_ = previous_reads; }};

    auto overrides = TypeMap{};
    for (const auto &inference : resolvers_) {
        if (!inference.inference) {
            continue;
        }

        auto current_arguments = arguments.with_type_map(type_map);
        auto mapping = inference.resolve(type_map, &current_arguments);
        if (!valid_resolver_mapping(*inference.variable, mapping)) {
            throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, inference.variable->name(),
                                      "inference callback returned an incompatible value"};
        }

        if (explicit_type_map != nullptr) {
            if (const auto *explicit_mapping = explicit_type_map->find(*inference.variable)) {
                if (*explicit_mapping != mapping) {
                    throw TypeResolutionError{TypeResolutionErrorCode::mismatch, inference.variable->name(),
                                              "inference callback conflicts with an explicit type mapping"};
                }
                continue;
            }
        }

        type_map.set(*inference.variable, mapping);
        overrides.set(*inference.variable, std::move(mapping));
    }
    return overrides;
}

ResolvedSignature Signature::complete_inferred_output(TypeMap &type_map, const TimeSeriesType &actual_output,
                                                      const WiringArguments *arguments) const {
    if (output_ == nullptr) {
        throw TypeResolutionError{TypeResolutionErrorCode::mismatch, name_,
                                  "an outputless signature cannot infer an output"};
    }

    if (const auto conflict = schema_role_conflict(parameters_, output_, &actual_output)) {
        throw TypeResolutionError{TypeResolutionErrorCode::mismatch, name_,
                                  schema_role_conflict_message(name_, *conflict), output_, &actual_output};
    }

    auto resolver_context = ResolverContext{resolvers_, arguments, std::vector<ResolverState>(resolvers_.size())};
    type_map.missing_mapping_handler(&resolver_context, &resolve_missing_mapping);
    auto clear_handler = util::scope_exit{[&]() noexcept { type_map.missing_mapping_handler(nullptr, nullptr); }};

    if (!output_->match(actual_output, type_map)) {
        throw TypeResolutionError{TypeResolutionErrorCode::mismatch, name_,
                                  "the graph result does not satisfy its output declaration", output_,
                                  &actual_output};
    }

    return complete_resolution_impl(type_map, arguments, {}, nullptr, nullptr);
}

ResolvedSignature Signature::complete_resolution_impl(
    TypeMap &type_map, const WiringArguments *arguments,
    const std::function<void(const TypeMap &)> &completion,
    std::vector<const Variable *> *observed_type_variables, bool *infer_output) const {
    auto resolver_context = ResolverContext{resolvers_, arguments, std::vector<ResolverState>(resolvers_.size())};
    type_map.missing_mapping_handler(&resolver_context, &resolve_missing_mapping);
    auto clear_handler = util::scope_exit{[&]() noexcept { type_map.missing_mapping_handler(nullptr, nullptr); }};

    auto *previous_reads = type_map.observed_reads_;
    if (observed_type_variables != nullptr) {
        type_map.observed_reads_ = observed_type_variables;
    }
    auto restore_reads = util::scope_exit{[&]() noexcept { type_map.observed_reads_ = previous_reads; }};

    std::vector<ResolvedParameter> parameters;
    parameters.reserve(parameters_.size());

    for (const Parameter &parameter : parameters_) {
        const Type &type = parameter.type->resolve(type_map);

        if (!type.is_resolved()) {
            throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, parameter.name,
                                      "parameter did not resolve to a concrete type"};
        }
        if (!type.is_scalar() && !type.is_time_series() && !type.is_graph()) {
            throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, parameter.name,
                                      "parameter resolved outside its supported categories"};
        }

        parameters.push_back({parameter.name, &type, parameter.activity, parameter.validity,
                              parameter.accepts_absent_scalar, parameter.variadic_mode, parameter.context,
                              parameter.dynamic_activity, parameter.valid_items});
    }

    const TimeSeriesType *output = nullptr;
    if (output_ != nullptr) {
        try {
            const Type &resolved_output = output_->resolve(type_map);
            if (!resolved_output.is_time_series()) {
                throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, name_,
                                          "output did not resolve to a time series type"};
            }
            if (!resolved_output.is_resolved()) {
                if (infer_output == nullptr) {
                    throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, name_,
                                              "output did not resolve to a concrete type"};
                }
                *infer_output = true;
            } else {
                output = static_cast<const TimeSeriesType *>(&resolved_output);
            }
        } catch (const details::ResolverTypeResolutionError &) {
            throw;
        } catch (const TypeResolutionError &error) {
            if (infer_output == nullptr || error.code() != TypeResolutionErrorCode::unmapped_variable) {
                throw;
            }
            *infer_output = true;
        }
    }

    auto signature = ResolvedSignature{name_, std::move(parameters), output};
    if (completion) {
        completion(type_map);
    }

    return signature;
}

} // namespace hg
