#include <hg/frame/aggregation.hpp>

#include <hg/util/index.hpp>
#include <hg/util/sparse_bunch.hpp>

namespace hg::frame {
namespace {

template <cell_type ARG> class CountNonNullAggregation {
  public:
    static constexpr auto input_retention = AggregationInputRetention::validity;

    CountNonNullAggregation(allocator memory, AggregationInput<ARG> input) : memory_{memory}, input_{input} {}
    ~CountNonNullAggregation() {
        auto &memory = memory_.memory_resource();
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
            remove_contribution(rows[index], groups[index]);
    }
    void move(std::span<const row_id_t> rows, std::span<const std::uint32_t> previous_groups,
              std::span<const std::uint32_t> groups) {
        for (auto index = std::size_t{}; index != rows.size(); ++index) {
            if (!input_.is_valid(rows[index]))
                continue;
            --groups_[previous_groups[index]];
            ++groups_[groups[index]];
        }
    }
    void update(std::span<const row_id_t> rows, std::span<const std::uint32_t> groups,
                const ColumnBatch<ARG> &values) {
        for (auto position = std::size_t{}; position != rows.size(); ++position) {
            const auto previous_valid = input_.is_valid(rows[position]);
            const auto next_valid = values.is_valid(position);
            if (previous_valid == next_valid)
                continue;
            if (next_valid)
                ++groups_[groups[position]];
            else
                --groups_[groups[position]];
        }
    }
    i64 result(std::uint32_t group, const AggregationRows &) const { return groups_[group]; }

  private:
    void remove_contribution(row_id_t id, std::uint32_t group) {
        if (!input_.is_valid(id))
            return;
        --groups_[group];
    }

    allocator memory_;
    AggregationInput<ARG> input_;
    util::sparse_bunch<i64> groups_;
    util::index<> group_positions_;
};

struct RowCountAggregation {
    static constexpr auto input_retention = AggregationInputRetention::none;

    template <cell_type ARG> RowCountAggregation(allocator, AggregationInput<ARG>) {}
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
        static_cast<void>(register_aggregation_function<i64, bool, CountNonNullAggregation<bool>>(kernels));
        static_cast<void>(register_aggregation_function<i64, i64, CountNonNullAggregation<i64>>(kernels));
        static_cast<void>(register_aggregation_function<i64, double, CountNonNullAggregation<double>>(kernels));
        static_cast<void>(register_aggregation_function<i64, date_t, CountNonNullAggregation<date_t>>(kernels));
        static_cast<void>(register_aggregation_function<i64, date_time_t, CountNonNullAggregation<date_time_t>>(kernels));
        static_cast<void>(register_aggregation_function<i64, string, CountNonNullAggregation<string>>(kernels));
        static_cast<void>(register_aggregation_function<i64, symbol, CountNonNullAggregation<symbol>>(kernels));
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
        static_cast<void>(register_aggregation_function<i64, date_t, RowCountAggregation>(kernels));
        static_cast<void>(register_aggregation_function<i64, date_time_t, RowCountAggregation>(kernels));
        static_cast<void>(register_aggregation_function<i64, string, RowCountAggregation>(kernels));
        static_cast<void>(register_aggregation_function<i64, symbol, RowCountAggregation>(kernels));
        return true;
    }();
    static_cast<void>(registered);
    return kernels;
}

} // namespace hg::frame
