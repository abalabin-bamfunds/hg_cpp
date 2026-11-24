#pragma once

#include <array>
#include <cstddef>
#include <initializer_list>
#include <memory>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>

namespace hg::util {

namespace detail {

inline constexpr std::size_t maximum_aggregate_members = 32;

struct aggregate_argument {
    template <typename T> operator T() const noexcept;
};

template <typename T, std::size_t... Index> consteval bool aggregate_initializable(std::index_sequence<Index...>) {
    return requires { T{(static_cast<void>(Index), aggregate_argument{})...}; };
}

template <typename T, std::size_t Count = maximum_aggregate_members + 1>
consteval std::size_t count_aggregate_members() {
    if constexpr (aggregate_initializable<T>(std::make_index_sequence<Count>{})) {
        return Count;
    } else if constexpr (Count > 0) {
        return count_aggregate_members<T, Count - 1>();
    } else {
        return 0;
    }
}

template <std::size_t Count> struct aggregate_tie;

template <> struct aggregate_tie<0> {
    template <typename T> static constexpr auto apply(T &) noexcept { return std::tuple{}; }
};

#define HG_DETAIL_AGGREGATE_TIE(Count, ...)                                                                            \
    template <> struct aggregate_tie<Count> {                                                                          \
        template <typename T> static constexpr auto apply(T &value) noexcept {                                         \
            auto &[__VA_ARGS__] = value;                                                                               \
            return std::tie(__VA_ARGS__);                                                                              \
        }                                                                                                              \
    };

#define HG_DETAIL_MEMBERS_1 m0
#define HG_DETAIL_MEMBERS_2 HG_DETAIL_MEMBERS_1, m1
#define HG_DETAIL_MEMBERS_3 HG_DETAIL_MEMBERS_2, m2
#define HG_DETAIL_MEMBERS_4 HG_DETAIL_MEMBERS_3, m3
#define HG_DETAIL_MEMBERS_5 HG_DETAIL_MEMBERS_4, m4
#define HG_DETAIL_MEMBERS_6 HG_DETAIL_MEMBERS_5, m5
#define HG_DETAIL_MEMBERS_7 HG_DETAIL_MEMBERS_6, m6
#define HG_DETAIL_MEMBERS_8 HG_DETAIL_MEMBERS_7, m7
#define HG_DETAIL_MEMBERS_9 HG_DETAIL_MEMBERS_8, m8
#define HG_DETAIL_MEMBERS_10 HG_DETAIL_MEMBERS_9, m9
#define HG_DETAIL_MEMBERS_11 HG_DETAIL_MEMBERS_10, m10
#define HG_DETAIL_MEMBERS_12 HG_DETAIL_MEMBERS_11, m11
#define HG_DETAIL_MEMBERS_13 HG_DETAIL_MEMBERS_12, m12
#define HG_DETAIL_MEMBERS_14 HG_DETAIL_MEMBERS_13, m13
#define HG_DETAIL_MEMBERS_15 HG_DETAIL_MEMBERS_14, m14
#define HG_DETAIL_MEMBERS_16 HG_DETAIL_MEMBERS_15, m15
#define HG_DETAIL_MEMBERS_17 HG_DETAIL_MEMBERS_16, m16
#define HG_DETAIL_MEMBERS_18 HG_DETAIL_MEMBERS_17, m17
#define HG_DETAIL_MEMBERS_19 HG_DETAIL_MEMBERS_18, m18
#define HG_DETAIL_MEMBERS_20 HG_DETAIL_MEMBERS_19, m19
#define HG_DETAIL_MEMBERS_21 HG_DETAIL_MEMBERS_20, m20
#define HG_DETAIL_MEMBERS_22 HG_DETAIL_MEMBERS_21, m21
#define HG_DETAIL_MEMBERS_23 HG_DETAIL_MEMBERS_22, m22
#define HG_DETAIL_MEMBERS_24 HG_DETAIL_MEMBERS_23, m23
#define HG_DETAIL_MEMBERS_25 HG_DETAIL_MEMBERS_24, m24
#define HG_DETAIL_MEMBERS_26 HG_DETAIL_MEMBERS_25, m25
#define HG_DETAIL_MEMBERS_27 HG_DETAIL_MEMBERS_26, m26
#define HG_DETAIL_MEMBERS_28 HG_DETAIL_MEMBERS_27, m27
#define HG_DETAIL_MEMBERS_29 HG_DETAIL_MEMBERS_28, m28
#define HG_DETAIL_MEMBERS_30 HG_DETAIL_MEMBERS_29, m29
#define HG_DETAIL_MEMBERS_31 HG_DETAIL_MEMBERS_30, m30
#define HG_DETAIL_MEMBERS_32 HG_DETAIL_MEMBERS_31, m31

HG_DETAIL_AGGREGATE_TIE(1, HG_DETAIL_MEMBERS_1)
HG_DETAIL_AGGREGATE_TIE(2, HG_DETAIL_MEMBERS_2)
HG_DETAIL_AGGREGATE_TIE(3, HG_DETAIL_MEMBERS_3)
HG_DETAIL_AGGREGATE_TIE(4, HG_DETAIL_MEMBERS_4)
HG_DETAIL_AGGREGATE_TIE(5, HG_DETAIL_MEMBERS_5)
HG_DETAIL_AGGREGATE_TIE(6, HG_DETAIL_MEMBERS_6)
HG_DETAIL_AGGREGATE_TIE(7, HG_DETAIL_MEMBERS_7)
HG_DETAIL_AGGREGATE_TIE(8, HG_DETAIL_MEMBERS_8)
HG_DETAIL_AGGREGATE_TIE(9, HG_DETAIL_MEMBERS_9)
HG_DETAIL_AGGREGATE_TIE(10, HG_DETAIL_MEMBERS_10)
HG_DETAIL_AGGREGATE_TIE(11, HG_DETAIL_MEMBERS_11)
HG_DETAIL_AGGREGATE_TIE(12, HG_DETAIL_MEMBERS_12)
HG_DETAIL_AGGREGATE_TIE(13, HG_DETAIL_MEMBERS_13)
HG_DETAIL_AGGREGATE_TIE(14, HG_DETAIL_MEMBERS_14)
HG_DETAIL_AGGREGATE_TIE(15, HG_DETAIL_MEMBERS_15)
HG_DETAIL_AGGREGATE_TIE(16, HG_DETAIL_MEMBERS_16)
HG_DETAIL_AGGREGATE_TIE(17, HG_DETAIL_MEMBERS_17)
HG_DETAIL_AGGREGATE_TIE(18, HG_DETAIL_MEMBERS_18)
HG_DETAIL_AGGREGATE_TIE(19, HG_DETAIL_MEMBERS_19)
HG_DETAIL_AGGREGATE_TIE(20, HG_DETAIL_MEMBERS_20)
HG_DETAIL_AGGREGATE_TIE(21, HG_DETAIL_MEMBERS_21)
HG_DETAIL_AGGREGATE_TIE(22, HG_DETAIL_MEMBERS_22)
HG_DETAIL_AGGREGATE_TIE(23, HG_DETAIL_MEMBERS_23)
HG_DETAIL_AGGREGATE_TIE(24, HG_DETAIL_MEMBERS_24)
HG_DETAIL_AGGREGATE_TIE(25, HG_DETAIL_MEMBERS_25)
HG_DETAIL_AGGREGATE_TIE(26, HG_DETAIL_MEMBERS_26)
HG_DETAIL_AGGREGATE_TIE(27, HG_DETAIL_MEMBERS_27)
HG_DETAIL_AGGREGATE_TIE(28, HG_DETAIL_MEMBERS_28)
HG_DETAIL_AGGREGATE_TIE(29, HG_DETAIL_MEMBERS_29)
HG_DETAIL_AGGREGATE_TIE(30, HG_DETAIL_MEMBERS_30)
HG_DETAIL_AGGREGATE_TIE(31, HG_DETAIL_MEMBERS_31)
HG_DETAIL_AGGREGATE_TIE(32, HG_DETAIL_MEMBERS_32)

#undef HG_DETAIL_AGGREGATE_TIE
#undef HG_DETAIL_MEMBERS_32
#undef HG_DETAIL_MEMBERS_31
#undef HG_DETAIL_MEMBERS_30
#undef HG_DETAIL_MEMBERS_29
#undef HG_DETAIL_MEMBERS_28
#undef HG_DETAIL_MEMBERS_27
#undef HG_DETAIL_MEMBERS_26
#undef HG_DETAIL_MEMBERS_25
#undef HG_DETAIL_MEMBERS_24
#undef HG_DETAIL_MEMBERS_23
#undef HG_DETAIL_MEMBERS_22
#undef HG_DETAIL_MEMBERS_21
#undef HG_DETAIL_MEMBERS_20
#undef HG_DETAIL_MEMBERS_19
#undef HG_DETAIL_MEMBERS_18
#undef HG_DETAIL_MEMBERS_17
#undef HG_DETAIL_MEMBERS_16
#undef HG_DETAIL_MEMBERS_15
#undef HG_DETAIL_MEMBERS_14
#undef HG_DETAIL_MEMBERS_13
#undef HG_DETAIL_MEMBERS_12
#undef HG_DETAIL_MEMBERS_11
#undef HG_DETAIL_MEMBERS_10
#undef HG_DETAIL_MEMBERS_9
#undef HG_DETAIL_MEMBERS_8
#undef HG_DETAIL_MEMBERS_7
#undef HG_DETAIL_MEMBERS_6
#undef HG_DETAIL_MEMBERS_5
#undef HG_DETAIL_MEMBERS_4
#undef HG_DETAIL_MEMBERS_3
#undef HG_DETAIL_MEMBERS_2
#undef HG_DETAIL_MEMBERS_1

template <typename T> union reflected_aggregate_storage {
    constexpr reflected_aggregate_storage() noexcept : empty{} {}
    constexpr ~reflected_aggregate_storage() noexcept {}

    std::byte empty;
    T value;
};

template <typename T> inline constexpr reflected_aggregate_storage<T> reflected_aggregate;

// A compiler signature retains the member name when the member pointer is a
// non-type template argument.
template <typename T> struct pointer_value {
    const T *pointer;
};

template <std::size_t Index, typename T> consteval auto aggregate_member_pointer() {
    auto members = aggregate_tie<count_aggregate_members<T>()>::apply(reflected_aggregate<T>.value);
    using Member = std::remove_reference_t<decltype(std::get<Index>(members))>;

    return pointer_value<Member>{std::addressof(std::get<Index>(members))};
}

template <auto Value> consteval std::string_view value_signature() {
#if defined(_MSC_VER)
    return __FUNCSIG__;
#else
    return __PRETTY_FUNCTION__;
#endif
}

template <typename T> consteval std::string_view type_signature() {
#if defined(_MSC_VER)
    return __FUNCSIG__;
#else
    return __PRETTY_FUNCTION__;
#endif
}

consteval bool identifier_character(char value) {
    return value == '_' || (value >= '0' && value <= '9') || (value >= 'A' && value <= 'Z') ||
           (value >= 'a' && value <= 'z');
}

template <auto Pointer> consteval std::string_view reflected_member_name() {
    constexpr auto signature = value_signature<Pointer>();
    constexpr auto marker = std::string_view{"reflected_aggregate"};

    constexpr auto marker_position = signature.find(marker);

#if defined(_MSC_VER)
    constexpr auto pointer_access = signature.find("->", marker_position);
    constexpr auto member_access =
        pointer_access == std::string_view::npos ? signature.find('.', marker_position) : pointer_access + 1;
    auto end = signature.rfind(">(void)");
#else
    constexpr auto member_access = signature.find('.', marker_position);
    auto end = signature.find(';', member_access);
    if (end == std::string_view::npos) {
        end = signature.rfind(']');
    }
#endif

    while (end > member_access && !identifier_character(signature[end - 1])) {
        --end;
    }

    auto begin = end;
    while (begin > member_access && identifier_character(signature[begin - 1])) {
        --begin;
    }

    return signature.substr(begin, end - begin);
}

template <std::size_t Index, typename T> consteval std::string_view aggregate_member_name() {
    return reflected_member_name<aggregate_member_pointer<Index, T>()>();
}

template <typename T, std::size_t... Index> consteval auto aggregate_member_names_impl(std::index_sequence<Index...>) {
    return std::array<std::string_view, sizeof...(Index)>{aggregate_member_name<Index, T>()...};
}

} // namespace detail

template <typename T>
inline constexpr std::size_t aggregate_member_count = [] {
    static_assert(std::is_aggregate_v<T>, "aggregate reflection requires an aggregate type");

    constexpr std::size_t count = detail::count_aggregate_members<T>();
    static_assert(count <= detail::maximum_aggregate_members, "aggregate reflection supports at most 32 members");

    return count;
}();

template <std::size_t Index, typename T>
using aggregate_member_type = std::remove_reference_t<std::tuple_element_t<
    Index, decltype(detail::aggregate_tie<aggregate_member_count<T>>::apply(std::declval<T &>()))>>;

template <typename T> constexpr auto aggregate_members(T &value) noexcept {
    return detail::aggregate_tie<aggregate_member_count<std::remove_cv_t<T>>>::apply(value);
}

template <typename T>
inline constexpr auto aggregate_member_names =
    detail::aggregate_member_names_impl<T>(std::make_index_sequence<aggregate_member_count<T>>{});

template <typename T> consteval std::string_view type_name() {
    constexpr std::string_view signature = detail::type_signature<T>();

#if defined(_MSC_VER)
    constexpr std::string_view prefix = "type_signature<";
    const std::size_t begin = signature.find(prefix) + prefix.size();
    const std::size_t end = signature.rfind(">(void)");
#else
    constexpr std::string_view prefix = "T = ";
    const std::size_t begin = signature.find(prefix) + prefix.size();
    const std::size_t semicolon = signature.find(';', begin);
    const std::size_t bracket = signature.find(']', begin);
    const std::size_t end = semicolon == std::string_view::npos ? bracket : semicolon;
#endif

    std::string_view name = signature.substr(begin, end - begin);

    for (const std::string_view keyword : {"class ", "struct ", "enum "}) {
        if (name.starts_with(keyword)) {
            name.remove_prefix(keyword.size());
            break;
        }
    }

    return name;
}

template <typename T> consteval std::string_view unqualified_type_name() {
    std::string_view name = type_name<T>();

    const std::size_t template_arguments = name.find('<');
    if (template_arguments != std::string_view::npos) {
        name = name.substr(0, template_arguments);
    }

    const std::size_t namespace_separator = name.rfind("::");
    if (namespace_separator != std::string_view::npos) {
        name.remove_prefix(namespace_separator + 2);
    }

    return name;
}

template <auto Value> consteval std::string_view enum_value_name() {
    constexpr auto signature = detail::value_signature<Value>();
#if defined(_MSC_VER)
    constexpr auto begin_marker = std::string_view{"value_signature<"};
    constexpr auto begin = signature.find(begin_marker) + begin_marker.size();
    constexpr auto end = signature.find(">(void)", begin);
#else
    constexpr auto begin_marker = std::string_view{"Value = "};
    constexpr auto begin = signature.find(begin_marker) + begin_marker.size();
    constexpr auto semicolon = signature.find(';', begin);
    constexpr auto bracket = signature.find(']', begin);
    constexpr auto end = semicolon == std::string_view::npos ? bracket : semicolon;
#endif

    auto name = signature.substr(begin, end - begin);
    const auto scope = name.rfind("::");
    if (scope != std::string_view::npos) {
        name.remove_prefix(scope + 2);
    }

    return name;
}

template <auto Function> consteval std::string_view function_name() {
    static_assert(std::is_pointer_v<decltype(Function)> &&
                  std::is_function_v<std::remove_pointer_t<decltype(Function)>>);

    constexpr auto signature = detail::value_signature<Function>();

#if defined(_MSC_VER)
    constexpr auto prefix = std::string_view{"value_signature<"};
    const auto begin = signature.find(prefix) + prefix.size();
    const auto end = signature.rfind(">(void)");
#else
    constexpr auto prefix = std::string_view{"Value = "};
    const auto begin = signature.find(prefix) + prefix.size();
    const auto semicolon = signature.find(';', begin);
    const auto bracket = signature.find(']', begin);
    const auto end = semicolon == std::string_view::npos ? bracket : semicolon;
#endif

    auto name = signature.substr(begin, end - begin);
    if (name.starts_with('&')) {
        name.remove_prefix(1);
    }

#if defined(_MSC_VER)
    const auto parameter_list = name.find('(');
    if (parameter_list != std::string_view::npos) {
        name = name.substr(0, parameter_list);
    }
#endif

    const auto namespace_separator = name.rfind("::");
    if (namespace_separator != std::string_view::npos) {
        name.remove_prefix(namespace_separator + 2);
    }

    const auto declaration_prefix = name.rfind(' ');
    if (declaration_prefix != std::string_view::npos) {
        name.remove_prefix(declaration_prefix + 1);
    }

    return name;
}

} // namespace hg::util
