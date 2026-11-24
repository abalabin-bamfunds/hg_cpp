#pragma once

#include <hg/scalar/details/handle_traits.hpp>
#include <hg/scalar/details/collection_storage.hpp>
#include <hg/scalar/list/type.hpp>
#include <hg/scalar/list/runtime_type.hpp>
#include <hg/scalar/data.hpp>
#include <hg/util/scope_exit.hpp>

#include <memory>
#include <memory_resource>

namespace hg {

template <typename T> struct scalar_storage_traits<List<T>> {
    using ItemTraits = scalar_storage_traits<T>;
    using stored_type = details::scalar_list_storage;
    using value_type = List<T>;

    static constexpr bool supports_equality = details::scalar_handle_traits<T>::supports_equality;
    static constexpr bool supports_hash = details::scalar_handle_traits<T>::supports_hash;
    static constexpr bool supports_alternative_layouts = details::scalar_storage_supports_alternative_layouts<T>;
    static constexpr bool uses_variable_memory = true;
    static constexpr bool requires_finalization = ItemTraits::requires_finalization;
    static constexpr bool assign_uses_memory_resource = true;

    static value_type read(const stored_type &value) noexcept {
        if constexpr (supports_alternative_layouts) {
            return value_type{value, static_cast<const ScalarListRuntimeType &>(cpp_scalar_runtime_type<List<T>>())};
        } else {
            return value_type{value};
        }
    }

    static value_type read_value(const ScalarData &value)
        requires(supports_alternative_layouts)
    {
        if (value.mode() == ScalarDataMode::source_view) {
            return *static_cast<const value_type *>(value.data());
        }

        return value_type{*static_cast<const stored_type *>(value.data()),
                          static_cast<const ScalarListRuntimeType &>(value.runtime_type())};
    }

    static ScalarData borrow_value(const value_type &value) noexcept {
        if constexpr (supports_alternative_layouts) {
            return {*value.runtime_type_.value, value.storage_};
        } else {
            return {cpp_scalar_runtime_type<List<T>>(), value.storage_};
        }
    }

    static std::size_t hash(value_type value) {
        constexpr auto combine_constant = std::size_t{0x9e3779b9};
        auto result = std::size_t{};

        for (auto i = std::size_t{}; i < value.size(); ++i) {
            result ^= ItemTraits::hash(value[i]) + combine_constant + (result << 6) + (result >> 2);
        }

        return result;
    }

    static bool equals(value_type left, value_type right) { return left == right; }

    static void construct(stored_type *destination, value_type value, allocator &memory) {
        if constexpr (!supports_alternative_layouts) {
            copy_construct(destination, value.storage(), memory);
        } else {
            std::construct_at(destination);
            auto rollback = util::scope_exit{[&]() noexcept { destroy(destination, memory); }};
            const auto &item_runtime_type = cpp_scalar_runtime_type<T>();
            for (auto index = std::size_t{}; index < value.size(); ++index) {
                const auto *item = value.runtime_type_.value->item(value.storage_, index);
                const auto source = ScalarData{value.runtime_type_.value->item_runtime_type(), item};
                destination->items.emplace_back_with(details::scalar_list_item_layout<T>, memory.memory_resource(),
                                                     [&](void *target) {
                    source.copy_construct(target, item_runtime_type, memory);
                });
            }
            rollback.release();
        }
    }

    template <std::ranges::contiguous_range Range>
        requires(details::scalar_view_source_for<std::ranges::range_reference_t<const Range>, T> ||
                 requires(typename ItemTraits::stored_type *destination,
                          std::ranges::range_reference_t<const Range> item,
                          allocator &memory) { ItemTraits::construct(destination, item, memory); })
    static void construct(stored_type *destination, const Range &value, allocator &memory) {
        std::construct_at(destination);
        auto rollback = util::scope_exit{[&]() noexcept { destroy(destination, memory); }};
        for (const auto &item : value) {
            destination->items.emplace_back_with(details::scalar_list_item_layout<T>, memory.memory_resource(),
                                                  [&](void *item_storage) {
                auto *stored = static_cast<typename ItemTraits::stored_type *>(item_storage);
                if constexpr (requires { ItemTraits::construct(stored, item, memory); }) {
                    ItemTraits::construct(stored, item, memory);
                } else {
                    details::scalar_data(item).copy_construct(stored, cpp_scalar_runtime_type<T>(), memory);
                }
            });
        }
        rollback.release();
    }

    static void copy_construct(stored_type *destination, const stored_type &source, allocator &memory) {
        std::construct_at(destination);
        auto rollback = util::scope_exit{[&]() noexcept { destroy(destination, memory); }};
        const auto *item_runtime_type = details::scalar_storage_copy_runtime_type<T>();
        for (auto index = std::size_t{}; index < source.items.size(); ++index) {
            const auto *source_item = source.items.get(static_cast<std::uint32_t>(index),
                                                       details::scalar_list_item_layout<T>);
            destination->items.emplace_back_with(details::scalar_list_item_layout<T>, memory.memory_resource(),
                                                 [&](void *item_storage) {
                details::copy_scalar_storage<T>(
                    static_cast<typename ItemTraits::stored_type *>(item_storage),
                    *static_cast<const typename ItemTraits::stored_type *>(source_item), memory, item_runtime_type);
            });
        }
        rollback.release();
    }

    static void assign(stored_type &destination, value_type value, allocator &memory) {
        details::replace_collection_storage<List<T>>(destination, value, memory);
    }

    static void destroy(stored_type *value, allocator &memory) noexcept {
        value->items.release_with(details::scalar_list_item_layout<T>, memory.memory_resource(),
                                  [&](void *item) noexcept {
                                      ItemTraits::destroy(static_cast<typename ItemTraits::stored_type *>(item),
                                                          memory);
                                  });
        std::destroy_at(value);
    }
};

} // namespace hg

namespace hg::details {

template <typename T> struct scalar_handle_traits<List<T>> {
    static constexpr bool supports_equality = scalar_handle_traits<T>::supports_equality;
    static constexpr bool supports_hash = scalar_handle_traits<T>::supports_hash;
};

} // namespace hg::details
