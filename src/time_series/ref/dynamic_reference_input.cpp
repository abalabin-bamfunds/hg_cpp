#include <hg/time_series/ref/dynamic_reference_input.hpp>

#include <hg/evaluation_context.hpp>
#include <hg/graph/output_notification.hpp>
#include <hg/graph/runtime_graph.hpp>
#include <hg/time_series/ref/ref_provider.hpp>
#include <hg/util/scope_exit.hpp>

namespace hg::details {

bool DynamicReferenceInputStorage::refresh(EvaluationTime evaluation_time) {
    const auto value = binding_ ? binding_.value() : Reference{};
    if (value == value_) {
        return false;
    }

    ReferenceProvider::retain(value);
    const auto previous = value_;
    value_ = value;
    if (value_) {
        last_updated_.publish(evaluation_time);
    } else if (last_updated_.valid()) {
        last_updated_.invalidate(evaluation_time);
    }
    ReferenceProvider::release(previous);
    return true;
}

void DynamicReferenceInputStorage::bind(ReferenceBinding binding, EvaluationContext &context,
                                        std::size_t storage_offset) {
    if (binding == binding_) {
        refresh(context.evaluation_time());
        return;
    }

    if (binding) {
        binding.subscribe(context.runtime_graph(), static_cast<std::uint32_t>(storage_offset), storage_offset,
                          static_cast<std::uint32_t>(context.node_index()), &notify);
    }
    auto remove_new_binding = util::scope_exit{[&]() noexcept {
        if (binding) {
            binding.unsubscribe(context.runtime_graph(), storage_offset);
        }
    }};

    const auto value = binding ? binding.value() : Reference{};
    if (value != value_) {
        ReferenceProvider::retain(value);
    }

    auto old_binding = binding_;
    const auto previous = value_;
    const auto changed = value != previous;
    binding_ = binding;
    value_ = value;
    if (changed) {
        if (value_) {
            last_updated_.publish(context.evaluation_time());
        } else if (last_updated_.valid()) {
            last_updated_.invalidate(context.evaluation_time());
        }
    }

    if (old_binding) {
        old_binding.unsubscribe(context.runtime_graph(), storage_offset);
    }
    if (changed) {
        ReferenceProvider::release(previous);
    }
    remove_new_binding.release();
}

void DynamicReferenceInputStorage::unbind(RuntimeGraph &graph, std::size_t storage_offset) noexcept {
    if (binding_) {
        binding_.unsubscribe(graph, storage_offset);
    }

    binding_ = {};
    ReferenceProvider::release(value_);
    value_ = {};
    if (last_updated_.valid()) {
        last_updated_.invalidate(graph.evaluation_time());
    }
}

void DynamicReferenceInputStorage::notify(OutputChangeContext &context, const CompiledNode *,
                                          std::size_t node_index, std::size_t storage_offset, OutputChange) {
    auto &input = *static_cast<DynamicReferenceInputStorage *>(
        context.runtime_graph().storage_at(storage_offset));
    if (input.refresh(context.evaluation_time())) {
        context.schedule(context.runtime_graph(), node_index);
    }
}

} // namespace hg::details
