#pragma once

#include <hg/graph.hpp>
#include <hg/graph/type_mapping.hpp>
#include <hg/graph/wiring_template.hpp>
#include <hg/scalar/opaque.hpp>
#include <hg/scalar/value.hpp>

#include <concepts>
#include <functional>
#include <type_traits>
#include <utility>

namespace hg::details {

struct try_except_operator_implementation {
    template <typename SelectOverload, typename Graph, typename... Arguments>
        requires std::derived_from<std::remove_cvref_t<Graph>, WiringTemplate> &&
                 (graph_code_argument<Arguments> && ...)
    static decltype(auto) invoke(const TypeMap &, SelectOverload &&select_overload, const Graph &graph,
                                 Arguments &&...arguments) {
        return std::invoke(std::forward<SelectOverload>(select_overload),
                           ScalarValue<Opaque<const WiringTemplate *>>{&graph},
                           std::forward<Arguments>(arguments)...);
    }

    template <typename SelectOverload, typename Function, typename... Arguments>
        requires(!std::derived_from<std::remove_cvref_t<Function>, WiringTemplate> &&
                 (graph_code_argument<Arguments> && ...))
    static decltype(auto) invoke(const TypeMap &type_map, SelectOverload &&select_overload, Function &&function,
                                 Arguments &&...arguments) {
        auto graph_template = hg::graph(std::forward<Function>(function));
        return invoke(type_map, std::forward<SelectOverload>(select_overload), graph_template,
                      std::forward<Arguments>(arguments)...);
    }
};

} // namespace hg::details
