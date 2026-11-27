#pragma once

#include <hg/graph/variadic_parameter.hpp>
#include <hg/node/input_property_types.hpp>

#include <concepts>
#include <cstddef>
#include <string_view>
#include <type_traits>

namespace hg::details {

template <typename T> struct is_compile_time_name : std::false_type {};

template <util::compile_time_string Text> struct is_compile_time_name<compile_time_name<Text>> : std::true_type {
    static constexpr std::string_view text = Text.view();
};

template <typename T>
inline constexpr bool is_activity = std::same_as<std::remove_cv_t<T>, InputActivity> ||
                                    std::same_as<std::remove_cv_t<T>, PassiveActivity>;

template <typename T>
inline constexpr bool is_validity = std::same_as<std::remove_cv_t<T>, InputValidity> ||
                                    std::same_as<std::remove_cv_t<T>, Optionality>;

template <typename T> inline constexpr bool is_valid_items = std::same_as<std::remove_cv_t<T>, ValidItems>;

template <typename T> inline constexpr bool is_name = is_compile_time_name<std::remove_cv_t<T>>::value;

template <typename T> inline constexpr bool is_dynamic_binding = std::same_as<std::remove_cv_t<T>, DynamicBinding>;

template <typename T> inline constexpr bool is_dynamic_activity = std::same_as<std::remove_cv_t<T>, DynamicActivity>;

template <typename T> inline constexpr bool is_context = std::same_as<std::remove_cv_t<T>, ContextParameter>;

template <typename T> inline constexpr bool is_variadic_mode = std::same_as<std::remove_cv_t<T>, VariadicMode>;

template <auto Property>
consteval void apply_input_property(InputActivity &activity, InputValidity &validity, bool &dynamic_binding,
                                    bool &dynamic_activity, bool &context, bool &valid_items,
                                    std::string_view &name) {
    using PropertyType = decltype(Property);

    if constexpr (is_activity<PropertyType>) {
        activity = Property;
    } else if constexpr (is_validity<PropertyType>) {
        validity = Property;
    } else if constexpr (is_dynamic_binding<PropertyType>) {
        dynamic_binding = true;
    } else if constexpr (is_dynamic_activity<PropertyType>) {
        dynamic_activity = true;
    } else if constexpr (is_context<PropertyType>) {
        context = true;
    } else if constexpr (is_valid_items<PropertyType>) {
        valid_items = true;
    } else if constexpr (is_name<PropertyType>) {
        name = is_compile_time_name<std::remove_cv_t<PropertyType>>::text;
    }
}

template <bool AllowVariadic, auto... Properties> struct basic_input_properties {
    static_assert((... && (is_activity<decltype(Properties)> || is_validity<decltype(Properties)> ||
                           is_dynamic_binding<decltype(Properties)> || is_dynamic_activity<decltype(Properties)> ||
                           is_name<decltype(Properties)> || is_context<decltype(Properties)> ||
                           is_valid_items<decltype(Properties)> ||
                           (AllowVariadic && is_variadic_mode<decltype(Properties)>))),
                  "unsupported input property");
    static_assert((std::size_t{} + ... + static_cast<std::size_t>(is_activity<decltype(Properties)>)) <= 1,
                  "an input can have only one activity property");
    static_assert((std::size_t{} + ... + static_cast<std::size_t>(is_validity<decltype(Properties)>)) <= 1,
                  "an input can have only one validity property");
    static_assert((std::size_t{} + ... + static_cast<std::size_t>(is_name<decltype(Properties)>)) <= 1,
                  "an input can have only one name property");
    static_assert((std::size_t{} + ... + static_cast<std::size_t>(is_dynamic_binding<decltype(Properties)>)) <= 1,
                  "an input can have only one dynamic_binding property");
    static_assert((std::size_t{} + ... + static_cast<std::size_t>(is_dynamic_activity<decltype(Properties)>)) <= 1,
                  "an input can have only one dynamic_activity property");
    static_assert((std::size_t{} + ... + static_cast<std::size_t>(is_context<decltype(Properties)>)) <= 1,
                  "an input can have only one context property");
    static_assert((std::size_t{} + ... + static_cast<std::size_t>(is_valid_items<decltype(Properties)>)) <= 1,
                  "an input can have only one valid_items property");
    static_assert((std::size_t{} + ... + static_cast<std::size_t>(is_variadic_mode<decltype(Properties)>)) <= 1,
                  "an input can have only one variadic property");
    static_assert(!(false || ... || is_context<decltype(Properties)>) ||
                      !(false || ... || is_dynamic_binding<decltype(Properties)>),
                  "a context input cannot use dynamic_binding");
    static_assert(!(false || ... || is_dynamic_binding<decltype(Properties)>) ||
                      !(false || ... || is_dynamic_activity<decltype(Properties)>),
                  "a dynamic_binding input cannot use dynamic_activity");
    static_assert(!(false || ... || is_context<decltype(Properties)>) ||
                      !(false || ... || is_variadic_mode<decltype(Properties)>),
                  "a context input cannot be variadic");

    static constexpr bool valid = true;

  private:
    struct values {
        InputActivity activity{active};
        InputValidity validity{required};
        bool dynamic_binding{};
        bool dynamic_activity{};
        bool context{};
        bool valid_items{};
        std::string_view name;
    };

    static consteval values parse() {
        values result;
        (apply_input_property<Properties>(result.activity, result.validity, result.dynamic_binding,
                                          result.dynamic_activity, result.context, result.valid_items, result.name),
         ...);

        return result;
    }

    static constexpr values parsed = parse();

  public:
    static constexpr InputActivity activity = parsed.activity;
    static constexpr InputValidity validity = parsed.validity;
    static constexpr bool dynamic_binding = parsed.dynamic_binding;
    static constexpr bool dynamic_activity = parsed.dynamic_activity;
    static constexpr bool context = parsed.context;
    static constexpr bool valid_items = parsed.valid_items;
    static constexpr std::string_view name = parsed.name;
};

template <auto... Properties> using input_properties = basic_input_properties<false, Properties...>;

template <auto... Properties> struct wiring_point_properties {
    static_assert((... && (is_name<decltype(Properties)> || is_validity<decltype(Properties)> ||
                           is_context<decltype(Properties)> || is_valid_items<decltype(Properties)> ||
                           is_variadic_mode<decltype(Properties)>)),
                  "unsupported wiring point property");
    static_assert((... && []<auto Property> {
        if constexpr (is_validity<decltype(Property)>) {
            return InputValidity{Property} != InputValidity::all_valid;
        } else {
            return true;
        }
    }.template operator()<Properties>()),
                  "all_valid is an input requirement and cannot annotate a wiring point");
    static_assert((std::size_t{} + ... + static_cast<std::size_t>(is_name<decltype(Properties)>)) <= 1,
                  "a wiring point can have only one name property");
    static_assert((std::size_t{} + ... + static_cast<std::size_t>(is_validity<decltype(Properties)>)) <= 1,
                  "a wiring point can have only one validity property");
    static_assert((std::size_t{} + ... + static_cast<std::size_t>(is_context<decltype(Properties)>)) <= 1,
                  "a wiring point can have only one context property");
    static_assert((std::size_t{} + ... + static_cast<std::size_t>(is_valid_items<decltype(Properties)>)) <= 1,
                  "a wiring point can have only one valid_items property");
    static_assert((std::size_t{} + ... + static_cast<std::size_t>(is_variadic_mode<decltype(Properties)>)) <= 1,
                  "a wiring point can have only one variadic property");
    static_assert(!(false || ... || is_context<decltype(Properties)>) ||
                      !(false || ... || is_variadic_mode<decltype(Properties)>),
                  "a context wiring point cannot be variadic");

    static constexpr std::string_view name = [] {
        auto result = std::string_view{};
        (([&] {
             if constexpr (is_name<decltype(Properties)>) {
                 result = is_compile_time_name<std::remove_cv_t<decltype(Properties)>>::text;
             }
         }()),
         ...);
        return result;
    }();
    static constexpr bool context = (false || ... || is_context<decltype(Properties)>);
    static constexpr bool valid_items = (false || ... || is_valid_items<decltype(Properties)>);
    static constexpr auto variadic_mode = hg::details::variadic_mode<Properties...>();
    static constexpr InputValidity validity = [] {
        auto result = InputValidity{required};
        (([&] {
             if constexpr (is_validity<decltype(Properties)>) {
                 result = InputValidity{Properties};
             }
         }()),
         ...);
        return result;
    }();
};

} // namespace hg::details
