#pragma once

#include <hg/scalar/canonical.hpp>
#include <hg/scalar/details/collection_storage.hpp>
#include <hg/scalar/details/handle_traits.hpp>
#include <hg/scalar/details/value_access.hpp>
#include <hg/scalar/cpp_runtime_type.hpp>
#include <hg/scalar/set/details/shared_runtime_type.hpp>
#include <hg/scalar/set/type.hpp>
#include <hg/util/scope_exit.hpp>

#include <cstdint>
#include <memory>
#include <ranges>
#include <type_traits>

namespace hg {

template <typename T> struct scalar_storage_traits<Set<T>> {
    using ItemTraits = scalar_storage_traits<T>;
    using stored_type = std::uintptr_t;
    using value_type = Set<T>;

    static constexpr bool supports_equality = details::scalar_handle_traits<T>::supports_equality;
    static constexpr bool supports_hash = details::scalar_handle_traits<T>::supports_hash;
    static constexpr bool supports_alternative_layouts = true;
    static constexpr bool uses_shared_handle = true;
    static constexpr bool uses_variable_memory = true;
    static constexpr bool requires_finalization = true;
    static constexpr bool assign_uses_memory_resource = true;

    static value_type read(const stored_type &value) noexcept {
        return value_type{cpp_scalar_runtime_type<Set<T>>().borrow(std::addressof(value))};
    }

    static value_type read_value(const ScalarData &value) {
        if (value.mode() == ScalarDataMode::source_view) {
            return *static_cast<const value_type *>(value.data());
        }
        return value_type{value};
    }

    static ScalarData borrow_value(const value_type &value) noexcept { return value.data(); }

    static std::size_t hash(value_type value) {
        auto result = std::size_t{};
        for (const auto &item : value) {
            result ^= ItemTraits::hash(item);
        }
        return result;
    }
    static bool equals(value_type left, value_type right) { return left == right; }

    static void construct(stored_type *destination, value_type value, allocator &memory) {
        cpp_scalar_runtime_type<Set<T>>().construct_from_value(destination, std::addressof(value), memory);
    }

    static const ScalarRuntimeType &runtime_type_for_copy(const ScalarData &source) {
        return source.runtime_type().runtime_type_for_copy(source);
    }

    template <std::ranges::input_range Range>
        requires(details::scalar_view_source_for<std::ranges::range_reference_t<const Range>, T> ||
                 (!details::scalar_data_source<std::ranges::range_reference_t<const Range>> &&
                  requires(typename ItemTraits::stored_type *destination,
                           std::ranges::range_reference_t<const Range> item,
                           allocator &memory) { ItemTraits::construct(destination, item, memory); }))
    static void construct(stored_type *destination, const Range &value, allocator &memory) {
        const auto &runtime_type = static_cast<const details::SharedSetRuntimeType &>(
            cpp_scalar_runtime_type<Set<T>>());
        if constexpr (std::ranges::sized_range<const Range>) {
            auto item = std::ranges::begin(value);
            using Source = std::remove_cvref_t<std::ranges::range_reference_t<const Range>>;
            runtime_type.construct_items_with_layout(
                destination, memory, std::ranges::size(value),
                []() -> const auto & { return details::scalar_set_item_layout<T>; },
                [&](std::size_t, void *stored, allocator &item_memory) {
                    if constexpr (details::scalar_data_source<Source>) {
                        details::scalar_data(*item).copy_construct(stored, runtime_type.item_runtime_type(), item_memory);
                    } else if constexpr (scalar_source_for<T, decltype(*item)>) {
                        ItemTraits::construct(static_cast<typename ItemTraits::stored_type *>(stored),
                                              scalar_source_value<T>(*item), item_memory);
                    } else {
                        ItemTraits::construct(static_cast<typename ItemTraits::stored_type *>(stored), *item,
                                              item_memory);
                    }
                    auto rollback = util::scope_exit{[&]() noexcept {
                        ItemTraits::destroy(static_cast<typename ItemTraits::stored_type *>(stored), item_memory);
                    }};
                    ++item;
                    rollback.release();
                },
                [](const void *stored) {
                    return ItemTraits::hash(
                        ItemTraits::read(*static_cast<const typename ItemTraits::stored_type *>(stored)));
                },
                [](const void *left, const void *right) {
                    return ItemTraits::equals(
                        ItemTraits::read(*static_cast<const typename ItemTraits::stored_type *>(left)),
                        ItemTraits::read(*static_cast<const typename ItemTraits::stored_type *>(right)));
                });
            return;
        }

        runtime_type.construct_initial_value(destination);
        auto rollback = util::scope_exit{[&]() noexcept { runtime_type.destroy(destination, memory); }};
        for (const auto &item : value) {
            using Source = std::remove_cvref_t<decltype(item)>;
            struct Context {
                const Source *source;
            } context{std::addressof(item)};
            const auto construct = [](void *opaque_context, const ScalarRuntimeType &item_runtime_type,
                                      void *stored, allocator &item_memory) {
                const auto &source = *static_cast<const Context *>(opaque_context)->source;
                if constexpr (details::scalar_data_source<Source>) {
                    details::scalar_data(source).copy_construct(stored, item_runtime_type, item_memory);
                } else if constexpr (scalar_source_for<T, decltype(source)>) {
                    ItemTraits::construct(static_cast<typename ItemTraits::stored_type *>(stored),
                                          scalar_source_value<T>(source), item_memory);
                } else {
                    ItemTraits::construct(static_cast<typename ItemTraits::stored_type *>(stored), source,
                                          item_memory);
                }
            };
            (void)runtime_type.insert_with(destination, memory, {&context, construct});
        }
        rollback.release();
    }

    static void copy_construct(stored_type *destination, const stored_type &source, allocator &memory) {
        cpp_scalar_runtime_type<Set<T>>().copy_construct(destination, std::addressof(source), memory);
    }

    static void assign(stored_type &destination, value_type value, allocator &) {
        value.data().assign(std::addressof(destination), cpp_scalar_runtime_type<Set<T>>());
    }

    static void destroy(stored_type *value, allocator &memory) noexcept {
        cpp_scalar_runtime_type<Set<T>>().destroy(value, memory);
    }
};

} // namespace hg

namespace hg::details {

template <typename T> struct scalar_handle_traits<Set<T>> {
    static constexpr bool supports_equality = scalar_handle_traits<T>::supports_equality;
    static constexpr bool supports_hash = scalar_handle_traits<T>::supports_hash;
};

} // namespace hg::details
