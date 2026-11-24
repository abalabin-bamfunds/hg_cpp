#pragma once

#include <hg/schema/reflection.hpp>
#include <hg/type/schema.hpp>
#include <hg/util/reflection.hpp>
#include <hg/util/static_storage.hpp>

#include <string>
#include <string_view>
#include <concepts>
#include <cctype>
#include <memory>

namespace hg::details {

HG_EXPORT std::string normalize_schema_qualified_name(std::string_view name);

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
