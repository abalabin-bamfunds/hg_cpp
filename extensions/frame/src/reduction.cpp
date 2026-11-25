#include "expression_evaluation.hpp"

#include <hg/frame/aggregation.hpp>
#include <hg/frame/frame.hpp>
#include <hg/frame/tsc.hpp>
#include <hg/graph.hpp>
#include <hg/library/operators.hpp>
#include <hg/node.hpp>
#include <hg/overload.hpp>
#include <hg/scalar/opaque.hpp>
#include <hg/time_series/tsb/details/wiring.hpp>

#include <array>
#include <memory>
#include <memory_resource>
#include <optional>
#include <span>
#include <vector>

namespace hg::frame {
namespace {

using namespace hg::literals;

class ReductionState {
  public:
    ReductionState(AggregationFunctionAdapter function, allocator memory)
        : function_{function}, memory_{memory} {}

    void clear() noexcept {
        state_.reset();
        input_.reset();
    }

    template <cell_type CELL> void rebuild(const In<TSC<CELL>> &input, std::pmr::memory_resource &scratch) {
        clear();
        input_ = function_.create_input(function_.input_retention, memory_);
        state_ = function_.create(memory_, input_.get());
        state_->add_group(0);
        const auto storage = input.extension_descriptor().storage;
        const auto column = ErasedColumnSeriesView{storage};
        const auto columns = std::array{column};
        for_each_aligned_column_batch(columns, storage.visible_rows, scratch,
                                      [&](std::span<const row_id_t> rows,
                                          std::span<const ColumnBatch<>> batches) {
                                          update(rows, batches.front(), scratch);
                                      });
    }

    template <cell_type CELL> void apply_changes(const In<TSC<CELL>> &input, std::pmr::memory_resource &scratch) {
        auto removed = std::pmr::vector<row_id_t>{&scratch};
        input.for_each_removed([&](row_id_t id) { removed.push_back(id); });
        if (input.has_row_id_remapping())
            input.for_each_row_id_remapping([&](row_id_t old_id, row_id_t) { removed.push_back(old_id); });
        if (!removed.empty()) {
            auto groups = std::pmr::vector<std::uint32_t>{removed.size(), 0, &scratch};
            state_->remove(removed, groups);
            if (input_ != nullptr)
                input_->remove(removed);
        }

        const auto storage = input.extension_descriptor().storage;
        auto changed = details::EvaluationRows{storage.visible_rows, &scratch};
        const auto changes = std::array{input.changes()};
        changed.select_changes(changes);
        if (changed.ids.empty())
            return;

        const auto column = ErasedColumnSeriesView{storage};
        const auto columns = std::array{column};
        for_each_aligned_column_batch(columns, changed.requested, scratch,
                                      [&](std::span<const row_id_t> rows,
                                          std::span<const ColumnBatch<>> batches) {
                                          update(rows, batches.front(), scratch);
                                      });
    }

    template <cell_type RESULT, cell_type ARG>
    std::optional<cell_value_t<RESULT>> result(const In<TSC<ARG>> &input) {
        const auto storage = input.extension_descriptor().storage;
        const auto membership = AggregationRows{
            storage.visible_rows, &storage.visible_rows, [](const void *, row_id_t) { return std::uint32_t{}; },
            [](const void *context, std::uint32_t) {
                return static_cast<const RowSet *>(context)->count();
            }};
        const auto value = state_->result(0, membership);
        if (!value)
            return std::nullopt;
        return Scalar<RESULT>::from(*value).value();
    }

    bool initialized() const noexcept { return state_ != nullptr; }

  private:
    void update(std::span<const row_id_t> rows, const ColumnBatch<> &values,
                std::pmr::memory_resource &scratch) {
        auto groups = std::pmr::vector<std::uint32_t>{rows.size(), 0, &scratch};
        state_->update(rows, groups, values);
        if (input_ != nullptr)
            input_->update(rows, values);
    }

    AggregationFunctionAdapter function_;
    allocator memory_;
    std::unique_ptr<details::AggregationInputCache> input_;
    std::unique_ptr<details::AggregationState> state_;
};

template <cell_type ARG, cell_type RESULT> struct aggregation_reduction_node {
    Scalar<Opaque<AggregationFunctionAdapter>> function;
    In<TSC<ARG>> values;
    State<ReductionState *> state;
    Out<TS<RESULT>> output;

    void start(EvaluationContext *context) const {
        auto memory = context->runtime_graph().allocation();
        *state = memory.new_object<ReductionState>(*function, memory);
    }

    void evaluate(EvaluationContext *context) const {
        auto &cache = **state;
        auto reset = util::scope_exit{[&]() noexcept { cache.clear(); }};
        auto scratch = details::ScratchResource{context->scratch()};
        if (!cache.initialized())
            cache.rebuild(values, scratch);
        else if (values.modified())
            cache.apply_changes(values, scratch);
        const auto result = cache.result<RESULT>(values);
        if (result)
            output.set(*result);
        else if (output.valid())
            output.invalidate();
        reset.release();
    }

    void on_invalidation() const {
        (*state)->clear();
        output.invalidate();
    }

    void stop(EvaluationContext *context) const noexcept {
        context->runtime_graph().allocation().delete_object(*state);
        *state = nullptr;
    }
};

template <cell_type ARG, cell_type RESULT, typename OP>
void add_reduction_overload(OP &operation, const ScalarDispatch<AggregationFunctionAdapter> &functions) {
    operation.overload(graph([&functions](wp<TSC<ARG>> values) -> wp<TS<RESULT>> {
        const auto *function = functions.find(cpp_scalar_type<ARG>());
        static const auto definition = node<aggregation_reduction_node<ARG, RESULT>>();
        return definition(ScalarValue<Opaque<AggregationFunctionAdapter>>{*function}, values).template as<TS<RESULT>>();
    }));
}

} // namespace

void register_count_non_null_reductions() {
    add_reduction_overload<bool, i64>(count_non_null, count_non_null_aggregation_kernels());
    add_reduction_overload<i64, i64>(count_non_null, count_non_null_aggregation_kernels());
    add_reduction_overload<double, i64>(count_non_null, count_non_null_aggregation_kernels());
    add_reduction_overload<date_t, i64>(count_non_null, count_non_null_aggregation_kernels());
    add_reduction_overload<date_time_t, i64>(count_non_null, count_non_null_aggregation_kernels());
    add_reduction_overload<string, i64>(count_non_null, count_non_null_aggregation_kernels());
    add_reduction_overload<symbol, i64>(count_non_null, count_non_null_aggregation_kernels());
}

namespace {

const auto registered = [] {
    add_reduction_overload<i64, i64>(operators::sum_, sum_aggregation_kernels());
    add_reduction_overload<double, double>(operators::sum_, sum_aggregation_kernels());
    add_reduction_overload<i64, double>(operators::mean, mean_aggregation_kernels());
    add_reduction_overload<double, double>(operators::mean, mean_aggregation_kernels());
    add_reduction_overload<i64, i64>(operators::min_, min_aggregation_kernels());
    add_reduction_overload<double, double>(operators::min_, min_aggregation_kernels());
    add_reduction_overload<date_t, date_t>(operators::min_, min_aggregation_kernels());
    add_reduction_overload<date_time_t, date_time_t>(operators::min_, min_aggregation_kernels());
    add_reduction_overload<i64, i64>(operators::max_, max_aggregation_kernels());
    add_reduction_overload<double, double>(operators::max_, max_aggregation_kernels());
    add_reduction_overload<date_t, date_t>(operators::max_, max_aggregation_kernels());
    add_reduction_overload<date_time_t, date_time_t>(operators::max_, max_aggregation_kernels());
    return true;
}();

} // namespace
} // namespace hg::frame
