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

struct CompactNestedGraphWiring {
    std::shared_ptr<const CompiledGraph> graph;
    GraphWiringStructure structure;
    std::vector<std::size_t> input_indices;
    std::optional<std::size_t> output_node;
    std::optional<std::size_t> output_input;
    const TimeSeriesRuntimeType *output_runtime_type;
};

struct NestedGraphPreparation {
    NestedGraphWiring wiring;
    ResolvedSignature signature;
    std::vector<WiringArgument> arguments;
    std::vector<WiringPoint> input_boundaries;
    std::optional<WiringPoint> result;
    std::optional<CompactNestedGraphWiring> compact;
    std::optional<GraphWiringStructure> structure;

    // Requires structured preparation from GraphArgument::prepare().
    [[nodiscard]] GraphArgument graph_argument() const;
    void prepare_compact(const WiringTemplate &graph, const TypeMap *type_map,
                         std::span<const WiringArgument> supplied);
};

enum class NestedGraphOutput { reference, value };
enum class NestedGraphInputs { references, borrowed };

[[nodiscard]] NestedGraphPreparation prepare_nested_graph_argument(const WiringTemplate &graph,
                                                                  const TypeMap *seed_type_map,
                                                                  std::span<const WiringArgument> supplied);
[[nodiscard]] NestedGraphPreparation prepare_nested_graph(const WiringTemplate &graph, const TypeMap *seed_type_map,
                                                          std::span<const WiringArgument> supplied,
                                                          NestedGraphOutput output = NestedGraphOutput::reference,
                                                          NestedGraphInputs inputs = NestedGraphInputs::references);
[[nodiscard]] WiringPoint wire_nested_input(const TimeSeriesReferenceType &type);
[[nodiscard]] WiringPoint wire_nested_constant_input(const TimeSeriesType &type);
[[nodiscard]] WiringPoint wire_nested_output(WiringPoint output, const TimeSeriesType &type);
[[nodiscard]] WiringPoint wire_validity_filtered_nested_output(WiringPoint output, const TimeSeriesType &type);
// Time-series parameters in graph_signature must already have complete reference types.
[[nodiscard]] NodeTemplate make_nested_node(NestedGraphWiring wiring, const ResolvedSignature &graph_signature);

} // namespace details
} // namespace hg
