#include <hg/graph/details/mesh_node.hpp>

#include <hg/allocator.hpp>
#include <hg/details/evaluation_exception_capture.hpp>
#include <hg/graph/nested_graph.hpp>
#include <hg/graph/runtime_graph.hpp>
#include <hg/map/details/map_node_definition.hpp>
#include <hg/map/details/map_runtime.hpp>
#include <hg/node.hpp>
#include <hg/node/node_invocation.hpp>
#include <hg/node/runtime_signature_node_template.hpp>
#include <hg/scalar/value.hpp>
#include <hg/time_series/ref/ref_input.hpp>
#include <hg/time_series/ref/ref_output.hpp>
#include <hg/time_series/ref/ref_provider.hpp>
#include <hg/time_series/tsd/tsd_key_subscription.hpp>
#include <hg/time_series/tsd/tsd_output.hpp>
#include <hg/type/time_series_value_type.hpp>
#include <hg/util/index.hpp>
#include <hg/util/scope_exit.hpp>
#include <hg/util/sparse_bunch.hpp>

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <limits>
#include <memory_resource>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

namespace hg::details {
namespace {

class MeshRuntimeState;

inline constexpr unsigned char mesh_context_section_type{};

struct MeshContextSection : EvaluationContextSection {
    MeshRuntimeState *mesh;
    branch_id_t branch_id;

    MeshContextSection(MeshRuntimeState &mesh, branch_id_t branch_id) noexcept
        : EvaluationContextSection{nullptr, &mesh_context_section_type}, mesh{&mesh}, branch_id{branch_id} {}

    static const MeshContextSection &find(const EvaluationContext &context, std::size_t depth) {
        const auto *section = context.find_section(&mesh_context_section_type, depth);
        if (section == nullptr) {
            throw std::logic_error{"a mesh dependency has no matching evaluation context"};
        }
        return *static_cast<const MeshContextSection *>(section);
    }
};

using KEY = ScalarVariable<"KEY", Hashable>;
using ITEM = TimeSeriesVariable<"ITEM">;

struct MeshDependencyState {
    static constexpr auto no_edge = std::numeric_limits<std::uint32_t>::max();

    MeshRuntimeState *mesh{};
    std::uint32_t edge{no_edge};

    bool evaluate(const Scalar<> &key,
                  const In<REF<ITEM, TimeSeriesGuarantee::deduplicated>, dynamic_binding> &item,
                  const Out<REF<ITEM, TimeSeriesGuarantee::deduplicated>> &output, EvaluationContext &context,
                  std::uint32_t mesh_depth);
    void invalidate(const In<REF<ITEM, TimeSeriesGuarantee::deduplicated>, dynamic_binding> &item,
                    const Out<REF<ITEM, TimeSeriesGuarantee::deduplicated>> &output);
    void deactivate() noexcept;
    void finalize() noexcept;
};

struct mesh_dependency_scalar {
    Scalar<KEY> key;
    std::uint32_t mesh_depth;
    State<MeshDependencyState> state;
    In<REF<ITEM, TimeSeriesGuarantee::deduplicated>, dynamic_binding> item;
    Out<REF<ITEM, TimeSeriesGuarantee::deduplicated>> output;

    void start(EvaluationContext *context) const noexcept { context->schedule_now(); }

    bool evaluate(EvaluationContext *context) const {
        return state->evaluate(Scalar<>::from(key), item, output, *context, mesh_depth);
    }

    void stop() const noexcept { state->deactivate(); }
    void finalize() const noexcept { state->finalize(); }
};

struct mesh_dependency_time_series {
    In<TS<KEY>> key;
    std::uint32_t mesh_depth;
    State<MeshDependencyState> state;
    In<REF<ITEM, TimeSeriesGuarantee::deduplicated>, dynamic_binding> item;
    Out<REF<ITEM, TimeSeriesGuarantee::deduplicated>> output;

    bool evaluate(EvaluationContext *context) const {
        const auto value = key.value_view();
        return state->evaluate(Scalar<>::from(value), item, output, *context, mesh_depth);
    }

    void on_invalidation() const { state->invalidate(item, output); }
    void stop() const noexcept { state->deactivate(); }
    void finalize() const noexcept { state->finalize(); }
};

const auto mesh_dependency_scalar_node = node<mesh_dependency_scalar>();
const auto mesh_dependency_time_series_node = node<mesh_dependency_time_series>();

struct CompiledMeshGraph {
    CompiledMapGraph map;
};

struct MeshNodeState {
    MeshRuntimeState *runtime{};
};

using MeshInvocation = NodeInvocation<CompiledMeshGraph, MeshNodeState>;

class MeshRuntimeState {
    static constexpr auto no_dependency = std::numeric_limits<std::uint32_t>::max() >> 1;

    struct BranchState {
        std::uint32_t first_dependency{no_dependency};
        std::uint32_t next_queued{no_dependency};
        union {
            std::uint32_t first_dependent;
            std::uint32_t destruction_dependent_count;
        };
        std::uint32_t dependent_count : 31 {};
        std::uint32_t stop_queued : 1 {};

        BranchState() noexcept : first_dependent{no_dependency} {}
    };

    static_assert(sizeof(BranchState) == 4 * sizeof(std::uint32_t));

    struct DependencyEdge {
        union {
            std::uint32_t branch_id{};
            std::uint32_t free_next;
        };
        std::uint32_t dependency_id : 31 {no_dependency};
        std::uint32_t active : 1 {};
        std::uint32_t dependency_previous{no_dependency};
        std::uint32_t dependency_next{no_dependency};
        std::uint32_t dependent_previous{no_dependency};
        std::uint32_t dependent_next{no_dependency};
    };

    static_assert(sizeof(DependencyEdge) == 6 * sizeof(std::uint32_t));

    struct EvaluationFrame {
        branch_id_t branch_id;
        std::uint32_t dependency_cursor{no_dependency};
        bool failed{};
    };

    struct CycleSearchFrame {
        branch_id_t branch_id;
        std::uint32_t dependency_cursor;
    };

  public:
    struct DependencyResult {
        TsdItemReferenceInput item;
        bool pending{};
    };

    MeshRuntimeState(allocator memory, EvaluationContext &context)
        : memory_{memory}, branches_{memory}, edges_{&memory.memory_resource()},
          evaluation_stack_{&memory.memory_resource()}, cycle_stack_{&memory.memory_resource()},
          dependencies_to_unlink_{&memory.memory_resource()} {
        branches_.entries().bind_evaluator(
            context, {.receiver = this, .inner_scheduled = inner_graph_scheduled});
    }

    MeshRuntimeState(const MeshRuntimeState &) = delete;
    MeshRuntimeState &operator=(const MeshRuntimeState &) = delete;

    ~MeshRuntimeState() {
        branch_states_.release_with(branch_state_positions_, memory_.memory_resource(),
                                    [&](BranchState *state) noexcept { std::destroy_at(state); });
        branch_state_positions_.release(memory_.memory_resource());
        active_evaluation_.release(memory_.memory_resource());
        cycle_visited_.release(memory_.memory_resource());
    }

    bool evaluate(const CompiledMeshGraph &compiled, MeshInvocation invocation) {
        evaluation_active_ = true;
        auto clear_active = util::scope_exit{[&]() noexcept { evaluation_active_ = false; }};
        initialize_output_reference(compiled, invocation);
        const auto *capture_section = EvaluationExceptionCaptureSection::find(invocation.context());

        if (!evaluation_stack_.empty()) {
            if (!evaluate_branches(compiled, invocation, capture_section)) {
                return false;
            }

            process_stops(compiled, invocation);
            if (!evaluate_ready(compiled, invocation, capture_section)) {
                return false;
            }
            process_stops(compiled, invocation);
            return true;
        }

        branches_.update(compiled.map, invocation, [&](MapEntries::Entry &entry) {
            auto &state = branch_state(entry.branch_id);
            const auto should_run = entry.presence_count != 0 || state.dependent_count != 0;
            if (should_run == entry.inner_graph.running()) {
                return;
            }
            if (should_run) {
                start(entry, compiled, invocation);
            } else {
                queue_stop(entry.branch_id);
            }
        });

        process_stops(compiled, invocation);
        if (!evaluate_ready(compiled, invocation, capture_section)) {
            return false;
        }
        process_stops(compiled, invocation);
        return true;
    }

    void stop(EvaluationContext &context) noexcept {
        branches_.stop_all(context);
        evaluation_stack_.clear();
        active_evaluation_.clear();
        dependencies_to_unlink_.clear();
        pending_dependency_ = no_dependency;
        dependency_unlink_pending_ = false;
        first_pending_stop_ = no_dependency;
        for (const auto branch_id : branch_state_positions_) {
            auto &state = branch_states_[branch_id];
            state.stop_queued = false;
            state.next_queued = no_dependency;
        }
    }

    void cancel_evaluation(EvaluationContext &context) noexcept {
        for (auto frame = evaluation_stack_.rbegin(); frame != evaluation_stack_.rend(); ++frame) {
            auto &entry = branches_.entries().table().value_at(frame->branch_id);
            auto section = MeshContextSection{*this, frame->branch_id};
            auto branch_context = context.child(section);
            entry.inner_graph.cancel_evaluation(branch_context);
        }

        evaluation_stack_.clear();
        active_evaluation_.clear();
        pending_dependency_ = no_dependency;
    }

    void destroy(EvaluationContext &context) noexcept {
        auto &entries = branches_.entries();
        branches_.stop_all(context);
        for (const auto item : entries.table()) {
            auto &state = existing_branch_state(item.value.branch_id);
            state.destruction_dependent_count = 0;
            state.next_queued = no_dependency;
        }
        for (const auto &edge : edges_) {
            if (edge.dependency_id != no_dependency) {
                ++existing_branch_state(edge.dependency_id).destruction_dependent_count;
            }
        }

        auto first = no_dependency;
        for (const auto item : entries.table()) {
            auto &state = existing_branch_state(item.value.branch_id);
            if (state.destruction_dependent_count == 0) {
                state.next_queued = first;
                first = item.value.branch_id;
            }
        }

        destroying_ = true;
        auto destroyed = std::size_t{};
        while (first != no_dependency) {
            const auto branch_id = first;
            auto &state = existing_branch_state(branch_id);
            first = state.next_queued;
            entries.table().value_at(branch_id).inner_graph.stop_and_destroy(context);

            auto edge_index = state.first_dependency;
            while (edge_index != no_dependency) {
                auto &edge = edges_[edge_index];
                const auto next = edge.dependency_next;
                if (edge.dependency_id != no_dependency) {
                    auto &dependency = existing_branch_state(edge.dependency_id);
                    --dependency.destruction_dependent_count;
                    if (dependency.destruction_dependent_count == 0) {
                        dependency.next_queued = first;
                        first = edge.dependency_id;
                    }
                }
                discard_edge(edge_index);
                edge_index = next;
            }
            state.first_dependency = no_dependency;
            ++destroyed;
        }
        destroying_ = false;
        assert(destroyed == entries.table().size());

        dependencies_to_unlink_.clear();
        dependency_unlink_pending_ = false;

        auto memory = context.runtime_graph().allocation();
        ReferenceProvider::finalize_root(output_reference_, memory);
        memory.delete_object(this);
    }

    DependencyResult resolve_dependency(branch_id_t branch_id, std::uint32_t &edge_index, const Scalar<> &key) {
        if (!evaluation_active_) {
            throw std::logic_error{"a mesh dependency request is outside mesh evaluation"};
        }

        if (edge_index == MeshDependencyState::no_edge) {
            edge_index = add_edge(branch_id);
        } else if (edges_[edge_index].branch_id != branch_id) {
            throw std::logic_error{"a mesh dependency moved between branches"};
        }

        auto &dependency_entry = branches_.entries().require(key);
        if (dependency_entry.branch_id >= no_dependency) {
            throw std::length_error{"a mesh has too many branches for runtime dependencies"};
        }
        auto &dependency = branch_state(dependency_entry.branch_id);
        auto &edge = edges_[edge_index];
        if (edge.dependency_id != dependency_entry.branch_id || !edge.active) {
            require_acyclic(branch_id, dependency_entry.branch_id);

            if (edge.dependency_id != dependency_entry.branch_id) {
                if (edge.active) {
                    edge.active = false;
                    release_dependency(edge.dependency_id);
                }
                unlink_dependency(edge_index);
                link_dependency(edge_index, dependency_entry.branch_id);
            }

            ++dependency.dependent_count;
            edge.active = true;
        }

        auto item = tsd_item_reference_input(Reference{&output_reference_}, key);

        const auto evaluation_required =
            !dependency_entry.inner_graph.running() || branches_.entries().ready().contains(dependency_entry.branch_id);
        if (evaluation_required) {
            pending_dependency_ = dependency_entry.branch_id;
            return {
                .item = item,
                .pending = true,
            };
        }

        return {.item = item};
    }

    void deactivate_dependency(std::uint32_t edge_index) {
        if (edge_index == MeshDependencyState::no_edge || !edges_[edge_index].active) {
            return;
        }
        auto &edge = edges_[edge_index];
        edge.active = false;
        release_dependency(edge.dependency_id);
    }

    void remove_dependency(std::uint32_t edge_index) noexcept {
        if (edge_index == MeshDependencyState::no_edge || destroying_) {
            return;
        }

        auto &edge = edges_[edge_index];
        if (edge.active) {
            edge.active = false;
            release_dependency(edge.dependency_id);
        }
        discard_edge(edge_index);
    }

  private:
    using Entry = MapEntries::Entry;

    void initialize_output_reference(const CompiledMeshGraph &compiled, MeshInvocation invocation) {
        if (!compiled.map.nested.output_node || output_reference_.owner_graph != nullptr) {
            return;
        }

        invocation.initialize_output_reference(output_reference_);
    }

    BranchState &branch_state(branch_id_t branch_id) {
        if (auto *state = branch_states_.get(branch_id, branch_state_positions_)) {
            return *state;
        }

        branch_state_positions_.set(branch_id, memory_.memory_resource());
        auto reset_position = util::scope_exit{[&]() noexcept { branch_state_positions_.reset(branch_id); }};
        auto &result = branch_states_.emplace_at(branch_id, memory_.memory_resource());
        reset_position.release();
        return result;
    }

    BranchState &existing_branch_state(branch_id_t branch_id) noexcept {
        auto *state = branch_states_.get(branch_id, branch_state_positions_);
        assert(state != nullptr);
        return *state;
    }

    void start(Entry &entry, const CompiledMeshGraph &compiled, MeshInvocation invocation) {
        auto section = MeshContextSection{*this, entry.branch_id};
        auto branch_context = invocation.context().child(section);
        branches_.start(entry, compiled.map, invocation, branch_context);
    }

    void queue_stop(branch_id_t branch_id) {
        auto &state = branch_state(branch_id);
        if (state.stop_queued) {
            return;
        }
        state.stop_queued = true;
        state.next_queued = first_pending_stop_;
        first_pending_stop_ = branch_id;
    }

    void release_dependency(branch_id_t dependency_id) {
        auto &dependency = branch_state(dependency_id);
        if (dependency.dependent_count == 0) {
            throw std::logic_error{"mesh dependency count underflow"};
        }

        --dependency.dependent_count;
        const auto &entry = branches_.entries().table().value_at(dependency_id);
        if (dependency.dependent_count == 0 && entry.presence_count == 0) {
            queue_stop(dependency_id);
        }
    }

    void queue_dependency_unlink(branch_id_t branch_id, EvaluationContext &context) {
        dependencies_to_unlink_.push_back(branch_id);
        if (dependency_unlink_pending_) {
            return;
        }

        context.add_cycle_callback(this, unlink_stopped_dependencies_callback);
        dependency_unlink_pending_ = true;
    }

    static void unlink_stopped_dependencies_callback(void *receiver, EvaluationContext &) noexcept {
        static_cast<MeshRuntimeState *>(receiver)->unlink_stopped_dependencies();
    }

    void unlink_stopped_dependencies() noexcept {
        dependency_unlink_pending_ = false;
        for (const auto branch_id : dependencies_to_unlink_) {
            auto edge_index = existing_branch_state(branch_id).first_dependent;
            while (edge_index != no_dependency) {
                const auto next = edges_[edge_index].dependent_next;
                if (!edges_[edge_index].active) {
                    unlink_dependency(edge_index);
                }
                edge_index = next;
            }
        }
        dependencies_to_unlink_.clear();
    }

    void process_stops(const CompiledMeshGraph &compiled, MeshInvocation invocation) {
        auto stops = std::pmr::vector<branch_id_t>{&memory_.memory_resource()};
        while (first_pending_stop_ != no_dependency) {
            const auto branch_id = first_pending_stop_;
            auto &state = branch_state(branch_id);
            first_pending_stop_ = std::exchange(state.next_queued, no_dependency);
            state.stop_queued = false;

            auto &entry = branches_.entries().table().value_at(branch_id);
            if (entry.presence_count != 0 || state.dependent_count != 0 || !entry.inner_graph.running()) {
                continue;
            }

            for (auto edge_index = state.first_dependency; edge_index != no_dependency;) {
                auto &edge = edges_[edge_index];
                edge_index = edge.dependency_next;
                if (!edge.active) {
                    continue;
                }
                edge.active = false;
                release_dependency(edge.dependency_id);
            }

            stops.push_back(branch_id);
        }
        for (auto position = stops.size(); position != 0; --position) {
            auto &entry = branches_.entries().table().value_at(stops[position - 1]);
            branches_.stop(entry, invocation.context());
            queue_dependency_unlink(entry.branch_id, invocation.context());
            erase_output(compiled, invocation, entry);
        }
    }

    bool evaluate_ready(const CompiledMeshGraph &compiled, MeshInvocation invocation,
                        const EvaluationExceptionCaptureSection *capture_section) {
        auto &ready = branches_.entries().ready();
        while (ready.begin() != ready.end()) {
            const auto branch_id = *ready.begin();
            ready.reset(branch_id);

            auto &entry = branches_.entries().table().value_at(branch_id);
            if (!entry.inner_graph.running()) {
                continue;
            }

            evaluation_stack_.clear();
            active_evaluation_.clear();
            push_evaluation(branch_id);
            if (!evaluate_branches(compiled, invocation, capture_section)) {
                return false;
            }
            process_stops(compiled, invocation);
        }
        return true;
    }

    bool evaluate_branches(const CompiledMeshGraph &compiled, MeshInvocation invocation,
                           const EvaluationExceptionCaptureSection *capture_section) {
        while (!evaluation_stack_.empty()) {
            auto &frame = evaluation_stack_.back();
            auto &state = branch_state(frame.branch_id);

            auto pushed_dependency = false;
            if (frame.dependency_cursor == no_dependency) {
                frame.dependency_cursor = state.first_dependency;
            }
            while (frame.dependency_cursor != no_dependency) {
                const auto edge_index =
                    std::exchange(frame.dependency_cursor, edges_[frame.dependency_cursor].dependency_next);
                const auto &edge = edges_[edge_index];
                const auto dependency = edge.dependency_id;
                if (!edge.active || dependency == no_dependency || !branches_.entries().ready().contains(dependency)) {
                    continue;
                }

                ensure_running(compiled, invocation, dependency);
                push_evaluation(dependency);
                pushed_dependency = true;
                break;
            }
            if (pushed_dependency) {
                continue;
            }

            auto &entry = branches_.entries().table().value_at(frame.branch_id);
            auto section = MeshContextSection{*this, frame.branch_id};
            auto branch_context = invocation.context().child(section);
            auto branch_failures = std::size_t{};
            auto complete = false;
            if (capture_section != nullptr) {
                auto branch_capture = EvaluationExceptionCaptureSection{
                    *capture_section->capture, capture_section->keep_running, &branch_failures};
                auto capture_context = branch_context.child(branch_capture);
                complete = entry.inner_graph.evaluate(capture_context);
            } else {
                complete = entry.inner_graph.evaluate(branch_context);
            }
            frame.failed = frame.failed || branch_failures != 0;
            if (!complete) {
                if (pending_dependency_ == no_dependency) {
                    return false;
                }
                const auto dependency_id = std::exchange(pending_dependency_, no_dependency);
                ensure_running(compiled, invocation, dependency_id);
                push_evaluation(dependency_id);
                continue;
            }

            publish_output(compiled, invocation, entry, frame.failed);
            branches_.entries().ready().reset(frame.branch_id);
            active_evaluation_.reset(frame.branch_id);
            evaluation_stack_.pop_back();
        }
        return true;
    }

    void ensure_running(const CompiledMeshGraph &compiled, MeshInvocation invocation, branch_id_t branch_id) {
        auto &entry = branches_.entries().table().value_at(branch_id);
        if (!entry.inner_graph.running()) {
            start(entry, compiled, invocation);
        }
    }

    void push_evaluation(branch_id_t branch_id) {
        if (active_evaluation_.contains(branch_id)) {
            throw std::runtime_error{"mesh branch dependency cycle"};
        }

        active_evaluation_.set(branch_id, memory_.memory_resource());
        branches_.entries().ready().reset(branch_id);
        evaluation_stack_.push_back({branch_id, no_dependency});
    }

    void link_dependency(std::uint32_t edge_index, branch_id_t dependency_id) {
        auto &dependency = branch_state(dependency_id);
        auto &edge = edges_[edge_index];
        edge.dependency_id = dependency_id;
        edge.dependent_previous = no_dependency;
        edge.dependent_next = dependency.first_dependent;
        if (edge.dependent_next != no_dependency) {
            edges_[edge.dependent_next].dependent_previous = edge_index;
        }
        dependency.first_dependent = edge_index;
    }

    void unlink_dependency(std::uint32_t edge_index) noexcept {
        auto &edge = edges_[edge_index];
        if (edge.dependency_id == no_dependency) {
            return;
        }

        auto &dependency = existing_branch_state(edge.dependency_id);
        if (edge.dependent_previous == no_dependency) {
            dependency.first_dependent = edge.dependent_next;
        } else {
            edges_[edge.dependent_previous].dependent_next = edge.dependent_next;
        }
        if (edge.dependent_next != no_dependency) {
            edges_[edge.dependent_next].dependent_previous = edge.dependent_previous;
        }

        edge.dependency_id = no_dependency;
        edge.dependent_previous = no_dependency;
        edge.dependent_next = no_dependency;
    }

    void discard_edge(std::uint32_t edge_index) noexcept {
        auto &edge = edges_[edge_index];
        if (!destroying_) {
            unlink_dependency(edge_index);
        }
        auto &branch = existing_branch_state(edge.branch_id);
        if (edge.dependency_previous == no_dependency) {
            branch.first_dependency = edge.dependency_next;
        } else {
            edges_[edge.dependency_previous].dependency_next = edge.dependency_next;
        }
        if (edge.dependency_next != no_dependency) {
            edges_[edge.dependency_next].dependency_previous = edge.dependency_previous;
        }

        edge.free_next = free_edge_;
        edge.dependency_id = no_dependency;
        edge.active = false;
        free_edge_ = edge_index;
    }

    std::uint32_t add_edge(branch_id_t branch_id) {
        const auto index = [&] {
            if (free_edge_ == no_dependency) {
                if (edges_.size() >= no_dependency) {
                    throw std::length_error{"a mesh has too many runtime dependencies"};
                }
                const auto result = static_cast<std::uint32_t>(edges_.size());
                edges_.push_back({});
                return result;
            }
            const auto result = free_edge_;
            free_edge_ = edges_[result].free_next;
            return result;
        }();

        auto &branch = branch_state(branch_id);
        auto &edge = edges_[index];
        edge = {
            .branch_id = branch_id,
            .dependency_id = no_dependency,
            .active = false,
            .dependency_previous = no_dependency,
            .dependency_next = branch.first_dependency,
            .dependent_previous = no_dependency,
            .dependent_next = no_dependency,
        };
        if (branch.first_dependency != no_dependency) {
            edges_[branch.first_dependency].dependency_previous = index;
        }
        branch.first_dependency = index;
        return index;
    }

    void require_acyclic(branch_id_t branch_id, branch_id_t dependency_id) {
        if (branch_id == dependency_id) {
            throw std::runtime_error{"mesh branch dependency cycle"};
        }

        cycle_stack_.clear();
        cycle_visited_.clear();
        cycle_visited_.set(dependency_id, memory_.memory_resource());
        cycle_stack_.push_back({dependency_id, branch_state(dependency_id).first_dependency});

        while (!cycle_stack_.empty()) {
            auto &frame = cycle_stack_.back();
            if (frame.dependency_cursor == no_dependency) {
                cycle_stack_.pop_back();
                continue;
            }

            const auto &edge = edges_[frame.dependency_cursor];
            frame.dependency_cursor = edge.dependency_next;
            const auto dependency = edge.dependency_id;
            if (!edge.active || cycle_visited_.contains(dependency)) {
                continue;
            }
            if (dependency == branch_id) {
                throw std::runtime_error{"mesh branch dependency cycle"};
            }

            cycle_visited_.set(dependency, memory_.memory_resource());
            cycle_stack_.push_back({dependency, branch_state(dependency).first_dependency});
        }
    }

    void publish_output(const CompiledMeshGraph &compiled, MeshInvocation invocation, Entry &entry, bool failed) {
        if (!compiled.map.nested.output_node) {
            return;
        }

        auto output = invocation.template output<TSD<SCALAR, REF<TS_T>>>();
        const auto key = branches_.entries().key(entry);
        auto item = output[Scalar<SCALAR>::from(key)];
        if (failed) {
            if (item.valid()) {
                item.invalidate();
                ReferenceProvider::notify_item_bindings(Reference{&output_reference_},
                                                        output.item_id(Scalar<SCALAR>::from(key)),
                                                        invocation.context());
            }
            return;
        }

        const auto result = entry.inner_graph.output(compiled.map.nested);
        const auto had_reference = item.valid();
        const auto reference_changed = had_reference != static_cast<bool>(result) ||
                                       (had_reference && item.value() != result);
        if (result) {
            item.set_value(result);
        } else {
            item.invalidate();
        }
        if (reference_changed) {
            ReferenceProvider::notify_item_bindings(Reference{&output_reference_},
                                                    output.item_id(Scalar<SCALAR>::from(key)),
                                                    invocation.context());
        }
    }

    void erase_output(const CompiledMeshGraph &compiled, MeshInvocation invocation, Entry &entry) {
        if (!compiled.map.nested.output_node) {
            return;
        }

        auto output = invocation.template output<TSD<SCALAR, REF<TS_T>>>();
        const auto key = branches_.entries().key(entry);
        const auto id = output.item_id(Scalar<SCALAR>::from(key));
        if (output.erase(Scalar<SCALAR>::from(key))) {
            ReferenceProvider::notify_item_bindings(Reference{&output_reference_}, id, invocation.context());
        }
    }

    static void inner_graph_scheduled(void *receiver, RuntimeGraphSchedulingHandler::token_type token) noexcept {
        auto &runtime = *static_cast<MeshRuntimeState *>(receiver);
        runtime.branches_.entries().mark_ready(static_cast<branch_id_t>(token));
    }

    allocator memory_;
    MapRuntime branches_;
    std::pmr::vector<DependencyEdge> edges_;
    std::uint32_t free_edge_{no_dependency};
    util::sparse_bunch<BranchState> branch_states_;
    util::occupancy_index branch_state_positions_;
    std::uint32_t first_pending_stop_{no_dependency};
    std::pmr::vector<EvaluationFrame> evaluation_stack_;
    util::index<> active_evaluation_;
    std::pmr::vector<CycleSearchFrame> cycle_stack_;
    util::index<> cycle_visited_;
    std::pmr::vector<branch_id_t> dependencies_to_unlink_;
    RootReference output_reference_;
    branch_id_t pending_dependency_{no_dependency};
    bool dependency_unlink_pending_{};
    bool evaluation_active_{};
    bool destroying_{};
};

bool MeshDependencyState::evaluate(const Scalar<> &key,
                                   const In<REF<ITEM, TimeSeriesGuarantee::deduplicated>, dynamic_binding> &item,
                                   const Out<REF<ITEM, TimeSeriesGuarantee::deduplicated>> &output,
                                   EvaluationContext &context, std::uint32_t mesh_depth) {
    const auto &section = MeshContextSection::find(context, mesh_depth);
    if (mesh != nullptr && mesh != section.mesh) {
        throw std::logic_error{"a mesh dependency changed its target mesh"};
    }
    mesh = section.mesh;

    const auto dependency = section.mesh->resolve_dependency(section.branch_id, edge, key);
    const auto selected = In<REF<ITEM, TimeSeriesGuarantee::deduplicated>>{
        *dependency.item.last_updated, dependency.item.binding, *dependency.item.runtime_type,
        dependency.item.modified};
    item.bind(selected);
    if (dependency.pending) {
        return false;
    }

    output.copy(item);
    return true;
}

void MeshDependencyState::invalidate(
    const In<REF<ITEM, TimeSeriesGuarantee::deduplicated>, dynamic_binding> &item,
    const Out<REF<ITEM, TimeSeriesGuarantee::deduplicated>> &output) {
    deactivate();
    item.unbind();
    output.invalidate();
}

void MeshDependencyState::deactivate() noexcept {
    if (mesh != nullptr) {
        mesh->deactivate_dependency(edge);
    }
}

void MeshDependencyState::finalize() noexcept {
    if (mesh != nullptr) {
        mesh->remove_dependency(edge);
        *this = {};
    }
}

class MeshNodeDefinition : public MapNodeDefinition {
  public:
    using compiled_data_type = CompiledMeshGraph;
    using state_type = MeshNodeState;

    static constexpr bool uses_cycle_callbacks = true;
    using MapNodeDefinition::MapNodeDefinition;

    compiled_data_type compile(const ResolvedSignature &signature, allocator &memory) const {
        return {
            .map = MapNodeDefinition::compile(signature, memory),
        };
    }

    static bool evaluate(NodeInvocation<compiled_data_type, state_type> invocation) {
        auto &state = invocation.state();
        if (state.runtime == nullptr) {
            auto memory = invocation.context().runtime_graph().allocation();
            state.runtime = memory.new_object<MeshRuntimeState>(memory, invocation.context());
        }
        return state.runtime->evaluate(invocation.compiled_data(), invocation);
    }

    static void cancel_evaluation(NodeInvocation<compiled_data_type, state_type> invocation) noexcept {
        if (invocation.state().runtime != nullptr) {
            invocation.state().runtime->cancel_evaluation(invocation.context());
        }
    }

    static void stop(NodeInvocation<compiled_data_type, state_type> invocation) noexcept {
        if (invocation.state().runtime != nullptr) {
            invocation.state().runtime->stop(invocation.context());
        }
    }

    static void destroy_state(NodeInvocation<compiled_data_type, state_type> invocation) noexcept {
        if (invocation.state().runtime != nullptr) {
            invocation.state().runtime->destroy(invocation.context());
            invocation.state().runtime = nullptr;
        }
    }
};

} // namespace

WiringPoint wire_mesh_dependency(const WiringArgument &key, std::size_t mesh_depth, const TimeSeriesType &target_type) {
    if (mesh_depth > std::numeric_limits<std::uint32_t>::max()) {
        throw WiringError{"mesh nesting exceeds the supported depth"};
    }

    auto type_map = TypeMap{};
    type_map.set(TimeSeriesVariableInstance<ITEM>::get(), &target_type);
    const auto depth = static_cast<std::uint32_t>(mesh_depth);

    if (key.is_time_series()) {
        const auto &time_series = static_cast<const TimeSeriesType &>(key.type());
        const auto *value = type_cast<TimeSeriesValueType>(&time_series.target_type());
        if (value == nullptr) {
            throw WiringError{"mesh()[key] requires a scalar or scalar-value time series key"};
        }

        return static_cast<WiringPoint>(mesh_dependency_time_series_node(type_map, key, depth));
    }
    if (key.is_scalar()) {
        return static_cast<WiringPoint>(mesh_dependency_scalar_node(type_map, key, depth));
    }

    throw WiringError{"mesh()[key] requires a scalar or scalar-value time series key"};
}

NodeTemplate make_mesh_node(MapGraphWiring wiring, const ResolvedSignature &outer_signature) {
    return NodeTemplate{RuntimeSignatureNodeTemplate<MeshNodeDefinition>{
        MeshNodeDefinition{std::move(wiring), outer_signature}}};
}

} // namespace hg::details
