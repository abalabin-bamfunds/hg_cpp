#pragma once

#include <hg/scalar/details/handle_traits.hpp>
#include <hg/scalar/details/collection_storage.hpp>
#include <hg/scalar/details/value_access.hpp>
#include <hg/scalar/cpp_runtime_type.hpp>
#include <hg/scalar/dict/type.hpp>
#include <hg/scalar/runtime_type.hpp>
#include <hg/util/scope_exit.hpp>

#include <memory>
#include <utility>

namespace hg {

template <typename K, typename V> struct scalar_storage_traits<Dict<K, V>> {
    using KeyTraits = scalar_storage_traits<K>;
    using ValueTraits = scalar_storage_traits<V>;
    using stored_type = details::scalar_dict_storage;
    using value_type = Dict<K, V>;

    static constexpr bool has_alternative_key_layout = details::scalar_storage_supports_alternative_layouts<K>;
    static constexpr bool has_alternative_mapped_layout = details::scalar_storage_supports_alternative_layouts<V>;
    static constexpr bool supports_equality =
        details::scalar_handle_traits<K>::supports_equality && details::scalar_handle_traits<V>::supports_equality;
    static constexpr bool supports_hash =
        details::scalar_handle_traits<K>::supports_hash && details::scalar_handle_traits<V>::supports_hash;
    static constexpr bool supports_alternative_layouts =
        details::scalar_storage_supports_alternative_layouts<K> ||
        details::scalar_storage_supports_alternative_layouts<V>;
    static constexpr bool uses_variable_memory = true;
    static constexpr bool requires_finalization =
        KeyTraits::requires_finalization || ValueTraits::requires_finalization;
    static constexpr bool assign_uses_memory_resource = true;

    static value_type read(const stored_type &value) noexcept {
        if constexpr (details::scalar_storage_supports_alternative_layouts<K> ||
                      details::scalar_storage_supports_alternative_layouts<V>) {
            return value_type{value, static_cast<const ScalarDictRuntimeType &>(cpp_scalar_runtime_type<Dict<K, V>>())};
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
                          static_cast<const ScalarDictRuntimeType &>(value.runtime_type())};
    }

    static ScalarData borrow_value(const value_type &value) noexcept {
        if constexpr (details::scalar_storage_supports_alternative_layouts<K> ||
                      details::scalar_storage_supports_alternative_layouts<V>) {
            return {*value.runtime_type_.value, value.storage_};
        } else {
            return {cpp_scalar_runtime_type<Dict<K, V>>(), value.storage_};
        }
    }

    static std::size_t hash(value_type value) {
        auto result = std::size_t{};
        for (const auto [key, item] : value) {
            result ^= KeyTraits::hash(key) ^ (ValueTraits::hash(item) << 1);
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
            const auto *key_runtime_type = [] {
                if constexpr (has_alternative_key_layout) {
                    return std::addressof(cpp_scalar_runtime_type<K>());
                } else {
                    return details::scalar_storage_copy_runtime_type<K>();
                }
            }();
            const auto *mapped_runtime_type = [] {
                if constexpr (has_alternative_mapped_layout) {
                    return std::addressof(cpp_scalar_runtime_type<V>());
                } else {
                    return details::scalar_storage_copy_runtime_type<V>();
                }
            }();
            auto copy = SourceCopy{destination, key_runtime_type, mapped_runtime_type, &memory};
            value.runtime_type_.value->for_each(value.storage_, &copy, copy_source_entry);
            rollback.release();
        }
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
        std::construct_at(destination);
        auto rollback = util::scope_exit{[&]() noexcept { destroy(destination, memory); }};
        for (const auto &[key, item] : value) {
            insert(destination, key, item, memory);
        }
        rollback.release();
    }

    static void copy_construct(stored_type *destination, const stored_type &source, allocator &memory) {
        std::construct_at(destination);
        auto rollback = util::scope_exit{[&]() noexcept { destroy(destination, memory); }};
        const auto *key_runtime_type = details::scalar_storage_copy_runtime_type<K>();
        const auto *mapped_runtime_type = details::scalar_storage_copy_runtime_type<V>();
        for (const auto position : source.positions) {
            const auto *key_data = source.key(position, details::scalar_dict_item_layout<K>);
            const auto *value_data = source.mapped(position, details::scalar_dict_item_layout<V>);
            decltype(auto) key = KeyTraits::read(*static_cast<const typename KeyTraits::stored_type *>(key_data));
            const auto key_hash = KeyTraits::hash(key);
            destination->emplace(
                key_hash, details::scalar_dict_item_layout<K>, details::scalar_dict_item_layout<V>,
                memory.memory_resource(),
                [&](void *stored) {
                    details::copy_scalar_storage<K>(static_cast<typename KeyTraits::stored_type *>(stored),
                                                    *static_cast<const typename KeyTraits::stored_type *>(key_data),
                                                    memory, key_runtime_type);
                },
                [&](void *stored) noexcept {
                    KeyTraits::destroy(static_cast<typename KeyTraits::stored_type *>(stored), memory);
                },
                [&](void *stored) {
                    details::copy_scalar_storage<V>(
                        static_cast<typename ValueTraits::stored_type *>(stored),
                        *static_cast<const typename ValueTraits::stored_type *>(value_data), memory,
                        mapped_runtime_type);
                },
                [&](void *stored) noexcept {
                    ValueTraits::destroy(static_cast<typename ValueTraits::stored_type *>(stored), memory);
                });
        }
        rollback.release();
    }

    static void assign(stored_type &destination, value_type value, allocator &memory) {
        details::replace_collection_storage<Dict<K, V>>(destination, value, memory);
    }

    static void destroy(stored_type *value, allocator &memory) noexcept {
        value->clear(details::scalar_dict_item_layout<K>, details::scalar_dict_item_layout<V>, memory.memory_resource(),
                     [&](void *key) noexcept {
                         KeyTraits::destroy(static_cast<typename KeyTraits::stored_type *>(key), memory);
                     },
                     [&](void *item) noexcept {
                         ValueTraits::destroy(static_cast<typename ValueTraits::stored_type *>(item), memory);
                     });
        std::destroy_at(value);
    }

  private:
    struct SourceCopy {
        stored_type *destination;
        const ScalarRuntimeType *key_runtime_type;
        const ScalarRuntimeType *mapped_runtime_type;
        allocator *memory;
    };

    static void copy_source_entry(void *context, ScalarDictRuntimeType::Entry entry) {
        auto &copy = *static_cast<SourceCopy *>(context);
        const auto key = ScalarData{entry.key.runtime_type, entry.key.data};
        const auto mapped = ScalarData{entry.value.runtime_type, entry.value.data};
        const auto key_hash = [&] {
            if constexpr (has_alternative_key_layout) {
                return key.hash();
            } else {
                return KeyTraits::hash(
                    KeyTraits::read(*static_cast<const typename KeyTraits::stored_type *>(entry.key.data)));
            }
        }();
        (void)copy.destination->try_emplace(
            key_hash, details::scalar_dict_item_layout<K>, details::scalar_dict_item_layout<V>,
            copy.memory->memory_resource(), [&](const void *stored) {
                if constexpr (has_alternative_key_layout) {
                    return copy.key_runtime_type->equals(stored, key);
                } else {
                    const auto &source_key = KeyTraits::read(
                        *static_cast<const typename KeyTraits::stored_type *>(entry.key.data));
                    return KeyTraits::equals(
                        KeyTraits::read(*static_cast<const typename KeyTraits::stored_type *>(stored)), source_key);
                }
            },
            [&](void *stored) {
                if constexpr (has_alternative_key_layout) {
                    key.copy_construct(stored, *copy.key_runtime_type, *copy.memory);
                } else {
                    details::copy_scalar_storage<K>(
                        static_cast<typename KeyTraits::stored_type *>(stored),
                        *static_cast<const typename KeyTraits::stored_type *>(entry.key.data), *copy.memory,
                        copy.key_runtime_type);
                }
            },
            [&](void *stored) noexcept {
                KeyTraits::destroy(static_cast<typename KeyTraits::stored_type *>(stored), *copy.memory);
            },
            [&](void *stored) {
                if constexpr (has_alternative_mapped_layout) {
                    mapped.copy_construct(stored, *copy.mapped_runtime_type, *copy.memory);
                } else {
                    details::copy_scalar_storage<V>(
                        static_cast<typename ValueTraits::stored_type *>(stored),
                        *static_cast<const typename ValueTraits::stored_type *>(entry.value.data), *copy.memory,
                        copy.mapped_runtime_type);
                }
            },
            [&](void *stored) noexcept {
                ValueTraits::destroy(static_cast<typename ValueTraits::stored_type *>(stored), *copy.memory);
            });
    }

    template <typename Key, typename Mapped>
    static void insert(stored_type *destination, const Key &key, const Mapped &mapped, allocator &memory) {
        constexpr auto has_key_scalar_data = details::scalar_data_source<Key>;
        constexpr auto has_mapped_scalar_data = details::scalar_data_source<Mapped>;
        constexpr auto has_key_borrow =
            std::same_as<std::remove_cvref_t<Key>, typename KeyTraits::value_type> &&
            requires(const Key &value) { { KeyTraits::borrow_value(value) } -> std::same_as<ScalarData>; };
        constexpr auto has_mapped_borrow =
            std::same_as<std::remove_cvref_t<Mapped>, typename ValueTraits::value_type> &&
            requires(const Mapped &value) { { ValueTraits::borrow_value(value) } -> std::same_as<ScalarData>; };
        const auto key_source = [&] {
            if constexpr (has_key_scalar_data) {
                return ScalarData{details::scalar_data(key)};
            } else if constexpr (has_key_borrow) {
                return KeyTraits::borrow_value(key);
            } else {
                return ScalarData{};
            }
        }();
        const auto mapped_source = [&] {
            if constexpr (has_mapped_scalar_data) {
                return ScalarData{details::scalar_data(mapped)};
            } else if constexpr (has_mapped_borrow) {
                return ValueTraits::borrow_value(mapped);
            } else {
                return ScalarData{};
            }
        }();
        const auto key_hash = [&] {
            if constexpr (has_key_scalar_data || has_key_borrow) {
                return key_source.hash();
            } else {
                return KeyTraits::hash(key);
            }
        }();
        (void)destination->try_emplace(
            key_hash, details::scalar_dict_item_layout<K>, details::scalar_dict_item_layout<V>,
            memory.memory_resource(), [&](const void *stored) {
                if constexpr (has_key_scalar_data || has_key_borrow) {
                    return cpp_scalar_runtime_type<K>().equals(stored, key_source);
                } else {
                    return KeyTraits::equals(
                        KeyTraits::read(*static_cast<const typename KeyTraits::stored_type *>(stored)), key);
                }
            },
            [&](void *stored) {
                if constexpr (has_key_scalar_data || has_key_borrow) {
                    key_source.copy_construct(stored, cpp_scalar_runtime_type<K>(), memory);
                } else {
                    KeyTraits::construct(static_cast<typename KeyTraits::stored_type *>(stored), key, memory);
                }
            },
            [&](void *stored) noexcept {
                KeyTraits::destroy(static_cast<typename KeyTraits::stored_type *>(stored), memory);
            },
            [&](void *stored) {
                if constexpr (has_mapped_scalar_data || has_mapped_borrow) {
                    mapped_source.copy_construct(stored, cpp_scalar_runtime_type<V>(), memory);
                } else {
                    ValueTraits::construct(static_cast<typename ValueTraits::stored_type *>(stored), mapped, memory);
                }
            },
            [&](void *stored) noexcept {
                ValueTraits::destroy(static_cast<typename ValueTraits::stored_type *>(stored), memory);
            });
    }
};

} // namespace hg

namespace hg::details {

template <typename K, typename V> struct scalar_handle_traits<Dict<K, V>> {
    static constexpr bool supports_equality =
        scalar_handle_traits<K>::supports_equality && scalar_handle_traits<V>::supports_equality;
    static constexpr bool supports_hash =
        scalar_handle_traits<K>::supports_hash && scalar_handle_traits<V>::supports_hash;
};

} // namespace hg::details
