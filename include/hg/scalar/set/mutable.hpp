#pragma once

#include <hg/scalar/details/allocation_context.hpp>
#include <hg/scalar/details/mutable_traits.hpp>
#include <hg/scalar/details/storage_traits.hpp>
#include <hg/scalar/set/type.hpp>

namespace hg {

template <typename T> class MutableSet : public Set<T> {
    using Base = Set<T>;
    using Storage = details::scalar_set_storage;
    using Traits = scalar_storage_traits<T>;

  public:
    explicit MutableSet(Storage &storage) noexcept : MutableSet{default_runtime_type(), storage} {}

    MutableSet(const ScalarRuntimeType &runtime_type, Storage &storage) noexcept
        : Base{storage, static_cast<const ScalarSetRuntimeType &>(runtime_type)} {}

    std::size_t size() const noexcept { return Base::size(); }
    bool empty() const noexcept { return Base::empty(); }
    bool contains(typename Traits::value_type value) const { return Base::contains(value); }

    [[nodiscard]] bool insert(typename Traits::value_type value) const {
        auto memory = details::current_scalar_allocator();
        if constexpr (details::scalar_storage_supports_alternative_layouts<T>) {
            return Base::runtime_type().insert(&mutable_storage(), details::make_scalar_source<T>(value), memory);
        } else {
            return mutable_storage().insert(
                Traits::hash(value), details::scalar_set_item_layout<T>, memory.memory_resource(),
                [&](const void *stored) {
                    return Traits::equals(
                        Traits::read(*static_cast<const typename Traits::stored_type *>(stored)), value);
                },
                [&](void *stored) {
                    Traits::construct(static_cast<typename Traits::stored_type *>(stored), value, memory);
                },
                [&](void *stored) noexcept {
                    Traits::destroy(static_cast<typename Traits::stored_type *>(stored), memory);
                });
        }
    }

    [[nodiscard]] bool erase(typename Traits::value_type value) const {
        auto memory = details::current_scalar_allocator();
        if constexpr (details::scalar_storage_supports_alternative_layouts<T>) {
            return Base::runtime_type().erase(&mutable_storage(), details::make_scalar_source<T>(value), memory);
        } else {
            return mutable_storage().erase(
                Traits::hash(value), details::scalar_set_item_layout<T>, memory.memory_resource(),
                [&](void *stored) noexcept {
                    Traits::destroy(static_cast<typename Traits::stored_type *>(stored), memory);
                },
                [&](const void *stored) {
                    return Traits::equals(
                        Traits::read(*static_cast<const typename Traits::stored_type *>(stored)), value);
                });
        }
    }

    void clear() const {
        auto memory = details::current_scalar_allocator();
        if constexpr (details::scalar_storage_supports_alternative_layouts<T>) {
            Base::runtime_type().clear(&mutable_storage(), memory);
        } else {
            mutable_storage().clear(details::scalar_set_item_layout<T>, memory.memory_resource(),
                                    [&](void *stored) noexcept {
                                        Traits::destroy(static_cast<typename Traits::stored_type *>(stored), memory);
                                    });
        }
    }

  private:
    static const ScalarSetRuntimeType &default_runtime_type() noexcept {
        return static_cast<const ScalarSetRuntimeType &>(cpp_scalar_runtime_type<Set<T>>().runtime_type_for_mutation());
    }

    // MutableSet is constructed from mutable storage; Set retains the same pointer for read-only access.
    Storage &mutable_storage() const noexcept { return const_cast<Storage &>(Base::storage()); }
};

} // namespace hg

namespace hg::details {

template <typename T>
    requires(!generic_scalar<Set<T>>)
struct scalar_mutable_traits<Set<T>> {
    using storage_type = scalar_set_storage;
    using view_type = MutableSet<T>;
};

} // namespace hg::details
