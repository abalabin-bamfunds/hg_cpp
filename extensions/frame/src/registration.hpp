#pragma once

namespace hg::frame::details {

void register_arithmetic_operators();
void register_comparison_operators();
void register_logical_operators();
void register_collection_operators();
void register_reduction_operators();
void register_column_expression_operators();
void register_group_by_operators();
void register_pivot_operators();
void register_with_columns_operators();
void register_join_operators();
void register_multi_join_operators();

} // namespace hg::frame::details
