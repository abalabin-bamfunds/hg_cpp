#pragma once

#include <chrono>
#include <compare>
#include <concepts>
#include <cstdint>
#include <ratio>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace hg {

class time_of_day_t {
  public:
    constexpr time_of_day_t() noexcept = default;

    template <typename Rep, typename Period>
        requires std::integral<Rep> && (!std::same_as<Rep, bool>) &&
                 (std::ratio_divide<Period, std::micro>::den == 1)
    explicit constexpr time_of_day_t(std::chrono::duration<Rep, Period> value) {
        constexpr auto microseconds_per_day = std::int64_t{86'400'000'000};
        constexpr auto microseconds_per_unit = std::ratio_divide<Period, std::micro>::num;
        constexpr auto maximum_units = (microseconds_per_day - 1) / microseconds_per_unit;
        const auto count = value.count();
        if (std::cmp_less(count, 0) || std::cmp_greater(count, maximum_units)) {
            throw std::out_of_range{"time_of_day_t must be within one day"};
        }
        microseconds_since_midnight_ = static_cast<std::int64_t>(count) * microseconds_per_unit;
    }

    constexpr std::chrono::microseconds time_since_midnight() const noexcept {
        return std::chrono::microseconds{microseconds_since_midnight_};
    }

    auto operator<=>(const time_of_day_t &) const = default;

  private:
    std::int64_t microseconds_since_midnight_{};
};

static_assert(sizeof(time_of_day_t) == sizeof(std::int64_t));

} // namespace hg
