#pragma once

#include <hg/schema/reflection.hpp>
#include <hg/type/schema.hpp>
#include <hg/util/reflection.hpp>
#include <hg/util/static_storage.hpp>

#include <string>
#include <string_view>
#include <cstddef>
#include <concepts>
#include <cctype>
#include <memory>

namespace hg::details {

HG_EXPORT std::string normalize_schema_qualified_name(std::string_view name);

consteval bool is_local_cpp_type_name(std::string_view name) {
    const auto is_lambda_boundary = [](char character) {
        return character == ':' || character == '<' || character == ' ' || character == '\t' || character == '\n' ||
               character == '\r' || character == '\f' || character == '\v';
    };
    auto quote = char{};
    auto escaped = false;
    auto scope_last = char{};
    auto scope_has_msvc_local_marker = false;
    for (auto index = std::size_t{}; index < name.size(); ++index) {
        const auto character = name[index];
        if (quote != char{}) {
            if (escaped) {
                escaped = false;
            } else if (character == '\\') {
                escaped = true;
            } else if (character == quote) {
                quote = char{};
            }
            continue;
        }

        if (character == '"') {
            quote = character;
            continue;
        }
        if (character == '\'' && !scope_has_msvc_local_marker) {
            quote = character;
            continue;
        }

        const auto suffix = name.substr(index);
        if (suffix.starts_with("(anonymous namespace)") || suffix.starts_with("{anonymous}") ||
            suffix.starts_with("anonymous-namespace") || suffix.starts_with("{lambda(") ||
            suffix.starts_with("(lambda at ")) {
            return true;
        }

        if (suffix.starts_with("<lambda")) {
            const auto marker_is_at_boundary = index == 0 || is_lambda_boundary(name[index - 1]);
            const auto lambda_suffix = suffix.substr(7);
            if (marker_is_at_boundary &&
                (lambda_suffix.starts_with("(") ||
                 (lambda_suffix.starts_with("_") && lambda_suffix.size() > 1 && lambda_suffix[1] >= '0' &&
                  lambda_suffix[1] <= '9'))) {
                return true;
            }
        }

        if (character == ':' && index + 1 < name.size() && name[index + 1] == ':') {
            if (scope_last == ')' || scope_has_msvc_local_marker) {
                return true;
            }
            scope_last = char{};
            scope_has_msvc_local_marker = false;
            ++index;
            continue;
        }

        scope_has_msvc_local_marker = scope_has_msvc_local_marker || character == '`';
        if (character != ' ') {
            scope_last = character;
        }
    }
    return false;
}

template <template <template <typename, auto...> typename> typename Schema>
consteval bool cpp_schema_is_local() {
    return is_local_cpp_type_name(util::type_name<Schema<schema_identity_field>>());
}

template <typename Declaration, typename Base = void> std::string declared_schema_qualified_name() {
    if constexpr (requires { std::string_view{Declaration::schema_name}; }) {
        if constexpr (std::same_as<Base, void>) {
            return std::string{std::string_view{Declaration::schema_name}};
        } else if constexpr (requires { &Base::schema_name; }) {
            if (static_cast<const void *>(std::addressof(Declaration::schema_name)) !=
                static_cast<const void *>(std::addressof(Base::schema_name))) {
                return std::string{std::string_view{Declaration::schema_name}};
            }
        } else {
            return std::string{std::string_view{Declaration::schema_name}};
        }
    }

    auto name = std::string{util::type_name<Declaration>()};
    auto end = name.size();
    while (end > 0 && std::isspace(static_cast<unsigned char>(name[end - 1]))) {
        --end;
    }
    if (end != 0 && name[end - 1] == '>') {
        auto depth = 0;
        for (auto index = end; index > 0; --index) {
            const auto character = name[index - 1];
            if (character == '>') {
                ++depth;
            } else if (character == '<' && --depth == 0) {
                name.resize(index - 1);
                break;
            }
        }
    }
    return normalize_schema_qualified_name(name);
}

template <template <template <typename, auto...> typename> typename Schema,
          template <typename, auto...> typename ReflectionField>
const std::string &cpp_schema_qualified_name() {
    using Reflection = schema_reflection<Schema, ReflectionField>;
    static const auto name = util::static_storage<std::string>{std::in_place, [] {
        if constexpr (Reflection::has_base) {
            using Base = typename Reflection::base_schema::template apply<schema_identity_field>;
            return declared_schema_qualified_name<Schema<schema_identity_field>, Base>();
        } else {
            return declared_schema_qualified_name<Schema<schema_identity_field>>();
        }
    }};
    return name.get();
}

} // namespace hg::details
