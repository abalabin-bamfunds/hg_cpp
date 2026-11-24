#pragma once

#include <hg/type/details/static_registry_entry.hpp>

#include <typeinfo>
#include <ddv/visitable.h>

#include <hg/util/symbol.hpp>

#include <atomic>
#include <concepts>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>

namespace hg {

class DictScalarType;
class EnumScalarType;
class BuiltinScalarType;
class GraphArgumentType;
class HierarchicalScalarType;
class ListScalarType;
class ScalarType;
class SetScalarType;
class StructScalarType;
class TupleScalarType;
class TimeSeriesBundleType;
class TimeSeriesDictionaryType;
class TimeSeriesListType;
class TimeSeriesReferenceType;
class TimeSeriesSetType;
class TimeSeriesType;
class TimeSeriesValueType;
class TimeSeriesWindowType;
class Type;
class TypeScalarType;
class TypeMap;
enum class TimeSeriesGuarantee;

using TypeVisitor = ddv::mux<Type, ScalarType, BuiltinScalarType, ListScalarType, SetScalarType, DictScalarType,
                             EnumScalarType, TypeScalarType, StructScalarType, TupleScalarType, HierarchicalScalarType,
                             GraphArgumentType,
                             TimeSeriesType, TimeSeriesValueType, TimeSeriesReferenceType, TimeSeriesListType,
                             TimeSeriesBundleType, TimeSeriesSetType, TimeSeriesDictionaryType, TimeSeriesWindowType>;

template <typename Target, typename Visitor> struct is_type_cast_target;

template <typename Target, typename... Categories>
struct is_type_cast_target<Target, ddv::mux<Categories...>>
    : std::bool_constant<(std::same_as<Target, Categories> || ...)> {};

template <typename Target>
concept type_cast_target = is_type_cast_target<Target, TypeVisitor>::value;

class Type : public ddv::visitable<Type, TypeVisitor> {
  public:
    using ChildVisitor = void (*)(void *, const Type &);

    Type() noexcept : registry_entry_{*this} {}
    Type(const Type &) = delete;
    Type &operator=(const Type &) = delete;
    Type(Type &&) = delete;
    Type &operator=(Type &&) = delete;
    virtual ~Type();

    VISITOR_SUPPORT()

    virtual bool is_resolved() const noexcept = 0;
    virtual bool is_graph() const noexcept { return false; }
    virtual bool is_scalar() const noexcept { return false; }
    virtual bool is_time_series() const noexcept { return false; }
    // True when a type-specific value inspection can recover an accepted more-specific semantic type.
    virtual bool supports_value_covariance() const noexcept { return false; }
    // Visit immediate child type descriptors. Composite extension types override this to expose their type arguments
    // and contained types; the visitor performs recursive traversal.
    virtual void for_each_child_type(void *, ChildVisitor) const {}
    // The returned view refers to an interned string and remains valid for the process lifetime.
    std::string_view format_name() const;
    // Qualified names default to the diagnostic name; types with stable declaration names may override this.
    std::string_view format_qualified_name() const;
    void invalidate_qualified_name_cache() const noexcept {
        formatted_qualified_name_.store({}, std::memory_order_release);
    }

    // Append hooks define the cached names returned by format_name() and format_qualified_name().
    virtual void append_name(std::string &result) const { result += "type"; }
    virtual void append_qualified_name(std::string &result) const { result += format_name(); }
    // Engine registration hook. Static registration requires this Type to have process-static storage.
    details::StaticRegistryEntry<Type> &registry_entry() const noexcept { return registry_entry_; }
    [[nodiscard]] bool accepts(const Type &supplied) const;
    [[nodiscard]] bool match(const Type &supplied, TypeMap &type_map) const;
    [[nodiscard]] virtual bool match(const Type &supplied, TypeMap &type_map,
                                     std::optional<TimeSeriesGuarantee> reference_limit) const;
    [[nodiscard]] virtual const Type &resolve(const TypeMap &type_map) const = 0;

    // Engine and extension matching hooks. match() handles reference compatibility first.
    [[nodiscard]] virtual bool do_match(const Type &supplied, TypeMap &) const { return this == &supplied; }

    // The default limits guarantees before calling the two-argument hook. Collections pass original child types and
    // the limit to match().
    [[nodiscard]] virtual bool do_match(const Type &supplied, TypeMap &type_map,
                                        std::optional<TimeSeriesGuarantee> reference_limit) const;

  private:
    mutable std::atomic<util::symbol> formatted_name_{};
    mutable std::atomic<util::symbol> formatted_qualified_name_{};
    mutable details::StaticRegistryEntry<Type> registry_entry_;
};

template <type_cast_target Target> Target *type_cast(Type *type) noexcept {
    if constexpr (std::same_as<Target, Type>) {
        return type;
    } else if constexpr (std::same_as<Target, ScalarType>) {
        return type != nullptr && type->is_scalar() ? static_cast<Target *>(type) : nullptr;
    } else if constexpr (std::same_as<Target, TimeSeriesType>) {
        return type != nullptr && type->is_time_series() ? static_cast<Target *>(type) : nullptr;
    } else if constexpr (std::same_as<Target, GraphArgumentType>) {
        return type != nullptr && type->is_graph() ? static_cast<Target *>(type) : nullptr;
    } else {
        auto *result = static_cast<Target *>(nullptr);
        if (type != nullptr) {
            type->visit([&](Target *value) { result = value; }, ddv::noop);
        }
        return result;
    }
}

template <type_cast_target Target> const Target *type_cast(const Type *type) noexcept {
    if constexpr (std::same_as<Target, Type>) {
        return type;
    } else if constexpr (std::same_as<Target, ScalarType>) {
        return type != nullptr && type->is_scalar() ? static_cast<const Target *>(type) : nullptr;
    } else if constexpr (std::same_as<Target, TimeSeriesType>) {
        return type != nullptr && type->is_time_series() ? static_cast<const Target *>(type) : nullptr;
    } else if constexpr (std::same_as<Target, GraphArgumentType>) {
        return type != nullptr && type->is_graph() ? static_cast<const Target *>(type) : nullptr;
    } else {
        const auto *result = static_cast<const Target *>(nullptr);
        if (type != nullptr) {
            type->visit([&](const Target *value) { result = value; }, ddv::noop);
        }
        return result;
    }
}

template <type_cast_target Target> Target &type_cast(Type &type) {
    auto *result = type_cast<Target>(&type);
    if (result == nullptr) {
        throw std::bad_cast{};
    }
    return *result;
}

template <type_cast_target Target> const Target &type_cast(const Type &type) {
    const auto *result = type_cast<Target>(&type);
    if (result == nullptr) {
        throw std::bad_cast{};
    }
    return *result;
}

} // namespace hg
