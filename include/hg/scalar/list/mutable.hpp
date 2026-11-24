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
    explicit MutableList(Storage &storage) noexcept : MutableList{default_runtime_type(), storage} {}

    MutableList(const ScalarRuntimeType &runtime_type, Storage &storage) noexcept
        : MutableList{static_cast<const ScalarListRuntimeType &>(runtime_type), storage} {}

    MutableList(const ScalarListRuntimeType &runtime_type, Storage &storage) noexcept
        : Base{details::ScalarData{runtime_type, std::addressof(storage)}} {}

    std::size_t size() const noexcept { return Base::size(); }
    bool empty() const noexcept { return Base::empty(); }
    decltype(auto) operator[](std::size_t index) const noexcept;

    void append(typename Traits::value_type value) const {
        auto memory = details::current_scalar_allocator();
        if constexpr (details::scalar_storage_supports_alternative_layouts<T>) {
            mutable_runtime_type().append(std::addressof(mutable_storage()), details::make_scalar_source<T>(value),
                                          memory);
        } else {
            mutable_storage().items.emplace_back_with(details::scalar_list_item_layout<T>, memory.memory_resource(),
                                                      [&](void *item) {
                Traits::construct(static_cast<typename Traits::stored_type *>(item), value, memory);
            });
        }
    }

    void set(std::size_t index, typename Traits::value_type value) const {
        if constexpr (details::scalar_storage_supports_alternative_layouts<T>) {
            mutable_runtime_type().set(std::addressof(mutable_storage()), index, details::make_scalar_source<T>(value));
        } else {
            auto memory = details::current_scalar_allocator();
            auto *item = mutable_storage().items.get(static_cast<std::uint32_t>(index),
                                                     details::scalar_list_item_layout<T>);
            Traits::assign(*static_cast<typename Traits::stored_type *>(item), value, memory);
        }
    }

    void erase(std::size_t index) const {
        auto memory = details::current_scalar_allocator();
        mutable_runtime_type().erase(std::addressof(mutable_storage()), index, memory);
    }

    void clear() const {
        auto memory = details::current_scalar_allocator();
        if constexpr (details::scalar_storage_supports_alternative_layouts<T>) {
            mutable_runtime_type().clear(std::addressof(mutable_storage()), memory);
        } else {
            mutable_storage().items.release_with(details::scalar_list_item_layout<T>, memory.memory_resource(),
                                                 [&](void *item) noexcept {
                Traits::destroy(static_cast<typename Traits::stored_type *>(item), memory);
            });
        }
    }

  private:
    static const ScalarListRuntimeType &default_runtime_type() noexcept {
        return static_cast<const ScalarListRuntimeType &>(
            cpp_scalar_runtime_type<List<T>>().runtime_type_for_mutation());
    }

    const ScalarListRuntimeType &mutable_runtime_type() const noexcept { return Base::runtime_type(); }

    Storage &mutable_storage() const noexcept { return *const_cast<Storage *>(this->storage_); }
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
