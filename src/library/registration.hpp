#pragma once

namespace hg::operators::details {

void register_numeric_operators();
void register_range_operators();
void register_temporal_operators();
void register_conversion_operators();
void register_copy_with_operators();
void register_tick_serialization_operators();
void register_collect_operators();
void register_emit_operators();
void register_string_operators();
void register_string_regex_operators();
void register_string_collection_operators();
void register_string_format_operators();
void register_log_operators();
void register_logical_operators();
void register_stream_operators();
void register_graph_utility_operators();
void register_buffering_operators();
void register_merge_operators();
void register_analytical_operators();
void register_random_operators();
void register_running_operators();
void register_timed_operators();
void register_window_operators();
void register_collection_operators();
void register_collection_reduction_operators();
void register_tss_operators();
void register_tsd_transform_operators();
void register_filter_by_operator();

} // namespace hg::operators::details
