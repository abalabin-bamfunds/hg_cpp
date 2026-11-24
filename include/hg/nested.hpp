#pragma once

#include <hg/graph/compiled_graph.hpp>
#include <hg/graph/details/nested.hpp>
#include <hg/graph/graph_template.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/graph/wiring_error.hpp>
#include <hg/node/node_template.hpp>
#include <hg/time_series/time_series_type.hpp>

#include <concepts>
#include <iterator>
#include <memory>
#include <span>
#include <utility>
#include <vector>

namespace hg::nested_details {

template <typename Graph, details::graph_code_argument Run>
    requires std::derived_from<Graph, WiringTemplate> && requires { typename Graph::result_type; }
auto wire(const Graph &graph, const TypeMap *seed_type_map, Run &&run,
          std::span<const WiringArgument> supplied) {
    using Result = typename Graph::result_type;
    static_assert(details::is_typed_wiring_point<Result>, "a nested graph must have an output");
    using Target = details::dereferenced_time_series_t<typename details::typed_wiring_point<Result>::time_series_type>;

    auto &outer_wiring = WiringContext::current().wiring();
    auto prepared = details::prepare_nested_graph(static_cast<const WiringTemplate &>(graph), seed_type_map,
                                                  supplied);
    auto inner_wiring = prepared.wiring.wiring;
    auto node_template = details::make_nested_node(std::move(prepared.wiring), prepared.signature);
    auto outer_arguments = std::vector<WiringArgument>{};
    outer_arguments.reserve(prepared.arguments.size() + 1);
    outer_arguments.emplace_back(std::forward<Run>(run));
    outer_arguments.insert(outer_arguments.end(), std::make_move_iterator(prepared.arguments.begin()),
                           std::make_move_iterator(prepared.arguments.end()));
    auto call = outer_wiring.invoke_node(node_template, outer_arguments);
    if (!call.output) {
        throw WiringError{"a nested graph node did not produce its declared output"};
    }
    outer_wiring.register_nested_service_consumers(*inner_wiring, call.identity);
    return wp<REF<Target>>{*call.output};
}

} // namespace hg::nested_details

namespace hg {

template <typename Graph, details::graph_code_argument Run, details::graph_code_argument... Arguments>
    requires std::derived_from<Graph, WiringTemplate> && requires { typename Graph::result_type; }
[[nodiscard]] auto nested(const Graph &graph, Run &&run, Arguments &&...arguments) {
    auto supplied = details::make_wiring_arguments(std::forward<Arguments>(arguments)...);
    return nested_details::wire(graph, nullptr, std::forward<Run>(run),
                                std::span<const WiringArgument>{supplied});
}

template <typename Graph, details::graph_code_argument Run>
    requires std::derived_from<Graph, WiringTemplate> && requires { typename Graph::result_type; }
[[nodiscard]] auto nested(const Graph &graph, Run &&run, std::span<const WiringArgument> arguments) {
    return nested_details::wire(graph, nullptr, std::forward<Run>(run), arguments);
}

} // namespace hg
