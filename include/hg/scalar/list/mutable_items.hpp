#pragma once

#include <hg/scalar/list/mutable.hpp>

namespace hg {

template <typename T> decltype(auto) MutableList<T>::operator[](std::size_t index) const noexcept {
    if constexpr (details::mutable_scalar<T>) {
        const auto &runtime_type = mutable_runtime_type();
        const auto &item_runtime_type = runtime_type.item_runtime_type();
        auto *item = const_cast<void *>(runtime_type.item(this->storage_, index));
        using ItemStorage = typename details::scalar_mutable_traits<T>::storage_type;
        return details::mutable_scalar_view<T>(item_runtime_type, *static_cast<ItemStorage *>(item));
    } else {
        return Base::operator[](index);
    }
}

} // namespace hg
