#pragma once

#include <hg/allocator.hpp>
#include <hg/evaluation_context.hpp>
#include <hg/global_state.hpp>
#include <hg/graph/compiled_graph.hpp>
#include <hg/graph/graph_instance_id.hpp>
#include <hg/graph/dynamic_node_subscriber.hpp>
#include <hg/graph/node.hpp>
#include <hg/graph/runtime_graph_scheduling.hpp>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <limits>
#include <optional>
#include <span>
#include <vector>

namespace hg {

namespace details {
struct DynamicSubscribers;
class EngineWakeup;
class EvaluationScratch;
class ServiceRequestBinding;
} // namespace details

class NestedGraph;
class Queue;
class RuntimeGraphEvaluator;
class TimeSeriesRuntimeType;
class EvaluationProfile;

class RuntimeGraph {
  public:
    RuntimeGraph(const CompiledGraph &compiled_graph, GlobalState &global_state);
    RuntimeGraph(const CompiledGraph &compiled_graph, allocator memory, GlobalState &global_state);
    RuntimeGraph(const CompiledGraph &compiled_graph, allocator memory, RuntimeGraphEvaluator &evaluator,
                 RuntimeGraphSchedulingHandler::token_type owner_token);
    // Borrowed views are valid only for graphs accepted by supports_borrowed_evaluation(). The caller keeps storage
    // and its allocator resource alive, uses increasing cycle times per storage instance, and passes each view's
    // input_validity() to the next view. Node code must not retain graph-allocator allocations beyond an invocation.
    // A missing mask creates the first view.
    RuntimeGraph(const CompiledGraph &compiled_graph, allocator memory, std::span<std::byte> storage,
                 GlobalState &global_state,
                 std::optional<CompiledGraph::ScheduleWord> previous_input_validity = std::nullopt);
    RuntimeGraph(const CompiledGraph &compiled_graph, allocator memory, std::span<std::byte> storage,
                 GlobalState &global_state, GraphInstanceId instance_id,
                 std::optional<CompiledGraph::ScheduleWord> previous_input_validity = std::nullopt);
    ~RuntimeGraph();

    // Borrowed storage is initialized once per runtime-graph instance and reused by temporary graph views. The caller
    // keeps it alive through every view and retains the first scheduling word's input-validity mask separately.
    static std::size_t borrowed_storage_size(const CompiledGraph &compiled_graph) noexcept;
    static std::size_t borrowed_storage_alignment(const CompiledGraph &compiled_graph) noexcept;
    static void initialize_borrowed_storage(const CompiledGraph &compiled_graph, std::span<std::byte> storage);

    RuntimeGraph(const RuntimeGraph &) = delete;
    RuntimeGraph &operator=(const RuntimeGraph &) = delete;
    RuntimeGraph(RuntimeGraph &&) = delete;
    RuntimeGraph &operator=(RuntimeGraph &&) = delete;

    // Overloads without a GlobalState or EvaluationContext apply only to outer graphs.
    void start(EvaluationTime evaluation_time, const RuntimeGraphInput *inputs = nullptr);
    void start(EvaluationTime evaluation_time, GlobalState &global_state,
               const RuntimeGraphInput *inputs = nullptr);
    void start(EvaluationTime evaluation_time, EvaluationProfile &profile,
               std::optional<Scalar<>> label = std::nullopt, const RuntimeGraphInput *inputs = nullptr);
    void start(EvaluationTime evaluation_time, GlobalState &global_state, EvaluationProfile &profile,
               std::optional<Scalar<>> label = std::nullopt, const RuntimeGraphInput *inputs = nullptr);
    void stop(const RuntimeGraphInput *inputs = nullptr) noexcept;
    void stop(GlobalState &global_state, const RuntimeGraphInput *inputs = nullptr) noexcept;
    void stop(EvaluationProfile &profile, const RuntimeGraphInput *inputs = nullptr) noexcept;
    void stop(GlobalState &global_state, EvaluationProfile &profile,
              const RuntimeGraphInput *inputs = nullptr) noexcept;
    void evaluate(EvaluationTime evaluation_time, const RuntimeGraphInput *inputs = nullptr);
    void evaluate(EvaluationTime evaluation_time, GlobalState &global_state,
                  const RuntimeGraphInput *inputs = nullptr);
    void evaluate(EvaluationTime evaluation_time, EvaluationProfile &profile,
                  const RuntimeGraphInput *inputs = nullptr);
    void evaluate(EvaluationTime evaluation_time, GlobalState &global_state, EvaluationProfile &profile,
                  const RuntimeGraphInput *inputs = nullptr);
    std::optional<EvaluationTime> next_scheduled_time() const noexcept;
    // Engine API. Reports unread committed messages, independent of timers.
    bool has_committed_queue_messages() const noexcept;
    std::optional<EvaluationTime> next_wall_clock_time() const noexcept;
    EvaluationTime evaluation_time() const noexcept { return evaluation_time_; }
    GraphInstanceId instance_id() const noexcept { return instance_id_; }
    GlobalState &global_state() const noexcept;
    const CompiledGraph &compiled_graph() const noexcept { return *compiled_graph_; }
    // Engine API. Binds shared context services to the outer graph. A borrowed graph view has no root evaluator.
    GlobalEvaluationContext make_global_evaluation_context(GlobalState &global_state,
                                                          details::EvaluationScratch &evaluation_scratch,
                                                          const WallClock &wall_clock,
                                                          EvaluationProfile *evaluation_profile = nullptr) noexcept;
    hg::allocator &allocation() noexcept { return allocator_; }
    const hg::allocator &allocation() const noexcept { return allocator_; }
    void *storage_at(std::size_t offset) noexcept { return storage_ + offset; }
    Node node(std::size_t index) noexcept { return {compiled_graph_->node(index), storage_}; }
    Node node(const CompiledNode &compiled_node) noexcept { return {compiled_node, storage_}; }
    const CompiledNode &compiled_node(std::size_t index) const noexcept { return compiled_graph_->node(index); }
    // Engine API. The graph must declare queue use, be started and outer, and not be finalized. A stopped graph returns
    // a closed handle.
    // The target must identify a queue node with a retained output runtime type.
    [[nodiscard]] Queue make_queue(std::size_t target);
    // Engine API. Bind once before start. Graphs without queues need no queue storage. The wakeup must outlive queue
    // admission closure by close_queue(), stop, or finalization.
    void bind_queue_wakeup(details::EngineWakeup &wakeup);
    // Engine API. Irreversibly closes queue admission, waits for admitted writers, and detaches the wakeup. Safe to
    // call again after a prior close.
    void close_queue() noexcept;

    void start(EvaluationContext &context, const RuntimeGraphInput *inputs = nullptr,
               std::optional<Scalar<>> label = std::nullopt);
    bool evaluate(EvaluationContext &context, const RuntimeGraphInput *inputs = nullptr);
    // Engine API. Evaluate one node using compact execution with caller-owned storage.
    bool evaluate_only_node(EvaluationContext &context, const RuntimeGraphInput *inputs = nullptr);
    void cancel_evaluation(EvaluationContext &context) noexcept;
    void stop(EvaluationContext &context, const RuntimeGraphInput *inputs = nullptr) noexcept;
    void finalize(EvaluationContext &context) noexcept;
    void finalize(GlobalState &global_state) noexcept;

    void schedule(std::size_t node_index) noexcept;
    void schedule_validity_check(std::size_t node_index) noexcept;

    // Engine-owned intrusive timer list head. These operations require timed scheduling storage.
    static constexpr std::uint32_t no_timer_owner = std::numeric_limits<std::uint32_t>::max();
    std::uint32_t timer_owner_head() const noexcept;
    void timer_owner_head(std::uint32_t slot) noexcept;

    // Suppresses propagation to the owning node and returns the previous state.
    bool set_owner_scheduling_suppressed(bool suppressed) noexcept;
    bool evaluation_pending() const noexcept;
    bool running() const noexcept { return started_ && !stopped_; }

    void update_reference_output(std::size_t node_index, Reference reference, EvaluationTime evaluation_time);
    void initialize_constant_output(std::size_t node_index, Scalar<> value, EvaluationTime evaluation_time);
    // Save this word between temporary borrowed views; spill words already live in borrowed storage.
    CompiledGraph::ScheduleWord input_validity() const noexcept { return inline_scheduling_.input_validity(); }

    void add_cycle_callback(void *receiver, void (*function)(void *, EvaluationContext &) noexcept,
                           bool call_on_stop = false);
    void remove_cycle_callback(const void *receiver) noexcept;
    void notify_dynamic_subscribers(details::DynamicSubscribers &subscribers, OutputChange change);
    void notify_dynamic_subscribers(details::DynamicSubscribers &subscribers, OutputChange change,
                                    const OutputChangeContext &publication_context);
    void notify_dynamic_subscriber(const details::DynamicNodeSubscriber &subscriber, OutputChange change) noexcept {
        auto active = subscriber.active();
        if (subscriber.controlled_activity()) {
            active = dynamic_input_active(subscriber.input_offset);
        }
        notify_node_subscriber(subscriber.node_index(), active, subscriber.required(),
                               active && !subscriber.required(),
                               change);
    }

  private:
    friend RuntimeGraphEvaluator;

    using ScheduleWord = CompiledGraph::ScheduleWord;
    using SchedulingInfo = CompiledGraph::SchedulingInfo;

    class ScheduledNodes;
    class CycleCallbacks;
    class OutputChangePublisher;
    struct QueueState;
    enum class NodeStatus : std::uint8_t { skipped, completed, pending };

    struct NodeOutputChange {
        TimeSeriesState prior_state;
        std::optional<OutputChange> change;
    };

    SchedulingInfo &scheduling_info(std::size_t word_index) noexcept {
        if (word_index == 0) {
            return inline_scheduling_;
        }

        const auto runtime_storage_size = compiled_graph_->runtime_storage_size();
        const auto spill_offset =
            (runtime_storage_size + alignof(SchedulingInfo) - 1) & ~(alignof(SchedulingInfo) - 1);
        return reinterpret_cast<SchedulingInfo *>(storage_ + spill_offset)[word_index - 1];
    }
    std::size_t runtime_allocation_size() const noexcept;
    std::size_t runtime_allocation_alignment() const noexcept;
    void initialize_storage();

    void notify_owner_scheduled() noexcept;
    CycleCallbacks *&cycle_callbacks() noexcept;
    CycleCallbacks *cycle_callbacks() const noexcept;
    QueueState *&queue_state() noexcept;
    QueueState *queue_state() const noexcept;
    void discard_queue() noexcept;
    void drain_queue(EvaluationContext &context);
    RuntimeGraph &outer_graph() noexcept;
    CycleCallbacks &require_cycle_callbacks();
    void run_cycle_callbacks(EvaluationContext &context) noexcept;
    void clear_cycle_callbacks(EvaluationContext &context) noexcept;
    std::optional<OutputChange> output_change(const CompiledNode &node, bool output_was_valid) const noexcept;
    std::optional<OutputChange> current_cycle_output_change(const CompiledNode &node) const noexcept;
    void publish_output(const CompiledNode &node, OutputChange change, TimeSeriesState prior_state);
    void notify_subscribers(std::span<const Subscriber> subscribers, OutputChange change);
    void notify_node_subscriber(std::size_t node_index, bool active, bool required, bool active_optional,
                                OutputChange change) noexcept;
    bool dynamic_input_active(std::uint32_t input_offset) const noexcept;
    void notify_runtime_graph_inputs(EvaluationContext &context);
    void initialize_inherited_time_series(std::size_t index, Reference reference);
    std::span<details::ServiceRequestBinding *> service_bindings() noexcept;
    NodeStatus apply_invalidation(const CompiledNode &node, std::size_t node_index,
                                  EvaluationContext &context, bool cancel_pending_evaluation,
                                  NodeOutputChange &output);
    NodeStatus evaluate_node(EvaluationContext &context, std::size_t node_index,
                             bool evaluation_requested, bool validity_check_requested, bool resuming,
                             NodeOutputChange &output);
    bool handle_node_exception(std::size_t node_index, EvaluationContext &context,
                               std::exception_ptr exception, bool cancel_evaluation);
    void stop_nodes(std::size_t node_count, EvaluationContext &context) noexcept;
    void cancel_node_evaluation(std::size_t node_index, EvaluationContext &context) noexcept;
    void cancel_paused_evaluation(EvaluationContext &context) noexcept;
    void clear_evaluation_requests() noexcept;
    bool inputs_are_valid(const CompiledNode &node, const EvaluationContext &context) const;
    const CompiledGraph *compiled_graph_;
    hg::allocator allocator_;
    RuntimeGraphEvaluator *evaluator_;
    GraphInstanceId instance_id_;
    std::byte *storage_{};
    EvaluationTime last_evaluation_time_{MIN_DT};
    EvaluationTime evaluation_time_{MIN_DT};
    // Only outer graphs use the global state pointer; inner graphs use the owner token.
    union {
        GlobalState *root_global_state_;
        RuntimeGraphSchedulingHandler::token_type owner_token_;
    };
    std::uint32_t paused_node_index_{std::numeric_limits<std::uint32_t>::max()};
    bool suppress_parent_scheduling_ : 1 {};
    bool owns_evaluator_ : 1 {};
    bool owns_storage_ : 1 {};
    bool started_ : 1 {};
    bool stopped_ : 1 {};
    bool finalized_ : 1 {};
    // Set when this graph adds a cycle callback. Nested graphs without records skip the outer record scan.
    bool adds_cycle_callbacks_ : 1 {};
    SchedulingInfo inline_scheduling_{};
};

static_assert(sizeof(RuntimeGraph) == 96);

} // namespace hg
