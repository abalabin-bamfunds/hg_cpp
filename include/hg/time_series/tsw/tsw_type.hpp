#pragma once

#include <hg/time_series/details/time_series_properties.hpp>
#include <hg/time_series/details/type_access.hpp>
#include <hg/type/window_period.hpp>

namespace hg {

template <typename Item, WindowPeriodArgument Period, WindowPeriodArgument Minimum = Period, auto... Properties>
struct TSW : details::time_series_type_access<TSW<Item, Period, Minimum, Properties...>> {
  private:
    using ParsedProperties = details::time_series_properties<Properties...>;
    static_assert(ParsedProperties::valid);

  public:
    using item_type = Item;
    static constexpr auto period = static_cast<WindowPeriod>(Period);
    static constexpr auto minimum = static_cast<WindowPeriod>(Minimum);
    static constexpr bool has_explicit_guarantee = ParsedProperties::has_guarantee;
    static constexpr auto guarantee = ParsedProperties::guarantee;
};

namespace details {

template <typename T> struct time_series_window : std::false_type {};

template <typename Item, WindowPeriodArgument Period, WindowPeriodArgument Minimum, auto... Properties>
struct time_series_window<TSW<Item, Period, Minimum, Properties...>> : std::true_type {
    using item_type = Item;
    static constexpr auto period = static_cast<WindowPeriod>(Period);
    static constexpr auto minimum = static_cast<WindowPeriod>(Minimum);
};

template <typename T>
inline constexpr bool is_time_series_window = time_series_window<std::remove_cv_t<T>>::value;

} // namespace details

} // namespace hg

#include <hg/type/details/time_series_window_type_traits.hpp>
