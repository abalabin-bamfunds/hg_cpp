#pragma once

#include <hg/scalar/canonical.hpp>
#include <hg/scalar/details/handle_traits.hpp>
#include <hg/scalar/details/collection_storage.hpp>
#include <hg/scalar/list/details/shared_runtime_type.hpp>
#include <hg/scalar/list/type.hpp>
#include <hg/scalar/runtime_type.hpp>
#include <hg/scalar/data.hpp>
#include <hg/util/scope_exit.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <ranges>

namespace hg {

template <typename T> struct scalar_storage_traits<List<T>> {
    using ItemTraits = scalar_storage_traits<T>;
    using stored_type = std::uintptr_t;
    using value_type = List<T>;

    static constexpr bool supports_equality = details::scalar_handle_traits<T>::supports_equality;
    static constexpr bool supports_hash = details::scalar_handle_traits<T>::supports_hash;
    static constexpr bool supports_alternative_layouts = true;
    static constexpr bool uses_shared_handle = true;
    static constexpr bool uses_variable_memory = true;
    static constexpr bool requires_finalization = true;
    static constexpr bool assign_uses_memory_resource = true;

    static value_type read(const stored_type &value) noexcept {
        return value_type{cpp_scalar_runtime_type<List<T>>().borrow(std::addressof(value))};
    }

    static value_type read_value(const ScalarData &value) {
        if (value.mode() == ScalarDataMode::source_view) {
            return *static_cast<const value_type *>(value.data());
        }
        return value_type{value};
    }

    static ScalarData borrow_value(const value_type &value) noexcept { return value.data(); }

    static std::size_t hash(value_type value) { return value.data().hash(); }

    static bool equals(value_type left, value_type right) { return left == right; }

    static void construct(stored_type *destination, value_type value, allocator &memory) {
        cpp_scalar_runtime_type<List<T>>().construct_from_value(destination, std::addressof(value), memory);
    }

    static const ScalarRuntimeType &runtime_type_for_copy(const ScalarData &source) {
        return source.runtime_type().runtime_type_for_copy(source);
    }

    template <std::ranges::contiguous_range Range>
        requires(details::scalar_view_source_for<std::ranges::range_reference_t<const Range>, T> ||
                 requires(typename ItemTraits::stored_type *destination,
                          std::ranges::range_reference_t<const Range> item,
                          allocator &memory) { ItemTraits::construct(destination, item, memory); })
    static void construct(stored_type *destination, const Range &value, allocator &memory) {
        const auto &list_runtime = static_cast<const details::SharedListRuntimeType &>(
            cpp_scalar_runtime_type<List<T>>());
        list_runtime.construct_items_with_layout(
            destination, memory, std::ranges::size(value),
            []() -> const auto & { return details::scalar_list_item_layout<T>; },
            [&](std::size_t index, void *item_destination, allocator &item_memory) {
                const auto &item = std::ranges::data(value)[index];
                if constexpr (requires { ItemTraits::construct(
                                  static_cast<typename ItemTraits::stored_type *>(item_destination), item,
                                  item_memory); }) {
                    if constexpr (scalar_source_for<T, decltype(item)>) {
                        ItemTraits::construct(static_cast<typename ItemTraits::stored_type *>(item_destination),
                                              scalar_source_value<T>(item), item_memory);
                    } else {
                        ItemTraits::construct(static_cast<typename ItemTraits::stored_type *>(item_destination),
                                              item, item_memory);
                    }
                } else {
                    details::scalar_data(item).copy_construct(item_destination, list_runtime.item_runtime_type(),
                                                              item_memory);
                }
            });
    }

    static void copy_construct(stored_type *destination, const stored_type &source, allocator &memory) {
        cpp_scalar_runtime_type<List<T>>().copy_construct(destination, std::addressof(source), memory);
    }

    static void assign(stored_type &destination, value_type value, allocator &) {
        value.data().assign(std::addressof(destination), cpp_scalar_runtime_type<List<T>>());
    }

    static void destroy(stored_type *value, allocator &memory) noexcept {
        cpp_scalar_runtime_type<List<T>>().destroy(value, memory);
    }
};

} // namespace hg

namespace hg::details {

template <typename T> struct scalar_handle_traits<List<T>> {
    static constexpr bool supports_equality = scalar_handle_traits<T>::supports_equality;
    static constexpr bool supports_hash = scalar_handle_traits<T>::supports_hash;
};

} // namespace hg::details
