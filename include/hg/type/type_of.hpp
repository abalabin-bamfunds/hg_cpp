#pragma once

#include <hg/type/scalar_type.hpp>
#include <hg/type/details/scalar_type.hpp>
#include <hg/type/type_map.hpp>
#include <hg/scalar/details/data.hpp>
#include <hg/scalar/storage_traits.hpp>

#include <functional>
#include <memory>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace hg {

class TypeScalarType : public ScalarType {
  public:
    VISITOR_SUPPORT()

    void append_name(std::string &result) const override;
    void append_qualified_name(std::string &result) const override;
    [[nodiscard]] bool do_match(const Type &supplied, TypeMap &type_map) const override;
    bool supports_equality() const noexcept override { return true; }
    bool supports_hash() const noexcept override { return true; }
    const Type &type() const noexcept { return *type_; }
    void for_each_child_type(void *context, ChildVisitor visitor) const override { visitor(context, type()); }

  protected:
    explicit TypeScalarType(const Type &type);

  private:
    const Type *type_;
};

const TypeScalarType &type_of(const Type &type);
const ScalarType &auto_resolve_type();
const ScalarType &untyped_absent_scalar_type();

namespace details {

template <typename T> const Type &type_of_declaration() {
    if constexpr (requires { T::type(); }) {
        return T::type();
    } else {
        return cpp_scalar_type<T>();
    }
}

} // namespace details

template <typename T> class TypeOf {
  public:
    TypeOf() : type_{std::addressof(details::type_of_declaration<T>())} {}
    explicit TypeOf(const Type &type) : type_(&type) {}

    const Type &type() const { return *type_; }

  private:
    const Type *type_{};
};

struct AutoResolve {};
inline constexpr AutoResolve AUTO_RESOLVE{};

namespace details {

template <typename T> struct is_type_of : std::false_type {};
template <typename T> struct is_type_of<TypeOf<T>> : std::true_type {};
template <typename T> inline constexpr bool is_type_of_v = is_type_of<std::remove_cvref_t<T>>::value;

} // namespace details

template <typename T> struct scalar_type_traits<TypeOf<T>> {
    static const ScalarType &type() { return type_of(details::type_of_declaration<T>()); }
};

template <typename T> struct scalar_declaration_traits<TypeOf<T>> {
    static constexpr bool generic = true;
    static constexpr bool is_collection = false;
    static constexpr bool supports_implicit_argument = true;
    static constexpr bool supports_time_series = true;
};

template <typename T> struct scalar_storage_traits<TypeOf<T>> {
    using stored_type = TypeOf<T>;
    using value_type = TypeOf<T>;

    static constexpr bool supports_equality = true;
    static constexpr bool supports_hash = true;
    static constexpr bool supports_alternative_layouts = true;
    static constexpr bool uses_shared_handle = false;
    static constexpr bool uses_variable_memory = false;
    static constexpr bool requires_finalization = false;
    static constexpr bool assign_uses_memory_resource = false;

    static value_type read(const stored_type &value) noexcept { return value; }
    static std::size_t hash(value_type value) { return std::hash<const Type *>{}(std::addressof(value.type())); }
    static bool equals(value_type left, value_type right) { return &left.type() == &right.type(); }
    static value_type read_value(const ScalarData &source) {
        auto *type = static_cast<const Type *>(nullptr);
        source.runtime_type().read_value(source.mode(), source.data_word(), std::addressof(type));
        if (type == nullptr) {
            throw std::invalid_argument{"a type scalar value has no descriptor"};
        }
        return value_type{*type};
    }
    static ScalarData borrow_value(const value_type &value) {
        const auto &type = type_of(value.type());
        const auto &runtime_type = resolve_default_scalar_runtime_type(type);
        return {runtime_type, reinterpret_cast<std::uintptr_t>(std::addressof(value.type())),
                ScalarDataMode::inline_value};
    }

    static void construct(stored_type *destination, value_type value, allocator &) {
        std::construct_at(destination, std::move(value));
    }
    static void destroy(stored_type *value, allocator &) noexcept { std::destroy_at(value); }
};

template <> struct scalar_type_traits<AutoResolve> {
    static const ScalarType &type() { return auto_resolve_type(); }
};

template <> struct scalar_declaration_traits<AutoResolve> {
    static constexpr bool generic = false;
    static constexpr bool is_collection = false;
    static constexpr bool supports_implicit_argument = true;
    static constexpr bool supports_time_series = false;
};

class GenericTypeScalarType final : public TypeScalarType {
  public:
    explicit GenericTypeScalarType(const Type &type) : TypeScalarType(type) {}

    bool is_resolved() const noexcept override { return false; }
    [[nodiscard]] const Type &resolve(const TypeMap &type_map) const override;
};

} // namespace hg
