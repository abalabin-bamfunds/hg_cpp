#pragma once

#include <hg/graph/nested_graph.hpp>
#include <hg/graph/wiring_argument.hpp>
#include <hg/type/signature.hpp>

#include <memory>
#include <vector>

namespace hg {

class NodeTemplate;
class GraphWiring;
class TimeSeriesType;
class TimeSeriesReferenceType;
class TypeMap;
class WiringPoint;

namespace details {

struct NestedGraphWiring {
    std::shared_ptr<const GraphWiring> wiring;
    std::vector<std::size_t> input_nodes;
    std::optional<std::size_t> output_node;

    [[nodiscard]] CompiledNestedGraph compile(allocator &memory) const;
};

struct NestedGraphPreparation {
    NestedGraphWiring wiring;
    ResolvedSignature signature;
    std::vector<WiringArgument> arguments;
};

[[nodiscard]] NestedGraphPreparation prepare_nested_graph(const WiringTemplate &graph, const TypeMap *seed_type_map,
                                                          std::span<const WiringArgument> supplied);
[[nodiscard]] WiringPoint wire_nested_input(const TimeSeriesReferenceType &type);
[[nodiscard]] WiringPoint wire_nested_constant_input(const TimeSeriesType &type);
[[nodiscard]] WiringPoint wire_nested_output(WiringPoint output, const TimeSeriesType &type);
[[nodiscard]] WiringPoint wire_validity_filtered_nested_output(WiringPoint output, const TimeSeriesType &type);
// Time-series parameters in graph_signature must already have complete reference types.
[[nodiscard]] NodeTemplate make_nested_node(NestedGraphWiring wiring, const ResolvedSignature &graph_signature);

} // namespace details
} // namespace hg
