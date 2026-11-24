#pragma once

#include <hg/graph/compiled_node.hpp>
#include <hg/graph/wiring_path.hpp>

#include <string>

namespace hg {

class EvaluationContext;

namespace details {

struct NodeExceptionCaptureMetadata {
    const CompiledNode *implementation;
    std::uint32_t implementation_output_item;
    bool invalidate_output_on_exception;
    NodeFunction start_function;
    NodeFunction stop_function;
    const WiringPath *wiring_path;

    static const NodeExceptionCaptureMetadata &from(const CompiledNode &published_node) noexcept;
    void register_output_sync(const CompiledNode &published_node, void *storage, EvaluationContext &context) const;
    void publish_exception(const CompiledNode &published_node, void *storage, EvaluationContext &context,
                           std::string message) const;
    static bool evaluate(const CompiledNode &published_node, void *storage, EvaluationContext *context);
    static void cancel_evaluation(const CompiledNode &published_node, void *storage,
                                  EvaluationContext *context) noexcept;
    static void start(const CompiledNode &published_node, void *storage, EvaluationContext *context);
    static void stop(const CompiledNode &published_node, void *storage, EvaluationContext *context);
    static void invalidate(const CompiledNode &published_node, void *storage, EvaluationContext *context);
    static void destroy_state(const CompiledNode &published_node, void *storage, EvaluationContext *context);
    static void prepare_queue_apply(const CompiledNode &published_node, void *storage,
                                    EvaluationContext &context);
    static void sync_output(void *receiver, EvaluationContext &context) noexcept;
    static void destroy_compiled_data(void *metadata) noexcept;
};

} // namespace details
} // namespace hg
