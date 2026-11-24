#pragma once

#include <hg/allocator.hpp>
#include <hg/graph/dynamic_node_subscriber.hpp>
#include <hg/graph/output_notification.hpp>
#include <hg/util/adaptive_set.hpp>
#include <hg/util/scope_exit.hpp>

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <memory_resource>
#include <utility>
#include <vector>

namespace hg {

class RuntimeGraph;

namespace details {

struct DynamicNodeSubscriberHash {
    std::size_t operator()(const DynamicNodeSubscriber &subscriber) const noexcept {
        return operator()(subscriber.identity());
    }

    std::size_t operator()(DynamicNodeSubscriber::Identity subscriber) const noexcept {
        // Mix aligned graph addresses because linear_hash_table selects buckets from the low hash bits.
        auto value = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(subscriber.graph)) ^
                     (static_cast<std::uint64_t>(subscriber.input_offset) << 32);
        value ^= value >> 30;
        value *= std::uint64_t{0xbf58476d1ce4e5b9};
        value ^= value >> 27;
        value *= std::uint64_t{0x94d049bb133111eb};
        return static_cast<std::size_t>(value ^ (value >> 31));
    }
};

struct DynamicNodeSubscriberEqual {
    bool operator()(const DynamicNodeSubscriber &left, const DynamicNodeSubscriber &right) const noexcept {
        return operator()(left, right.identity());
    }

    bool operator()(const DynamicNodeSubscriber &left, DynamicNodeSubscriber::Identity right) const noexcept {
        return left.graph == right.graph && left.input_offset == right.input_offset;
    }
};

struct DynamicInputSubscriber {
    DynamicInputSubscriber(RuntimeGraph &target_graph, std::uint32_t input_offset, std::size_t data,
                           std::uint32_t node_index, InputNotificationFunction function,
                           const CompiledNode *compiled_node) noexcept
        : graph{&target_graph}, function{function}, data{data}, input_offset{input_offset}, node_index{node_index},
          compiled_node{compiled_node} {}

    RuntimeGraph *graph;
    InputNotificationFunction function;
    std::size_t data;
    std::uint32_t input_offset;
    std::uint32_t node_index;
    const CompiledNode *compiled_node;
};

struct RuntimeObserver {
    RuntimeObserver(RuntimeGraph &receiving_graph, void *receiver, RuntimeObserverFunction function) noexcept
        : graph{&receiving_graph}, receiver{receiver}, function{function} {}

    RuntimeGraph *graph;
    void *receiver;
    RuntimeObserverFunction function;
};

struct DynamicSubscribers {
    explicit DynamicSubscribers(allocator memory) : memory_{memory} {}

    [[nodiscard]] static DynamicSubscribers &ensure(DynamicSubscribers *&subscribers, allocator memory) {
        if (subscribers != nullptr) {
            return *subscribers;
        }

        subscribers = memory.new_object<DynamicSubscribers>(memory);
        return *subscribers;
    }

    static void release(DynamicSubscribers *subscribers) noexcept {
        if (subscribers == nullptr) {
            return;
        }
        assert(subscribers->retained_uses_ == 0);

        auto allocation = subscribers->memory_;
        if (subscribers->input_subscribers_ != nullptr) {
            allocation.delete_object(subscribers->input_subscribers_);
        }
        if (subscribers->observers_ != nullptr) {
            allocation.delete_object(subscribers->observers_);
        }
        subscribers->node_subscribers_.release(allocation);
        allocation.delete_object(subscribers);
    }

    std::size_t add(RuntimeGraph &graph, std::uint32_t input_offset, std::size_t data, std::uint32_t node_index,
                    bool active, bool required, InputNotificationFunction input_function = nullptr,
                    bool controlled_activity = false, const CompiledNode *compiled_node = nullptr) {
        auto added = std::size_t{};
        auto node_subscriber_added = false;
        auto rollback_node_subscriber = util::scope_exit{[&]() noexcept {
            if (node_subscriber_added) {
                node_subscribers_.erase(
                    DynamicNodeSubscriber::Identity{&graph, input_offset}, memory_);
            }
        }};
        if (active || required || controlled_activity) {
            node_subscriber_added = add(
                DynamicNodeSubscriber{graph, input_offset, node_index, active, required, controlled_activity});
            added += node_subscriber_added;
        }
        if (input_function != nullptr) {
            input_subscribers().records.emplace_back(graph, input_offset, data, node_index, input_function,
                                                     compiled_node);
            ++added;
        }
        rollback_node_subscriber.release();
        return added;
    }

    bool add(DynamicNodeSubscriber subscriber) {
        return node_subscribers_.insert(subscriber, memory_).second;
    }

    std::size_t remove(RuntimeGraph &graph, std::size_t input_offset) noexcept {
        auto removed = static_cast<std::size_t>(node_subscribers_.erase(
            DynamicNodeSubscriber::Identity{&graph, static_cast<std::uint32_t>(input_offset)}, memory_));

        if (input_subscribers_ == nullptr) {
            return removed;
        }
        const auto input_subscriber = std::ranges::find_if(input_subscribers_->records, [&](const auto &candidate) {
            return candidate.graph == &graph && candidate.input_offset == input_offset;
        });
        if (input_subscriber != input_subscribers_->records.end()) {
            *input_subscriber = input_subscribers_->records.back();
            input_subscribers_->records.pop_back();
            ++removed;
        }
        return removed;
    }

    std::size_t add_observer(RuntimeGraph &graph, void *receiver, RuntimeObserverFunction function) {
        observers().records.emplace_back(graph, receiver, function);
        return 1;
    }

    bool remove_observer(RuntimeGraph &graph, const void *receiver) noexcept {
        if (observers_ == nullptr) {
            return false;
        }

        const auto record = std::ranges::find_if(observers_->records, [&](const auto &candidate) {
            return candidate.graph == &graph && candidate.receiver == receiver;
        });
        if (record != observers_->records.end()) {
            *record = observers_->records.back();
            observers_->records.pop_back();
            return true;
        }
        return false;
    }

    template <typename Function> void for_each_node_subscriber(Function &&function) const {
        for (const auto &record : node_subscribers_) {
            function(record);
        }
    }

    template <typename Function> void for_each_input_subscriber(Function &&function) const {
        if (input_subscribers_ == nullptr) {
            return;
        }
        for (const auto &record : input_subscribers_->records) {
            function(record);
        }
    }

    template <typename Function> void for_each_observer(Function &&function) const {
        if (observers_ == nullptr) {
            return;
        }
        for (const auto &record : observers_->records) {
            function(record);
        }
    }

    bool empty() const noexcept {
        return node_subscribers_.empty() && (input_subscribers_ == nullptr || input_subscribers_->records.empty()) &&
               (observers_ == nullptr || observers_->records.empty());
    }

    void add_retained_use() noexcept { ++retained_uses_; }

    bool remove_retained_use() noexcept {
        assert(retained_uses_ != 0);
        return --retained_uses_ == 0;
    }

    std::size_t retained_uses() const noexcept { return retained_uses_; }

  private:
    struct InputSubscribers {
        explicit InputSubscribers(allocator memory) : records{&memory.memory_resource()} {}
        std::pmr::vector<DynamicInputSubscriber> records;
    };

    struct Observers {
        explicit Observers(allocator memory) : records{&memory.memory_resource()} {}
        std::pmr::vector<RuntimeObserver> records;
    };

    InputSubscribers &input_subscribers() {
        if (input_subscribers_ == nullptr) {
            input_subscribers_ = memory_.new_object<InputSubscribers>(memory_);
        }
        return *input_subscribers_;
    }

    Observers &observers() {
        if (observers_ == nullptr) {
            observers_ = memory_.new_object<Observers>(memory_);
        }
        return *observers_;
    }

    static constexpr auto node_subscriber_index_threshold = std::uint32_t{32};

    allocator memory_;
    util::adaptive_set<DynamicNodeSubscriber, node_subscriber_index_threshold, DynamicNodeSubscriberHash,
                       DynamicNodeSubscriberEqual>
        node_subscribers_;
    InputSubscribers *input_subscribers_{};
    Observers *observers_{};
    std::size_t retained_uses_{};
};

static_assert(sizeof(DynamicInputSubscriber) == 5 * sizeof(void *));
static_assert(sizeof(RuntimeObserver) == 3 * sizeof(void *));

} // namespace details
} // namespace hg
