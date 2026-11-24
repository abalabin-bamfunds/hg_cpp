#pragma once

#include <hg/graph/wiring_argument.hpp>
#include <hg/graph/wiring_point.hpp>

#include <span>

namespace hg {

class NodeTemplate;

namespace details {

WiringPoint wire_try_except(const NodeTemplate &node_template, std::span<const WiringArgument> arguments);

} // namespace details
} // namespace hg
