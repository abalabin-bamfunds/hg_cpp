#pragma once

#include <hg/graph/details/graph_signature.hpp>
#include <hg/graph/wiring_parameter.hpp>
#include <hg/node/details/aggregate_resolver.hpp>
#include <hg/util/reflection.hpp>

#include <concepts>
#include <string_view>
#include <type_traits>
#include <utility>

namespace hg::details {

template <typename T>
inline constexpr bool supported_graph_field =
    is_typed_wiring_point<T> || std::same_as<std::remove_cv_t<T>, GraphArgument> ||
    graph_argument_facade<T> || graph_scalar_view_argument<T> || is_type_of_v<T> ||
    supported_scalar_argument<T> || supported_optional_scalar_argument<T>;

template <typename Definition, std::size_t... Index>
consteval bool supported_graph_fields(std::index_sequence<Index...>) {
    return (supported_graph_field<std::remove_cv_t<util::aggregate_member_type<Index, Definition>>> && ...);
}

template <typename Definition, typename Index> class aggregate_graph_function;

template <typename Definition, std::size_t... Index>
class aggregate_graph_function<Definition, std::index_sequence<Index...>> {
    using Result = decltype(std::declval<const Definition &>().wire());

  public:
    Result operator()(std::remove_cv_t<util::aggregate_member_type<Index, Definition>>... arguments) const {
        Definition definition{std::move(arguments)...};

        if constexpr (std::same_as<Result, void>) {
            std::as_const(definition).wire();
        } else {
            return std::as_const(definition).wire();
        }
    }
};

template <typename Definition>
using aggregate_graph_function_t =
    aggregate_graph_function<Definition, std::make_index_sequence<util::aggregate_member_count<Definition>>>;

template <typename Definition, typename Field>
void append_aggregate_graph_field_resolvers(std::vector<VariableResolver> &resolvers) {
    using Value = std::remove_cv_t<Field>;

    if constexpr (is_typed_wiring_point<Value>) {
        append_aggregate_resolvers<Definition, typename typed_wiring_point<Value>::time_series_type>(resolvers);
    } else if constexpr (graph_argument_facade<Value>) {
        append_aggregate_resolvers<Definition, Value>(resolvers);
    } else if constexpr (graph_scalar_view_argument<Value>) {
        using Scalar = typename graph_scalar_view<Value>::scalar_type;
        append_aggregate_resolvers<Definition, Scalar>(resolvers);
    }
}

template <typename Definition, std::size_t... Index>
std::vector<VariableResolver> aggregate_graph_resolvers(std::index_sequence<Index...>) {
    auto resolvers = std::vector<VariableResolver>{};
    (append_aggregate_graph_field_resolvers<Definition,
                                            util::aggregate_member_type<Index, Definition>>(resolvers),
     ...);

    using Result = std::remove_cvref_t<decltype(std::declval<const Definition &>().wire())>;
    if constexpr (is_typed_wiring_point<Result>) {
        append_aggregate_resolvers<Definition, typename typed_wiring_point<Result>::time_series_type>(resolvers);
    }

    return resolvers;
}

template <typename Definition, bool = std::is_aggregate_v<Definition>>
struct aggregate_graph_definition : std::false_type {};

template <typename Definition>
        struct aggregate_graph_definition<Definition, true>
    : std::bool_constant <
      supported_graph_fields<Definition>(std::make_index_sequence<util::aggregate_member_count<Definition>>{}) &&
    requires(const Definition &definition) {
    definition.wire();
}>{};

template <typename Definition> [[nodiscard]] Signature aggregate_graph_signature() {
    using Function = aggregate_graph_function_t<Definition>;
    constexpr auto &member_names = util::aggregate_member_names<Definition>;
    using Index = std::make_index_sequence<util::aggregate_member_count<Definition>>;

    auto result = make_graph_signature<Function>(util::symbol{util::unqualified_type_name<Definition>()},
                                                 std::span<const std::string_view>{member_names},
                                                 aggregate_graph_resolvers<Definition>(Index{}));
    if constexpr (requires { typename Definition::defaults; }) {
        const auto defaults = typename Definition::defaults{};
        const auto parameters = aggregate_wiring_parameters(defaults);
        return result.with_defaults(parameters);
    }
    return result;
}

} // namespace hg::details
