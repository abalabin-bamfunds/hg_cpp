#pragma once

#include <hg/scalar/type.hpp>
#include <hg/type/guarantee_variable_instance.hpp>
#include <hg/type/type_map.hpp>
#include <hg/type/type_parameter.hpp>
#include <hg/type/type_resolution_error.hpp>

#include <cstddef>
#include <tuple>
#include <type_traits>
#include <utility>

namespace hg {

template <typename Declaration> struct type_token;

namespace details {
template <typename Target, typename... Parameters> class TypeParameterizedWiring;
}

namespace details {

template <typename Parameter, typename Value> struct type_mapping {};
template <typename Parameter> struct runtime_type_mapping {
    const Type *value;
};

template <typename T> struct is_type_mapping : std::false_type {};

template <typename Parameter, typename Value>
struct is_type_mapping<type_mapping<Parameter, Value>> : std::true_type {};
template <typename Parameter> struct is_type_mapping<runtime_type_mapping<Parameter>> : std::true_type {};
template <typename Parameter> struct is_type_mapping<guarantee_mapping<Parameter>> : std::true_type {};

template <typename T> inline constexpr bool is_type_mapping_v = is_type_mapping<std::remove_cv_t<T>>::value;

template <typename T> struct is_type_token : std::false_type {};

template <typename Declaration> struct is_type_token<type_token<Declaration>> : std::true_type {};

template <typename T> inline constexpr bool is_type_token_v = is_type_token<std::remove_cv_t<T>>::value;

template <typename Declaration> const Type &mapping_value_type() {
    using Value = std::remove_cv_t<Declaration>;

    if constexpr (requires { Value::type(); }) {
        return Value::type();
    } else {
        return cpp_scalar_type<Value>();
    }
}

template <type_parameter_declaration Parameter> void add_type_mapping(TypeMap &type_map, const Type &supplied) {
    const auto &parameter = type_parameter<Parameter>();

    if (!supplied.is_resolved()) {
        throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, parameter.name(),
                                  "an explicit type argument must be resolved", &parameter, &supplied};
    }
    if (!parameter.match(supplied, type_map)) {
        throw TypeResolutionError{TypeResolutionErrorCode::mismatch, parameter.name(),
                                  "an explicit type argument does not satisfy its type parameter", &parameter,
                                  &supplied};
    }
}

template <type_parameter_declaration Parameter, typename Value>
void add_type_mapping(TypeMap &type_map) {
    add_type_mapping<Parameter>(type_map, mapping_value_type<Value>());
}

template <guarantee_variable_declaration Parameter>
void add_guarantee_mapping(TypeMap &type_map, TimeSeriesGuarantee supplied) {
    const auto &variable = guarantee_variable_instance<Parameter>();
    if (variable.minimum() && !satisfies(supplied, *variable.minimum())) {
        throw TypeResolutionError{TypeResolutionErrorCode::mismatch, variable.name(),
                                  "an explicit guarantee does not satisfy its minimum"};
    }

    if (const auto *mapping = type_map.find(variable)) {
        const auto *guarantee = std::get_if<TimeSeriesGuarantee>(mapping);
        if (guarantee == nullptr) {
            throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, variable.name(),
                                      "a guarantee variable has a non-guarantee mapping"};
        }
        if (*guarantee != supplied) {
            throw TypeResolutionError{TypeResolutionErrorCode::mismatch, variable.name(),
                                      "an explicit guarantee conflicts with another mapping"};
        }
        return;
    }

    type_map.set(variable, supplied);
}

template <typename Parameters, std::size_t Position> void add_type_mappings(TypeMap &) {}

template <typename Parameters, std::size_t Position, typename Parameter, typename Value, typename... Rest>
void add_type_mappings(TypeMap &type_map, type_mapping<Parameter, Value>, Rest... rest) {
    static_assert(type_parameter_declaration<Parameter>,
                  "the left side of an explicit type mapping must be a type variable");
    add_type_mapping<Parameter, Value>(type_map);
    add_type_mappings<Parameters, Position>(type_map, rest...);
}

template <typename Parameters, std::size_t Position, typename Parameter, typename... Rest>
void add_type_mappings(TypeMap &type_map, runtime_type_mapping<Parameter> mapping, Rest... rest) {
    static_assert(type_parameter_declaration<Parameter>,
                  "the left side of an explicit type mapping must be a type variable");
    add_type_mapping<Parameter>(type_map, *mapping.value);
    add_type_mappings<Parameters, Position>(type_map, rest...);
}

template <typename Parameters, std::size_t Position, guarantee_variable_declaration Parameter, typename... Rest>
void add_type_mappings(TypeMap &type_map, guarantee_mapping<Parameter> mapping, Rest... rest) {
    add_guarantee_mapping<Parameter>(type_map, mapping.value);
    add_type_mappings<Parameters, Position>(type_map, rest...);
}

template <typename Parameters, std::size_t Position, typename Value, typename... Rest>
void add_type_mappings(TypeMap &type_map, type_token<Value>, Rest... rest) {
    static_assert(Position < std::tuple_size_v<Parameters>,
                  "too many positional type arguments for this wiring construct");
    using Parameter = std::tuple_element_t<Position, Parameters>;
    add_type_mapping<Parameter, Value>(type_map);
    add_type_mappings<Parameters, Position + 1>(type_map, rest...);
}

template <typename... Parameters, typename... Mappings>
TypeMap make_type_map(Mappings... mappings) {
    static_assert((type_parameter_declaration<Parameters> && ...),
                  "positional type parameters must be type variables");
    static_assert(((is_type_token_v<Mappings> || is_type_mapping_v<Mappings>) && ...),
                  "a mapped wiring call accepts only type arguments and type mappings");

    auto result = TypeMap{};
    add_type_mappings<std::tuple<Parameters...>, 0>(result, mappings...);
    return result;
}

} // namespace details

template <typename Declaration> struct type_token {
    template <typename Value>
    constexpr auto operator=(type_token<Value>) const noexcept
        -> details::type_mapping<Declaration, Value> {
        return {};
    }

    auto operator=(const Type &value) const noexcept -> details::runtime_type_mapping<Declaration> {
        return {&value};
    }
};

template <typename Declaration> inline constexpr auto type = type_token<Declaration>{};

namespace details {

template <typename Target, typename... Parameters> class TypeParameterizedWiring {
  public:
    auto operator[](const TypeMap &type_map) const & {
        auto configured = static_cast<const Target &>(*this);
        configured.configure_type_map(type_map.copy());
        return configured;
    }

    auto operator[](const TypeMap &type_map) && {
        auto configured = static_cast<Target &&>(*this);
        configured.configure_type_map(type_map.copy());
        return configured;
    }

    template <typename... Mappings> auto operator[](Mappings... mappings) const & {
        auto configured = static_cast<const Target &>(*this);
        configured.configure_type_map(make_type_map<Parameters...>(mappings...));
        return configured;
    }

    template <typename... Mappings> auto operator[](Mappings... mappings) && {
        auto configured = static_cast<Target &&>(*this);
        configured.configure_type_map(make_type_map<Parameters...>(mappings...));
        return configured;
    }
};

} // namespace details

} // namespace hg
