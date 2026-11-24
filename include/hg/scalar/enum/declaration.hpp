#pragma once

#include <hg/util/reflection.hpp>

#include <array>
#include <bit>
#include <concepts>
#include <cstdint>
#include <type_traits>

namespace hg {

template <typename E> struct enum_traits;

namespace details {

consteval bool valid_enum_member_name(std::string_view name) {
    return !name.empty() && name.find_first_of("() ") == std::string_view::npos;
}

} // namespace details

// Enum declarations must have a fixed underlying type because conversions can produce unnamed in-range values.
template <auto... Values> struct enum_members {
    static_assert(sizeof...(Values) != 0, "an enum declaration must list at least one enumerator");

    using enum_type = std::common_type_t<decltype(Values)...>;
    static_assert(std::is_enum_v<enum_type>, "enum_members requires enum values");
    static_assert((std::same_as<enum_type, decltype(Values)> && ...), "enum_members values must have one enum type");

    static constexpr auto values = std::array<enum_type, sizeof...(Values)>{Values...};
    static constexpr auto names = std::array<std::string_view, sizeof...(Values)>{util::enum_value_name<Values>()...};
    static_assert((details::valid_enum_member_name(util::enum_value_name<Values>()) && ...),
                  "enum_members values must name declared enumerators");
};

namespace details {

template <typename E>
concept native_enum = std::is_enum_v<E> && requires {
    typename enum_traits<E>::enum_type;
    enum_traits<E>::values;
    enum_traits<E>::names;
} && std::same_as<typename enum_traits<E>::enum_type, E>;

template <typename E>
    requires std::is_enum_v<E>
constexpr std::uint64_t enum_value_bits(E value) noexcept {
    using Underlying = std::underlying_type_t<E>;
    if constexpr (std::same_as<Underlying, bool>) {
        return static_cast<std::uint64_t>(static_cast<Underlying>(value));
    } else {
        using Unsigned = std::make_unsigned_t<Underlying>;
        return static_cast<std::uint64_t>(static_cast<Unsigned>(static_cast<Underlying>(value)));
    }
}

template <native_enum E> constexpr E enum_from_value_bits(std::uint64_t bits) noexcept {
    using Underlying = std::underlying_type_t<E>;
    if constexpr (std::same_as<Underlying, bool>) {
        return static_cast<E>(bits != 0);
    } else {
        using Unsigned = std::make_unsigned_t<Underlying>;
        return static_cast<E>(std::bit_cast<Underlying>(static_cast<Unsigned>(bits)));
    }
}

} // namespace details

} // namespace hg
