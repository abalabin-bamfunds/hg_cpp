#pragma once

#include <hg/scalar/details/hash.hpp>
#include <hg/scalar/details/value_access.hpp>
#include <hg/scalar/set/details/storage.hpp>
#include <hg/scalar/storage_traits.hpp>
#include <hg/scalar/declaration.hpp>
#include <hg/scalar/set/runtime_type.hpp>

#include <cstddef>
#include <iterator>
#include <type_traits>

namespace hg {

template <typename T> class MutableSet;

namespace details {

template <typename T>
inline constexpr util::runtime_item_layout scalar_set_item_layout{
    sizeof(typename scalar_storage_traits<T>::stored_type), alignof(typename scalar_storage_traits<T>::stored_type)};

} // namespace details

template <typename T> class Set {
    using Storage = details::scalar_set_storage;
    using ItemTraits = scalar_storage_traits<T>;
    static constexpr bool has_alternative_item_layouts = details::scalar_storage_supports_alternative_layouts<T>;

  public:
    using item_type = T;
    using value_type = typename scalar_storage_traits<T>::value_type;

    Set() = delete;

  private:
    template <typename> friend struct scalar_storage_traits;
    friend class MutableSet<T>;
    template <typename> friend class Scalar;

  public:
    std::size_t size() const noexcept { return storage_->size(); }
    bool empty() const noexcept { return storage_->empty(); }
    bool contains(value_type value) const;
    const ScalarSetRuntimeType &runtime_type() const noexcept { return *runtime_type_; }
    details::ScalarData data() const noexcept { return runtime_type().borrow_view(storage_); }

    class const_iterator {
      public:
        const_iterator() noexcept = default;

        using difference_type = std::ptrdiff_t;
        using value_type = typename ItemTraits::value_type;
        using iterator_concept = std::forward_iterator_tag;
        using iterator_category = std::forward_iterator_tag;

        value_type operator*() const;
        const_iterator &operator++() noexcept {
            ++position_;
            return *this;
        }
        const_iterator operator++(int) noexcept {
            auto previous = *this;
            ++*this;
            return previous;
        }
        friend bool operator==(const const_iterator &, const const_iterator &) = default;

      private:
        friend class Set;
        const_iterator(const Set *set, util::occupancy_index::iterator position) noexcept
            : set_{set}, position_{position} {}

        const Set *set_{};
        util::occupancy_index::iterator position_;
    };

    using iterator = const_iterator;

    const_iterator begin() const noexcept { return {this, storage_->positions.begin()}; }
    const_iterator end() const noexcept { return {this, storage_->positions.end()}; }

    friend bool operator==(const Set &left, const Set &right) {
        if (left.size() != right.size()) {
            return false;
        }

        for (const auto item : left) {
            if (!right.contains(item)) {
                return false;
            }
        }

        return true;
    }

  private:
    Set(const Storage &storage, const ScalarSetRuntimeType &runtime_type) noexcept
        : storage_(&storage), runtime_type_(&runtime_type) {}
    explicit Set(details::ScalarData value) noexcept
        : storage_(static_cast<const Storage *>(
              static_cast<const ScalarSetRuntimeType &>(value.runtime_type()).view_storage(value))),
          runtime_type_(&static_cast<const ScalarSetRuntimeType &>(value.runtime_type())) {}

    const Storage &storage() const noexcept { return *storage_; }
    value_type read_item(std::uint32_t position) const;

    const Storage *storage_{};
    const ScalarSetRuntimeType *runtime_type_{};
};

template <details::scalar_variable Variable> class Set<Variable> {
  public:
    Set() = delete;

    using item_type = Variable;
};

template <typename T> struct is_set : std::false_type {};
template <typename T> struct is_set<Set<T>> : std::true_type {};
template <typename T> inline constexpr bool is_set_v = is_set<T>::value;

template <typename T> auto Set<T>::contains(value_type value) const -> bool {
    if constexpr (has_alternative_item_layouts) {
        const auto view = data();
        return runtime_type_->contains(view.data(), details::make_scalar_source<T>(value));
    } else {
        return storage_->find(ItemTraits::hash(value), details::scalar_set_item_layout<T>, [&](const void *stored) {
            return ItemTraits::equals(
                ItemTraits::read(*static_cast<const typename ItemTraits::stored_type *>(stored)), value);
        }).has_value();
    }
}

template <typename T> auto Set<T>::read_item(std::uint32_t position) const -> value_type {
    if constexpr (has_alternative_item_layouts) {
        const auto &item_runtime_type = runtime_type_->item_runtime_type();
        const auto layout = util::runtime_item_layout{item_runtime_type.size(), item_runtime_type.alignment()};
        const auto *stored = storage_->item(position, layout);
        return details::scalar_data_value<T>(item_runtime_type.borrow(stored));
    } else {
        const auto *stored = storage_->item(position, details::scalar_set_item_layout<T>);
        return ItemTraits::read(*static_cast<const typename ItemTraits::stored_type *>(stored));
    }
}

template <typename T> auto Set<T>::const_iterator::operator*() const -> value_type {
    return set_->read_item(*position_);
}

} // namespace hg

namespace hg::details {

template <typename T> inline constexpr bool generic_scalar<Set<T>> = generic_scalar<T>;

} // namespace hg::details
