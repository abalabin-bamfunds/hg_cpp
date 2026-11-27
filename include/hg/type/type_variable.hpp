#pragma once

#include <hg/type/details/declaration_variables.hpp>
#include <hg/type/schema.hpp>
#include <hg/type/scalar_type.hpp>
#include <hg/type/time_series_type.hpp>
#include <hg/type/time_series_reference_type.hpp>
#include <hg/type/type_map.hpp>
#include <hg/type/type_resolution_error.hpp>
#include <hg/type/type_registry.hpp>
#include <hg/util/compile_time_string.hpp>
#include <hg/util/static_storage.hpp>

#include <algorithm>
#include <concepts>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

namespace hg {

template <typename Category> class TypeVariableType;

namespace details {

// Provides the Category behavior that a type variable derives from its alternatives and constraints.
template <typename Category, typename Derived> class TypeVariableCategory : public Category {};

template <typename Category> class SchemaRoleIdentity {
  public:
    const Variable &get(const Variable &variable) const noexcept { return variable; }
};

template <> class SchemaRoleIdentity<SchemaType> {
  public:
    SchemaRoleIdentity() = default;
    explicit SchemaRoleIdentity(const Variable *identity) : identity_(identity) {}

    const Variable &get(const Variable &variable) const noexcept {
        return identity_ == nullptr ? variable : *identity_;
    }

  private:
    const Variable *identity_{};
};

template <> class TypeVariableCategory<TimeSeriesType, TypeVariableType<TimeSeriesType>> : public TimeSeriesType {
  public:
    [[nodiscard]] const TimeSeriesType &with_guarantee(GuaranteeParameter guarantee) const override;
};

// A scalar type variable supports an operation when a constraint requires it or every alternative supports it.
template <typename Derived> class TypeVariableCategory<ScalarType, Derived> : public ScalarType {
  public:
    bool supports_equality() const noexcept override {
        const auto &variable = static_cast<const Derived &>(*this);
        return std::ranges::contains(variable.constraints(), &supports_scalar_equality) ||
               (!variable.alternatives().empty() && std::ranges::all_of(variable.alternatives(), [](const auto *type) {
                    return type->supports_equality();
                }));
    }

    bool supports_hash() const noexcept override {
        const auto &variable = static_cast<const Derived &>(*this);
        return std::ranges::contains(variable.constraints(), &supports_scalar_hash) ||
               (!variable.alternatives().empty() &&
                std::ranges::all_of(variable.alternatives(), [](const auto *type) { return type->supports_hash(); }));
    }
};

} // namespace details

// Engine and extension descriptor. Graph authors use ScalarVariable, TimeSeriesVariable, or TypeVariable declarations.
template <typename Category>
class TypeVariableType final : public details::TypeVariableCategory<Category, TypeVariableType<Category>>,
                               public Variable {
    static_assert(std::derived_from<Category, Type>);

  public:
    using Constraint = bool (*)(const Category &) noexcept;
    using Category::match;

    explicit TypeVariableType(util::symbol name, std::vector<const Category *> alternatives = {},
                              std::vector<Constraint> constraints = {})
        : Variable(name), alternatives_(std::move(alternatives)), constraints_(std::move(constraints)) {}

    // Share declaration identity for signature checks. TypeMap binds each descriptor independently.
    TypeVariableType(util::symbol name, std::vector<const Category *> alternatives,
                     std::vector<Constraint> constraints,
                     const TypeVariableType<SchemaType> &schema_role_identity)
        requires std::same_as<Category, SchemaType>
        : Variable(name), schema_role_identity_{&schema_role_identity.schema_role_identity()},
          alternatives_(std::move(alternatives)), constraints_(std::move(constraints)) {}

    TypeVariableType(util::symbol name, std::vector<const Category *> alternatives,
                     std::vector<Constraint> constraints,
                     const TypeVariableType<ScalarType> &schema_role_identity)
        requires std::same_as<Category, SchemaType>
        : Variable(name), schema_role_identity_{&schema_role_identity},
          alternatives_(std::move(alternatives)), constraints_(std::move(constraints)) {}

    bool is_resolved() const noexcept override { return false; }
    void append_name(std::string &result) const override { result += name().text(); }

    void map_to_self(TypeMap &type_map) const override { type_map.set(*this, static_cast<const Type *>(this)); }
    void for_each_child_type(void *context, Type::ChildVisitor visitor) const override {
        for (const auto *alternative : alternatives_) {
            visitor(context, *alternative);
        }
    }
    const Variable &schema_role_identity() const noexcept requires std::same_as<Category, SchemaType> {
        return schema_role_identity_.get(*this);
    }

    // Alternatives may constrain the reference itself; constraints and mappings observe its limited target.
    [[nodiscard]] bool match(const Type &supplied, TypeMap &type_map,
                             std::optional<TimeSeriesGuarantee> reference_limit) const override {
        const auto *supplied_variable = dynamic_cast<const TypeVariableType<Category> *>(&supplied);
        if (supplied_variable != nullptr && !supplied_variable->alternatives_.empty()) {
            const auto *existing_mapping = type_map.find(*this);
            if (existing_mapping != nullptr) {
                const auto *mapped_type = std::get_if<const Type *>(existing_mapping);
                if (mapped_type == nullptr) {
                    throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, name(),
                                              "type variable has a non-type mapping"};
                }
                if (*mapped_type != supplied_variable) {
                    return false;
                }
            }

            for (const auto *alternative : supplied_variable->alternatives_) {
                auto trial_type_map = type_map.matching_reference_target() ? type_map.reference_target_overlay()
                                                                           : type_map.overlay();
                if (match_candidate(*alternative, trial_type_map, reference_limit) == nullptr) {
                    return false;
                }
            }

            if (existing_mapping == nullptr && supplied_variable != this) {
                type_map.set(*this, supplied_variable);
            }
            return true;
        }

        auto trial_type_map = type_map.matching_reference_target() ? type_map.reference_target_overlay()
                                                                   : type_map.overlay();
        const auto *candidate = match_candidate(supplied, trial_type_map, reference_limit);
        if (candidate == nullptr) {
            return false;
        }

        const auto *existing_mapping = type_map.find(*this);
        if (existing_mapping != nullptr) {
            const auto *mapped_type = std::get_if<const Type *>(existing_mapping);
            if (mapped_type == nullptr) {
                throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, name(),
                                          "type variable has a non-type mapping"};
            }
            if (*mapped_type != candidate) {
                if ((*mapped_type)->is_resolved()) {
                    return false;
                }
                if (dynamic_cast<const Variable *>(*mapped_type) != nullptr) {
                    return false;
                }

                trial_type_map.set(*this, candidate);
                if (!(*mapped_type)->match(*candidate, trial_type_map, reference_limit)) {
                    return false;
                }

                trial_type_map.set(*this, *mapped_type);
                type_map.apply(std::move(trial_type_map));
                return true;
            }
        }

        type_map.apply(std::move(trial_type_map));
        if (existing_mapping == nullptr) {
            type_map.set(*this, candidate);
        }
        return true;
    }

  private:
    [[nodiscard]] const Type *match_candidate(const Type &supplied, TypeMap &type_map,
                                              std::optional<TimeSeriesGuarantee> reference_limit) const {
        auto effective_limit = reference_limit;
        auto observed_type = &supplied;

        if (const auto *reference = type_cast<TimeSeriesReferenceType>(&supplied)) {
            if (!reference->is_resolved() || !reference->target_type().is_resolved()) {
                return nullptr;
            }

            const auto argument_limit = reference->reference_limit();
            effective_limit = effective_limit ? weakest(*effective_limit, argument_limit) : argument_limit;
            observed_type = &reference->target_type();
        }

        if (effective_limit) {
            const auto *time_series = type_cast<TimeSeriesType>(observed_type);
            if (time_series != nullptr && time_series->is_resolved()) {
                observed_type = &time_series->with_guarantee_limit(*effective_limit);
            }
        }

        if constexpr (std::same_as<Category, TimeSeriesType>) {
            const auto *time_series = type_cast<TimeSeriesType>(observed_type);
            if (!type_map.matching_reference_target() && time_series != nullptr && time_series->is_resolved() &&
                time_series->contains_reference()) {
                observed_type = &time_series->reference_free_type();
            }
        }

        const Category *candidate;
        if constexpr (!std::same_as<Category, Type>) {
            candidate = dynamic_cast<const Category *>(observed_type);
            if (candidate == nullptr) {
                return nullptr;
            }
        } else {
            candidate = observed_type;
        }

        if (!std::ranges::all_of(constraints_, [candidate](auto constraint) { return constraint(*candidate); })) {
            return nullptr;
        }

        if (alternatives_.empty()) {
            return observed_type;
        }

        auto alternative_matched = false;
        auto selected_type_map = TypeMap{};

        for (const auto *alternative : alternatives_) {
            auto trial_type_map = type_map.matching_reference_target() ? type_map.reference_target_overlay()
                                                                       : type_map.overlay();

            if (!alternative->match(supplied, trial_type_map, reference_limit)) {
                continue;
            }

            alternative_matched = true;
            if (!selected_type_map.apply_compatible(std::move(trial_type_map))) {
                throw TypeResolutionError{TypeResolutionErrorCode::ambiguous_constraint, name(),
                                          "matching alternatives produce conflicting type mappings"};
            }
        }

        if (!alternative_matched) {
            return nullptr;
        }

        type_map.apply(std::move(selected_type_map));
        return observed_type;
    }

  public:
    [[nodiscard]] const Type &resolve(const TypeMap &type_map) const override {
        const auto *mapping = type_map.find(*this);
        if (mapping == nullptr) {
            throw TypeResolutionError{TypeResolutionErrorCode::unmapped_variable, name(),
                                      "type variable has no type map entry"};
        }

        const auto *type = std::get_if<const Type *>(mapping);
        if (type == nullptr) {
            throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, name(),
                                      "type variable has a non-type mapping"};
        }

        if (*type == this || (*type)->is_resolved()) {
            return **type;
        }

        auto resolution_type_map = type_map.with_identity_defaults();
        resolution_type_map.set(*this, static_cast<const Type *>(this));
        return (*type)->resolve(resolution_type_map);
    }

    std::span<const Category *const> alternatives() const noexcept { return alternatives_; }
    std::span<const Constraint> constraints() const noexcept { return constraints_; }

  private:
    [[no_unique_address]] details::SchemaRoleIdentity<Category> schema_role_identity_;
    std::vector<const Category *> alternatives_;
    std::vector<Constraint> constraints_;
};

template <util::compile_time_string Name, typename... Alternatives> struct TypeVariable {
    static_assert(sizeof...(Alternatives) > 0, "a type variable requires at least one alternative");

    static const TypeVariableType<Type> &type() {
        static const auto &variable = TypeRegistry::instance().get_or_create_static<
            TypeVariable<Name, Alternatives...>, TypeVariableType<Type>>([&]() -> const auto & {
                static const auto variable = util::static_storage<TypeVariableType<Type>>{
                    util::symbol{Name.view()}, std::vector<const Type *>{&alternative_type<Alternatives>()...}};
                return variable.get();
            });

        return variable;
    }

    static constexpr auto name = Name;

  private:
    template <typename Alternative> static const Type &alternative_type() {
        if constexpr (requires { Alternative::type(); }) {
            return Alternative::type();
        } else {
            return cpp_scalar_type<Alternative>();
        }
    }
};

template <util::compile_time_string Name, typename... Alternatives>
using Union = TypeVariable<Name, Alternatives...>;

namespace details {

template <typename T> struct is_type_variable_declaration : std::false_type {};

template <util::compile_time_string Name, typename... Alternatives>
struct is_type_variable_declaration<TypeVariable<Name, Alternatives...>> : std::true_type {};

template <typename T>
concept type_variable_declaration = is_type_variable_declaration<std::remove_cv_t<T>>::value;

template <util::compile_time_string Name, typename... Alternatives>
struct declaration_variable_traits<TypeVariable<Name, Alternatives...>> {
    using Declaration = TypeVariable<Name, Alternatives...>;

    template <typename Visitor> static void for_each(Visitor &&visitor) {
        visitor.template operator()<Declaration>(static_cast<const Variable &>(Declaration::type()));
        (for_each_declaration_variable<Alternatives>(visitor), ...);
    }
};

} // namespace details

} // namespace hg
