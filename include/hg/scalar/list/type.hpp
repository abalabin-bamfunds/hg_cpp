#pragma once

#include <hg/scalar/details/value_access.hpp>
#include <hg/scalar/storage_traits.hpp>
#include <hg/scalar/declaration.hpp>
#include <hg/util/runtime_bunch.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <type_traits>
#include <utility>

namespace hg {

template <typename T> class MutableList;
class ScalarListRuntimeType;

namespace details {

struct scalar_list_storage {
    static constexpr bool supports_byte_copy_initialization = true;

    util::runtime_contiguous_bunch items;

    void swap(scalar_list_storage &other) noexcept { items.swap(other.items); }
};

template <typename T> inline constexpr util::runtime_item_layout scalar_list_item_layout{
    sizeof(scalar_stored_t<T>), alignof(scalar_stored_t<T>)};

template <bool HasAlternativeItemLayouts> struct list_runtime_type {};

template <> struct list_runtime_type<true> {
    const ScalarListRuntimeType *value{};
};

} // namespace details

template <typename T> class List {
    using ItemTraits = scalar_storage_traits<T>;
    using Storage = details::scalar_list_storage;
    static constexpr bool has_alternative_item_layouts = details::scalar_storage_supports_alternative_layouts<T>;

  public:
    using item_type = T;
    using value_type = typename ItemTraits::value_type;

    List() = delete;

    std::size_t size() const noexcept { return storage_->items.size(); }
    bool empty() const noexcept { return storage_->items.empty(); }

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

    explicit List(const Storage &storage) noexcept requires(!has_alternative_item_layouts) : storage_(&storage) {}
    List(const Storage &storage, const ScalarListRuntimeType &runtime_type) noexcept
        requires(has_alternative_item_layouts)
        : storage_(&storage), runtime_type_{&runtime_type} {}

    const Storage &storage() const noexcept { return *storage_; }
    const void *item_data(std::size_t index) const noexcept {
        return storage_->items.get(static_cast<std::uint32_t>(index), details::scalar_list_item_layout<T>);
    }

    const Storage *storage_{};
#if defined(_MSC_VER)
    [[msvc::no_unique_address]]
#else
    [[no_unique_address]]
#endif
    details::list_runtime_type<has_alternative_item_layouts> runtime_type_{};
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
    if constexpr (details::scalar_storage_supports_alternative_layouts<T>) {
        const auto item = runtime_type_.value->item_runtime_type().borrow(runtime_type_.value->item(storage_, index));
        return details::scalar_data_value<T>(item);
    } else {
        return scalar_storage_traits<T>::read(
            *static_cast<const typename scalar_storage_traits<T>::stored_type *>(item_data(index)));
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

static_assert(sizeof(hg::List<int>) == sizeof(void *));
