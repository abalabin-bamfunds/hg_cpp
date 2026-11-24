#include <hg/frame/aggregation.hpp>

#include "numeric_sum.hpp"

#include <hg/util/index.hpp>
#include <hg/util/sparse_bunch.hpp>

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
    explicit NumericAggregation(allocator memory) : memory_{memory} {}
    ~NumericAggregation() {
        auto &memory = memory_.memory_resource();
        contributions_.release(valid_rows_, memory);
        valid_rows_.release(memory);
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
            erase(rows[index], groups[index]);
    }
    void move(std::span<const row_id_t> rows, std::span<const std::uint32_t> previous_groups,
              std::span<const std::uint32_t> groups) {
        for (auto index = std::size_t{}; index != rows.size(); ++index) {
            const auto id = rows[index];
            if (!valid_rows_.contains(id))
                continue;
            const auto value = contributions_[id];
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
        for (auto index = std::size_t{}; index != rows.size(); ++index) {
            const auto id = rows[index];
            const auto group = groups[index];
            erase(id, group);
            if (!values.is_valid(index))
                continue;
            const auto value = values.value_at(index);
            contributions_.emplace_at(id, memory_.memory_resource(), value);
            valid_rows_.set(id, memory_.memory_resource());
            groups_[group].sum.add(value);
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
                if (recompute_groups_.contains(group) && valid_rows_.contains(id))
                    groups_[group].sum.add_finite_contribution(contributions_[id]);
            });
            recompute_groups_.clear();
            recompute_group_count_ = 0;
        }
    }
    void erase(row_id_t id, std::uint32_t group) {
        if (!valid_rows_.contains(id))
            return;
        groups_[group].sum.remove(contributions_[id]);
        mark_recompute_if_overflowed(group);
        contributions_.erase_at(id, memory_.memory_resource());
        valid_rows_.reset(id);
    }

    allocator memory_;
    util::sparse_bunch<ARG> contributions_;
    util::index<> valid_rows_;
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
