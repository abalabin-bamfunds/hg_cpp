#pragma once

#include <hg/scalar/bundle/scalar_type.hpp>
#include <hg/scalar/details/data.hpp>
#include <hg/scalar/details/handle_traits.hpp>
#include <hg/scalar/dict/type.hpp>
#include <hg/scalar/list/type.hpp>
#include <hg/scalar/set/type.hpp>
#include <hg/scalar/tuple/scalar_type.hpp>
#include <hg/scalar/storage_traits.hpp>

#include <concepts>
#include <type_traits>
#include <utility>

namespace hg::details {

template <typename... T> struct hierarchical_capability_stack {};

template <typename T, typename Stack, bool Hash> struct hierarchical_capability {
    static constexpr bool value =
        Hash ? scalar_handle_traits<T>::supports_hash : scalar_handle_traits<T>::supports_equality;
};

template <typename T, typename... Seen, bool Hash>
struct hierarchical_capability<List<T>, hierarchical_capability_stack<Seen...>, Hash>
    : hierarchical_capability<T, hierarchical_capability_stack<Seen...>, Hash> {};

template <typename T, typename... Seen, bool Hash>
struct hierarchical_capability<Set<T>, hierarchical_capability_stack<Seen...>, Hash>
    : hierarchical_capability<T, hierarchical_capability_stack<Seen...>, Hash> {};

template <typename K, typename V, typename... Seen, bool Hash>
struct hierarchical_capability<Dict<K, V>, hierarchical_capability_stack<Seen...>, Hash> {
    static constexpr bool value = hierarchical_capability<K, hierarchical_capability_stack<Seen...>, Hash>::value &&
                                  hierarchical_capability<V, hierarchical_capability_stack<Seen...>, Hash>::value;
};

template <typename... Items, typename... Seen, bool Hash>
struct hierarchical_capability<Tuple<Items...>, hierarchical_capability_stack<Seen...>, Hash> {
    static constexpr bool value =
        (hierarchical_capability<Items, hierarchical_capability_stack<Seen...>, Hash>::value && ...);
};

template <template <template <typename, auto...> typename> typename Schema, typename... Seen, bool Hash>
struct hierarchical_capability<Bundle<Schema>, hierarchical_capability_stack<Seen...>, Hash> {
  private:
    using Declaration = Bundle<Schema>;
    using Reflection = hierarchical_scalar_schema_reflection<Schema>;
    using Next = hierarchical_capability_stack<Seen..., Declaration>;

    template <std::size_t... Index> static consteval bool direct_fields(std::index_sequence<Index...>) {
        return (hierarchical_capability<typename Reflection::template direct_field<Index>::scalar_type, Next,
                                        Hash>::value &&
                ...);
    }

    template <typename SchemaReflection = Reflection> static consteval bool calculate() {
        if constexpr ((std::same_as<Declaration, Seen> || ...)) {
            return true;
        } else {
            auto result = direct_fields(std::make_index_sequence<Reflection::direct_field_count>{});
            if constexpr (SchemaReflection::has_base) {
                using Base = typename SchemaReflection::base_schema;
                result = result && hierarchical_capability<Bundle<Base::template apply>, Next, Hash>::value;
            }
            return result;
        }
    }

  public:
    static constexpr bool value = calculate();
};

template <template <template <typename, auto...> typename> typename Schema>
    requires schema_variable_template<Schema>
struct scalar_handle_traits<Bundle<Schema>> {
    static constexpr bool supports_equality = false;
    static constexpr bool supports_hash = false;
};

template <template <template <typename, auto...> typename> typename Schema>
    requires (!schema_variable_template<Schema>)
struct scalar_handle_traits<Bundle<Schema>> {
    static constexpr bool supports_equality =
        hierarchical_capability<Bundle<Schema>, hierarchical_capability_stack<>, false>::value;
    static constexpr bool supports_hash =
        hierarchical_capability<Bundle<Schema>, hierarchical_capability_stack<>, true>::value;
};

template <typename Source>
concept hierarchical_scalar_handle = requires(const Source &source) {
    typename std::remove_cvref_t<Source>::scalar_type;
    requires hierarchical_scalar_declaration<typename std::remove_cvref_t<Source>::scalar_type>;
    { scalar_data(source) } -> std::same_as<const ScalarData &>;
};

} // namespace hg::details

namespace hg {

template <template <template <typename, auto...> typename> typename Schema>
struct scalar_storage_traits<Bundle<Schema>> {
    using Declaration = Bundle<Schema>;
    using stored_type = details::scalar_bundle_storage;
    using value_type = Declaration;

    static constexpr bool supports_equality = details::scalar_handle_traits<Declaration>::supports_equality;
    static constexpr bool supports_hash = details::scalar_handle_traits<Declaration>::supports_hash;
    static constexpr bool supports_alternative_layouts = true;
    static constexpr bool uses_variable_memory = true;
    static constexpr bool requires_finalization = false;
    static constexpr bool assign_uses_memory_resource = false;

    static value_type read(const stored_type &value) noexcept {
        return value_type{cpp_scalar_runtime_type<Declaration>().borrow(std::addressof(value))};
    }

    static value_type read_value(const ScalarData &value) noexcept {
        if (value.mode() == ScalarDataMode::source_view) {
            return *static_cast<const value_type *>(value.data());
        }
        return value_type{value};
    }

    static ScalarData borrow_value(const value_type &value) noexcept { return value.data(); }

    static std::size_t hash(value_type value) {
        return value.data().hash();
    }

    static bool equals(value_type left, value_type right) {
        return left.data().equals(right.data());
    }

    static void construct(stored_type *destination, value_type value, allocator &memory) {
        value.data().copy_construct(destination, cpp_scalar_runtime_type<Declaration>(), memory);
    }

    template <details::hierarchical_scalar_handle Source>
    static void construct(stored_type *destination, const Source &source, allocator &memory) {
        const auto &value = details::scalar_data(source);
        const auto &runtime_type = cpp_scalar_runtime_type<Declaration>();
        runtime_type.construct_from_input(destination, value, memory);
    }

    static void copy_construct(stored_type *destination, const stored_type &source, allocator &memory) {
        cpp_scalar_runtime_type<Declaration>().copy_construct(destination, &source, memory);
    }

    static void assign(stored_type &destination, value_type value, allocator &) {
        value.data().assign(&destination, cpp_scalar_runtime_type<Declaration>());
    }

    template <details::hierarchical_scalar_handle Source>
    static void assign(stored_type &destination, const Source &source, allocator &) {
        const auto &value = details::scalar_data(source);
        const auto &runtime_type = cpp_scalar_runtime_type<Declaration>();
        runtime_type.assign_from_input(&destination, value);
    }

    static void destroy(stored_type *value, allocator &memory) noexcept {
        cpp_scalar_runtime_type<Declaration>().destroy(value, memory);
    }
};

} // namespace hg
