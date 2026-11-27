#include <hg/frame/aggregation.hpp>
#include <hg/frame/frame.hpp>
#include <hg/frame/pivot.hpp>
#include <hg/library/operators.hpp>

#include "registration.hpp"

namespace hg::operators {

operator_<auto(frame::TSF<SCHEMA>, List<symbol>) -> frame::GroupByExpression> group_by{"group_by", {"source", "keys"}};
operator_<OUT, auto(frame::GroupByExpression, TSB<AGGREGATIONS>) -> OUT> agg{"agg", {"group", "aggregations"}};
operator_<OUT, auto(frame::TSF<SCHEMA>, TSB<FIELDS>) -> OUT> with_columns{"with_columns", {"source", "assignments"}};
operator_<OUT, auto(frame::TSF<SCHEMA>, TSB<FIELDS>) -> OUT> select{"select", {"source", "selections"}};
operator_<OUT, auto(frame::TSF<SCHEMA>, TSB<FIELDS>) -> OUT> rename{"rename", {"source", "mappings"}};
operator_<OUT, auto(frame::TSF<SCHEMA>, Opaque<frame::PivotConfiguration>, TSB<AGGREGATIONS>) -> OUT>
    pivot{"pivot", {"source", "configuration", "measures"}};

} // namespace hg::operators

namespace hg::frame {

operator_<OUT, auto(TS_T) -> OUT> count_non_null{"count_non_null", {"values"}};

namespace {

const auto registered = [] {
    details::register_arithmetic_operators();
    details::register_comparison_operators();
    details::register_logical_operators();
    details::register_collection_operators();
    details::register_reduction_operators();
    details::register_column_expression_operators();
    details::register_group_by_operators();
    details::register_pivot_operators();
    details::register_with_columns_operators();
    details::register_join_operators();
    details::register_multi_join_operators();
    return true;
}();

} // namespace
} // namespace hg::frame

extern "C" HG_FRAME_EXPORT bool hg_frame_registration_anchor() noexcept { return hg::frame::registered; }
