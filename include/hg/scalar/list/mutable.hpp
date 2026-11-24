#pragma once

#include <hg/scalar/details/allocation_context.hpp>
#include <hg/scalar/details/mutable_traits.hpp>
#include <hg/scalar/details/storage_traits.hpp>
#include <hg/scalar/list/type.hpp>

#include <cstddef>
#include <cstdint>

namespace hg {

template <typename T> class MutableList : public List<T> {
    using Base = List<T>;
    using Storage = details::scalar_list_storage;
    using Traits = scalar_storage_traits<T>;

  public:
    explicit MutableList(Storage &storage) noexcept : Base{scalar_storage_traits<List<T>>::read(storage)} {}

    std::size_t size() const noexcept { return Base::size(); }
    bool empty() const noexcept { return Base::empty(); }
    decltype(auto) operator[](std::size_t index) const noexcept;

    void append(typename Traits::value_type value) const {
        auto memory = details::current_scalar_allocator();
        mutable_storage().items.emplace_back_with(details::scalar_list_item_layout<T>, memory.memory_resource(),
                                                  [&](void *item) {
            Traits::construct(static_cast<typename Traits::stored_type *>(item), value, memory);
        });
    }

    void set(std::size_t index, typename Traits::value_type value) const {
        auto memory = details::current_scalar_allocator();
        auto *item = mutable_storage().items.get(static_cast<std::uint32_t>(index),
                                                 details::scalar_list_item_layout<T>);
        Traits::assign(*static_cast<typename Traits::stored_type *>(item), value, memory);
    }

    void erase(std::size_t index) const {
        auto memory = details::current_scalar_allocator();
        const auto &runtime_type = static_cast<const ScalarListRuntimeType &>(cpp_scalar_runtime_type<List<T>>());
        runtime_type.erase(&mutable_storage(), index, memory);
    }

    void clear() const {
        auto memory = details::current_scalar_allocator();
        mutable_storage().items.release_with(details::scalar_list_item_layout<T>, memory.memory_resource(),
                                             [&](void *item) noexcept {
            Traits::destroy(static_cast<typename Traits::stored_type *>(item), memory);
        });
    }

  private:
    Storage &mutable_storage() const noexcept { return const_cast<Storage &>(Base::storage()); }
};

} // namespace hg

namespace hg::details {

template <typename T>
    requires(!generic_scalar<List<T>>)
struct scalar_mutable_traits<List<T>> {
    using storage_type = scalar_list_storage;
    using view_type = MutableList<T>;
};

} // namespace hg::details
