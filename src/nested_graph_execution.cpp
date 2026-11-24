#include <hg/graph/details/nested_graph_execution.hpp>

#include <hg/evaluation_profile.hpp>

#include <algorithm>

namespace hg::details {

void CompactGraphExecution::start(const CompactNestedGraphWiring &compiled, EvaluationContext &context) {
    const auto storage_size = RuntimeGraph::borrowed_storage_size(*compiled.graph);
    const auto allocation_size = storage_size + compiled.input_indices.size();
    auto memory = context.runtime_graph().allocation();
    if (allocation_size != 0) {
        storage = static_cast<std::byte *>(memory.allocate_bytes(
            allocation_size, RuntimeGraph::borrowed_storage_alignment(*compiled.graph)));
    }
    auto release = util::scope_exit{[&]() noexcept {
        if (storage != nullptr) {
            memory.deallocate_bytes(storage, allocation_size, RuntimeGraph::borrowed_storage_alignment(*compiled.graph));
            storage = nullptr;
        }
    }};
    RuntimeGraph::initialize_borrowed_storage(*compiled.graph, {storage, storage_size});
    if (!compiled.input_indices.empty()) {
        std::fill_n(storage + storage_size, compiled.input_indices.size(), std::byte{});
    }
    graph_id = GraphInstanceIdAllocator::allocate();
    profile = context.evaluation_profile();
    if (profile != nullptr) {
        profile->start_graph(graph_id, *compiled.graph, context.runtime_graph().instance_id(),
                             static_cast<std::uint32_t>(context.node_index()));
        profile_started = true;
    }
    release.release();
}

void CompactGraphExecution::stop(EvaluationContext &) noexcept {
    if (profile_started) {
        profile->stop_graph(graph_id);
        profile_started = false;
    }
}

void CompactGraphExecution::destroy(const CompactNestedGraphWiring &compiled, EvaluationContext &context) noexcept {
    stop(context);
    if (storage != nullptr) {
        context.runtime_graph().allocation().deallocate_bytes(
            storage, RuntimeGraph::borrowed_storage_size(*compiled.graph) + compiled.input_indices.size(),
            RuntimeGraph::borrowed_storage_alignment(*compiled.graph));
        storage = nullptr;
    }
}

} // namespace hg::details
