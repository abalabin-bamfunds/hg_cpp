#pragma once

#include <hg/scalar/dict/mutable.hpp>

namespace hg {

template <typename K, typename V> decltype(auto) MutableDict<K, V>::at(typename KeyTraits::value_type key) const {
    if constexpr (has_alternative_layouts) {
        const auto item = runtime_type().at(&mutable_storage(), details::make_scalar_source<K>(key));
        if constexpr (details::mutable_scalar<V>) {
            using MappedStorage = typename details::scalar_mutable_traits<V>::storage_type;
            return details::mutable_scalar_view<V>(item.runtime_type, *static_cast<MappedStorage *>(item.data));
        } else if constexpr (details::scalar_storage_supports_alternative_layouts<V>) {
            return details::scalar_data_value<V>(item.runtime_type.borrow(item.data));
        } else {
            return ValueTraits::read(*static_cast<typename ValueTraits::stored_type *>(item.data));
        }
    } else {
        const auto position = mutable_storage().find(KeyTraits::hash(key), details::scalar_dict_item_layout<K>,
                                                     [&](const void *stored) {
                                                         return KeyTraits::equals(
                                                             KeyTraits::read(
                                                                 *static_cast<const typename KeyTraits::stored_type *>(
                                                                     stored)),
                                                             key);
                                                     });
        if (!position) {
            throw std::out_of_range{"dictionary key was not found"};
        }
        auto &stored = *static_cast<typename ValueTraits::stored_type *>(
            mutable_storage().mapped(*position, details::scalar_dict_item_layout<V>));
        if constexpr (details::mutable_scalar<V>) {
            return details::mutable_scalar_view<V>(stored);
        } else {
            return ValueTraits::read(stored);
        }
    }
}

} // namespace hg
