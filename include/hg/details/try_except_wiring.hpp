#pragma once

#include <hg/graph/wiring_argument.hpp>
#include <hg/graph/wiring_point.hpp>

#include <span>

namespace hg {

class NodeTemplate;
class WiringTemplate;

namespace details {

WiringPoint wire_try_except(const NodeTemplate &node_template, std::span<const WiringArgument> arguments);
WiringPoint wire_try_except_graph(const WiringTemplate &graph, std::span<const WiringArgument> arguments);

} // namespace details
} // namespace hg
