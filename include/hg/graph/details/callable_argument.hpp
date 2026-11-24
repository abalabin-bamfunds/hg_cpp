#pragma once

#include <hg/graph.hpp>
#include <hg/node.hpp>

namespace hg {

template <typename Function> GraphArgument GraphArgument::from_callable(Function &&function) {
    if constexpr (details::callable_node<std::remove_cvref_t<Function>>) {
        return GraphArgument{node(std::forward<Function>(function))};
    } else {
        return GraphArgument{graph(std::forward<Function>(function))};
    }
}

} // namespace hg
