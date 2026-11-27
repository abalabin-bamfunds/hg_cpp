# Library alphabetical index

To look up an operation by name, follow its entry to the contract and usage details.
Library operators are available in `hgraph.operators` in Python and `hg::operators` in C++.
Graph composition helpers use `hgraph` in Python and `hg` in C++. The linked entries
specify imports and headers.

| Name | Contract |
| --- | --- |
| `abs` | [Reference](library-numeric.md#arithmetic) |
| `agg` (frame, C++) | [Reference](../extensions/frame-grouping.md) |
| `add` | [Reference](library-numeric.md#arithmetic) |
| `all_` | [Reference](library-collections.md#boolean-reductions) |
| `all_valid` | [Reference](library-selection.md#all_valid) |
| `and_` | [Reference](library-numeric.md#arithmetic) |
| `any_` | [Reference](library-collections.md#boolean-reductions) |
| `assert_` | [Reference](library-selection.md#assert_) |
| `args` (C++) | [Reference](graph-code.md#variadic-parameters) |
| `batch` | [Reference](library-time.md#batch) |
| `bit_and` | [Reference](library-numeric.md#integer-bitwise-operators) |
| `bit_or` | [Reference](library-numeric.md#integer-bitwise-operators) |
| `bit_xor` | [Reference](library-numeric.md#integer-bitwise-operators) |
| `casefold` | [Reference](library-text.md#construction-and-queries) |
| `cast` | [Reference](graph-code.md#cast) |
| `clip` | [Reference](library-numeric.md#clip) |
| `cmp_` | [Reference](library-numeric.md#arithmetic) |
| `collapse_keys` | [Reference](library-collections.md#dictionary-transforms) |
| `collect` | [Reference](library-collections.md#construction-and-conversion) |
| `combine` | [Collections](library-collections.md#construction-and-conversion), [dates](library-temporal.md#calendar-dates), [durations](library-temporal.md#duration-construction) |
| `const_` | [Reference](sources.md#const_) |
| `contains_` | [Reference](library-collections.md#collection-queries) |
| `convert` | [Reference](library-numeric.md#convert) |
| `copy_with` | [Reference](library-collections.md#copy_with) |
| `count` | [Reference](library-stateful.md#count) |
| `debounce` | [Reference](library-time.md#debounce) |
| `dedup` | [Reference](library-selection.md#dedup) |
| `default_` | [Reference](library-selection.md#default_) |
| `delay` | [Reference](library-time.md#delay) |
| `diff` | [Reference](library-stateful.md#diff) |
| `difference` | [Reference](library-collections.md#time-series-set-operations) |
| `dispatch` | [Reference](operators.md#runtime-dispatch) |
| `div` | [Reference](library-numeric.md#arithmetic) |
| `divmod` | [Reference](library-numeric.md#quotient-and-remainder) |
| `downcast` | [Reference](graph-code.md#downcast) |
| `drop` | [Reference](library-selection.md#take-drop-step) |
| `elapsed` | [Reference](library-time.md#elapsed) |
| `emit` | [Reference](library-collections.md#construction-and-conversion) |
| `eq` | [Reference](library-numeric.md#arithmetic) |
| `ewma` | [Reference](library-stateful.md#ewma) |
| `feedback` | [Reference](sources.md#feedback) |
| `filter_` | [Reference](library-selection.md#filter_) |
| `filter_by` | [Reference](higher-order.md#filter_by) |
| `flip` | [Reference](library-collections.md#dictionary-transforms) |
| `flip_keys` | [Reference](library-collections.md#dictionary-transforms) |
| `floordiv` | [Reference](library-numeric.md#arithmetic) |
| `freeze` | [Reference](library-selection.md#freeze) |
| `format_` | [Reference](library-text.md#formatting-and-printing) |
| `gate` | [Reference](library-selection.md#gate) |
| `ge` | [Reference](library-numeric.md#arithmetic) |
| `getattr` | [Collections](library-collections.md#getitem-and-getattr), [temporal fields](library-temporal.md#calendar-and-duration-fields) |
| `getitem` | [Reference](library-collections.md#getitem-and-getattr) |
| `pivot` (frame, C++) | [Reference](../extensions/frame-pivot.md) |
| `group_by` (frame, C++) | [Reference](../extensions/frame-grouping.md) |
| `gt` | [Reference](library-numeric.md#arithmetic) |
| `if_` | [Reference](library-selection.md#if_) |
| `if_cmp` | [Reference](library-numeric.md#arithmetic) |
| `if_then_else` | [Reference](library-selection.md#if_then_else) |
| `if_true` | [Reference](library-selection.md#if_true) |
| `in_range` | [Reference](library-numeric.md#in_range) |
| `index_of` | [Reference](library-collections.md#collection-queries) |
| `invert` | [Reference](library-numeric.md#integer-bitwise-operators) |
| `intersection` | [Reference](library-collections.md#time-series-set-operations) |
| `is_empty` | [Reference](library-collections.md#time-series-set-operations) |
| `join` | [Reference](library-text.md#split-and-join) |
| `keys_` | [Reference](library-collections.md#collection-queries) |
| `keys_where_true` | [Reference](library-collections.md#collection-queries) |
| `kwargs` (C++) | [Reference](graph-code.md#variadic-parameters) |
| `lag` | [Reference](library-stateful.md#lag) |
| `last_modified_time` | [Reference](library-time.md#last_modified_time) |
| `last_modified_wall_clock_time` | [Reference](library-time.md#last_modified_wall_clock_time) |
| `le` | [Reference](library-numeric.md#arithmetic) |
| `len_` | [Reference](library-collections.md#collection-queries) |
| `ln` | [Reference](library-numeric.md#logarithms-and-signs) |
| `log_` | [Reference](library-text.md#formatting-and-printing) |
| `lower` | [Reference](library-text.md#construction-and-queries) |
| `lshift` | [Reference](library-numeric.md#bit-shifts) |
| `lt` | [Reference](library-numeric.md#arithmetic) |
| `map` | [Reference](higher-order.md#map) |
| `match_` | [Reference](library-text.md#regular-expressions) |
| `matches` | [Reference](library-text.md#regular-expressions) |
| `max_` | [Reference](library-collections.md#collection-reductions) |
| `maxs` | [Reference](library-stateful.md#sums-mins-maxs-means) |
| `mean` | [Reference](library-collections.md#collection-reductions) |
| `means` | [Reference](library-stateful.md#sums-mins-maxs-means) |
| `merge` | [Reference](library-selection.md#merge) |
| `mesh` | [Reference](higher-order.md#mesh) |
| `min_` | [Reference](library-collections.md#collection-reductions) |
| `mins` | [Reference](library-stateful.md#sums-mins-maxs-means) |
| `mod` | [Reference](library-numeric.md#arithmetic) |
| `modified` | [Reference](library-time.md#modified) |
| `mul` | [Reference](library-numeric.md#arithmetic) |
| `ne` | [Reference](library-numeric.md#arithmetic) |
| `neg` | [Reference](library-numeric.md#arithmetic) |
| `not_` | [Reference](library-numeric.md#arithmetic) |
| `nothing` | [Reference](sources.md#nothing) |
| `null_sink` | [Reference](library-selection.md#null_sink) |
| `opt` | [Reference](graph-code.md#optional-arguments) |
| `or_` | [Reference](library-numeric.md#arithmetic) |
| `partition` | [Reference](library-collections.md#dictionary-transforms) |
| `passive` | [Guide](../guide/advanced-nodes/inputs.md#active-and-passive-inputs) |
| `pass_through` | [Reference](higher-order.md#map) |
| `pos` | [Reference](library-numeric.md#arithmetic) |
| `pow` | [Reference](library-numeric.md#arithmetic) |
| `race` | [Reference](library-selection.md#race) |
| `print_` | [Reference](library-text.md#formatting-and-printing) |
| `reduce` (C++) | [Reference](higher-order.md#reduce) |
| `rekey` | [Reference](library-collections.md#dictionary-transforms) |
| `replace` | [Reference](library-text.md#regular-expressions) |
| `resample` | [Reference](library-time.md#resample) |
| `round` | [Reference](library-numeric.md#rounding) |
| `route_by_index` | [Reference](library-selection.md#route_by_index) |
| `rshift` | [Reference](library-numeric.md#bit-shifts) |
| `sample` | [Reference](library-selection.md#sample) |
| `schedule` | [Reference](library-time.md#schedule) |
| `sign` | [Reference](library-numeric.md#logarithms-and-signs) |
| `slice_` | [Reference](library-selection.md#slice_) |
| `split` | [Reference](library-text.md#split-and-join) |
| `step` | [Reference](library-selection.md#take-drop-step) |
| `str_` | [Reference](library-text.md#construction-and-queries) |
| `sub` | [Reference](library-numeric.md#arithmetic) |
| `substr` | [Reference](library-text.md#construction-and-queries) |
| `stop_engine` | [Reference](execution.md#stop_engine) |
| `sum_` | [Collections](library-collections.md#collection-reductions), [frames](../extensions/frame-grouping.md#numeric-sum-rules) |
| `sums` | [Reference](library-stateful.md#sums-mins-maxs-means) |
| `switch_` | [Reference](higher-order.md#switch_) |
| `symmetric_difference` | [Reference](library-collections.md#time-series-set-operations) |
| `take` | [Reference](library-selection.md#take-drop-step) |
| `throttle` | [Reference](library-time.md#throttle) |
| `timeout` | [Reference](library-time.md#timeout) |
| `to_window` | [Reference](library-stateful.md#to_window) |
| `type_` (C++) | {ref}`Reference <concrete-scalar-type>` |
| `uncollapse_keys` | [Reference](library-collections.md#dictionary-transforms) |
| `union` (C++ `union_`) | [Reference](library-collections.md#time-series-set-operations) |
| `unpartition` | [Reference](library-collections.md#dictionary-transforms) |
| `until_true` | [Reference](library-selection.md#until_true) |
| `upper` | [Reference](library-text.md#construction-and-queries) |
| `valid` | [Reference](library-selection.md#valid) |
| `valid_items` | [Reference](graph-code.md#optional-arguments) |
| `values` | [Reference](library-collections.md#collection-queries) |
