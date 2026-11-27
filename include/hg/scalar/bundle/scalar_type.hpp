#pragma once

#include <hg/optionality.hpp>
#include <hg/scalar/declaration.hpp>
#include <hg/scalar/bundle/type.hpp>
#include <hg/scalar/tuple/scalar_type.hpp>
#include <hg/schema/reflection.hpp>
#include <hg/schema/name.hpp>
#include <hg/schema/template_identity.hpp>
#include <hg/time_series/schema_variable.hpp>
#include <hg/type/details/declaration_variables.hpp>
#include <hg/type/schema.hpp>
#include <hg/type/schema_variable_instance.hpp>
#include <hg/type/scalar_type.hpp>
#include <hg/type/type_registry.hpp>
#include <hg/util/symbol.hpp>
#include <hg/util/static_storage.hpp>

#include <array>
#include <algorithm>
#include <concepts>
#include <cstddef>
#include <span>
#include <string_view>
#include <type_traits>
#include <typeinfo>
#include <utility>
#include <vector>

namespace hg {

template <typename T> class List;
template <typename T> class Set;
template <typename K, typename V> class Dict;

class HierarchicalScalarType;
class ResolvedHierarchicalScalarType;
class TypeMap;

namespace details {
const ResolvedHierarchicalScalarType &canonical_hierarchical_scalar_type(
    const std::type_info &identity, const std::type_info &declaration_identity, std::string_view name,
    void (*initialize)(ResolvedHierarchicalScalarType &));
const ResolvedHierarchicalScalarType &canonical_hierarchical_scalar_type(const Schema &schema);
const ResolvedHierarchicalScalarType &canonical_hierarchical_scalar_type(const Schema &schema,
                                                                          bool generic_resolution);
template <template <template <typename, auto...> typename> typename Schema>
const ResolvedHierarchicalScalarType &hierarchical_scalar_type();
template <template <template <typename, auto...> typename> typename Schema>
void initialize_hierarchical_scalar_type(ResolvedHierarchicalScalarType &type);

} // namespace details

class HierarchicalScalarType : public ScalarType, public SchemaTypeOwner {
  public:
    using generic_scalar_view = Scalar<HIERARCHICAL>;

    VISITOR_SUPPORT()

    RuntimeTypeFactory default_runtime_type_factory() const noexcept override;
    void append_name(std::string &result) const override;
    void append_qualified_name(std::string &result) const override;
    const SchemaType &schema_type() const noexcept override = 0;
    SchemaTypeRole schema_type_role() const noexcept final { return SchemaTypeRole::scalar; }
    void for_each_child_type(void *context, ChildVisitor visitor) const override {
        visitor(context, schema_type());
    }

  protected:
    bool do_match(const Type &supplied, TypeMap &type_map) const override = 0;
};

class ResolvedHierarchicalScalarType final : public HierarchicalScalarType {
  public:
    util::symbol name() const noexcept { return schema_->name(); }
    const Schema &schema() const noexcept { return *schema_; }
    const SchemaType &schema_type() const noexcept override { return *schema_; }
    const ResolvedHierarchicalScalarType *base() const noexcept { return base_; }
    // Rebinds the scalar base after schema registration finalizes recursive schema shells.
    void finalize_base();
    std::span<const SchemaField> direct_fields() const noexcept { return schema_->direct_fields(); }
    std::span<const SchemaField> fields() const noexcept { return schema_->fields(); }
    std::size_t field_count() const noexcept { return schema_->field_count(); }
    const SchemaField &field(std::size_t index) const { return schema_->field(index); }
    const SchemaField *find(util::symbol name) const noexcept { return schema_->find(name); }
    bool derives_from(const ResolvedHierarchicalScalarType &type) const noexcept;

    bool is_resolved() const noexcept override { return true; }
    const Type &resolve(const TypeMap &) const override { return *this; }
    bool supports_value_covariance() const noexcept override { return true; }
    bool supports_equality() const noexcept override { return supports_equality_; }
    bool supports_hash() const noexcept override { return supports_hash_; }
    // Recomputes recursive capabilities during semantic type completion.
    bool finalize_capabilities() noexcept;

  protected:
    bool do_match(const Type &supplied, TypeMap &type_map) const override;

  private:
    ResolvedHierarchicalScalarType() noexcept = default;
    void set_base(const ResolvedHierarchicalScalarType *base) noexcept { base_ = base; }
    void initialize(const Schema &schema);

    friend const ResolvedHierarchicalScalarType &details::canonical_hierarchical_scalar_type(
        const std::type_info &, const std::type_info &, std::string_view,
        void (*)(ResolvedHierarchicalScalarType &));
    template <template <template <typename, auto...> typename> typename Schema>
    friend const ResolvedHierarchicalScalarType &details::hierarchical_scalar_type();
    template <template <template <typename, auto...> typename> typename Schema>
    friend void details::initialize_hierarchical_scalar_type(ResolvedHierarchicalScalarType &);
    friend const ResolvedHierarchicalScalarType &details::canonical_hierarchical_scalar_type(const Schema &);

    const Schema *schema_{};
    const ResolvedHierarchicalScalarType *base_{};
    bool supports_equality_{true};
    bool supports_hash_{true};
};

class GenericHierarchicalScalarType final : public HierarchicalScalarType {
  public:
    explicit GenericHierarchicalScalarType(const SchemaType &schema);

    const SchemaType &schema_type() const noexcept override { return *schema_; }
    bool is_resolved() const noexcept override { return false; }
    [[nodiscard]] const Type &resolve(const TypeMap &type_map) const override;
    bool supports_equality() const noexcept override { return false; }
    bool supports_hash() const noexcept override { return false; }

  protected:
    bool do_match(const Type &supplied, TypeMap &type_map) const override;

  private:
    const SchemaType *schema_;
};

// Extension-facing canonical lookup for a resolved, runtime schema.
[[nodiscard]] const ResolvedHierarchicalScalarType &hierarchical_scalar_type(const Schema &schema);
[[nodiscard]] const HierarchicalScalarType &hierarchical_scalar_type(const SchemaType &schema);

namespace details {

inline bool is_hierarchical_scalar(const ScalarType &type) noexcept {
    return type_cast<HierarchicalScalarType>(&type) != nullptr;
}

template <typename Scalar, auto... Properties> struct hierarchical_scalar_schema_field {
    using scalar_type = Scalar;

    template <template <typename, auto...> typename Field>
    using rebind = Field<Scalar, Properties...>;

    static constexpr bool valid_properties =
        (std::same_as<std::remove_cv_t<decltype(Properties)>, Optionality> && ...);
    static constexpr bool valid = valid_properties && sizeof...(Properties) <= 1;

    static constexpr bool optional = [] {
        if constexpr (valid_properties) {
            return ((Properties == Optionality::optional) || ...);
        } else {
            return false;
        }
    }();
};

template <>
inline constexpr bool is_schema_reflection_field<hierarchical_scalar_schema_field> = true;

template <template <template <typename, auto...> typename> typename Schema>
using hierarchical_scalar_schema_reflection = schema_reflection<Schema, hierarchical_scalar_schema_field>;

template <typename... Declarations> struct hierarchical_scalar_schema_stack {};

template <typename T, typename Stack> struct hierarchical_scalar_field_supported
    : std::bool_constant<scalar_type_mapped<T>> {};

template <typename T, typename... Seen>
struct hierarchical_scalar_field_supported<List<T>, hierarchical_scalar_schema_stack<Seen...>>
    : hierarchical_scalar_field_supported<T, hierarchical_scalar_schema_stack<Seen...>> {};

template <typename T, typename... Seen>
struct hierarchical_scalar_field_supported<Set<T>, hierarchical_scalar_schema_stack<Seen...>>
    : hierarchical_scalar_field_supported<T, hierarchical_scalar_schema_stack<Seen...>> {};

template <typename K, typename V, typename... Seen>
struct hierarchical_scalar_field_supported<Dict<K, V>, hierarchical_scalar_schema_stack<Seen...>>
    : std::bool_constant<
          hierarchical_scalar_field_supported<K, hierarchical_scalar_schema_stack<Seen...>>::value &&
          hierarchical_scalar_field_supported<V, hierarchical_scalar_schema_stack<Seen...>>::value> {};

template <typename... Items, typename... Seen>
struct hierarchical_scalar_field_supported<Tuple<Items...>, hierarchical_scalar_schema_stack<Seen...>> {
    static constexpr bool value =
        (hierarchical_scalar_field_supported<Items, hierarchical_scalar_schema_stack<Seen...>>::value && ...);
};

template <template <template <typename, auto...> typename> typename Schema, typename Stack>
struct hierarchical_scalar_schema_supported_impl;

template <template <template <typename, auto...> typename> typename Schema, typename Stack>
struct hierarchical_scalar_schema_generic_impl;

template <typename T, typename Stack> struct hierarchical_scalar_field_generic {
    static constexpr bool value = [] {
        if constexpr (scalar_type_mapped<T>) {
            return scalar_declaration_traits<T>::generic;
        }
        return false;
    }();
};

template <typename T, typename... Seen>
struct hierarchical_scalar_field_generic<List<T>, hierarchical_scalar_schema_stack<Seen...>>
    : hierarchical_scalar_field_generic<T, hierarchical_scalar_schema_stack<Seen...>> {};

template <typename T, typename... Seen>
struct hierarchical_scalar_field_generic<Set<T>, hierarchical_scalar_schema_stack<Seen...>>
    : hierarchical_scalar_field_generic<T, hierarchical_scalar_schema_stack<Seen...>> {};

template <typename K, typename V, typename... Seen>
struct hierarchical_scalar_field_generic<Dict<K, V>, hierarchical_scalar_schema_stack<Seen...>>
    : std::bool_constant<
          hierarchical_scalar_field_generic<K, hierarchical_scalar_schema_stack<Seen...>>::value ||
          hierarchical_scalar_field_generic<V, hierarchical_scalar_schema_stack<Seen...>>::value> {};

template <typename... Items, typename... Seen>
struct hierarchical_scalar_field_generic<Tuple<Items...>, hierarchical_scalar_schema_stack<Seen...>>
    : std::bool_constant<
          (hierarchical_scalar_field_generic<Items, hierarchical_scalar_schema_stack<Seen...>>::value || ...)> {};

template <template <template <typename, auto...> typename> typename Schema, typename... Seen>
struct hierarchical_scalar_field_supported<Bundle<Schema>, hierarchical_scalar_schema_stack<Seen...>> {
    using Declaration = Bundle<Schema>;

    static constexpr bool value = [] {
        if constexpr ((std::same_as<Declaration, Seen> || ...)) {
            return true;
        } else if constexpr (schema_variable_template<Schema>) {
            return true;
        } else {
            return hierarchical_scalar_schema_supported_impl<
                Schema, hierarchical_scalar_schema_stack<Seen..., Declaration>>::value;
        }
    }();
};

template <template <template <typename, auto...> typename> typename Schema, typename... Seen>
struct hierarchical_scalar_field_generic<Bundle<Schema>, hierarchical_scalar_schema_stack<Seen...>> {
    using Declaration = Bundle<Schema>;

    static constexpr bool value = [] {
        if constexpr ((std::same_as<Declaration, Seen> || ...)) {
            return false;
        } else if constexpr (schema_variable_template<Schema>) {
            return true;
        } else {
            return hierarchical_scalar_schema_generic_impl<
                Schema, hierarchical_scalar_schema_stack<Seen..., Declaration>>::value;
        }
    }();
};

template <template <template <typename, auto...> typename> typename Schema, typename... Seen>
struct hierarchical_scalar_schema_supported_impl<Schema, hierarchical_scalar_schema_stack<Seen...>> {
  private:
    using Reflection = hierarchical_scalar_schema_reflection<Schema>;
    using Stack = hierarchical_scalar_schema_stack<Seen...>;

    template <std::size_t... Index> static consteval bool direct_fields(std::index_sequence<Index...>) {
        return ((Reflection::template direct_field<Index>::valid &&
                 hierarchical_scalar_field_supported<
                     typename Reflection::template direct_field<Index>::scalar_type, Stack>::value) &&
                ...);
    }

    template <typename SchemaReflection = Reflection> static consteval bool calculate() {
        auto supported = direct_fields(std::make_index_sequence<Reflection::direct_field_count>{});
        if constexpr (SchemaReflection::has_base) {
            using Base = typename SchemaReflection::base_schema;
            supported = supported &&
                        hierarchical_scalar_schema_supported_impl<Base::template apply, Stack>::value;
        }
        return supported;
    }

  public:
    static constexpr bool value = calculate();
};

template <template <template <typename, auto...> typename> typename Schema, typename... Seen>
struct hierarchical_scalar_schema_generic_impl<Schema, hierarchical_scalar_schema_stack<Seen...>> {
  private:
    using Reflection = hierarchical_scalar_schema_reflection<Schema>;
    using Stack = hierarchical_scalar_schema_stack<Seen...>;

    template <std::size_t... Index> static consteval bool direct_fields(std::index_sequence<Index...>) {
        return (hierarchical_scalar_field_generic<
                    typename Reflection::template direct_field<Index>::scalar_type, Stack>::value || ...);
    }

    template <typename SchemaReflection = Reflection> static consteval bool calculate() {
        auto generic = schema_template_identity_traits<Schema<schema_identity_field>>::generic ||
                       direct_fields(std::make_index_sequence<Reflection::direct_field_count>{});
        if constexpr (SchemaReflection::has_base) {
            using Base = typename SchemaReflection::base_schema;
            generic = generic || hierarchical_scalar_schema_generic_impl<Base::template apply, Stack>::value;
        }
        return generic;
    }

  public:
    static constexpr bool value = calculate();
};

template <template <template <typename, auto...> typename> typename Schema>
inline constexpr bool hierarchical_scalar_schema_supported =
    hierarchical_scalar_schema_supported_impl<Schema, hierarchical_scalar_schema_stack<Bundle<Schema>>>::value;

template <template <template <typename, auto...> typename> typename Schema>
inline constexpr bool hierarchical_scalar_schema_generic = [] {
    if constexpr (schema_variable_template<Schema>) {
        return true;
    } else {
        return hierarchical_scalar_schema_generic_impl<Schema,
                                                       hierarchical_scalar_schema_stack<Bundle<Schema>>>::value;
    }
}();

template <typename Declaration, typename Stack> struct hierarchical_scalar_declaration_variables {
    template <typename Visitor> static void for_each(Visitor &visitor) {
        for_each_declaration_variable<Declaration>(visitor);
    }
};

template <typename T, typename Stack>
struct hierarchical_scalar_declaration_variables<List<T>, Stack> {
    template <typename Visitor> static void for_each(Visitor &visitor) {
        hierarchical_scalar_declaration_variables<T, Stack>::for_each(visitor);
    }
};

template <typename T, typename Stack>
struct hierarchical_scalar_declaration_variables<Set<T>, Stack> {
    template <typename Visitor> static void for_each(Visitor &visitor) {
        hierarchical_scalar_declaration_variables<T, Stack>::for_each(visitor);
    }
};

template <typename K, typename V, typename Stack>
struct hierarchical_scalar_declaration_variables<Dict<K, V>, Stack> {
    template <typename Visitor> static void for_each(Visitor &visitor) {
        hierarchical_scalar_declaration_variables<K, Stack>::for_each(visitor);
        hierarchical_scalar_declaration_variables<V, Stack>::for_each(visitor);
    }
};

template <typename... Items, typename Stack>
struct hierarchical_scalar_declaration_variables<Tuple<Items...>, Stack> {
    template <typename Visitor> static void for_each(Visitor &visitor) {
        (hierarchical_scalar_declaration_variables<Items, Stack>::for_each(visitor), ...);
    }
};

template <template <template <typename, auto...> typename> typename Schema, typename... Seen>
struct hierarchical_scalar_declaration_variables<Bundle<Schema>, hierarchical_scalar_schema_stack<Seen...>> {
    using Declaration = Bundle<Schema>;
    using Stack = hierarchical_scalar_schema_stack<Seen..., Declaration>;

    template <typename Visitor> static void for_each(Visitor &visitor) {
        if constexpr (!(std::same_as<Declaration, Seen> || ...)) {
            if constexpr (schema_variable_template<Schema>) {
                using SchemaDeclaration = schema_type<Schema>;
                visitor.template operator()<SchemaDeclaration>(schema_variable_instance<Schema>());
            } else {
                using Reflection = hierarchical_scalar_schema_reflection<Schema>;
                if constexpr (Reflection::has_base) {
                    using Base = typename Reflection::base_schema;
                    hierarchical_scalar_declaration_variables<Bundle<Base::template apply>, Stack>::for_each(visitor);
                }
                [&]<std::size_t... Index>(std::index_sequence<Index...>) {
                    (hierarchical_scalar_declaration_variables<
                         typename Reflection::template direct_field<Index>::scalar_type, Stack>::for_each(visitor),
                     ...);
                }(std::make_index_sequence<Reflection::direct_field_count>{});
                schema_template_identity_traits<Schema<schema_identity_field>>::for_each_argument(
                    [&]<typename Argument> {
                        hierarchical_scalar_declaration_variables<Argument, Stack>::for_each(visitor);
                    });
            }
        }
    }
};

template <template <template <typename, auto...> typename> typename Schema, std::size_t... Index>
auto hierarchical_scalar_fields(std::index_sequence<Index...>) {
    using Reflection = hierarchical_scalar_schema_reflection<Schema>;
    return std::array<SchemaField, sizeof...(Index)>{SchemaField{
        util::symbol{Reflection::template direct_field_name<Index>()},
        &cpp_scalar_type<typename Reflection::template direct_field<Index>::scalar_type>(),
        Reflection::template direct_field<Index>::optional}...};
}

template <template <template <typename, auto...> typename> typename Schema>
const hg::Schema &cpp_hierarchical_scalar_schema() {
    using Reflection = hierarchical_scalar_schema_reflection<Schema>;
    const hg::Schema *base = nullptr;
    if constexpr (Reflection::has_base) {
        using Base = typename Reflection::base_schema;
        base = &cpp_hierarchical_scalar_schema<Base::template apply>();
    }

    const auto fields = hierarchical_scalar_fields<Schema>(
        std::make_index_sequence<Reflection::direct_field_count>{});
    const auto name = util::symbol{util::unqualified_type_name<Schema<hierarchical_scalar_schema_field>>()};
    auto metadata = declared_schema_metadata<Schema, hierarchical_scalar_schema_field>();
    const auto qualified_name = util::symbol{cpp_schema_qualified_name<Schema, hierarchical_scalar_schema_field>()};
    auto identity = schema_identity<Schema<schema_identity_field>>();
    auto declared_variables = std::vector<const Variable *>{};
    for_each_declaration_variable<Bundle<Schema>>([&]<typename>(const Variable &variable) {
        if (!std::ranges::contains(declared_variables, &variable)) {
            declared_variables.push_back(&variable);
        }
    });
    if (const auto *template_identity = std::get_if<TemplateSchemaIdentity>(&identity)) {
        template_identity->remove_argument_variables(declared_variables);
    }
    return hg::schema(name, std::move(identity), base, fields,
                      std::move(metadata), qualified_name, std::move(declared_variables), {},
                      cpp_schema_is_local<Schema>());
}

template <template <template <typename, auto...> typename> typename Schema>
void initialize_hierarchical_scalar_type(ResolvedHierarchicalScalarType &type) {
    static_assert(hierarchical_scalar_schema_supported<Schema>,
                  "a hierarchical scalar schema requires supported scalar fields and optional properties");

    using Reflection = hierarchical_scalar_schema_reflection<Schema>;
    const auto *base = [] {
        if constexpr (Reflection::has_base) {
            using Base = typename Reflection::base_schema;
            return &hierarchical_scalar_type<Base::template apply>();
        } else {
            return static_cast<const ResolvedHierarchicalScalarType *>(nullptr);
        }
    }();
    type.set_base(base);
    type.initialize(cpp_hierarchical_scalar_schema<Schema>());
}

template <template <template <typename, auto...> typename> typename Schema>
const ResolvedHierarchicalScalarType &hierarchical_scalar_type() {
    return canonical_hierarchical_scalar_type(
        typeid(Schema<schema_identity_field>), typeid(Schema<schema_identity_field>),
        util::unqualified_type_name<Schema<hierarchical_scalar_schema_field>>(),
        &initialize_hierarchical_scalar_type<Schema>);
}

template <template <template <typename, auto...> typename> typename Schema>
const GenericHierarchicalScalarType &generic_hierarchical_scalar_type() {
    const auto &schema = []() -> const SchemaType & {
        if constexpr (schema_variable_template<Schema>) {
            return schema_type<Schema>::type();
        } else {
            return cpp_hierarchical_scalar_schema<Schema>();
        }
    }();
    return static_cast<const GenericHierarchicalScalarType &>(hierarchical_scalar_type(schema));
}

} // namespace details

template <template <template <typename, auto...> typename> typename Schema>
struct scalar_type_traits<Bundle<Schema>> {
    static const ScalarType &type() {
        if constexpr (details::hierarchical_scalar_schema_generic<Schema>) {
            return details::generic_hierarchical_scalar_type<Schema>();
        } else {
            return details::hierarchical_scalar_type<Schema>();
        }
    }
};

template <template <template <typename, auto...> typename> typename Schema>
struct scalar_declaration_traits<Bundle<Schema>> {
    static constexpr bool generic = details::hierarchical_scalar_schema_generic<Schema>;
    static constexpr bool is_collection = false;
    static constexpr bool supports_implicit_argument = [] {
        if constexpr (details::schema_variable_template<Schema>) {
            return false;
        } else {
            return details::hierarchical_scalar_schema_supported<Schema>;
        }
    }();
    static constexpr bool supports_time_series = details::schema_variable_template<Schema> ||
                                                 details::hierarchical_scalar_schema_supported<Schema>;
};

namespace details {

template <template <template <typename, auto...> typename> typename Schema>
struct declaration_variable_traits<Bundle<Schema>> {
    template <typename Visitor> static void for_each(Visitor &&visitor) {
        hierarchical_scalar_declaration_variables<Bundle<Schema>, hierarchical_scalar_schema_stack<>>::for_each(
            visitor);
    }
};

} // namespace details

} // namespace hg
