#include <hg/details/node_exception_capture.hpp>

#include <hg/evaluation_context.hpp>
#include <hg/graph/node.hpp>
#include <hg/graph/runtime_graph.hpp>
#include <hg/node/details/output_factory.hpp>
#include <hg/node/node_error.hpp>
#include <hg/scalar/bundle/value.hpp>
#include <hg/scalar/details/allocation_context.hpp>
#include <hg/time_series/details/output_path.hpp>
#include <hg/time_series/output_state.hpp>
#include <hg/time_series/ts/ts_output.hpp>
#include <hg/time_series/tsb/tsb_output.hpp>
#include <hg/time_series/time_series_runtime_type.hpp>
#include <hg/try_except.hpp>

#include <exception>
#include <memory>
#include <string>
#include <utility>

namespace hg {
namespace {

struct CapturedOutputSync {
    const CompiledNode *published_node;
    bool output_was_valid;
};

std::string exception_message(std::exception_ptr exception) {
    try {
        std::rethrow_exception(exception);
    } catch (const std::exception &error) {
        return error.what();
    } catch (...) {
        return "non-standard exception";
    }
}

} // namespace

namespace details {

const NodeExceptionCaptureMetadata &NodeExceptionCaptureMetadata::from(
    const CompiledNode &published_node) noexcept {
    return *static_cast<const NodeExceptionCaptureMetadata *>(
        published_node.node_invocation_metadata()->compiled_data(published_node));
}

void NodeExceptionCaptureMetadata::register_output_sync(const CompiledNode &published_node, void *storage,
                                                        EvaluationContext &context) const {
    if (!implementation->has_output()) {
        return;
    }

    const auto implementation_node = Node{*implementation, storage};
    auto *receiver = static_cast<CapturedOutputSync *>(
        context.scratch().allocate(sizeof(CapturedOutputSync), alignof(CapturedOutputSync)));
    std::construct_at(receiver,
                      CapturedOutputSync{&published_node, implementation_node.output_last_updated().valid()});
    context.add_invocation_cleanup(receiver, &NodeExceptionCaptureMetadata::sync_output);
}

void NodeExceptionCaptureMetadata::publish_exception(const CompiledNode &published_node, void *storage,
                                                     EvaluationContext &context, std::string message) const {
    const auto runtime_node = Node{published_node, storage};
    auto error = bundle<NODE_ERROR>(details::current_scalar_allocator(), std::move(message), wiring_path->text(),
                                    context.evaluation_time());

    if (!implementation->has_output()) {
        auto output = details::output_factory::make<Out<TS<NodeError>>>(
            runtime_node.output_last_updated(), runtime_node.output_value(), published_node.output_runtime_type(),
            context);
        output.set_value(std::move(error));
        return;
    }

    auto output = details::output_factory::make<Out<TSB<details::TryCatchBundle>>>(
        runtime_node.output_last_updated(), runtime_node.output_value(), published_node.output_runtime_type(),
        context);
    output->exception.set_value(std::move(error));
}

bool NodeExceptionCaptureMetadata::evaluate(const CompiledNode &published_node, void *storage,
                                            EvaluationContext *context) {
    const auto &capture = from(published_node);
    capture.register_output_sync(published_node, storage, *context);

    try {
        if (!capture.implementation->evaluation_function()(*capture.implementation, storage, context)) {
            return false;
        }
        context->run_invocation_end_callbacks();
        return true;
    } catch (...) {
        if (context->global_context().exception_propagating) {
            throw;
        }

        const auto exception = std::current_exception();
        if (const auto cancel = capture.implementation->cancel_evaluation_function()) {
            cancel(*capture.implementation, storage, context);
        }
        if (capture.invalidate_output_on_exception && capture.implementation->has_output()) {
            auto implementation_output = OutputState{capture.implementation->output_runtime_type()};
            const auto implementation = Node{*capture.implementation, storage};
            implementation_output.bind(implementation.output_last_updated(), implementation.output_value(), *context);
            implementation_output.invalidate();
        }
        context->cancel_invocation_end_callbacks();
        capture.publish_exception(published_node, storage, *context, exception_message(exception));
        return true;
    }
}

void NodeExceptionCaptureMetadata::cancel_evaluation(const CompiledNode &published_node, void *storage,
                                                     EvaluationContext *context) noexcept {
    const auto &capture = from(published_node);
    if (!capture.implementation->has_output()) {
        if (const auto cancel = capture.implementation->cancel_evaluation_function()) {
            cancel(*capture.implementation, storage, context);
        }
        return;
    }

    const auto implementation = Node{*capture.implementation, storage};
    auto output_sync = CapturedOutputSync{&published_node, implementation.output_last_updated().valid()};
    if (const auto cancel = capture.implementation->cancel_evaluation_function()) {
        cancel(*capture.implementation, storage, context);
    }
    sync_output(&output_sync, *context);
}

void NodeExceptionCaptureMetadata::start(const CompiledNode &published_node, void *storage,
                                         EvaluationContext *context) {
    const auto &capture = from(published_node);
    capture.register_output_sync(published_node, storage, *context);
    capture.start_function(*capture.implementation, storage, context);
}

void NodeExceptionCaptureMetadata::stop(const CompiledNode &published_node, void *storage,
                                        EvaluationContext *context) {
    const auto &capture = from(published_node);
    capture.stop_function(*capture.implementation, storage, context);
}

void NodeExceptionCaptureMetadata::invalidate(const CompiledNode &published_node, void *storage,
                                              EvaluationContext *context) {
    const auto &capture = from(published_node);
    capture.register_output_sync(published_node, storage, *context);
    switch (capture.implementation->invalidation_mode()) {
    case InvalidationMode::invalidate_output:
        if (capture.implementation->has_output()) {
            const auto implementation = Node{*capture.implementation, storage};
            auto output = OutputState{capture.implementation->output_runtime_type()};
            output.bind(implementation.output_last_updated(), implementation.output_value(), *context);
            output.invalidate();
        }
        return;
    case InvalidationMode::preserve_output:
        return;
    case InvalidationMode::invoke:
        capture.implementation->invalidation_function()(*capture.implementation, storage, context);
        return;
    }
}

void NodeExceptionCaptureMetadata::destroy_state(const CompiledNode &published_node, void *storage,
                                                 EvaluationContext *context) {
    const auto &capture = from(published_node);
    const auto destruction = capture.implementation->state_destruction_function();
    destruction(*capture.implementation, storage, context);
}

void NodeExceptionCaptureMetadata::prepare_queue_apply(const CompiledNode &published_node, void *storage,
                                                       EvaluationContext &context) {
    from(published_node).register_output_sync(published_node, storage, context);
}

void NodeExceptionCaptureMetadata::sync_output(void *receiver, EvaluationContext &context) noexcept {
    const auto &sync = *static_cast<const CapturedOutputSync *>(receiver);
    const auto &capture = from(*sync.published_node);
    const auto implementation = context.runtime_graph().node(*capture.implementation);
    if (implementation.output_last_updated().time() != context.evaluation_time()) {
        return;
    }

    const auto published = context.runtime_graph().node(*sync.published_node);
    auto path = OutputPath{context, sync.published_node->output_runtime_type(), published.output_last_updated(),
                           published.output_value(), capture.implementation_output_item, nullptr};
    publish_output_path(&path, sync.output_was_valid);
}

void NodeExceptionCaptureMetadata::destroy_compiled_data(void *metadata) noexcept {
    const auto &capture = *static_cast<const NodeExceptionCaptureMetadata *>(metadata);
    const auto *implementation_metadata = capture.implementation->node_invocation_metadata();
    if (implementation_metadata == nullptr || implementation_metadata->destruction_function == nullptr) {
        return;
    }

    implementation_metadata->destruction_function(
        const_cast<void *>(implementation_metadata->compiled_data(*capture.implementation)));
}

} // namespace details
} // namespace hg
