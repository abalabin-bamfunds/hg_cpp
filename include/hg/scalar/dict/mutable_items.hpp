#pragma once

#include <hg/scalar/dict/mutable.hpp>

namespace hg {

template <typename K, typename V> decltype(auto) MutableDict<K, V>::at(typename KeyTraits::value_type key) const {
    const auto position = mutable_storage().find(KeyTraits::hash(key), details::scalar_dict_item_layout<K>,
                                                 [&](const void *stored) {
                                                     return KeyTraits::equals(
                                                         KeyTraits::read(*static_cast<const typename KeyTraits::stored_type *>(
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

} // namespace hg
