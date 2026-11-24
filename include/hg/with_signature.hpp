#pragma once

#include <hg/graph/wiring_template.hpp>

#include <concepts>
#include <type_traits>
#include <utility>

namespace hg {

template <typename Target>
    requires std::derived_from<std::remove_cvref_t<Target>, WiringTemplate>
[[nodiscard]] auto with_signature(Target &&target, Signature signature) {
    auto configured = std::remove_cvref_t<Target>{std::forward<Target>(target)};
    configured.configure_forwarded_signature(std::move(signature));
    return configured;
}

} // namespace hg
