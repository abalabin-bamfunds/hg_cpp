#pragma once

#include <hg/scalar/list/mutable.hpp>

namespace hg {

template <typename T> decltype(auto) MutableList<T>::operator[](std::size_t index) const noexcept {
    if constexpr (details::mutable_scalar<T>) {
        auto &stored = *static_cast<typename Traits::stored_type *>(const_cast<void *>(Base::item_data(index)));
        return details::mutable_scalar_view<T>(stored);
    } else {
        return Base::operator[](index);
    }
}

} // namespace hg
