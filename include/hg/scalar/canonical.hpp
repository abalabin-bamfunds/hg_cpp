#pragma once

#include <hg/scalar/builtins.hpp>
#include <hg/scalar/enum/declaration.hpp>
#include <hg/scalar/struct/declaration.hpp>

#include <array>
#include <chrono>
#include <concepts>
#include <cstdint>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace hg {

template <typename T> class List;

namespace details {

template <typename T> struct array_traits {
    static constexpr bool is_array = false;
};

template <typename T, std::size_t Size> struct array_traits<std::array<T, Size>> {
    static constexpr bool is_array = true;
    using type = T;
};

template <typename T> struct chrono_duration_traits {
    static constexpr bool is_duration = false;
};

template <typename Rep, typename Period> struct chrono_duration_traits<std::chrono::duration<Rep, Period>> {
    static constexpr bool is_duration = true;
    using rep = Rep;
    using period = Period;
};

template <typename T>
concept canonical_integer_source =
    std::integral<std::remove_cvref_t<T>> && !std::same_as<std::remove_cvref_t<T>, bool> &&
    !std::same_as<std::remove_cvref_t<T>, char> && !std::same_as<std::remove_cvref_t<T>, signed char> &&
    !std::same_as<std::remove_cvref_t<T>, unsigned char> &&
    (std::numeric_limits<std::remove_cvref_t<T>>::digits <= std::numeric_limits<std::int64_t>::digits);

template <typename T>
concept canonical_boolean_source = std::same_as<std::remove_cvref_t<T>, bool>;

template <typename T>
concept canonical_duration_source = [] {
    using Duration = std::remove_cvref_t<T>;
    if constexpr (!chrono_duration_traits<Duration>::is_duration || std::same_as<Duration, timedelta_t>) {
        return false;
    } else {
        using Rep = typename chrono_duration_traits<Duration>::rep;
        using Period = typename chrono_duration_traits<Duration>::period;
        if constexpr (!std::integral<Rep> || std::same_as<Rep, bool> || 1'000'000 % Period::den != 0) {
            return false;
        } else {
            constexpr auto microseconds_per_period = 1'000'000 / Period::den;
            return Period::num <= std::numeric_limits<std::intmax_t>::max() / microseconds_per_period;
        }
    }
}();

template <typename T>
concept canonical_exact_source =
    std::same_as<std::remove_cvref_t<T>, byte> ||
    std::same_as<std::remove_cvref_t<T>, date_t> ||
    std::same_as<std::remove_cvref_t<T>, time_of_day_t> ||
    std::same_as<std::remove_cvref_t<T>, date_time_t> ||
    std::same_as<std::remove_cvref_t<T>, timedelta_t> ||
    std::same_as<std::remove_cvref_t<T>, symbol>;

template <typename T> struct is_character_string : std::false_type {};

template <typename Traits, typename Allocator>
struct is_character_string<std::basic_string<char, Traits, Allocator>> : std::true_type {};

template <typename T> struct is_byte_span : std::false_type {};

template <typename Element, std::size_t Extent>
struct is_byte_span<std::span<Element, Extent>> : std::bool_constant<std::same_as<std::remove_cv_t<Element>, byte>> {};

template <typename T> concept canonical_bytes_source = is_byte_span<std::remove_cvref_t<T>>::value;

template <typename T>
concept canonical_string_source =
    std::same_as<std::remove_cvref_t<T>, std::string_view> || is_character_string<std::remove_cvref_t<T>>::value ||
    (std::is_array_v<std::remove_reference_t<T>> &&
     std::same_as<std::remove_cv_t<std::remove_extent_t<std::remove_reference_t<T>>>, char>);

template <typename T> struct canonical_scalar;

template <canonical_integer_source T> struct canonical_scalar<T> {
    using type = std::int64_t;
};

template <canonical_boolean_source T> struct canonical_scalar<T> {
    using type = bool;
};

template <canonical_duration_source T> struct canonical_scalar<T> {
    using type = timedelta_t;
};

template <canonical_exact_source T> struct canonical_scalar<T> {
    using type = std::remove_cvref_t<T>;
};

template <canonical_bytes_source T> struct canonical_scalar<T> {
    using type = bytes;
};

template <canonical_string_source T> struct canonical_scalar<T> {
    using type = string;
};

template <typename T>
    requires std::same_as<std::remove_cvref_t<T>, float> || std::same_as<std::remove_cvref_t<T>, double>
struct canonical_scalar<T> {
    using type = std::remove_cvref_t<T>;
};

template <typename T>
    requires (!array_traits<std::remove_cvref_t<T>>::is_array) && native_struct<std::remove_cvref_t<T>>
struct canonical_scalar<T> {
    using type = std::remove_cvref_t<T>;
};

template <typename T>
    requires native_enum<std::remove_cvref_t<T>>
struct canonical_scalar<T> {
    using type = std::remove_cvref_t<T>;
};

template <typename T>
    requires requires {
        typename canonical_scalar<typename array_traits<std::remove_cvref_t<T>>::type>::type;
    }
struct canonical_scalar<T> {
    using type = List<typename canonical_scalar<typename array_traits<std::remove_cvref_t<T>>::type>::type>;
};

} // namespace details

template <typename T> using canonical_scalar_t = typename details::canonical_scalar<T>::type;

template <typename T>
concept scalar_source = requires { typename canonical_scalar_t<T>; };

namespace details {

template <typename T, bool = scalar_source<T>> struct canonical_scalar_type {
    using type = std::remove_cvref_t<T>;
};

template <typename T> struct canonical_scalar_type<T, true> {
    using type = canonical_scalar_t<T>;
};

template <typename T> using canonical_scalar_type_t = typename canonical_scalar_type<T>::type;

template <typename Target, typename Source>
    requires std::constructible_from<std::remove_cvref_t<Target>, Source>
constexpr auto scalar_api_value(Source &&source)
    noexcept(std::is_nothrow_constructible_v<std::remove_cvref_t<Target>, Source>) {
    return std::remove_cvref_t<Target>(std::forward<Source>(source));
}

} // namespace details

template <typename Target, typename Source>
concept scalar_source_for = std::same_as<std::remove_cvref_t<Source>, Target> ||
                            (scalar_source<Source> && std::same_as<canonical_scalar_t<Source>, Target>);

template <details::canonical_integer_source T> constexpr std::int64_t canonical_scalar(T value) noexcept {
    return static_cast<std::int64_t>(value);
}

template <details::canonical_boolean_source T> constexpr bool canonical_scalar(T value) noexcept {
    return value;
}

template <details::canonical_duration_source T> constexpr timedelta_t canonical_scalar(T value) {
    using Duration = std::remove_cvref_t<T>;
    using Rep = typename details::chrono_duration_traits<Duration>::rep;
    using Period = typename details::chrono_duration_traits<Duration>::period;
    constexpr auto factor = Period::num * (1'000'000 / Period::den);
    constexpr auto maximum = std::numeric_limits<i64>::max() / factor;
    constexpr auto minimum = std::numeric_limits<i64>::min() / factor;
    const auto count = value.count();
    auto outside_range = count > maximum;
    if constexpr (std::signed_integral<Rep>) {
        outside_range = outside_range || count < minimum;
    }
    if (outside_range) {
        throw std::overflow_error{"chrono duration is outside the timedelta_t range"};
    }
    return timedelta_t{static_cast<i64>(count) * factor};
}

template <details::canonical_exact_source T>
constexpr std::remove_cvref_t<T> canonical_scalar(T value) noexcept {
    return value;
}

template <details::canonical_bytes_source T>
constexpr std::span<const byte> canonical_scalar(const T &value) noexcept {
    return value;
}

template <details::canonical_string_source T>
constexpr std::string_view canonical_scalar(const T &value) noexcept {
    return std::string_view{value};
}

template <typename T, std::size_t Size>
constexpr const std::array<T, Size> &canonical_scalar(const std::array<T, Size> &value) noexcept {
    return value;
}

constexpr date_time_t canonical_scalar(date_time_t value) noexcept {
    return value;
}

template <details::native_enum T> constexpr T canonical_scalar(T value) noexcept { return value; }

template <std::same_as<float> T> constexpr float canonical_scalar(T value) noexcept {
    return value;
}

template <std::same_as<double> T> constexpr double canonical_scalar(T value) noexcept {
    return value;
}

template <typename T>
    requires (!details::array_traits<std::remove_cvref_t<T>>::is_array) &&
             native_struct<std::remove_cvref_t<T>>
constexpr decltype(auto) canonical_scalar(T &&value) noexcept {
    return std::forward<T>(value);
}

template <typename Target, typename Source>
    requires scalar_source_for<Target, Source>
constexpr decltype(auto) scalar_source_value(Source &&source)
    noexcept([] {
        if constexpr (std::same_as<std::remove_cvref_t<Source>, Target>) {
            return true;
        } else {
            return noexcept(canonical_scalar(std::declval<Source>()));
        }
    }()) {
    if constexpr (std::same_as<std::remove_cvref_t<Source>, Target>) {
        return std::forward<Source>(source);
    } else {
        return canonical_scalar(std::forward<Source>(source));
    }
}

} // namespace hg
