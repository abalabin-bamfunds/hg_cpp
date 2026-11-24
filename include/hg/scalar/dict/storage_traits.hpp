#pragma once

#include <hg/scalar/canonical.hpp>
#include <hg/scalar/details/collection_storage.hpp>
#include <hg/scalar/details/handle_traits.hpp>
#include <hg/scalar/details/value_access.hpp>
#include <hg/scalar/cpp_runtime_type.hpp>
#include <hg/scalar/dict/details/shared_runtime_type.hpp>
#include <hg/scalar/dict/type.hpp>

#include <cstdint>
#include <memory>
#include <ranges>
#include <type_traits>
#include <utility>

namespace hg {

template <typename K, typename V> struct scalar_storage_traits<Dict<K, V>> {
    using KeyTraits = scalar_storage_traits<K>;
    using ValueTraits = scalar_storage_traits<V>;
    using stored_type = std::uintptr_t;
    using value_type = Dict<K, V>;

    static constexpr bool has_alternative_key_layout = details::scalar_storage_supports_alternative_layouts<K>;
    static constexpr bool has_alternative_mapped_layout = details::scalar_storage_supports_alternative_layouts<V>;
    static constexpr bool supports_equality =
        details::scalar_handle_traits<K>::supports_equality && details::scalar_handle_traits<V>::supports_equality;
    static constexpr bool supports_hash =
        details::scalar_handle_traits<K>::supports_hash && details::scalar_handle_traits<V>::supports_hash;
    static constexpr bool supports_alternative_layouts = true;
    static constexpr bool uses_shared_handle = true;
    static constexpr bool uses_variable_memory = true;
    static constexpr bool requires_finalization = true;
    static constexpr bool assign_uses_memory_resource = true;

    static value_type read(const stored_type &value) noexcept {
        return value_type{cpp_scalar_runtime_type<Dict<K, V>>().borrow(std::addressof(value))};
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
        for (const auto &[key, mapped] : value) {
            result ^= KeyTraits::hash(key) ^ (ValueTraits::hash(mapped) << 1);
        }
        return result;
    }
    static bool equals(value_type left, value_type right) { return left == right; }

    static void construct(stored_type *destination, value_type value, allocator &memory) {
        cpp_scalar_runtime_type<Dict<K, V>>().construct_from_value(destination, std::addressof(value), memory);
    }

    static const ScalarRuntimeType &runtime_type_for_copy(const ScalarData &source) {
        return source.runtime_type().runtime_type_for_copy(source);
    }

    template <std::ranges::input_range Range>
        requires requires(std::ranges::range_reference_t<const Range> entry) {
            { entry.first } -> std::convertible_to<typename KeyTraits::value_type>;
        } && (details::scalar_view_source_for<
                  decltype(std::declval<std::ranges::range_reference_t<const Range>>().second), V> ||
              requires(typename ValueTraits::stored_type *destination,
                       decltype(std::declval<std::ranges::range_reference_t<const Range>>().second) item,
                       allocator &memory) { ValueTraits::construct(destination, item, memory); })
    static void construct(stored_type *destination, const Range &value, allocator &memory) {
        const auto &runtime_type = static_cast<const details::SharedDictRuntimeType &>(
            cpp_scalar_runtime_type<Dict<K, V>>());
        if constexpr (std::ranges::sized_range<const Range>) {
            auto entry = std::ranges::begin(value);
            using KeySource = std::remove_cvref_t<
                decltype(std::declval<std::ranges::range_reference_t<const Range>>().first)>;
            using MappedSource = std::remove_cvref_t<
                decltype(std::declval<std::ranges::range_reference_t<const Range>>().second)>;
            runtime_type.construct_entries_with_layout(
                destination, memory, std::ranges::size(value),
                []() -> const auto & { return details::scalar_dict_item_layout<K>; },
                []() -> const auto & { return details::scalar_dict_item_layout<V>; },
                [&](std::size_t, void *stored, allocator &item_memory) {
                    const auto &source = (*entry).first;
                    if constexpr (details::scalar_data_source<KeySource>) {
                        details::scalar_data(source).copy_construct(stored, runtime_type.key_runtime_type(),
                                                                    item_memory);
                    } else if constexpr (scalar_source_for<K, decltype(source)>) {
                        KeyTraits::construct(static_cast<typename KeyTraits::stored_type *>(stored),
                                             scalar_source_value<K>(source), item_memory);
                    } else {
                        KeyTraits::construct(static_cast<typename KeyTraits::stored_type *>(stored), source,
                                             item_memory);
                    }
                },
                [&](std::size_t, void *stored, allocator &item_memory) {
                    const auto &source = (*entry).second;
                    if constexpr (details::scalar_data_source<MappedSource>) {
                        details::scalar_data(source).copy_construct(stored, runtime_type.mapped_runtime_type(),
                                                                    item_memory);
                    } else if constexpr (scalar_source_for<V, decltype(source)>) {
                        ValueTraits::construct(static_cast<typename ValueTraits::stored_type *>(stored),
                                               scalar_source_value<V>(source), item_memory);
                    } else {
                        ValueTraits::construct(static_cast<typename ValueTraits::stored_type *>(stored), source,
                                               item_memory);
                    }
                },
                [&](std::size_t) { ++entry; },
                [](const void *stored) {
                    return KeyTraits::hash(
                        KeyTraits::read(*static_cast<const typename KeyTraits::stored_type *>(stored)));
                },
                [](const void *left, const void *right) {
                    return KeyTraits::equals(
                        KeyTraits::read(*static_cast<const typename KeyTraits::stored_type *>(left)),
                        KeyTraits::read(*static_cast<const typename KeyTraits::stored_type *>(right)));
                });
            return;
        }

        runtime_type.construct_initial_value(destination);
        auto rollback = util::scope_exit{[&]() noexcept { runtime_type.destroy(destination, memory); }};
        for (const auto &entry : value) {
            using Key = std::remove_cvref_t<decltype(entry.first)>;
            using Mapped = std::remove_cvref_t<decltype(entry.second)>;
            struct Context {
                const Key *key;
                const Mapped *mapped;
            } context{std::addressof(entry.first), std::addressof(entry.second)};
            const auto construct_key = [](void *opaque_context, const ScalarRuntimeType &key_runtime_type,
                                          void *stored, allocator &item_memory) {
                const auto &source = *static_cast<const Context *>(opaque_context)->key;
                if constexpr (details::scalar_data_source<Key>) {
                    details::scalar_data(source).copy_construct(stored, key_runtime_type, item_memory);
                } else if constexpr (scalar_source_for<K, decltype(source)>) {
                    KeyTraits::construct(static_cast<typename KeyTraits::stored_type *>(stored),
                                         scalar_source_value<K>(source), item_memory);
                } else {
                    KeyTraits::construct(static_cast<typename KeyTraits::stored_type *>(stored), source, item_memory);
                }
            };
            const auto construct_mapped = [](void *opaque_context, const ScalarRuntimeType &mapped_runtime_type,
                                             void *stored, allocator &item_memory) {
                const auto &source = *static_cast<const Context *>(opaque_context)->mapped;
                if constexpr (details::scalar_data_source<Mapped>) {
                    details::scalar_data(source).copy_construct(stored, mapped_runtime_type, item_memory);
                } else if constexpr (scalar_source_for<V, decltype(source)>) {
                    ValueTraits::construct(static_cast<typename ValueTraits::stored_type *>(stored),
                                           scalar_source_value<V>(source), item_memory);
                } else {
                    ValueTraits::construct(static_cast<typename ValueTraits::stored_type *>(stored), source,
                                           item_memory);
                }
            };
            (void)runtime_type.try_emplace_with(destination, memory, {&context, construct_key},
                                                {&context, construct_mapped});
        }
        rollback.release();
    }

    static void copy_construct(stored_type *destination, const stored_type &source, allocator &memory) {
        cpp_scalar_runtime_type<Dict<K, V>>().copy_construct(destination, std::addressof(source), memory);
    }

    static void assign(stored_type &destination, value_type value, allocator &) {
        value.data().assign(std::addressof(destination), cpp_scalar_runtime_type<Dict<K, V>>());
    }

    static void destroy(stored_type *value, allocator &memory) noexcept {
        cpp_scalar_runtime_type<Dict<K, V>>().destroy(value, memory);
    }
};

} // namespace hg

namespace hg::details {

template <typename K, typename V> struct scalar_handle_traits<Dict<K, V>> {
    static constexpr bool supports_equality =
        scalar_handle_traits<K>::supports_equality && scalar_handle_traits<V>::supports_equality;
    static constexpr bool supports_hash = scalar_handle_traits<K>::supports_hash && scalar_handle_traits<V>::supports_hash;
};

} // namespace hg::details
