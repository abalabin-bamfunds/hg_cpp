#include <hg/frame/aggregation.hpp>

#include <hg/util/index.hpp>
#include <hg/util/sparse_bunch.hpp>

namespace hg::frame {
namespace {

class CountNonNullAggregation {
  public:
    explicit CountNonNullAggregation(allocator memory) : memory_{memory} {}
    ~CountNonNullAggregation() {
        auto &memory = memory_.memory_resource();
        valid_rows_.release(memory);
        groups_.release(group_positions_, memory);
        group_positions_.release(memory);
    }

    void add_group(std::uint32_t group) {
        groups_.emplace_at(group, memory_.memory_resource(), i64{});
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
            if (!valid_rows_.contains(rows[index]))
                continue;
            --groups_[previous_groups[index]];
            ++groups_[groups[index]];
        }
    }
    template <cell_type CELL>
    void update(std::span<const row_id_t> rows, std::span<const std::uint32_t> groups,
                const ColumnBatch<CELL> &values) {
        for (auto index = std::size_t{}; index != rows.size(); ++index) {
            const auto id = rows[index];
            erase(id, groups[index]);
            if (!values.is_valid(index))
                continue;
            valid_rows_.set(id, memory_.memory_resource());
            ++groups_[groups[index]];
        }
    }
    i64 result(std::uint32_t group, const AggregationRows &) const { return groups_[group]; }

  private:
    void erase(row_id_t id, std::uint32_t group) {
        if (!valid_rows_.contains(id))
            return;
        valid_rows_.reset(id);
        --groups_[group];
    }

    allocator memory_;
    util::index<> valid_rows_;
    util::sparse_bunch<i64> groups_;
    util::index<> group_positions_;
};

struct RowCountAggregation {
    explicit RowCountAggregation(allocator) {}
    void add_group(std::uint32_t) {}
    void erase_group(std::uint32_t) {}
    void remove(std::span<const row_id_t>, std::span<const std::uint32_t>) {}
    void move(std::span<const row_id_t>, std::span<const std::uint32_t>, std::span<const std::uint32_t>) {}
    template <cell_type CELL>
    void update(std::span<const row_id_t>, std::span<const std::uint32_t>, const ColumnBatch<CELL> &) {}
    i64 result(std::uint32_t group, const AggregationRows &membership) const {
        return static_cast<i64>(membership.group_size(group));
    }
};

} // namespace

const ScalarDispatch<AggregationFunctionAdapter> &count_non_null_aggregation_kernels() {
    static auto kernels = ScalarDispatch<AggregationFunctionAdapter>{};
    static const auto registered = [&] {
        static_cast<void>(register_aggregation_function<i64, bool, CountNonNullAggregation>(kernels));
        static_cast<void>(register_aggregation_function<i64, i64, CountNonNullAggregation>(kernels));
        static_cast<void>(register_aggregation_function<i64, double, CountNonNullAggregation>(kernels));
        static_cast<void>(register_aggregation_function<i64, string, CountNonNullAggregation>(kernels));
        static_cast<void>(register_aggregation_function<i64, symbol, CountNonNullAggregation>(kernels));
        return true;
    }();
    static_cast<void>(registered);
    return kernels;
}

const ScalarDispatch<AggregationFunctionAdapter> &row_count_aggregation_kernels() {
    static auto kernels = ScalarDispatch<AggregationFunctionAdapter>{};
    static const auto registered = [&] {
        static_cast<void>(register_aggregation_function<i64, bool, RowCountAggregation>(kernels));
        static_cast<void>(register_aggregation_function<i64, i64, RowCountAggregation>(kernels));
        static_cast<void>(register_aggregation_function<i64, double, RowCountAggregation>(kernels));
        static_cast<void>(register_aggregation_function<i64, string, RowCountAggregation>(kernels));
        static_cast<void>(register_aggregation_function<i64, symbol, RowCountAggregation>(kernels));
        return true;
    }();
    static_cast<void>(registered);
    return kernels;
}

} // namespace hg::frame
