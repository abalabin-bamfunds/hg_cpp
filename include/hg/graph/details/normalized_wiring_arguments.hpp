#pragma once

#include <hg/allocator.hpp>
#include <hg/graph/details/wiring_argument_descriptor.hpp>
#include <hg/graph/wiring_argument.hpp>
#include <hg/type/signature.hpp>
#include <hg/type/type_map.hpp>

#include <span>
#include <optional>
#include <vector>

namespace hg::details {

class WiringRecordOverlay;

struct NormalizedWiringArguments {
    std::vector<WiringArgument> arguments;
    std::vector<WiringArgumentDescriptor> descriptors;
    std::vector<std::optional<std::size_t>> supplied_argument_indices;

    void resolve_untyped_absent_scalars(const Signature &signature, const ResolvedSignature &resolved_signature);
};

[[nodiscard]] NormalizedWiringArguments normalize_wiring_arguments(const Signature &signature,
                                                                   std::span<const WiringArgument> arguments,
                                                                   allocator &memory,
                                                                   const Signature *parameter_aliases = nullptr,
                                                                   const TypeMap *seed_type_map = nullptr);
// The overlay and supplied arguments must outlive returned captures. This
// overload commits argument materializations to the graph and stores variadic
// capture records in the overlay; captures borrow supplied argument values.
[[nodiscard]] NormalizedWiringArguments normalize_wiring_arguments(const Signature &signature,
                                                                   std::span<const WiringArgument> arguments,
                                                                   allocator &memory,
                                                                   WiringRecordOverlay &temporary_captures,
                                                                   const Signature *parameter_aliases = nullptr,
                                                                   const TypeMap *seed_type_map = nullptr);
// Records must outlive the returned arguments.
[[nodiscard]] NormalizedWiringArguments probe_wiring_arguments(const Signature &signature,
                                                               std::span<const WiringArgument> arguments,
                                                               WiringRecordOverlay &records,
                                                               const Signature *parameter_aliases = nullptr,
                                                               const TypeMap *seed_type_map = nullptr,
                                                               bool *scalar_inference_cacheable = nullptr);

} // namespace hg::details
