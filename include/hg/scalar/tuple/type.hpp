#pragma once

#include <hg/scalar/data.hpp>

#include <cstddef>
#include <tuple>
#include <type_traits>

namespace hg {

template <typename T> struct scalar_storage_traits;
template <typename... Items> class Tuple;

namespace details {

template <typename... Items> const ScalarData &scalar_data(const Tuple<Items...> &value) noexcept;

} // namespace details

template <typename... Items> class Tuple {
  public:
    Tuple() = delete;

    static constexpr std::size_t size = sizeof...(Items);
    template <std::size_t Index> using item_type = std::tuple_element_t<Index, std::tuple<Items...>>;

    template <std::size_t Index> auto get() const -> typename scalar_storage_traits<item_type<Index>>::value_type;
    const ScalarData &data() const noexcept { return value_; }
    using scalar_type = Tuple<Items...>;

  private:
    template <typename> friend struct scalar_storage_traits;

    explicit Tuple(ScalarData value) noexcept : value_{value} {}

    ScalarData value_;
};

template <typename T> struct is_tuple_scalar : std::false_type {};
template <typename... Items> struct is_tuple_scalar<Tuple<Items...>> : std::true_type {};
template <typename T> inline constexpr bool is_tuple_scalar_v = is_tuple_scalar<std::remove_cvref_t<T>>::value;

} // namespace hg
