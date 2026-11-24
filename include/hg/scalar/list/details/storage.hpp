#pragma once

#include <hg/scalar/storage_traits.hpp>
#include <hg/util/runtime_bunch.hpp>

namespace hg::details {

struct scalar_list_storage {
    static constexpr bool supports_byte_copy_initialization = true;

    util::runtime_contiguous_bunch items;

    void swap(scalar_list_storage &other) noexcept { items.swap(other.items); }
};

template <typename T> inline constexpr util::runtime_item_layout scalar_list_item_layout{
    sizeof(scalar_stored_t<T>), alignof(scalar_stored_t<T>)};

} // namespace hg::details
