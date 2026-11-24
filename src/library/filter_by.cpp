#include "registration.hpp"

#include <hg/graph.hpp>
#include <hg/library/operators.hpp>
#include <hg/operators.hpp>
#include <hg/time_series/tsb/tsb.hpp>

namespace hg {

namespace operators::details {
using namespace hg::literals;

void register_filter_by_operator() {
    filter_by.overload(graph(
        {"values"_n, "graph"_n, "args"_n, "kwargs"_n},
        require = [](const WiringArguments &arguments) {
            const auto *output_type = arguments.graph("graph")->exact_type().output();
            if (output_type == nullptr || !TS<bool>::type().accepts(*output_type)) {
                return reject("filter_by predicate must return TS<bool>");
            }
            return accept;
        },
        [](wp<TSD<K, TS_T>> values, GRAPH_T graph,
           wp<TSB<hg::details::MAP_POSITIONAL>, var_args> args,
           wp<TSB<hg::details::MAP_NAMED>, var_kwargs> kwargs) -> wp<OUT> {
            const auto mask = static_cast<const WiringTemplate &>(map)(graph, values, hg::args(args),
                                                                        hg::kwargs(kwargs));
            return operators::getitem(values, operators::keys_where_true(*mask)).as<OUT>();
        }));
}

} // namespace operators::details
} // namespace hg
