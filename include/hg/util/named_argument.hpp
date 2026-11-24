#pragma once

#include <hg/util/compile_time_string.hpp>

#include <cstddef>
#include <initializer_list>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace hg {
class Literal;
}

namespace literal {
class ScalarLiteralItem;
template <typename Leaf> class Literal;
using ScalarLiteral = Literal<ScalarLiteralItem>;
} // namespace literal

namespace hg::details {

template <util::compile_time_string Name, typename Value> struct named_argument;

template <util::compile_time_string Name, typename Value> struct named_argument {
    static constexpr auto name = Name;

    Value value;
};

template <typename Argument> struct argument_value {
    using type = std::remove_cvref_t<Argument>;
};

template <util::compile_time_string Name, typename Value>
struct argument_value<named_argument<Name, Value>> {
    using type = std::remove_cvref_t<Value>;
};

template <typename Argument>
using argument_value_t = typename argument_value<std::remove_cvref_t<Argument>>::type;

template <util::compile_time_string Name> struct compile_time_name {
    static constexpr auto text = Name;

    // MSVC requires an initialized member when this value is a template argument.
    char marker{};

    [[nodiscard]] auto operator=(std::initializer_list<literal::ScalarLiteral> values)
        -> named_argument<Name, hg::Literal>;
    [[nodiscard]] auto operator=(std::initializer_list<literal::ScalarLiteral> values) const
        -> named_argument<Name, hg::Literal>;

    template <typename Value> [[nodiscard]] constexpr auto operator=(Value &&value) const {
        if constexpr (std::is_array_v<std::remove_reference_t<Value>> &&
                      std::is_same_v<std::remove_cv_t<std::remove_extent_t<std::remove_reference_t<Value>>>, char>) {
            constexpr auto extent = std::extent_v<std::remove_reference_t<Value>>;
            const auto text = std::string_view{value, extent};
            const auto size = !text.empty() && text.back() == '\0' ? text.size() - 1 : text.size();
            return named_argument<Name, std::string>{std::string{text.data(), size}};
        } else {
            return named_argument<Name, std::decay_t<Value>>{std::forward<Value>(value)};
        }
    }
};

template <typename T> struct is_named_argument : std::false_type {};

template <util::compile_time_string Name, typename Value>
struct is_named_argument<named_argument<Name, Value>> : std::true_type {};

template <typename T> inline constexpr bool is_named_argument_v = is_named_argument<std::remove_cvref_t<T>>::value;

template <util::compile_time_string Name, typename T>
inline constexpr bool named_argument_is = [] {
    using Argument = std::remove_cvref_t<T>;

    if constexpr (is_named_argument_v<Argument>) {
        return Argument::name == Name;
    } else {
        return false;
    }
}();

template <util::compile_time_string Name, typename... Arguments>
inline constexpr std::size_t named_argument_count =
    (std::size_t{} + ... + static_cast<std::size_t>(named_argument_is<Name, Arguments>));

template <util::compile_time_string Name, typename First, typename... Rest>
decltype(auto) named_argument_value(First &&first, Rest &&...rest) {
    if constexpr (named_argument_is<Name, First>) {
        return std::forward<First>(first).value;
    } else {
        return named_argument_value<Name>(std::forward<Rest>(rest)...);
    }
}

} // namespace hg::details

namespace hg::literals {

template <util::compile_time_string Name> [[nodiscard]] consteval auto operator""_n() {
    return details::compile_time_name<Name>{};
}

} // namespace hg::literals
