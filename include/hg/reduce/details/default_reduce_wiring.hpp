#pragma once

#include <hg/graph/graph_argument.hpp>
#include <hg/graph/wiring_argument.hpp>
#include <hg/reduce/details/reduce_graph_argument.hpp>
#include <hg/type/signature.hpp>

#include <optional>

namespace hg {

class WiringTemplate;

namespace details {

struct DefaultReduceWiring {
    ReduceGraphWiring graph;
    const TimeSeriesType *output_type{};

    static const DefaultReduceWiring &from(const GraphArgument &argument);
    std::optional<WiringPoint> wire(const WiringArgument &dictionary, const WiringArgument *default_value) const;
};

GraphArgument build_reduce_graph_argument(const WiringTemplate &function, const WiringArgument &dictionary,
                                         const std::optional<WiringArgument> &default_value,
                                         const TypeMap &type_map);

} // namespace details
} // namespace hg
