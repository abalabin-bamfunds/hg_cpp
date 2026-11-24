#pragma once

#include <hg/browser/adaptor_description.hpp>
#include <hg/browser/browser_types.hpp>
#include <hg/browser/browser_values.hpp>
#include <hg/allocator.hpp>
#include <hg/graph/compiled_graph.hpp>

#include <algorithm>
#include <atomic>
#include <memory>
#include <memory_resource>
#include <vector>

namespace hg::browser::internal {

struct CycleOutputsLifetime {
    std::shared_ptr<const CompiledGraph> graph;
    std::vector<std::shared_ptr<const AdaptorDescription>> adaptors;
    std::shared_ptr<BrowserAllocationResource> memory;
    std::shared_ptr<BrowserTypes> types;
    std::weak_ptr<BrowserValues> values;
    BrowserLimits limits;
    std::atomic_size_t capacity_baseline{};
    mutable std::atomic_size_t unreleased_cycles{};
    mutable std::atomic_size_t unreleased_frame_bytes{};

    bool output_pressure_reached() const noexcept {
        if (unreleased_cycles.load(std::memory_order_relaxed) >= limits.max_unreleased_cycles ||
            unreleased_frame_bytes.load(std::memory_order_relaxed) >= limits.max_unreleased_frame_bytes) {
            return true;
        }
        const auto values_owner = values.lock();
        if (values_owner == nullptr) {
            return false;
        }
        if (values_owner->value_count() >= limits.max_values) {
            return true;
        }

        const auto has_releasable_owner = unreleased_cycles.load(std::memory_order_relaxed) != 0 ||
                                          values_owner->value_count() != 0;
        if (!has_releasable_owner) {
            return false;
        }
        const auto baseline = capacity_baseline.load(std::memory_order_relaxed);
        const auto capacity = memory->allocated_capacity();
        const auto available = memory->capacity_limit() - std::min(baseline, memory->capacity_limit());
        const auto pressure_capacity = baseline + available - available / 4;
        return capacity > baseline && capacity >= pressure_capacity;
    }

    void retain_cycle_outputs() const noexcept {
        unreleased_cycles.fetch_add(1, std::memory_order_relaxed);
    }

    void retain_frame(std::size_t frame_bytes) const noexcept {
        unreleased_frame_bytes.fetch_add(frame_bytes, std::memory_order_relaxed);
    }

    void release_cycle_outputs(std::size_t frame_bytes) const noexcept {
        unreleased_frame_bytes.fetch_sub(frame_bytes, std::memory_order_relaxed);
        unreleased_cycles.fetch_sub(1, std::memory_order_relaxed);
    }

    allocator cycle_outputs_allocator() const noexcept { return allocator{*memory}; }
};

} // namespace hg::browser::internal
