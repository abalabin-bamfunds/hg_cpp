#pragma once

#include <hg/type/scalar_type.hpp>
#include <hg/type/schema.hpp>

#include <typeindex>
#include <typeinfo>
#include <utility>

namespace hg::details {

template <template <template <typename, auto...> typename, typename...> typename Schema>
struct schema_template_primary_identity {};

template <typename Schema> struct schema_template_identity_traits {
    static constexpr bool supported = false;
    static constexpr bool generic = false;

    static SchemaIdentity get() { return std::type_index{typeid(Schema)}; }

    template <typename Visitor> static void for_each_argument(Visitor &&) {}
};

template <template <template <typename, auto...> typename, typename...> typename Schema,
          template <typename, auto...> typename Field, typename... Arguments>
struct schema_template_identity_traits<Schema<Field, Arguments...>> {
    static constexpr bool supported = sizeof...(Arguments) != 0 && (scalar_type_mapped<Arguments> && ...);
    static constexpr bool generic = supported && (scalar_declaration_traits<Arguments>::generic || ...);

    static SchemaIdentity get() {
        if constexpr (supported) {
            return TemplateSchemaIdentity{typeid(schema_template_primary_identity<Schema>),
                                          {&cpp_scalar_type<Arguments>()...}};
        } else {
            return std::type_index{typeid(Schema<Field, Arguments...>)};
        }
    }

    template <typename Visitor> static void for_each_argument(Visitor &&visitor) {
        if constexpr (supported) {
            (visitor.template operator()<Arguments>(), ...);
        }
    }
};

template <typename Schema> SchemaIdentity schema_identity() {
    return schema_template_identity_traits<Schema>::get();
}

} // namespace hg::details
