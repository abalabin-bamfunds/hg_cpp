#pragma once

#include <hg/scalar/details/allocation_context.hpp>
#include <hg/scalar/details/mutable_traits.hpp>
#include <hg/scalar/details/storage_traits.hpp>
#include <hg/scalar/dict/type.hpp>
#include <hg/scalar/runtime_type.hpp>
#include <hg/scalar/value.hpp>

namespace hg {

template <typename K, typename V> class MutableDict : public Dict<K, V> {
    using Base = Dict<K, V>;
    using Storage = details::scalar_dict_storage;
    using KeyTraits = scalar_storage_traits<K>;
    using ValueTraits = scalar_storage_traits<V>;

  public:
    explicit MutableDict(Storage &storage) noexcept : Base{scalar_storage_traits<Dict<K, V>>::read(storage)} {}

    std::size_t size() const noexcept { return Base::size(); }
    bool empty() const noexcept { return Base::empty(); }
    bool contains(typename KeyTraits::value_type key) const { return Base::contains(key); }
    decltype(auto) at(typename KeyTraits::value_type key) const;

    void insert_or_assign(typename KeyTraits::value_type key, typename ValueTraits::value_type value) const {
        auto memory = details::current_scalar_allocator();
        const auto hash = KeyTraits::hash(key);
        const auto key_equal = [&](const void *stored) {
            return KeyTraits::equals(
                KeyTraits::read(*static_cast<const typename KeyTraits::stored_type *>(stored)), key);
        };
        const auto construct_key = [&](void *destination) {
            KeyTraits::construct(static_cast<typename KeyTraits::stored_type *>(destination), key, memory);
        };
        const auto destroy_key = [&](void *destination) noexcept {
            KeyTraits::destroy(static_cast<typename KeyTraits::stored_type *>(destination), memory);
        };
        const auto construct_value = [&](void *destination) {
            ValueTraits::construct(static_cast<typename ValueTraits::stored_type *>(destination), value, memory);
        };
        const auto destroy_value = [&](void *destination) noexcept {
            ValueTraits::destroy(static_cast<typename ValueTraits::stored_type *>(destination), memory);
        };

        if constexpr (requires(typename ValueTraits::stored_type &stored) {
                          ValueTraits::assign(stored, value, memory);
                      }) {
            mutable_storage().insert_or_assign(hash, details::scalar_dict_item_layout<K>,
                                               details::scalar_dict_item_layout<V>, memory.memory_resource(), key_equal,
                                               construct_key, destroy_key, construct_value, destroy_value,
                                               [&](void *destination) {
                                                   ValueTraits::assign(
                                                       *static_cast<typename ValueTraits::stored_type *>(destination),
                                                       value, memory);
                                               });
        } else {
            (void)mutable_storage().erase(hash, details::scalar_dict_item_layout<K>,
                                          details::scalar_dict_item_layout<V>, memory.memory_resource(), destroy_key,
                                          destroy_value, key_equal);
            mutable_storage().emplace(hash, details::scalar_dict_item_layout<K>,
                                      details::scalar_dict_item_layout<V>, memory.memory_resource(), construct_key,
                                      destroy_key, construct_value, destroy_value);
        }
    }

    void insert_or_assign(typename KeyTraits::value_type key, const Scalar<V> &value) const {
        auto memory = details::current_scalar_allocator();
        const auto &runtime_type = cpp_scalar_runtime_type<V>();
        mutable_storage().insert_or_assign(
            KeyTraits::hash(key), details::scalar_dict_item_layout<K>, details::scalar_dict_item_layout<V>,
            memory.memory_resource(), [&](const void *stored) {
                return KeyTraits::equals(
                    KeyTraits::read(*static_cast<const typename KeyTraits::stored_type *>(stored)), key);
            },
            [&](void *destination) {
                KeyTraits::construct(static_cast<typename KeyTraits::stored_type *>(destination), key, memory);
            },
            [&](void *destination) noexcept {
                KeyTraits::destroy(static_cast<typename KeyTraits::stored_type *>(destination), memory);
            },
            [&](void *destination) { details::scalar_data(value).copy_construct(destination, runtime_type, memory); },
            [&](void *destination) noexcept {
                ValueTraits::destroy(static_cast<typename ValueTraits::stored_type *>(destination), memory);
            },
            [&](void *destination) { details::scalar_data(value).assign(destination, runtime_type); });
    }

    [[nodiscard]] bool erase(typename KeyTraits::value_type key) const {
        auto memory = details::current_scalar_allocator();
        return mutable_storage().erase(
            KeyTraits::hash(key), details::scalar_dict_item_layout<K>, details::scalar_dict_item_layout<V>,
            memory.memory_resource(), [&](void *stored) noexcept {
                KeyTraits::destroy(static_cast<typename KeyTraits::stored_type *>(stored), memory);
            },
            [&](void *stored) noexcept {
                ValueTraits::destroy(static_cast<typename ValueTraits::stored_type *>(stored), memory);
            },
            [&](const void *stored) {
                return KeyTraits::equals(
                    KeyTraits::read(*static_cast<const typename KeyTraits::stored_type *>(stored)), key);
            });
    }

    void clear() const {
        auto memory = details::current_scalar_allocator();
        mutable_storage().clear(
            details::scalar_dict_item_layout<K>, details::scalar_dict_item_layout<V>, memory.memory_resource(),
            [&](void *stored) noexcept {
                KeyTraits::destroy(static_cast<typename KeyTraits::stored_type *>(stored), memory);
            },
            [&](void *stored) noexcept {
                ValueTraits::destroy(static_cast<typename ValueTraits::stored_type *>(stored), memory);
            });
    }

  private:
    // MutableDict is constructed from mutable storage; Dict retains the same pointer for read-only access.
    Storage &mutable_storage() const noexcept { return const_cast<Storage &>(Base::storage()); }
};

} // namespace hg

namespace hg::details {

template <typename K, typename V>
    requires(!generic_scalar<Dict<K, V>>)
struct scalar_mutable_traits<Dict<K, V>> {
    using storage_type = scalar_dict_storage;
    using view_type = MutableDict<K, V>;
};

} // namespace hg::details
