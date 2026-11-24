#pragma once

#include <hg/allocator.hpp>
#include <hg/evaluation_time.hpp>
#include <hg/time_series/item_id.hpp>
#include <hg/time_series/time_series_runtime_type.hpp>
#include <hg/util/byte_copy.hpp>
#include <hg/util/index.hpp>
#include <hg/util/occupancy_index.hpp>
#include <hg/util/runtime_bunch.hpp>
#include <hg/util/scope_exit.hpp>

#include <cstddef>
#include <cstdint>

namespace hg::details {

template <std::size_t Size> class fixed_time_series_list_changes {
  public:
    bool mark(std::size_t index, EvaluationTime evaluation_time) noexcept {
        if (time_ != evaluation_time) {
            updated_.clear();
            time_ = evaluation_time;
        }

        return updated_.set(static_cast<std::uint32_t>(index));
    }

    bool contains(std::size_t index) const noexcept {
        return updated_.contains(static_cast<std::uint32_t>(index));
    }

    bool contains(std::size_t index, EvaluationTime evaluation_time) const noexcept {
        return time_ == evaluation_time && contains(index);
    }

    auto begin() const noexcept { return updated_.begin(); }
    auto end() const noexcept { return updated_.end(); }

    EvaluationTime time() const noexcept { return time_; }

  private:
    static_assert(Size < util::dynamic_index_extent);

    EvaluationTime time_{MIN_DT};
    util::index<static_cast<std::uint32_t>(Size)> updated_;
};

struct time_series_list_storage {
    static constexpr bool supports_byte_copy_initialization = true;

    EvaluationTime change_time{MIN_DT};
    std::uint32_t valid_child_count{};
    util::index<> updated;

    [[nodiscard]] bool mark(std::size_t index, EvaluationTime evaluation_time, bool item_was_valid,
                            bool item_is_valid, allocator &memory) noexcept {
        if (change_time != evaluation_time) {
            updated.clear();
            change_time = evaluation_time;
        }

        if (item_was_valid != item_is_valid) {
            if (item_is_valid) {
                ++valid_child_count;
            } else {
                --valid_child_count;
            }
        }
        return updated.set(static_cast<std::uint32_t>(index), memory);
    }
};

static_assert(util::byte_copy_initializable<time_series_list_storage>);
static_assert(sizeof(time_series_list_storage) == 24);

class sparse_time_series_list_storage {
  public:
    static constexpr bool supports_byte_copy_initialization = true;

    bool contains(item_id_t id) const noexcept { return live.contains(id); }
    bool has_storage(item_id_t id) const noexcept { return allocated.contains(id); }
    std::size_t size() const noexcept { return live_count; }

    bool ensure_item(item_id_t id, const TimeSeriesRuntimeType &item_runtime_type,
                     const util::runtime_item_layout &item_layout, std::size_t item_value_offset,
                     EvaluationTime evaluation_time, allocator &memory) {
        reset_change_tracking(evaluation_time, item_runtime_type, item_layout, item_value_offset, memory);
        if (live.contains(id)) {
            return false;
        }

        const auto created = !allocated.contains(id);
        if (created) {
            items.emplace_at_with(id, item_layout, memory.memory_resource(), [&](void *destination) {
                construct_item(destination, item_runtime_type, item_value_offset, memory);
            });
            auto rollback_item = util::scope_exit{[&]() noexcept {
                items.erase_at_with(id, item_layout, memory.memory_resource(), [&](void *item) noexcept {
                    destroy_item(item, item_runtime_type, item_value_offset, memory);
                });
            }};
            allocated.set(id, memory.memory_resource());
            rollback_item.release();
        }
        auto rollback_created = util::scope_exit{[&]() noexcept {
            if (created) {
                allocated.reset(id);
                items.erase_at_with(id, item_layout, memory.memory_resource(), [&](void *item) noexcept {
                    destroy_item(item, item_runtime_type, item_value_offset, memory);
                });
            }
        }};

        const auto restored = removed.contains(id);
        live.set(id, memory.memory_resource());
        ++live_count;
        auto rollback_live = util::scope_exit{[&]() noexcept {
            live.reset(id);
            --live_count;
        }};
        if (!restored) {
            added.set(id, memory.memory_resource());
        }
        auto rollback_added = util::scope_exit{[&]() noexcept {
            if (!restored) {
                added.reset(id);
            }
        }};
        updated.set(id, memory.memory_resource());

        if (restored) {
            removed.reset(id);
        } else {
            retired.reset(id);
        }
        if (item_last_updated(id, item_layout).valid()) {
            ++valid_child_count;
        }
        valid = true;
        rollback_added.release();
        rollback_live.release();
        rollback_created.release();
        return true;
    }

    bool erase_item(item_id_t id, const TimeSeriesRuntimeType &item_runtime_type,
                    const util::runtime_item_layout &item_layout, std::size_t item_value_offset,
                    EvaluationTime evaluation_time, allocator &memory) {
        reset_change_tracking(evaluation_time, item_runtime_type, item_layout, item_value_offset, memory);
        if (!live.contains(id)) {
            return false;
        }

        const auto was_added = added.contains(id);
        if (was_added) {
            retired.set(id, memory.memory_resource());
        } else {
            removed.set(id, memory.memory_resource());
            updated.set(id, memory.memory_resource());
        }

        if (item_last_updated(id, item_layout).valid()) {
            --valid_child_count;
        }
        live.reset(id);
        --live_count;
        if (was_added) {
            added.reset(id);
        }
        updated.reset(id);
        valid = true;
        return true;
    }

    void clear(EvaluationTime evaluation_time, const TimeSeriesRuntimeType &item_runtime_type,
               const util::runtime_item_layout &item_layout, std::size_t item_value_offset, allocator &memory) {
        reset_change_tracking(evaluation_time, item_runtime_type, item_layout, item_value_offset, memory);
        auto id = next_live(0);
        while (id != util::occupancy_index::npos) {
            const auto next = next_live(id + 1);
            erase_item(id, item_runtime_type, item_layout, item_value_offset, evaluation_time, memory);
            id = next;
        }
        valid = true;
    }

    void invalidate(EvaluationTime evaluation_time, const TimeSeriesRuntimeType &item_runtime_type,
                    const util::runtime_item_layout &item_layout, std::size_t item_value_offset, allocator &memory) {
        clear(evaluation_time, item_runtime_type, item_layout, item_value_offset, memory);
        valid = false;
    }

    bool mark_item_modified(item_id_t id, EvaluationTime evaluation_time, bool item_was_valid,
                            const TimeSeriesRuntimeType &item_runtime_type,
                            const util::runtime_item_layout &item_layout, std::size_t item_value_offset,
                            allocator &memory) noexcept {
        reset_change_tracking(evaluation_time, item_runtime_type, item_layout, item_value_offset, memory);
        if (live.contains(id)) {
            const auto item_is_valid = item_last_updated(id, item_layout).valid();
            if (item_was_valid != item_is_valid) {
                if (item_is_valid) {
                    ++valid_child_count;
                } else {
                    --valid_child_count;
                }
            }
        }
        return updated.set(id, memory.memory_resource());
    }

    TimeSeriesState &item_last_updated(item_id_t id, const util::runtime_item_layout &layout) noexcept {
        return *static_cast<TimeSeriesState *>(items.get(id, layout));
    }

    const TimeSeriesState &item_last_updated(item_id_t id, const util::runtime_item_layout &layout) const noexcept {
        return *static_cast<const TimeSeriesState *>(items.get(id, layout));
    }

    void *item_value(item_id_t id, const util::runtime_item_layout &layout, std::size_t item_value_offset) noexcept {
        return static_cast<std::byte *>(items.get(id, layout)) + item_value_offset;
    }

    const void *item_value(item_id_t id, const util::runtime_item_layout &layout,
                           std::size_t item_value_offset) const noexcept {
        return static_cast<const std::byte *>(items.get(id, layout)) + item_value_offset;
    }

    item_id_t next_live(item_id_t start) const noexcept {
        const auto id = live.first_set(start);
        return id == live.size() ? util::occupancy_index::npos : id;
    }

    EvaluationTime change_time{MIN_DT};
    std::uint32_t valid_child_count{};
    bool valid{};
    util::index<> live;
    std::uint32_t live_count{};
    util::occupancy_index allocated;
    util::index<> added;
    util::index<> removed;
    util::index<> retired;
    util::index<> updated;
    util::runtime_sparse_bunch items;

    void release(const TimeSeriesRuntimeType &item_runtime_type, const util::runtime_item_layout &item_layout,
                 std::size_t item_value_offset, allocator &memory) noexcept {
        for (const auto id : allocated) {
            items.erase_at_with(id, item_layout, memory.memory_resource(), [&](void *item) noexcept {
                destroy_item(item, item_runtime_type, item_value_offset, memory);
            });
        }
        items.release(item_layout, memory.memory_resource());
        live.release(memory.memory_resource());
        allocated.release(memory.memory_resource());
        added.release(memory.memory_resource());
        removed.release(memory.memory_resource());
        retired.release(memory.memory_resource());
        updated.release(memory.memory_resource());
        std::destroy_at(this);
    }

  private:
    void reset_change_tracking(EvaluationTime evaluation_time, const TimeSeriesRuntimeType &item_runtime_type,
                               const util::runtime_item_layout &item_layout, std::size_t item_value_offset,
                               allocator &memory) {
        if (change_time == evaluation_time) {
            return;
        }

        const auto destroy = [&](const util::index<> &positions) {
            for (const auto id : positions) {
                if (!allocated.reset(id)) {
                    continue;
                }
                items.erase_at_with(id, item_layout, memory.memory_resource(), [&](void *item) noexcept {
                    destroy_item(item, item_runtime_type, item_value_offset, memory);
                });
            }
        };
        destroy(removed);
        destroy(retired);
        added.clear();
        removed.clear();
        retired.clear();
        updated.clear();
        change_time = evaluation_time;
    }

    static void construct_item(void *item, const TimeSeriesRuntimeType &item_runtime_type,
                               std::size_t item_value_offset, allocator &memory) {
        auto *bytes = static_cast<std::byte *>(item);
        auto *last_updated = std::construct_at(reinterpret_cast<TimeSeriesState *>(bytes));
        auto rollback = util::scope_exit{[&]() noexcept { std::destroy_at(last_updated); }};
        item_runtime_type.construct_runtime_value(bytes + item_value_offset, memory);
        rollback.release();
    }

    static void destroy_item(void *item, const TimeSeriesRuntimeType &item_runtime_type,
                             std::size_t item_value_offset, allocator &memory) noexcept {
        auto *bytes = static_cast<std::byte *>(item);
        item_runtime_type.destroy_value(bytes + item_value_offset, memory);
        std::destroy_at(reinterpret_cast<TimeSeriesState *>(bytes));
    }
};

static_assert(util::byte_copy_initializable<sparse_time_series_list_storage>);

} // namespace hg::details
