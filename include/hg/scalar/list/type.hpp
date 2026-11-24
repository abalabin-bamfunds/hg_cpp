#pragma once

#include <hg/scalar/details/value_access.hpp>
#include <hg/scalar/list/details/storage.hpp>
#include <hg/scalar/list/runtime_type.hpp>
#include <hg/scalar/storage_traits.hpp>
#include <hg/scalar/declaration.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <type_traits>
#include <utility>

namespace hg {

template <typename T> class MutableList;

template <typename T> class List {
    using ItemTraits = scalar_storage_traits<T>;
    using Storage = details::scalar_list_storage;
    static constexpr bool has_alternative_item_layouts = details::scalar_storage_supports_alternative_layouts<T>;

  public:
    using item_type = T;
    using value_type = typename ItemTraits::value_type;

    List() = delete;

    std::size_t size() const noexcept { return storage_->items.size(); }
    bool empty() const noexcept { return size() == 0; }

    value_type operator[](std::size_t index) const;

    class const_iterator {
      public:
        const_iterator() noexcept = default;

        using difference_type = std::ptrdiff_t;
        using value_type = std::remove_cvref_t<typename List::value_type>;
        using iterator_category = std::input_iterator_tag;

        decltype(auto) operator*() const { return (*list_)[index_]; }
        const_iterator &operator++() noexcept {
            ++index_;
            return *this;
        }
        void operator++(int) noexcept { ++*this; }
        friend bool operator==(const const_iterator &, const const_iterator &) = default;

      private:
        friend class List;
        const_iterator(const List *list, std::size_t index) noexcept : list_{list}, index_{index} {}

        const List *list_{};
        std::size_t index_{};
    };

    const_iterator begin() const noexcept { return {this, 0}; }
    const_iterator end() const noexcept { return {this, size()}; }

    const ScalarListRuntimeType &runtime_type() const noexcept {
        return *runtime_type_;
    }
    details::ScalarData data() const noexcept { return runtime_type().borrow_view(storage_); }

    friend bool operator==(const List &left, const List &right) {
        if (left.size() != right.size()) {
            return false;
        }

        for (auto i = std::size_t{}; i < left.size(); ++i) {
            if (!ItemTraits::equals(left[i], right[i])) {
                return false;
            }
        }

        return true;
    }

  private:
    template <typename> friend struct scalar_storage_traits;
    template <typename> friend class Scalar;
    friend class MutableList<T>;

    explicit List(details::ScalarData value) noexcept
        : storage_{static_cast<const Storage *>(
              static_cast<const ScalarListRuntimeType &>(value.runtime_type()).view_storage(value))},
          runtime_type_{&static_cast<const ScalarListRuntimeType &>(value.runtime_type())} {}

    const Storage *storage_{};
    const ScalarListRuntimeType *runtime_type_{};
};

template <details::scalar_variable Variable> class List<Variable> {
  public:
    List() = delete;

    using item_type = Variable;
};

template <typename T> struct is_list : std::false_type {};
template <typename T> struct is_list<List<T>> : std::true_type {};

template <typename T> inline constexpr bool is_list_v = is_list<T>::value;

template <typename T> auto List<T>::operator[](std::size_t index) const -> value_type {
    if constexpr (has_alternative_item_layouts) {
        const auto &item_runtime_type = runtime_type().item_runtime_type();
        const auto item_layout = util::runtime_item_layout{item_runtime_type.size(), item_runtime_type.alignment()};
        const auto item = item_runtime_type.borrow(
            storage_->items.get(static_cast<std::uint32_t>(index), item_layout));
        return details::scalar_data_value<T>(item);
    } else {
        return ItemTraits::read(*static_cast<const typename ItemTraits::stored_type *>(storage_->items.get(
            static_cast<std::uint32_t>(index), details::scalar_list_item_layout<T>)));
    }
}

} // namespace hg

namespace hg::details {

template <typename T> inline constexpr bool generic_scalar<List<T>> = generic_scalar<T>;

} // namespace hg::details

template <typename T> struct std::hash<hg::List<T>> {
    std::size_t operator()(const hg::List<T> &value) const {
        return hg::scalar_storage_traits<hg::List<T>>::hash(value);
    }
};

static_assert(sizeof(hg::List<int>) == 2 * sizeof(void *));
