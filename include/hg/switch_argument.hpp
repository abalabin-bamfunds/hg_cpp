#pragma once

#include <hg/graph/wiring_argument.hpp>
#include <hg/graph/wiring_template.hpp>

#include <span>
#include <utility>
#include <vector>

namespace hg {

struct default_switch_case_t {};
inline constexpr default_switch_case_t DEFAULT{};

struct SwitchCaseArgument {
    SwitchCaseArgument(WiringArgument key, WiringTemplate function)
        : keys{std::move(key)}, function{std::move(function)} {}

    SwitchCaseArgument(std::span<const WiringArgument> case_keys,
                       WiringTemplate function)
        : keys{case_keys.begin(), case_keys.end()}, function{std::move(function)} {}

    SwitchCaseArgument(default_switch_case_t, WiringTemplate function)
        : default_case{true}, function{std::move(function)} {}

    std::vector<WiringArgument> keys;
    bool default_case{};
    WiringTemplate function;
};

} // namespace hg
