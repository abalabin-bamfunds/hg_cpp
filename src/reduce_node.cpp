#include <hg/reduce/details/reduce_node.hpp>

#include <hg/allocator.hpp>
#include <hg/graph/details/compiled_graph_builder.hpp>
#include <hg/graph/details/graph_wiring_structure.hpp>
#include <hg/graph/details/nested_graph_context.hpp>
#include <hg/evaluation_profile.hpp>
#include <hg/graph/runtime_graph.hpp>
#include <hg/graph/runtime_graph_evaluator.hpp>
#include <hg/node/node_invocation.hpp>
#include <hg/node/runtime_signature_node_template.hpp>
#include <hg/reduce/details/reduce_node_definition.hpp>
#include <hg/time_series/ref/ref_input.hpp>
#include <hg/time_series/time_series_runtime_type.hpp>
#include <hg/time_series/ts/ts_output.hpp>
#include <hg/time_series/tss/tss_input.hpp>
#include <hg/time_series/tsd/tsd_input.hpp>
#include <hg/type/time_series_dict_type.hpp>
#include <hg/type/time_series_reference_type.hpp>
#include <hg/type/time_series_value_type.hpp>
#include <hg/util/hash_dictionary.hpp>
#include <hg/util/occupancy_index.hpp>
#include <hg/util/sparse_bunch.hpp>

#include <algorithm>
#include <array>
#include <cassert>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory_resource>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

namespace hg::details {
namespace {

struct CompactReduceRuntime;
struct NestedReduceRuntime;

struct CompactReduceNodeState {
    CompactReduceRuntime *runtime{};
};

struct NestedReduceNodeState {
    NestedReduceRuntime *runtime{};
};

using CompactReduceInvocation = NodeInvocation<CompiledCompactReduceGraph, CompactReduceNodeState>;
using NestedReduceInvocation = NodeInvocation<CompiledNestedReduceGraph, NestedReduceNodeState>;

using ReduceNodeIndex = util::occupancy_index::size_type;
inline constexpr auto invalid_reduce_node = util::occupancy_index::npos;
inline constexpr auto compact_pair_storage_block_size = std::size_t{4096};

struct ReduceTreeNode {
    ReduceNodeIndex parent{invalid_reduce_node};
    ReduceNodeIndex left{invalid_reduce_node};
    ReduceNodeIndex right{invalid_reduce_node};
    union {
        item_id_t item_id{};
        ReduceNodeIndex pair_index;
    };
    std::uint32_t flags{leaf_flag};

    static constexpr std::uint32_t leaf_flag = std::uint32_t{1} << 31;
    static constexpr std::uint32_t changed_flag = std::uint32_t{1} << 30;
    static constexpr std::uint32_t split_bit_mask = 0x1f;

    bool is_leaf() const noexcept { return (flags & leaf_flag) != 0; }
    std::uint8_t split_bit() const noexcept { return static_cast<std::uint8_t>(flags & split_bit_mask); }
    bool changed() const noexcept { return (flags & changed_flag) != 0; }
    void mark_changed() noexcept { flags |= changed_flag; }
    void clear_changed() noexcept { flags &= ~changed_flag; }
};

// Stores the valid items of a TSD in a compressed binary Patricia tree keyed by physical item ID. Each branch holds
// the index of the reducer pair that combines its children. The owning runtime supplies pairs through
// acquire_pair(branch_index), which returns invalid_reduce_node when branches have no pair, and
// release_pair(pair_index).
class ReduceTree {
  public:
    explicit ReduceTree(allocator memory) : memory_{memory} {}

    ReduceTree(const ReduceTree &) = delete;
    ReduceTree &operator=(const ReduceTree &) = delete;

    ReduceTreeNode &operator[](ReduceNodeIndex index) noexcept { return nodes_[index]; }
    const ReduceTreeNode &operator[](ReduceNodeIndex index) const noexcept { return nodes_[index]; }
    ReduceNodeIndex root() const noexcept { return root_; }
    bool empty() const noexcept { return root_ == invalid_reduce_node; }

    template <typename Keys, typename Items, typename Pairs>
    void insert_keys(const Keys &keys, const Items &items, Pairs &pairs) {
        keys.for_each([&](const auto &key) {
            const auto id = items.find_item_id(key);
            if (id != util::occupancy_index::npos) {
                insert(id, pairs);
            }
        });
    }

    template <typename Keys, typename Items, typename Pairs>
    void update_keys(const Keys &keys, const Items &items, Pairs &pairs) {
        if (!keys.modified()) {
            return;
        }

        items.for_each_removed_physical_id([&](item_id_t id) { remove(id, pairs); });
        keys.for_each_removed([&](const auto &key) {
            const auto id = items.find_item_id(key);
            if (id != util::occupancy_index::npos) {
                remove(id, pairs);
            }
        });
        keys.for_each_added([&](const auto &key) {
            const auto id = items.find_item_id(key);
            if (id != util::occupancy_index::npos) {
                insert(id, pairs);
            }
        });
    }

    template <typename Items> void mark_updated_paths(const Items &items) {
        items.for_each_updated([&](const auto &key) {
            const auto id = items.find_item_id(key);
            if (const auto *leaf = leaf_by_id_.find(id)) {
                mark_path_changed(*leaf);
            }
        });
    }

    void mark_path_changed(ReduceNodeIndex child) noexcept {
        auto current = child;
        auto parent = nodes_[current].parent;
        while (parent != invalid_reduce_node) {
            auto &branch = nodes_[parent];
            branch.mark_changed();
            current = parent;
            parent = branch.parent;
        }
    }

    // Releases the tree nodes. The caller releases the pairs.
    void clear() noexcept {
        auto &memory = memory_.memory_resource();
        leaf_by_id_.release(memory);
        nodes_.release(positions_, memory);
        positions_.release(memory);
        root_ = invalid_reduce_node;
    }

  private:
    static bool bit(item_id_t id, std::uint8_t bit) noexcept { return ((id >> bit) & 1U) != 0; }

    ReduceNodeIndex allocate_node() {
        auto &memory = memory_.memory_resource();
        const auto index = positions_.acquire(memory);
        try {
            nodes_.emplace_at(index, memory);
        } catch (...) {
            positions_.reset(index);
            throw;
        }
        return index;
    }

    void release_node(ReduceNodeIndex index) noexcept {
        nodes_.erase_at(index, memory_.memory_resource());
        positions_.reset(index);
    }

    template <typename Pairs> ReduceNodeIndex allocate_branch(std::uint8_t split_bit, Pairs &pairs) {
        const auto index = allocate_node();
        auto release = util::scope_exit{[&]() noexcept { release_node(index); }};
        nodes_[index].flags = split_bit;
        const auto pair_index = pairs.acquire_pair(index);

        nodes_[index].pair_index = pair_index;
        release.release();
        return index;
    }

    template <typename Pairs> void release_branch(ReduceNodeIndex index, Pairs &pairs) noexcept {
        const auto pair_index = nodes_[index].pair_index;
        if (pair_index != invalid_reduce_node) {
            pairs.release_pair(pair_index);
        }
        release_node(index);
    }

    template <typename Pairs> void insert(item_id_t id, Pairs &pairs) {
        if (leaf_by_id_.contains(id)) {
            return;
        }

        const auto leaf_index = allocate_node();
        auto release_leaf = util::scope_exit{[&]() noexcept { release_node(leaf_index); }};
        auto &leaf = nodes_[leaf_index];
        leaf.item_id = id;
        leaf_by_id_.try_emplace(id, memory_.memory_resource(), leaf_index);
        auto remove_leaf_record = util::scope_exit{[&]() noexcept {
            leaf_by_id_.erase(id, memory_.memory_resource());
        }};

        if (root_ == invalid_reduce_node) {
            root_ = leaf_index;
            release_leaf.release();
            remove_leaf_record.release();
            return;
        }

        auto existing_index = root_;
        while (!nodes_[existing_index].is_leaf()) {
            const auto &branch = nodes_[existing_index];
            existing_index = bit(id, branch.split_bit()) ? branch.right : branch.left;
        }
        const auto existing_id = nodes_[existing_index].item_id;
        const auto differing_bits = id ^ existing_id;
        const auto split_bit = static_cast<std::uint8_t>(std::bit_width(differing_bits) - 1);

        auto parent = invalid_reduce_node;
        auto subtree = root_;
        while (!nodes_[subtree].is_leaf() && nodes_[subtree].split_bit() > split_bit) {
            parent = subtree;
            const auto &branch = nodes_[subtree];
            subtree = bit(id, branch.split_bit()) ? branch.right : branch.left;
        }

        const auto branch_index = allocate_branch(split_bit, pairs);
        auto release_new_branch = util::scope_exit{[&]() noexcept { release_branch(branch_index, pairs); }};
        auto &branch = nodes_[branch_index];
        branch.parent = parent;
        branch.mark_changed();
        if (bit(id, split_bit)) {
            branch.left = subtree;
            branch.right = leaf_index;
        } else {
            branch.left = leaf_index;
            branch.right = subtree;
        }
        nodes_[subtree].parent = branch_index;
        leaf.parent = branch_index;

        if (parent == invalid_reduce_node) {
            root_ = branch_index;
        } else {
            auto &old_parent = nodes_[parent];
            if (old_parent.left == subtree) {
                old_parent.left = branch_index;
            } else {
                old_parent.right = branch_index;
            }
            old_parent.mark_changed();
        }

        mark_path_changed(branch_index);
        release_new_branch.release();
        release_leaf.release();
        remove_leaf_record.release();
    }

    template <typename Pairs> void remove(item_id_t id, Pairs &pairs) noexcept {
        const auto *found = leaf_by_id_.find(id);
        if (found == nullptr) {
            return;
        }
        const auto leaf_index = *found;
        leaf_by_id_.erase(id, memory_.memory_resource());
        const auto parent = nodes_[leaf_index].parent;
        if (parent == invalid_reduce_node) {
            root_ = invalid_reduce_node;
            release_node(leaf_index);
            return;
        }

        auto &branch = nodes_[parent];
        const auto sibling = branch.left == leaf_index ? branch.right : branch.left;
        const auto grandparent = branch.parent;
        nodes_[sibling].parent = grandparent;
        if (grandparent == invalid_reduce_node) {
            root_ = sibling;
        } else {
            auto &ancestor = nodes_[grandparent];
            if (ancestor.left == parent) {
                ancestor.left = sibling;
            } else {
                ancestor.right = sibling;
            }
            ancestor.mark_changed();
            mark_path_changed(sibling);
        }

        release_branch(parent, pairs);
        release_node(leaf_index);
    }

    allocator memory_;
    util::hash_dictionary<item_id_t, ReduceNodeIndex> leaf_by_id_;
    util::occupancy_index positions_;
    util::sparse_bunch<ReduceTreeNode> nodes_;
    ReduceNodeIndex root_{invalid_reduce_node};
};

struct CompactReduceInput {
    TimeSeriesState last_updated;
    const void *value{};
    const TimeSeriesRuntimeType *runtime_type{};
};

struct DenseReducePairState {
    static constexpr std::uint8_t left_input = 1U << 0;
    static constexpr std::uint8_t right_input = 1U << 1;
    static constexpr std::uint8_t both_inputs = left_input | right_input;

    CompiledGraph::ScheduleWord input_validity{};
    std::array<TimeSeriesState, 2> input_states{};
    std::uint8_t changed_inputs{};
    bool initialized{};
    bool profile_started{};
};

struct DenseReduceLevel {
    explicit DenseReduceLevel(std::pmr::memory_resource *memory) : pairs{memory}, dirty_pairs{memory} {}

    DenseReduceLevel(const DenseReduceLevel &) = delete;
    DenseReduceLevel &operator=(const DenseReduceLevel &) = delete;
    DenseReduceLevel(DenseReduceLevel &&) noexcept = default;
    DenseReduceLevel &operator=(DenseReduceLevel &&) noexcept = default;

    std::pmr::vector<DenseReducePairState> pairs;
    std::pmr::vector<std::size_t> dirty_pairs;
};

struct DenseReduceSource {
    std::size_t level{};
    std::size_t index{};
    bool leaf{};

    bool operator==(const DenseReduceSource &) const noexcept = default;
};

struct DenseReduceRemapping {
    std::size_t slot{};
    item_id_t new_id{};
};

class CompactReduceRuntime {
  public:
    explicit CompactReduceRuntime(allocator memory)
        : memory_{memory}, dense_levels_{&memory_.memory_resource()}, dense_item_ids_{&memory_.memory_resource()},
          compact_pair_blocks_{&memory_.memory_resource()} {}

    CompactReduceRuntime(const CompactReduceRuntime &) = delete;
    CompactReduceRuntime &operator=(const CompactReduceRuntime &) = delete;

    void evaluate(const CompiledCompactReduceGraph &compiled, CompactReduceInvocation invocation) {
        const auto values = invocation.template input<In<TSD<SCALAR, TS_T>>>(compiled.dictionary_parameter);
        if (!values.valid()) {
            clear_dense_graph();
            initialized_ = false;
            invocation.template output<TS_T>().invalidate();
            using_default_ = false;
            return;
        }

        auto force_publish = false;
        if (!initialized_) {
            build_dense_graph(compiled, values);
            initialized_ = true;
            force_publish = true;
        } else {
            update_dense_graph(values);
        }

        evaluate_dense_graph(values, invocation);
        publish_dense_result(compiled, values, invocation, force_publish);
    }

    void start(EvaluationContext &context) noexcept {
        profile_ = context.evaluation_profile();
        parent_graph_id_ = context.runtime_graph().instance_id();
        owner_node_index_ = static_cast<std::uint32_t>(context.node_index());
    }

    void stop() noexcept {
        if (profile_ != nullptr) {
            for (auto level_index = std::size_t{}; level_index < dense_levels_.size(); ++level_index) {
                auto &level = dense_levels_[level_index];
                for (auto pair_index = std::size_t{}; pair_index < level.pairs.size(); ++pair_index) {
                    stop_compact_pair(level_index, pair_index);
                }
            }
        }
        profile_ = nullptr;
    }

    void destroy() noexcept {
        profile_ = nullptr;
        clear_dense_graph();
        memory_.delete_object(this);
    }

  private:
    template <typename Values> CompactReduceInput compact_item(const Values &values, item_id_t id) const {
        const auto &runtime_type =
            static_cast<const TimeSeriesDictionaryRuntimeType &>(values.runtime_type());
        const auto item = runtime_type.item(values.last_updated_state(), values.data(), id);
        return {item.last_updated, item.last_updated.valid() ? item.value : nullptr, &item.runtime_type};
    }

    static std::size_t dense_pair_ordinal(std::size_t level_index, std::size_t pair_index) noexcept {
        assert(level_index < std::numeric_limits<std::size_t>::digits);
        const auto odd_index = pair_index * 2 + 1;
        assert(odd_index <= std::numeric_limits<std::size_t>::max() >> level_index);
        const auto ordinal = (odd_index << level_index) - 1;
        assert(static_cast<std::uint64_t>(ordinal) < (std::uint64_t{1} << 32));
        return ordinal;
    }

    GraphInstanceId compact_pair_graph_id(std::size_t level_index, std::size_t pair_index) const noexcept {
        return GraphInstanceId{compact_graph_id_base_.value + dense_pair_ordinal(level_index, pair_index)};
    }

    void start_compact_pair(std::size_t level_index, std::size_t pair_index) noexcept {
        if (profile_ == nullptr) {
            return;
        }

        const auto graph_id = compact_pair_graph_id(level_index, pair_index);
        profile_->start_graph(graph_id, *compact_graph_->graph, parent_graph_id_, owner_node_index_, std::nullopt);
        dense_levels_[level_index].pairs[pair_index].profile_started = true;
    }

    void stop_compact_pair(std::size_t level_index, std::size_t pair_index) noexcept {
        auto &pair_state = dense_levels_[level_index].pairs[pair_index];
        if (!pair_state.profile_started || profile_ == nullptr) {
            return;
        }

        const auto graph_id = compact_pair_graph_id(level_index, pair_index);
        profile_->stop_graph(graph_id);
        pair_state.profile_started = false;
    }

    std::byte *compact_pair_storage(std::size_t pair_ordinal) const noexcept {
        const auto block_index = pair_ordinal / compact_storage_slots_per_block_;
        const auto block_offset = pair_ordinal % compact_storage_slots_per_block_;
        assert(block_index < compact_pair_blocks_.size());
        assert(compact_pair_blocks_[block_index] != nullptr);
        return compact_pair_blocks_[block_index] + block_offset * compact_storage_stride_;
    }

    void initialize_compact_pair_storage(std::size_t pair_ordinal) {
        const auto block_index = pair_ordinal / compact_storage_slots_per_block_;
        while (compact_pair_blocks_.size() <= block_index) {
            compact_pair_blocks_.push_back(nullptr);
        }
        if (compact_pair_blocks_[block_index] == nullptr) {
            compact_pair_blocks_[block_index] = static_cast<std::byte *>(
                memory_.allocate_bytes(compact_storage_block_bytes_, compact_storage_alignment_));
        }

        const auto storage = std::span{compact_pair_storage(pair_ordinal), compact_storage_size_};
        RuntimeGraph::initialize_borrowed_storage(*compact_graph_->graph, storage);
    }

    static std::size_t dense_level_count(std::size_t leaf_count) noexcept {
        return leaf_count < 2 ? 0 : static_cast<std::size_t>(std::bit_width(leaf_count - 1));
    }

    static std::size_t dense_level_input_count(std::size_t leaf_count, std::size_t level_index) noexcept {
        if (leaf_count == 0) {
            return 0;
        }
        if (level_index >= std::numeric_limits<std::size_t>::digits) {
            return 1;
        }
        return 1 + ((leaf_count - 1) >> level_index);
    }

    std::optional<DenseReduceSource> dense_input_source(std::size_t level_index, std::size_t input_index,
                                                        std::size_t leaf_count) const {
        if (level_index == 0) {
            if (input_index >= leaf_count) {
                return std::nullopt;
            }
            return DenseReduceSource{0, input_index, true};
        }
        return dense_output_source(level_index - 1, input_index, leaf_count);
    }

    std::optional<DenseReduceSource> dense_output_source(std::size_t level_index, std::size_t output_index,
                                                         std::size_t leaf_count) const {
        const auto input_count = dense_level_input_count(leaf_count, level_index);
        const auto pair_count = input_count / 2;
        if (output_index < pair_count) {
            return DenseReduceSource{level_index, output_index, false};
        }
        if ((input_count & 1U) != 0 && output_index == pair_count) {
            return dense_input_source(level_index, input_count - 1, leaf_count);
        }
        return std::nullopt;
    }

    std::optional<DenseReduceSource> dense_root_source(std::size_t leaf_count,
                                                       const CompiledCompactReduceGraph &compact) const {
        if (leaf_count == 0) {
            return std::nullopt;
        }
        if (leaf_count == 1) {
            return DenseReduceSource{0, 0, true};
        }

        auto level_index = dense_level_count(leaf_count) - 1;
        auto source = dense_output_source(level_index, 0, leaf_count);
        while (source && !source->leaf && !compact.output_node) {
            const auto child_index = source->index * 2 + *compact.output_input;
            source = dense_input_source(source->level, child_index, leaf_count);
        }
        return source;
    }

    CompactReduceInput dense_source_value(const DenseReduceSource &source, const auto &values) const {
        if (source.leaf) {
            return compact_item(values, dense_item_ids_[source.index]);
        }

        const auto &compiled_node = compact_graph_->graph->node(*compact_graph_->output_node);
        const auto runtime_node = Node{compiled_node, compact_pair_storage(dense_pair_ordinal(source.level, source.index))};
        const auto &state = runtime_node.output_last_updated();
        return {state, state.valid() ? runtime_node.output_value() : nullptr, compact_graph_->output_runtime_type};
    }

    void mark_dense_pair_inputs(std::size_t level_index, std::size_t pair_index, std::uint8_t changed) {
        auto &level = dense_levels_[level_index];
        auto &pair = level.pairs[pair_index];
        if (pair.changed_inputs == 0) {
            level.dirty_pairs.push_back(pair_index);
        }
        pair.changed_inputs |= changed;
    }

    void mark_dense_input_changed(std::size_t level_index, std::size_t input_index) {
        if (!compact_has_output_node_) {
            return;
        }

        const auto leaf_count = dense_item_ids_.size();
        while (level_index < dense_levels_.size()) {
            const auto input_count = dense_level_input_count(leaf_count, level_index);
            const auto pair_count = input_count / 2;
            if (input_index < pair_count * 2) {
                const auto pair_index = input_index / 2;
                const auto mask = static_cast<std::uint8_t>((input_index & 1U) == 0
                                                                ? DenseReducePairState::left_input
                                                                : DenseReducePairState::right_input);
                mark_dense_pair_inputs(level_index, pair_index, mask);
                return;
            }

            if ((input_count & 1U) == 0 || input_index != pair_count * 2) {
                return;
            }
            input_index = pair_count;
            ++level_index;
        }
    }

    void append_dense_leaf(item_id_t id, std::pmr::vector<std::size_t> &changed_slots) {
        if (dense_slot_by_id_.contains(id)) {
            return;
        }

        const auto slot = dense_item_ids_.size();
        dense_item_ids_.push_back(id);
        auto rollback_id = util::scope_exit{[&]() noexcept { dense_item_ids_.pop_back(); }};
        const auto inserted = dense_slot_by_id_.try_emplace(id, memory_.memory_resource(), slot).second;
        if (!inserted) {
            return;
        }
        auto rollback_mapping = util::scope_exit{[&]() noexcept {
            dense_slot_by_id_.erase(id, memory_.memory_resource());
        }};
        changed_slots.push_back(slot);
        rollback_mapping.release();
        rollback_id.release();
    }

    void remove_dense_leaf(item_id_t id, std::pmr::vector<std::size_t> &changed_slots) {
        const auto *found = dense_slot_by_id_.find(id);
        if (found == nullptr) {
            return;
        }

        const auto slot = *found;
        const auto last_slot = dense_item_ids_.size() - 1;
        if (slot != last_slot) {
            changed_slots.push_back(slot);
        }
        dense_slot_by_id_.erase(id, memory_.memory_resource());
        if (slot != last_slot) {
            const auto moved_id = dense_item_ids_[last_slot];
            dense_item_ids_[slot] = moved_id;
            *dense_slot_by_id_.find(moved_id) = slot;
        }
        dense_item_ids_.pop_back();
    }

    void apply_dense_remappings(const auto &values, std::pmr::vector<std::size_t> &changed_slots) {
        auto remappings = std::pmr::vector<DenseReduceRemapping>{&memory_.memory_resource()};
        values.for_each_item_id_remapping([&](item_id_t old_id, item_id_t new_id) {
            if (old_id == new_id) {
                return;
            }
            if (const auto *slot = dense_slot_by_id_.find(old_id)) {
                remappings.push_back({*slot, new_id});
            }
        });

        for (const auto &remapping : remappings) {
            dense_slot_by_id_.erase(dense_item_ids_[remapping.slot], memory_.memory_resource());
        }
        for (const auto &remapping : remappings) {
            dense_item_ids_[remapping.slot] = remapping.new_id;
            const auto inserted =
                dense_slot_by_id_.try_emplace(remapping.new_id, memory_.memory_resource(), remapping.slot).second;
            if (!inserted) {
                throw std::logic_error{"sampled TSD item ID remapping is not one-to-one"};
            }
            changed_slots.push_back(remapping.slot);
        }
        for (const auto &remapping : remappings) {
            if (!compact_item(values, remapping.new_id).last_updated.valid()) {
                remove_dense_leaf(remapping.new_id, changed_slots);
            }
        }
    }

    void build_dense_graph(const CompiledCompactReduceGraph &compiled, const auto &values) {
        clear_dense_graph();
        compact_graph_ = &compiled;
        compact_has_output_node_ = compact_graph_->output_node.has_value();
        dense_root_changed_ = true;
        if (compact_has_output_node_) {
            compact_storage_size_ = RuntimeGraph::borrowed_storage_size(*compact_graph_->graph);
            compact_storage_alignment_ = RuntimeGraph::borrowed_storage_alignment(*compact_graph_->graph);
            if (compact_storage_size_ >
                std::numeric_limits<std::size_t>::max() - (compact_storage_alignment_ - 1)) {
                throw std::length_error{"reduce compact graph storage is too large"};
            }
            compact_storage_stride_ = (compact_storage_size_ + compact_storage_alignment_ - 1) &
                                      ~(compact_storage_alignment_ - 1);
            if (compact_storage_stride_ == 0) {
                throw std::length_error{"reduce compact graph storage is too large"};
            }
            compact_storage_slots_per_block_ =
                std::max<std::size_t>(1, compact_pair_storage_block_size / compact_storage_stride_);
            if (compact_storage_slots_per_block_ >
                std::numeric_limits<std::size_t>::max() / compact_storage_stride_) {
                throw std::length_error{"reduce compact graph storage is too large"};
            }
            compact_storage_block_bytes_ = compact_storage_slots_per_block_ * compact_storage_stride_;
            compact_graph_id_base_ = GraphInstanceIdAllocator::reserve(std::uint64_t{1} << 32).at(0);
        }

        values.for_each_id_value([&](item_id_t id, const auto &item) {
            if (!item.valid()) {
                return;
            }
            if (dense_slot_by_id_.contains(id)) {
                throw std::logic_error{"a TSD contains duplicate physical item IDs"};
            }
            dense_slot_by_id_.try_emplace(id, memory_.memory_resource(), dense_item_ids_.size());
            dense_item_ids_.push_back(id);
        });
        resize_dense_levels(0, dense_item_ids_.size());
    }

    void clear_dense_graph() noexcept {
        auto &memory = memory_.memory_resource();
        for (auto level_index = std::size_t{}; level_index < dense_levels_.size(); ++level_index) {
            auto &level = dense_levels_[level_index];
            for (auto pair_index = std::size_t{}; pair_index < level.pairs.size(); ++pair_index) {
                stop_compact_pair(level_index, pair_index);
            }
        }
        dense_levels_.clear();
        dense_item_ids_.clear();
        dense_slot_by_id_.release(memory);
        for (auto *block : compact_pair_blocks_) {
            if (block != nullptr) {
                memory_.deallocate_bytes(block, compact_storage_block_bytes_, compact_storage_alignment_);
            }
        }
        compact_pair_blocks_.clear();
        compact_storage_size_ = 0;
        compact_storage_alignment_ = 0;
        compact_storage_stride_ = 0;
        compact_storage_slots_per_block_ = 0;
        compact_storage_block_bytes_ = 0;
        compact_graph_ = nullptr;
        initialized_ = false;
        compact_has_output_node_ = false;
        dense_root_changed_ = false;
    }

    static bool same_dense_root_source(const std::optional<DenseReduceSource> &left, item_id_t left_item_id,
                                       const std::optional<DenseReduceSource> &right,
                                       item_id_t right_item_id) noexcept {
        if (left.has_value() != right.has_value()) {
            return false;
        }
        if (!left) {
            return true;
        }
        if (left->leaf != right->leaf) {
            return false;
        }
        if (left->leaf) {
            return left_item_id == right_item_id;
        }
        return left->level == right->level && left->index == right->index;
    }

    void update_dense_graph(const auto &values) {
        if (!values.modified()) {
            return;
        }

        const auto previous_leaf_count = dense_item_ids_.size();
        const auto previous_root = dense_root_source(previous_leaf_count, *compact_graph_);
        const auto previous_root_item_id = previous_root && previous_root->leaf
                                               ? dense_item_ids_[previous_root->index]
                                               : item_id_t{};
        auto changed_slots = std::pmr::vector<std::size_t>{&memory_.memory_resource()};
        values.for_each_removed_physical_id([&](item_id_t id) { remove_dense_leaf(id, changed_slots); });
        apply_dense_remappings(values, changed_slots);

        for (auto id = values.next_added_id(0); id != util::occupancy_index::npos;
             id = values.next_added_id(id + 1)) {
            if (compact_item(values, id).last_updated.valid()) {
                append_dense_leaf(id, changed_slots);
            }
        }
        values.for_each_updated([&](const auto &key) {
            const auto id = values.find_item_id(key);
            if (id == util::occupancy_index::npos) {
                return;
            }
            const auto item = compact_item(values, id);
            const auto *slot = dense_slot_by_id_.find(id);
            if (!item.last_updated.valid()) {
                remove_dense_leaf(id, changed_slots);
            } else if (slot != nullptr) {
                changed_slots.push_back(*slot);
            } else {
                append_dense_leaf(id, changed_slots);
            }
        });

        const auto leaf_count = dense_item_ids_.size();
        resize_dense_levels(previous_leaf_count, leaf_count);
        for (const auto slot : changed_slots) {
            if (slot < leaf_count) {
                mark_dense_input_changed(0, slot);
            }
        }

        const auto current_root = dense_root_source(leaf_count, *compact_graph_);
        const auto current_root_item_id = current_root && current_root->leaf ? dense_item_ids_[current_root->index]
                                                                            : item_id_t{};
        dense_root_changed_ = !same_dense_root_source(previous_root, previous_root_item_id, current_root,
                                                      current_root_item_id);
    }

    void resize_dense_levels(std::size_t previous_leaf_count, std::size_t leaf_count) {
        if (previous_leaf_count == leaf_count) {
            return;
        }
        if (!compact_has_output_node_) {
            return;
        }

        const auto level_count = dense_level_count(leaf_count);
        auto &memory = memory_.memory_resource();
        dense_levels_.reserve(level_count);
        while (dense_levels_.size() < level_count) {
            dense_levels_.emplace_back(&memory);
        }

        for (auto level_index = std::size_t{}; level_index < level_count; ++level_index) {
            auto &level = dense_levels_[level_index];
            level.dirty_pairs.clear();
            const auto previous_pair_count = level.pairs.size();
            const auto pair_count = dense_level_input_count(leaf_count, level_index) / 2;
            while (level.pairs.size() > pair_count) {
                stop_compact_pair(level_index, level.pairs.size() - 1);
                level.pairs.pop_back();
            }
            while (level.pairs.size() < pair_count) {
                const auto pair_index = level.pairs.size();
                level.pairs.emplace_back();
                auto &pair = level.pairs.back();
                initialize_compact_pair_storage(dense_pair_ordinal(level_index, pair_index));
                pair.changed_inputs = DenseReducePairState::both_inputs;
                level.dirty_pairs.push_back(pair_index);
                start_compact_pair(level_index, pair_index);
            }

            const auto common_pair_count = std::min(previous_pair_count, pair_count);
            if (common_pair_count == 0) {
                continue;
            }

            // A leaf-count change can alter a carried source only for the final common pair at each level.
            const auto pair_index = common_pair_count - 1;
            for (auto side = std::size_t{}; side < 2; ++side) {
                const auto input_index = pair_index * 2 + side;
                const auto previous_source = dense_input_source(level_index, input_index, previous_leaf_count);
                const auto current_source = dense_input_source(level_index, input_index, leaf_count);
                if (previous_source != current_source) {
                    const auto mask = static_cast<std::uint8_t>(side == 0 ? DenseReducePairState::left_input
                                                                          : DenseReducePairState::right_input);
                    mark_dense_pair_inputs(level_index, pair_index, mask);
                }
            }
        }

        while (dense_levels_.size() > level_count) {
            const auto level_index = dense_levels_.size() - 1;
            auto &level = dense_levels_.back();
            for (auto pair_index = std::size_t{}; pair_index < level.pairs.size(); ++pair_index) {
                stop_compact_pair(level_index, pair_index);
            }
            dense_levels_.pop_back();
        }
    }

    bool evaluate_dense_pair(const auto &values, CompactReduceInvocation invocation, std::size_t level_index,
                             std::size_t pair_index) {
        const auto &compact = *compact_graph_;
        auto &pair = dense_levels_[level_index].pairs[pair_index];
        const auto pair_ordinal = dense_pair_ordinal(level_index, pair_index);
        const auto storage = std::span{compact_pair_storage(pair_ordinal), compact_storage_size_};
        const auto &compiled_output = compact.graph->node(*compact.output_node);
        const auto output = Node{compiled_output, storage.data()};
        auto runtime = RuntimeGraph{*compact.graph, memory_, storage, invocation.context().global_state(),
                                    compact_pair_graph_id(level_index, pair_index),
                                    pair.initialized ? std::optional{pair.input_validity} : std::nullopt};

        const auto leaf_count = dense_item_ids_.size();
        const auto left_source = dense_input_source(level_index, pair_index * 2, leaf_count);
        const auto right_source = dense_input_source(level_index, pair_index * 2 + 1, leaf_count);
        if (!left_source || !right_source) {
            throw std::logic_error{"compact reduce pair has no input source"};
        }
        const auto left = dense_source_value(*left_source, values);
        const auto right = dense_source_value(*right_source, values);
        const auto evaluation_time = invocation.context().evaluation_time();
        auto runtime_graph_inputs = std::array<RuntimeGraphInput, 2>{};
        const auto bind_input = [&](const CompactReduceInput &input, std::size_t side, std::size_t binding_index) {
            const auto mask = static_cast<std::uint8_t>(side == 0 ? DenseReducePairState::left_input
                                                                  : DenseReducePairState::right_input);
            auto &state = pair.input_states[side];
            auto change = RuntimeGraphInputChange::unchanged;
            if ((pair.changed_inputs & mask) != 0) {
                if (input.last_updated.valid()) {
                    change = state.valid() ? RuntimeGraphInputChange::update : RuntimeGraphInputChange::revalidation;
                    state.publish(evaluation_time);
                } else if (state.valid()) {
                    change = RuntimeGraphInputChange::invalidation;
                    state.invalidate(evaluation_time);
                }
            }
            runtime_graph_inputs[binding_index] = RuntimeGraphInput{&state, input.value, input.runtime_type, change};
        };
        bind_input(left, 0, compact.input_indices[0]);
        bind_input(right, 1, compact.input_indices[1]);
        const auto completed = compact.graph->node_count() == 1
                                   ? runtime.evaluate_only_node(invocation.context(), runtime_graph_inputs.data())
                                   : runtime.evaluate(invocation.context(), runtime_graph_inputs.data());
        if (!completed) {
            throw std::logic_error{"a borrowed reduce graph cannot pend evaluation"};
        }

        pair.input_validity = runtime.input_validity();
        pair.initialized = true;
        pair.changed_inputs = 0;
        return output.output_last_updated().time() == evaluation_time;
    }

    void evaluate_dense_graph(const auto &values, CompactReduceInvocation invocation) {
        if (!compact_has_output_node_ || dense_item_ids_.size() < 2) {
            return;
        }

        for (auto level_index = std::size_t{}; level_index < dense_levels_.size(); ++level_index) {
            auto &level = dense_levels_[level_index];
            for (auto queue_index = std::size_t{}; queue_index < level.dirty_pairs.size(); ++queue_index) {
                const auto pair_index = level.dirty_pairs[queue_index];
                if (evaluate_dense_pair(values, invocation, level_index, pair_index)) {
                    mark_dense_input_changed(level_index + 1, pair_index);
                }
            }
            level.dirty_pairs.clear();
        }
    }

    void publish_dense_result(const CompiledCompactReduceGraph &compiled, const auto &values,
                              CompactReduceInvocation invocation, bool force) {
        auto output = invocation.template output<TS_T>();
        if (dense_item_ids_.empty()) {
            dense_root_changed_ = false;
            publish_empty_result(compiled, invocation, output);
            return;
        }

        const auto root = dense_root_source(dense_item_ids_.size(), compiled);
        if (!root) {
            output.invalidate();
            using_default_ = false;
            dense_root_changed_ = false;
            return;
        }
        const auto sample = dense_source_value(*root, values);
        if (!sample.last_updated.valid()) {
            output.invalidate();
            using_default_ = false;
            dense_root_changed_ = false;
            return;
        }
        if (!force && !dense_root_changed_ &&
            sample.last_updated.time() != invocation.context().evaluation_time()) {
            return;
        }

        const auto &value_type = static_cast<const TimeSeriesValueRuntimeType &>(*sample.runtime_type);
        const auto value = Scalar<>::from(value_type.scalar_runtime_type(), sample.value);
        output.visit([&](Out<TS<SCALAR>> *target) { target->set_value(value); }, ddv::noop);
        using_default_ = false;
        dense_root_changed_ = false;
    }

    template <typename Output>
    void publish_empty_result(const CompiledCompactReduceGraph &compiled, CompactReduceInvocation invocation,
                              Output &output) {
        if (compiled.default_parameter) {
            const auto fallback = invocation.scalar(*compiled.default_parameter);
            if (!fallback.has_value()) {
                output.invalidate();
                using_default_ = false;
                return;
            }
            if (!using_default_) {
                output.visit([&](Out<TS<SCALAR>> *value) { value->set_value(fallback.value()); }, ddv::noop);
            }
            using_default_ = true;
        } else {
            output.invalidate();
            using_default_ = false;
        }
    }

    allocator memory_;
    std::pmr::vector<DenseReduceLevel> dense_levels_;
    std::pmr::vector<item_id_t> dense_item_ids_;
    util::hash_dictionary<item_id_t, std::size_t> dense_slot_by_id_;
    std::pmr::vector<std::byte *> compact_pair_blocks_;
    const CompiledCompactReduceGraph *compact_graph_{};
    EvaluationProfile *profile_{};
    GraphInstanceId parent_graph_id_{};
    std::uint32_t owner_node_index_{};
    GraphInstanceId compact_graph_id_base_{};
    std::size_t compact_storage_size_{};
    std::size_t compact_storage_alignment_{};
    std::size_t compact_storage_stride_{};
    std::size_t compact_storage_slots_per_block_{};
    std::size_t compact_storage_block_bytes_{};
    bool initialized_{};
    bool using_default_{};
    bool compact_has_output_node_{};
    bool dense_root_changed_{};
};

struct NestedReducePair {
    NestedGraph graph;
    ReduceNodeIndex branch{invalid_reduce_node};
    // A pair graph reads only the outputs of pair graphs with lower split bits, because a branch's split bit is
    // higher than the split bits below it and does not change.
    std::uint8_t split_bit{};
};

// Evaluates one reducer graph instance for each tree branch. A branch starts its graph when it is first evaluated and
// passes the item references or child graph outputs of its children as graph inputs.
class NestedReduceRuntime {
  public:
    NestedReduceRuntime(allocator memory, EvaluationContext &context)
        : memory_{memory}, tree_{memory}, retired_pairs_{&memory_.memory_resource()} {
        evaluator_.bind_owner(context.runtime_graph(), context.node_index(),
                              {.receiver = this, .inner_scheduled = pair_scheduled});
    }

    NestedReduceRuntime(const NestedReduceRuntime &) = delete;
    NestedReduceRuntime &operator=(const NestedReduceRuntime &) = delete;

    bool evaluate(const CompiledNestedReduceGraph &compiled, NestedReduceInvocation invocation) {
        auto &context = invocation.context();
        const auto keys = invocation.template input<In<TSS<SCALAR>>>(compiled.keys_parameter);
        if (!keys.valid()) {
            clear(context);
            invocation.template output<REF<TS_T>>().invalidate();
            return true;
        }

        const auto items = invocation.template input<In<TSD<SCALAR, REF<TS_T>>>>(compiled.items_parameter);
        if (!items.valid()) {
            clear(context);
            invocation.template output<REF<TS_T>>().invalidate();
            return true;
        }

        // A pending evaluation resumes in the same cycle, after the tree has applied its changes.
        if (!pending_) {
            if (items.has_item_id_remapping()) {
                clear(context);
            }

            auto pairs = Pairs{*this, context};
            if (!initialized_) {
                tree_.insert_keys(keys, items, pairs);
                initialized_ = true;
            } else {
                tree_.update_keys(keys, items, pairs);
            }
            tree_.mark_updated_paths(items);
        }

        pending_ = !tree_.empty() && !evaluate_branch(tree_.root(), compiled, items, invocation);
        if (pending_) {
            return false;
        }
        return publish_result(compiled, invocation, items);
    }

    void stop(EvaluationContext &context) noexcept {
        clear(context);
        // NestedGraph::stop destroys the graph in a later cycle callback, and cycle callbacks run in reverse order.
        // Stopping lower branches first destroys each graph before the graphs whose outputs it reads.
        const auto split_bit = [this](ReduceNodeIndex index) { return pairs_[index].split_bit; };
        std::ranges::sort(retired_pairs_, std::ranges::less{}, split_bit);
        for (const auto index : retired_pairs_) {
            pairs_[index].graph.stop(context);
        }
    }

    void cancel_evaluation(EvaluationContext &context) noexcept {
        for (const auto index : pair_positions_) {
            pairs_[index].graph.cancel_evaluation(context);
        }
        pending_ = false;
    }

    void destroy(EvaluationContext &context) noexcept {
        auto &memory = memory_.memory_resource();
        clear(context);
        context.runtime_graph().remove_cycle_callback(this);
        for (const auto index : pair_positions_) {
            context.runtime_graph().remove_cycle_callback(&pairs_[index].graph);
        }
        release_retired_pairs(context);
        pairs_.release(pair_positions_, memory);
        pair_positions_.release(memory);
        retired_pairs_.clear();
        tree_.clear();
        memory_.delete_object(this);
    }

  private:
    struct Pairs {
        NestedReduceRuntime &runtime;
        EvaluationContext &context;

        ReduceNodeIndex acquire_pair(ReduceNodeIndex branch) { return runtime.acquire_pair(branch); }
        void release_pair(ReduceNodeIndex index) noexcept { runtime.retire_pair(index, context); }
    };

    ReduceNodeIndex acquire_pair(ReduceNodeIndex branch) {
        auto &memory = memory_.memory_resource();
        const auto index = pair_positions_.acquire(memory);
        try {
            pairs_.emplace_at(index, memory,
                              NestedReducePair{.branch = branch, .split_bit = tree_[branch].split_bit()});
        } catch (...) {
            pair_positions_.reset(index);
            throw;
        }
        return index;
    }

    // Detaches the pair from the tree. Its graph is destroyed at the end of the outer cycle so that references to the
    // graph output remain valid in the cycle in which the branch is removed.
    void retire_pair(ReduceNodeIndex index, EvaluationContext &context) noexcept {
        pairs_[index].branch = invalid_reduce_node;
        if (retired_pairs_.empty()) {
            context.add_cycle_callback(this, release_retired_pairs_callback);
        }
        retired_pairs_.push_back(index);
    }

    static void pair_scheduled(void *receiver, RuntimeGraphSchedulingHandler::token_type token) noexcept {
        static_cast<NestedReduceRuntime *>(receiver)->request_evaluation(static_cast<ReduceNodeIndex>(token));
    }

    void request_evaluation(ReduceNodeIndex pair_index) noexcept {
        const auto branch = pairs_[pair_index].branch;
        if (branch == invalid_reduce_node) {
            return;
        }
        tree_[branch].mark_changed();
        tree_.mark_path_changed(branch);
    }

    static void release_retired_pairs_callback(void *receiver, EvaluationContext &context) noexcept {
        static_cast<NestedReduceRuntime *>(receiver)->release_retired_pairs(context);
    }

    // Destroys higher branches first, so each graph is destroyed before the graphs whose outputs it reads.
    void release_retired_pairs(EvaluationContext &context) noexcept {
        auto &memory = memory_.memory_resource();
        const auto split_bit = [this](ReduceNodeIndex index) { return pairs_[index].split_bit; };
        std::ranges::sort(retired_pairs_, std::ranges::greater{}, split_bit);
        for (const auto index : retired_pairs_) {
            pairs_[index].graph.stop_and_destroy(context);
            pairs_.erase_at(index, memory);
            pair_positions_.reset(index);
        }
        retired_pairs_.clear();
    }

    void clear(EvaluationContext &context) noexcept {
        for (const auto index : pair_positions_) {
            if (pairs_[index].branch != invalid_reduce_node) {
                retire_pair(index, context);
            }
        }
        tree_.clear();
        initialized_ = false;
        pending_ = false;
    }

    template <typename Items>
    Reference reference(ReduceNodeIndex index, const CompiledNestedReduceGraph &compiled, const Items &items) const {
        const auto &node = tree_[index];
        if (!node.is_leaf()) {
            return pairs_[node.pair_index].graph.output(compiled.nested);
        }

        const auto &runtime_type = static_cast<const TimeSeriesDictionaryRuntimeType &>(items.runtime_type());
        const auto item = runtime_type.item(items.last_updated_state(), items.data(), node.item_id);
        return item.last_updated.valid() ? item.runtime_type.reference(item.value) : Reference{};
    }

    // Evaluates the changed branches below index before the branch at index. Returns false when a reducer graph
    // pends.
    template <typename Items>
    bool evaluate_branch(ReduceNodeIndex index, const CompiledNestedReduceGraph &compiled, const Items &items,
                         NestedReduceInvocation invocation) {
        auto &branch = tree_[index];
        if (branch.is_leaf() || !branch.changed()) {
            return true;
        }
        if (!evaluate_branch(branch.left, compiled, items, invocation) ||
            !evaluate_branch(branch.right, compiled, items, invocation)) {
            return false;
        }

        auto &context = invocation.context();
        auto &graph = pairs_[branch.pair_index].graph;
        const auto inputs = std::array{NestedGraphInput{reference(branch.left, compiled, items)},
                                       NestedGraphInput{reference(branch.right, compiled, items)}};
        if (graph.running()) {
            graph.update_inputs(compiled.nested, inputs, context);
        } else {
            const auto inherited_count = compiled.nested.graph->inherited_time_series_count();
            auto startup = NestedGraphStartupContext{
                invocation, compiled.nested, invocation.parameter_count() - inherited_count, inherited_count};
            graph.start(compiled.nested, evaluator_, startup.context(), inputs, branch.pair_index);
        }
        if (!graph.evaluate(context)) {
            return false;
        }
        branch.clear_changed();
        return true;
    }

    bool publish_empty_result(const CompiledNestedReduceGraph &compiled, NestedReduceInvocation invocation,
                              Out<REF<TS_T>> &output) {
        if (compiled.default_parameter) {
            const auto fallback = invocation.template input<In<REF<TS_T>, optional>>(*compiled.default_parameter);
            return publish_reference_result(fallback.valid() ? fallback.value() : Reference{}, output);
        } else {
            output.invalidate();
        }
        return true;
    }

    bool publish_reference_result(Reference reference, Out<REF<TS_T>> &output) {
        if (!reference) {
            output.invalidate();
            return true;
        }

        if (output.valid() && output.value() == reference) {
            return true;
        }

        output.set_value(reference);
        return true;
    }

    template <typename Items>
    bool publish_result(const CompiledNestedReduceGraph &compiled, NestedReduceInvocation invocation,
                        const Items &items) {
        auto output = invocation.template output<REF<TS_T>>();
        if (tree_.empty()) {
            return publish_empty_result(compiled, invocation, output);
        }

        return publish_reference_result(this->reference(tree_.root(), compiled, items), output);
    }

    allocator memory_;
    RuntimeGraphEvaluator evaluator_;
    ReduceTree tree_;
    util::occupancy_index pair_positions_;
    util::sparse_bunch<NestedReducePair> pairs_;
    std::pmr::vector<ReduceNodeIndex> retired_pairs_;
    bool initialized_{};
    bool pending_{};
};

class CompactReduceNodeTemplate : public details::CompactReduceNodeDefinition {
  public:
    using state_type = CompactReduceNodeState;

    using details::CompactReduceNodeDefinition::CompactReduceNodeDefinition;

    static void start(CompactReduceInvocation invocation) {
        auto &runtime = invocation.state().runtime;
        if (runtime == nullptr) {
            auto memory = invocation.context().runtime_graph().allocation();
            runtime = memory.new_object<CompactReduceRuntime>(memory);
        }
        runtime->start(invocation.context());
    }

    static void evaluate(CompactReduceInvocation invocation) {
        invocation.state().runtime->evaluate(invocation.compiled_data(), invocation);
    }

    static void stop(CompactReduceInvocation invocation) noexcept {
        invocation.state().runtime->stop();
    }

    static void destroy_state(CompactReduceInvocation invocation) noexcept {
        if (invocation.state().runtime != nullptr) {
            invocation.state().runtime->destroy();
            invocation.state().runtime = nullptr;
        }
    }
};

class NestedReduceNodeTemplate : public details::NestedReduceNodeDefinition {
  public:
    using state_type = NestedReduceNodeState;
    static constexpr bool uses_cycle_callbacks = true;
    static constexpr bool uses_timed_scheduling = true;

    using details::NestedReduceNodeDefinition::NestedReduceNodeDefinition;

    static void start(NestedReduceInvocation invocation) {
        auto &runtime = invocation.state().runtime;
        if (runtime == nullptr) {
            auto memory = invocation.context().runtime_graph().allocation();
            runtime = memory.new_object<NestedReduceRuntime>(memory, invocation.context());
        }
    }

    static bool evaluate(NestedReduceInvocation invocation) {
        return invocation.state().runtime->evaluate(invocation.compiled_data(), invocation);
    }

    static void cancel_evaluation(NestedReduceInvocation invocation) noexcept {
        if (invocation.state().runtime != nullptr) {
            invocation.state().runtime->cancel_evaluation(invocation.context());
        }
    }

    static void stop(NestedReduceInvocation invocation) noexcept {
        if (invocation.state().runtime != nullptr) {
            invocation.state().runtime->stop(invocation.context());
        }
    }

    static void destroy_state(NestedReduceInvocation invocation) noexcept {
        if (invocation.state().runtime != nullptr) {
            invocation.state().runtime->destroy(invocation.context());
            invocation.state().runtime = nullptr;
        }
    }
};

} // namespace

NodeTemplate make_nested_reduce_node(ReduceNestedGraphWiring wiring, const ResolvedSignature &signature,
                                     std::uint32_t keys_parameter, std::uint32_t items_parameter,
                                     std::optional<std::uint32_t> default_parameter) {
    return NodeTemplate{RuntimeSignatureNodeTemplate<NestedReduceNodeTemplate>{NestedReduceNodeTemplate{
        std::move(wiring), signature, keys_parameter, items_parameter, default_parameter}}};
}

NodeTemplate make_compact_reduce_node(ReduceCompactGraphWiring wiring, const ResolvedSignature &signature,
                                      std::uint32_t dictionary_parameter,
                                      std::optional<std::uint32_t> default_parameter) {
    return NodeTemplate{RuntimeSignatureNodeTemplate<CompactReduceNodeTemplate>{
        CompactReduceNodeTemplate{std::move(wiring), signature, dictionary_parameter, default_parameter}}};
}

} // namespace hg::details
