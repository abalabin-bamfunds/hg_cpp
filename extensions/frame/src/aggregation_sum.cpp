#include <hg/frame/aggregation.hpp>

#include "numeric_sum.hpp"

#include <hg/util/index.hpp>
#include <hg/util/sparse_bunch.hpp>

#include <memory>
#include <type_traits>

namespace hg::frame {
namespace {

template <numeric_cell_type ARG, bool MEAN> class NumericAggregation {
    using sum_type = std::conditional_t<MEAN && std::same_as<ARG, i64>, details::IntegerMeanSum,
                                        details::NumericSum<ARG>>;
    struct Group {
        sum_type sum;
    };

  public:
    static constexpr auto input_retention = AggregationInputRetention::values;

    NumericAggregation(allocator memory, AggregationInput<ARG> input) : memory_{memory}, input_{input} {}
    ~NumericAggregation() {
        auto &memory = memory_.memory_resource();
        groups_.release(group_positions_, memory);
        group_positions_.release(memory);
        recompute_groups_.release(memory);
    }

    void add_group(std::uint32_t group) {
        groups_.emplace_at(group, memory_.memory_resource());
        group_positions_.set(group, memory_.memory_resource());
    }
    void erase_group(std::uint32_t group) {
        if (recompute_groups_.contains(group)) {
            recompute_groups_.reset(group);
            --recompute_group_count_;
        }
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
            const auto id = rows[index];
            if (!input_.is_valid(id))
                continue;
            const auto value = input_.value(id);
            auto &previous = groups_[previous_groups[index]].sum;
            previous.remove(value);
            mark_recompute_if_overflowed(previous_groups[index]);
            auto &next = groups_[groups[index]].sum;
            next.add(value);
            mark_recompute_if_overflowed(groups[index]);
        }
    }
    void update(std::span<const row_id_t> rows, std::span<const std::uint32_t> groups,
                const ColumnBatch<ARG> &values) {
        for (auto position = std::size_t{}; position != rows.size(); ++position) {
            const auto id = rows[position];
            const auto group = groups[position];
            remove_contribution(id, group);
            if (!values.is_valid(position))
                continue;
            groups_[group].sum.add(values.value_at(position));
            mark_recompute_if_overflowed(group);
        }
    }
    auto result(std::uint32_t group, const AggregationRows &membership) {
        recompute_overflowed_groups(membership);
        const auto &sum = groups_[group].sum;
        if constexpr (MEAN) {
            const auto count = sum.contribution_count();
            if (count == 0)
                return std::optional<double>{};
            return std::optional<double>{sum.result() / static_cast<double>(count)};
        } else {
            return sum.result();
        }
    }

  private:
    void mark_recompute_if_overflowed(std::uint32_t group) {
        if constexpr (std::same_as<ARG, double>) {
            if (groups_[group].sum.finite_overflowed() && !recompute_groups_.contains(group)) {
                recompute_groups_.set(group, memory_.memory_resource());
                ++recompute_group_count_;
            }
        }
    }
    void recompute_overflowed_groups(const AggregationRows &membership) {
        if constexpr (std::same_as<ARG, double>) {
            if (recompute_group_count_ == 0)
                return;
            for (const auto group : recompute_groups_)
                groups_[group].sum.reset_finite_accumulator();
            membership.rows.each([&](row_id_t id) {
                const auto group = membership.group(id);
                if (recompute_groups_.contains(group) && input_.is_valid(id))
                    groups_[group].sum.add_finite_contribution(input_.value(id));
            });
            recompute_groups_.clear();
            recompute_group_count_ = 0;
        }
    }
    void remove_contribution(row_id_t id, std::uint32_t group) {
        if (!input_.is_valid(id))
            return;
        groups_[group].sum.remove(input_.value(id));
        mark_recompute_if_overflowed(group);
    }

    allocator memory_;
    AggregationInput<ARG> input_;
    util::sparse_bunch<Group> groups_;
    util::index<> group_positions_;
    util::index<> recompute_groups_;
    std::size_t recompute_group_count_{};
};

} // namespace

const ScalarDispatch<AggregationFunctionAdapter> &sum_aggregation_kernels() {
    static auto kernels = ScalarDispatch<AggregationFunctionAdapter>{};
    static const auto registered = [&] {
        static_cast<void>(register_aggregation_function<i64, i64, NumericAggregation<i64, false>>(kernels));
        static_cast<void>(register_aggregation_function<double, double, NumericAggregation<double, false>>(kernels));
        return true;
    }();
    static_cast<void>(registered);
    return kernels;
}

const ScalarDispatch<AggregationFunctionAdapter> &mean_aggregation_kernels() {
    static auto kernels = ScalarDispatch<AggregationFunctionAdapter>{};
    static const auto registered = [&] {
        static_cast<void>(register_aggregation_function<double, i64, NumericAggregation<i64, true>>(kernels));
        static_cast<void>(register_aggregation_function<double, double, NumericAggregation<double, true>>(kernels));
        return true;
    }();
    static_cast<void>(registered);
    return kernels;
}

} // namespace hg::frame
