#include <hg/frame/aggregation.hpp>

#include <hg/util/index.hpp>
#include <hg/util/sparse_bunch.hpp>

#include <cmath>
#include <limits>
#include <memory_resource>
#include <type_traits>
#include <variant>
#include <vector>

namespace hg::frame {
namespace {

template <cell_type CELL, bool Minimum> class ExtremaAggregation {
    struct Entry {
        row_id_t row;
        CELL value;
    };
    struct Group {
        using NanCount = std::conditional_t<std::same_as<CELL, double>, std::size_t, std::monostate>;

        explicit Group(std::pmr::memory_resource &memory) : heap{&memory} {}

        std::pmr::vector<Entry> heap;
        [[no_unique_address]] NanCount nan_count{};
    };

  public:
    static constexpr auto input_retention = AggregationInputRetention::none;

    ExtremaAggregation(allocator memory, AggregationInput<CELL>) : memory_{memory} {}
    ~ExtremaAggregation() {
        auto &memory = memory_.memory_resource();
        row_positions_.release(present_rows_, memory);
        present_rows_.release(memory);
        groups_.release(group_positions_, memory);
        group_positions_.release(memory);
    }

    void add_group(std::uint32_t group) {
        groups_.emplace_at(group, memory_.memory_resource(), memory_.memory_resource());
        group_positions_.set(group, memory_.memory_resource());
    }
    void erase_group(std::uint32_t group) {
        groups_.erase_at(group, memory_.memory_resource());
        group_positions_.reset(group);
    }
    void remove(std::span<const row_id_t> rows, std::span<const std::uint32_t> groups) {
        for (auto index = std::size_t{}; index != rows.size(); ++index)
            erase(rows[index], groups[index]);
    }
    void move(std::span<const row_id_t> rows, std::span<const std::uint32_t> previous_groups,
              std::span<const std::uint32_t> groups) {
        for (auto index = std::size_t{}; index != rows.size(); ++index) {
            const auto id = rows[index];
            if (!present_rows_.contains(id))
                continue;
            const auto previous = previous_groups[index];
            const auto position = row_positions_[id];
            const auto value = [&] {
                if constexpr (std::same_as<CELL, double>)
                    return position == no_row ? std::numeric_limits<double>::quiet_NaN()
                                              : groups_[previous].heap[position].value;
                else
                    return groups_[previous].heap[position].value;
            }();
            erase(id, previous);
            insert(id, groups[index], value);
        }
    }
    void update(std::span<const row_id_t> rows, std::span<const std::uint32_t> groups,
                const ColumnBatch<CELL> &values) {
        for (auto index = std::size_t{}; index != rows.size(); ++index) {
            const auto id = rows[index];
            const auto group = groups[index];
            if (!values.is_valid(index)) {
                erase(id, group);
                continue;
            }

            const auto value = values.value_at(index);
            if constexpr (std::same_as<CELL, double>) {
                if (std::isnan(value)) {
                    erase(id, group);
                    insert(id, group, value);
                    continue;
                }
            }

            if (present_rows_.contains(id) && row_positions_[id] != no_row) {
                update_heap(group, row_positions_[id], value);
                continue;
            }

            erase(id, group);
            insert(id, group, value);
        }
    }
    std::optional<CELL> result(std::uint32_t group, const AggregationRows &) {
        compact(group);
        const auto &entry = groups_[group];
        if (entry.heap.empty()) {
            if constexpr (std::same_as<CELL, double>) {
                if (entry.nan_count != 0)
                    return std::numeric_limits<double>::quiet_NaN();
            }
            return std::nullopt;
        }
        return entry.heap[0].value;
    }

  private:
    bool precedes(CELL left, CELL right) const noexcept { return Minimum ? left < right : left > right; }

    void swap_entries(std::uint32_t group, std::uint32_t left, std::uint32_t right) noexcept {
        auto &heap = groups_[group].heap;
        std::swap(heap[left], heap[right]);
        row_positions_[heap[left].row] = left;
        row_positions_[heap[right].row] = right;
    }

    void sift_up(std::uint32_t group, std::uint32_t position) noexcept {
        auto &heap = groups_[group].heap;
        while (position != 0) {
            const auto parent = (position - 1) / 2;
            if (!precedes(heap[position].value, heap[parent].value))
                return;
            swap_entries(group, position, parent);
            position = parent;
        }
    }

    void sift_down(std::uint32_t group, std::uint32_t position) noexcept {
        auto &heap = groups_[group].heap;
        while (true) {
            const auto left = std::uint64_t{position} * 2 + 1;
            if (left >= heap.size())
                return;
            const auto right = left + 1;
            auto next = static_cast<std::uint32_t>(left);
            if (right < heap.size() && precedes(heap[right].value, heap[left].value))
                next = static_cast<std::uint32_t>(right);
            if (!precedes(heap[next].value, heap[position].value))
                return;
            swap_entries(group, position, next);
            position = next;
        }
    }

    void update_heap(std::uint32_t group, std::uint32_t position, CELL value) noexcept {
        auto &heap = groups_[group].heap;
        const auto previous = heap[position].value;
        heap[position].value = value;
        if (precedes(value, previous))
            sift_up(group, position);
        else if (precedes(previous, value))
            sift_down(group, position);
    }

    void compact(std::uint32_t group) {
        auto &heap = groups_[group].heap;
        if (heap.empty()) {
            std::pmr::vector<Entry>{heap.get_allocator().resource()}.swap(heap);
            return;
        }
        if (heap.size() > heap.capacity() / 4)
            return;

        auto compacted = std::pmr::vector<Entry>{heap.get_allocator().resource()};
        compacted.reserve(heap.size() * 2);
        compacted.insert(compacted.end(), heap.begin(), heap.end());
        heap.swap(compacted);
    }

    void insert(row_id_t id, std::uint32_t group, CELL value) {
        auto &entry = groups_[group];
        if constexpr (std::same_as<CELL, double>) {
            if (std::isnan(value)) {
                row_positions_.emplace_at(id, memory_.memory_resource(), no_row);
                present_rows_.set(id, memory_.memory_resource());
                ++entry.nan_count;
                return;
            }
        }
        const auto position = static_cast<std::uint32_t>(entry.heap.size());
        row_positions_.emplace_at(id, memory_.memory_resource(), position);
        present_rows_.set(id, memory_.memory_resource());
        entry.heap.emplace_back(Entry{id, value});
        sift_up(group, position);
    }

    void erase(row_id_t id, std::uint32_t group) {
        if (!present_rows_.contains(id))
            return;
        const auto position = row_positions_[id];
        auto &heap = groups_[group].heap;
        if (position == no_row) {
            if constexpr (std::same_as<CELL, double>)
                --groups_[group].nan_count;
        } else {
            const auto last = static_cast<std::uint32_t>(heap.size() - 1);
            if (position != last)
                swap_entries(group, position, last);
            heap.pop_back();
            if (position < heap.size()) {
                const auto parent = position == 0 ? 0 : (position - 1) / 2;
                if (position != 0 && precedes(heap[position].value, heap[parent].value))
                    sift_up(group, position);
                else
                    sift_down(group, position);
            }
        }
        row_positions_.erase_at(id, memory_.memory_resource());
        present_rows_.reset(id);
    }

    allocator memory_;
    util::sparse_bunch<std::uint32_t> row_positions_;
    util::index<> present_rows_;
    util::sparse_bunch<Group> groups_;
    util::index<> group_positions_;
};

} // namespace

const ScalarDispatch<AggregationFunctionAdapter> &min_aggregation_kernels() {
    static auto kernels = ScalarDispatch<AggregationFunctionAdapter>{};
    static const auto registered = [&] {
        static_cast<void>(register_aggregation_function<i64, i64, ExtremaAggregation<i64, true>>(kernels));
        static_cast<void>(register_aggregation_function<double, double, ExtremaAggregation<double, true>>(kernels));
        static_cast<void>(register_aggregation_function<date_t, date_t, ExtremaAggregation<date_t, true>>(kernels));
        static_cast<void>(register_aggregation_function<date_time_t, date_time_t,
                                                         ExtremaAggregation<date_time_t, true>>(kernels));
        return true;
    }();
    static_cast<void>(registered);
    return kernels;
}

const ScalarDispatch<AggregationFunctionAdapter> &max_aggregation_kernels() {
    static auto kernels = ScalarDispatch<AggregationFunctionAdapter>{};
    static const auto registered = [&] {
        static_cast<void>(register_aggregation_function<i64, i64, ExtremaAggregation<i64, false>>(kernels));
        static_cast<void>(register_aggregation_function<double, double, ExtremaAggregation<double, false>>(kernels));
        static_cast<void>(register_aggregation_function<date_t, date_t, ExtremaAggregation<date_t, false>>(kernels));
        static_cast<void>(register_aggregation_function<date_time_t, date_time_t,
                                                         ExtremaAggregation<date_time_t, false>>(kernels));
        return true;
    }();
    static_cast<void>(registered);
    return kernels;
}

} // namespace hg::frame
