#pragma once

#include <hg/scalar/details/hash.hpp>
#include <hg/scalar/details/value_access.hpp>
#include <hg/scalar/dict/details/storage.hpp>
#include <hg/scalar/storage_traits.hpp>
#include <hg/scalar/declaration.hpp>
#include <hg/scalar/dict/runtime_type.hpp>

#include <cstddef>
#include <iterator>
#include <stdexcept>
#include <type_traits>

namespace hg {

template <typename K, typename V> class MutableDict;

namespace details {

template <bool HasAlternativeLayouts> struct dict_runtime_type {};

template <> struct dict_runtime_type<true> {
    const ScalarDictRuntimeType *value{};
};

template <typename T>
inline constexpr util::runtime_item_layout scalar_dict_item_layout{
    sizeof(typename scalar_storage_traits<T>::stored_type), alignof(typename scalar_storage_traits<T>::stored_type)};

} // namespace details

template <typename K, typename V> class Dict {
    using Storage = details::scalar_dict_storage;
    using KeyTraits = scalar_storage_traits<K>;
    using ValueTraits = scalar_storage_traits<V>;
    static constexpr bool has_alternative_key_layout = details::scalar_storage_supports_alternative_layouts<K>;
    static constexpr bool has_alternative_mapped_layout = details::scalar_storage_supports_alternative_layouts<V>;

  public:
    using key_type = K;
    using mapped_type = V;
    using key_value_type = typename scalar_storage_traits<K>::value_type;
    using mapped_value_type = typename scalar_storage_traits<V>::value_type;

    Dict() = delete;

  private:
    template <typename> friend struct scalar_storage_traits;
    friend class MutableDict<K, V>;
    template <typename> friend class Scalar;

  public:
    std::size_t size() const noexcept { return storage_->size(); }
    bool empty() const noexcept { return storage_->empty(); }
    bool contains(key_value_type key) const;

    mapped_value_type at(key_value_type key) const;

    struct entry {
        key_value_type key;
        mapped_value_type value;
    };

    class iterator {
      public:
        using iterator_concept = std::forward_iterator_tag;
        using iterator_category = std::forward_iterator_tag;
        using value_type = entry;
        using difference_type = std::ptrdiff_t;

        iterator() = default;

        value_type operator*() const;
        iterator &operator++() noexcept {
            ++position_;
            return *this;
        }
        iterator operator++(int) noexcept {
            auto previous = *this;
            ++*this;
            return previous;
        }
        bool operator==(const iterator &) const noexcept = default;

      private:
        friend Dict;

        iterator(const Dict *dict, util::occupancy_index::iterator position) : dict_{dict}, position_{position} {}

        const Dict *dict_{};
        util::occupancy_index::iterator position_;
    };

    iterator begin() const noexcept { return iterator{this, storage_->positions.begin()}; }
    iterator end() const noexcept { return iterator{this, storage_->positions.end()}; }

    friend bool operator==(const Dict &left, const Dict &right) {
        if (left.size() != right.size()) {
            return false;
        }

        for (const auto [key, value] : left) {
            if (!right.contains(key) || !ValueTraits::equals(right.at(key), value)) {
                return false;
            }
        }

        return true;
    }

  private:
    explicit Dict(const Storage &storage) noexcept
        requires(!has_alternative_key_layout && !has_alternative_mapped_layout)
        : storage_(&storage) {}
    Dict(const Storage &storage, const ScalarDictRuntimeType &runtime_type) noexcept : storage_(&storage) {
        if constexpr (has_alternative_key_layout || has_alternative_mapped_layout) {
            runtime_type_.value = &runtime_type;
        } else {
            (void)runtime_type;
        }
    }

    const Storage &storage() const noexcept { return *storage_; }
    key_value_type read_key(std::uint32_t position) const;
    mapped_value_type read_mapped(std::uint32_t position) const;

    const Storage *storage_{};
#if defined(_MSC_VER)
    [[msvc::no_unique_address]]
#else
    [[no_unique_address]]
#endif
    details::dict_runtime_type<has_alternative_key_layout || has_alternative_mapped_layout> runtime_type_{};
};

template <details::scalar_variable K, details::scalar_variable V> class Dict<K, V> {
  public:
    Dict() = delete;

    using key_type = K;
    using mapped_type = V;
};

template <typename K, details::scalar_variable V> class Dict<K, V> {
  public:
    Dict() = delete;

    using key_type = K;
    using mapped_type = V;
};

template <details::scalar_variable K, typename V> class Dict<K, V> {
  public:
    Dict() = delete;

    using key_type = K;
    using mapped_type = V;
};

template <typename T> struct is_dict : std::false_type {};
template <typename K, typename V> struct is_dict<Dict<K, V>> : std::true_type {};
template <typename T> inline constexpr bool is_dict_v = is_dict<T>::value;

template <typename K, typename V> auto Dict<K, V>::contains(key_value_type key) const -> bool {
    if constexpr (has_alternative_key_layout) {
        return runtime_type_.value->contains(storage_, details::make_scalar_source<K>(key));
    } else {
        return storage_->find(KeyTraits::hash(key), details::scalar_dict_item_layout<K>, [&](const void *stored) {
            return KeyTraits::equals(
                KeyTraits::read(*static_cast<const typename KeyTraits::stored_type *>(stored)), key);
        }).has_value();
    }
}

template <typename K, typename V> auto Dict<K, V>::at(key_value_type key) const -> mapped_value_type {
    if constexpr (has_alternative_key_layout) {
        const auto item = runtime_type_.value->at(storage_, details::make_scalar_source<K>(key));
        if constexpr (has_alternative_mapped_layout) {
            return details::scalar_data_value<V>(item.runtime_type.borrow(item.data));
        } else {
            return ValueTraits::read(*static_cast<const typename ValueTraits::stored_type *>(item.data));
        }
    } else {
        const auto position = storage_->find(KeyTraits::hash(key), details::scalar_dict_item_layout<K>,
                                             [&](const void *stored) {
                                                 return KeyTraits::equals(
                                                     KeyTraits::read(*static_cast<const typename KeyTraits::stored_type *>(
                                                         stored)),
                                                     key);
                                             });
        if (!position) {
            throw std::out_of_range{"dictionary key was not found"};
        }

        return read_mapped(*position);
    }
}

template <typename K, typename V> auto Dict<K, V>::read_key(std::uint32_t position) const -> key_value_type {
    if constexpr (has_alternative_key_layout) {
        const auto &key_runtime_type = runtime_type_.value->key_runtime_type();
        const auto layout = util::runtime_item_layout{key_runtime_type.size(), key_runtime_type.alignment()};
        const auto *stored = storage_->key(position, layout);
        return details::scalar_data_value<K>(key_runtime_type.borrow(stored));
    } else {
        const auto *stored = storage_->key(position, details::scalar_dict_item_layout<K>);
        return KeyTraits::read(*static_cast<const typename KeyTraits::stored_type *>(stored));
    }
}

template <typename K, typename V> auto Dict<K, V>::read_mapped(std::uint32_t position) const -> mapped_value_type {
    if constexpr (has_alternative_mapped_layout) {
        const auto &mapped_runtime_type = runtime_type_.value->mapped_runtime_type();
        const auto layout = util::runtime_item_layout{mapped_runtime_type.size(), mapped_runtime_type.alignment()};
        const auto *stored = storage_->mapped(position, layout);
        return details::scalar_data_value<V>(mapped_runtime_type.borrow(stored));
    } else {
        const auto *stored = storage_->mapped(position, details::scalar_dict_item_layout<V>);
        return ValueTraits::read(*static_cast<const typename ValueTraits::stored_type *>(stored));
    }
}

template <typename K, typename V> auto Dict<K, V>::iterator::operator*() const -> value_type {
    return {dict_->read_key(*position_), dict_->read_mapped(*position_)};
}

} // namespace hg

namespace hg::details {

template <typename K, typename V>
inline constexpr bool generic_scalar<Dict<K, V>> = generic_scalar<K> || generic_scalar<V>;

} // namespace hg::details
