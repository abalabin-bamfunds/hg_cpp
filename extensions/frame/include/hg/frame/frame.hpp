#pragma once

#include <hg/frame/export.hpp>
#include <hg/frame/aggregation.hpp>
#include <hg/frame/expression.hpp>
#include <hg/frame/literal.hpp>
#include <hg/frame/tsc.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/library/operators.hpp>
#include <hg/node.hpp>
#include <hg/node/input_fwd.hpp>
#include <hg/node/input_properties.hpp>
#include <hg/time_series/cpp_runtime_type.hpp>
#include <hg/time_series/input_data.hpp>
#include <hg/time_series/output_binding.hpp>
#include <hg/time_series/output_state.hpp>
#include <hg/time_series/time_series_type.hpp>
#include <hg/time_series/tsb/tsb_input.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/tsb/details/wiring.hpp>
#include <hg/type/time_series_bundle_type.hpp>
#include <hg/type/declaration_variables.hpp>
#include <hg/type/schema.hpp>
#include <hg/type/fixed_item_time_series_type.hpp>
#include <hg/type/type_registry.hpp>
#include <hg/type/type_map.hpp>
#include <hg/type/schema_metadata_values.hpp>
#include <hg/node/output_declaration_traits.hpp>
#include <hg/runtime_type_registry.hpp>
#include <hg/schema/reflection.hpp>
#include <hg/scalar/bundle/scalar_type.hpp>
#include <hg/scalar/dict/scalar_type.hpp>
#include <hg/scalar/list/scalar.hpp>
#include <hg/scalar/details/allocation_context.hpp>
#include <hg/scalar/details/allocation_pool.hpp>
#include <hg/util/compile_time_string.hpp>
#include <hg/util/contiguous_bunch.hpp>
#include <hg/util/buffer.hpp>
#include <hg/util/hash_dictionary.hpp>
#include <hg/util/reflection.hpp>
#include <hg/util/static_storage.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <deque>
#include <functional>
#include <initializer_list>
#include <limits>
#include <memory>
#include <memory_resource>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <typeinfo>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace hg {
class NativeTickReadContext;
class WireTickReadContext;
}

namespace hg::frame {

// Erased key cells are used only by extension storage operations and retained removal deltas.
using KeyValue = std::variant<std::monostate, i64, symbol, ScalarValue<string>>;

inline std::size_t key_value_hash(const KeyValue &key) {
    return std::visit(
        [](const auto &value) -> std::size_t {
            using Value = std::remove_cvref_t<decltype(value)>;
            if constexpr (std::same_as<Value, std::monostate>)
                return std::size_t{0x9e3779b9};
            else if constexpr (std::same_as<Value, ScalarValue<string>>)
                return value.hash();
            else
                return scalar_storage_traits<Value>::hash(value);
        },
        key);
}

inline bool key_values_equal(std::span<const KeyValue> left, std::span<const KeyValue> right) {
    if (left.size() != right.size())
        return false;
    for (auto index = std::size_t{}; index != left.size(); ++index) {
        const auto equal = std::visit(
            [](const auto &left_value, const auto &right_value) {
                using Left = std::remove_cvref_t<decltype(left_value)>;
                using Right = std::remove_cvref_t<decltype(right_value)>;
                if constexpr (!std::same_as<Left, Right>)
                    return false;
                else if constexpr (std::same_as<Left, ScalarValue<string>>)
                    return left_value.equals(right_value);
                else
                    return left_value == right_value;
            },
            left[index], right[index]);
        if (!equal)
            return false;
    }
    return true;
}

template <util::compile_time_string... Names> hg::SchemaMetadata key_metadata() {
    static_assert(sizeof...(Names) != 0, "a frame key must name at least one column");
    auto names = std::array<std::string_view, sizeof...(Names)>{Names.view()...};
    auto value = hg::ScalarValue<hg::List<hg::string>>{names};
    return hg::make_schema_metadata({hg::schema_metadata_entry("hg.frame.key", value)});
}

template <typename T> class Cell {
  public:
    using scalar_type = T;
    using value_type = std::conditional_t<hg::details::scalar_variable<T>, Scalar<>,
                                          std::conditional_t<cell_type<T>, cell_value_t<T>, T>>;

    Cell() = delete;
    Cell(hg::details::FieldProbe &probe) noexcept { probe.record(this); }
    Cell(value_type value) : value_{std::move(value)} {}
    Cell(std::optional<value_type> value) : value_{std::move(value)} {}
    Cell(std::nullopt_t) noexcept {}
    const std::optional<value_type> &value() const noexcept { return value_; }

  private:
    std::optional<value_type> value_;
};

template <typename T> class PatchCell {
  public:
    using scalar_type = T;
    using value_type = std::conditional_t<hg::details::scalar_variable<T>, Scalar<>,
                                          std::conditional_t<cell_type<T>, cell_value_t<T>, T>>;

    PatchCell() noexcept = default;
    PatchCell(hg::details::FieldProbe &probe) noexcept { probe.record(this); }
    PatchCell(value_type value) : value_{std::move(value)}, changed_{true} {}
    PatchCell(std::optional<value_type> value) : value_{std::move(value)}, changed_{true} {}
    PatchCell(std::nullopt_t) noexcept : changed_{true} {}

    bool changed() const noexcept { return changed_; }
    const std::optional<value_type> &value() const noexcept { return value_; }

  private:
    std::optional<value_type> value_;
    bool changed_{};
};

template <template <template <typename, auto...> typename> typename Schema>
using Row = Schema<Cell>;

template <template <template <typename, auto...> typename> typename Schema>
using RowPatch = Schema<PatchCell>;

template <template <template <typename, auto...> typename> typename Schema, auto... Properties>
struct TSF : TimeSeriesDeclaration<TSF<Schema, Properties...>, Properties...> {};

template <template <typename, auto...> typename Field> struct GroupBySchema {
    Field<TSF<SCHEMA>> source;
    Field<List<symbol>> keys;
};

using GroupByExpression = TSB<GroupBySchema>;

template <template <typename, auto...> typename Field> struct AggregationExpressionSchema {
    Field<AggregationOperation> operation;
    Field<TS_T> operand;
};

using AggregationExpression = TSB<AggregationExpressionSchema>;

template <template <typename, auto...> typename Field>
using RESULT = SchemaVariableDeclaration<"RESULT">;

} // namespace hg::frame

namespace hg::operators {

template <template <typename, auto...> typename Field>
using FIELDS = BundleSchemaVariableDeclaration<"FIELDS", Field>;

extern HG_FRAME_EXPORT operator_<OUT, auto(frame::TSF<SCHEMA>, TSB<FIELDS>) -> OUT> with_columns;
extern HG_FRAME_EXPORT operator_<OUT, auto(frame::TSF<SCHEMA>, TSB<FIELDS>) -> OUT> select;
extern HG_FRAME_EXPORT operator_<OUT, auto(frame::TSF<SCHEMA>, TSB<FIELDS>) -> OUT> rename;

template <template <typename, auto...> typename Field>
using AGGREGATIONS = BundleSchemaVariableDeclaration<"FRAME_AGGREGATIONS", Field>;

extern HG_FRAME_EXPORT operator_<auto(frame::TSF<SCHEMA>, List<symbol>) -> frame::GroupByExpression>
    group_by;
extern HG_FRAME_EXPORT operator_<OUT, auto(frame::GroupByExpression, TSB<AGGREGATIONS>) -> OUT> agg;

template <template <typename, auto...> typename Field>
using JOIN_OPTIONS = BundleSchemaVariableDeclaration<"FRAME_JOIN_OPTIONS", Field>;

} // namespace hg::operators

namespace hg {

template <auto... Properties>
struct wiring_point_methods<frame::GroupByExpression,
                            wp<frame::GroupByExpression, Properties...>> {
    using point_type = wp<frame::GroupByExpression, Properties...>;

    auto agg(std::span<const WiringArgument> assignments) const {
        return operators::agg(static_cast<const point_type &>(*this), kwargs(bundle(assignments)))
            .template as<frame::TSF<frame::RESULT>>();
    }

    template <typename... Assignments>
        requires(sizeof...(Assignments) != 0 &&
                 (details::is_named_bundle_wiring_field<std::remove_cvref_t<Assignments>> && ...))
    auto agg(Assignments &&...assignments) const {
        return operators::agg(static_cast<const point_type &>(*this),
                              std::forward<Assignments>(assignments)...)
            .template as<frame::TSF<frame::RESULT>>();
    }
};

} // namespace hg

namespace hg::frame {

template <util::compile_time_string... Names> struct ColumnNames {};
template <util::compile_time_string... Names> constexpr auto columns() noexcept { return ColumnNames<Names...>{}; }

class FrameType final : public ScalarType {
  public:
    explicit FrameType(const SchemaType &schema) noexcept : schema_{std::addressof(schema)} {}

    void append_name(std::string &result) const override;
    const SchemaType &schema_type() const noexcept { return *schema_; }
    bool is_resolved() const noexcept override { return schema_->is_resolved(); }
    bool supports_equality() const noexcept override { return true; }
    const Type &resolve(const TypeMap &type_map) const override;

  protected:
    bool do_match(const Type &supplied, TypeMap &type_map) const override;

  private:
    const SchemaType *schema_;
};

class FrameSeriesType final : public FixedItemTimeSeriesType {
  public:
    FrameSeriesType(const SchemaType &schema, GuaranteeParameter guarantee);

    void append_name(std::string &result) const override;
    const SchemaType &schema_type() const noexcept { return *schema_; }
    bool is_resolved() const noexcept override { return schema_->is_resolved() && guarantee().is_resolved(); }
    std::size_t item_count() const noexcept override { return schema_->field_count(); }
    const TimeSeriesType &item_type(std::size_t index) const override;
    const TimeSeriesType &with_guarantee(GuaranteeParameter guarantee) const override;
    const TimeSeriesType &with_guarantee_limit(TimeSeriesGuarantee limit) const override;
    const Type &resolve(const TypeMap &type_map) const override;

  protected:
    bool do_match(const Type &supplied, TypeMap &type_map) const override;

  private:
    const SchemaType *schema_;
    std::vector<const TimeSeriesType *> item_types_;
};

const FrameType &frame_type(const SchemaType &schema);
const FrameSeriesType &frame_series_type(const SchemaType &schema, GuaranteeParameter guarantee);

template <template <template <typename, auto...> typename> typename Schema>
const SchemaType &frame_schema_type() {
    if constexpr (hg::details::schema_variable_template<Schema>) {
        return hg::details::schema_variable_instance<Schema>();
    } else {
        return hg::details::cpp_hierarchical_scalar_schema<Schema>();
    }
}

template <template <template <typename, auto...> typename> typename Schema>
const TimeSeriesType &frame_time_series_type(TimeSeriesGuarantee guarantee);
template <template <template <typename, auto...> typename> typename Schema>
const TimeSeriesRuntimeType &frame_time_series_runtime_type(const TimeSeriesType &type);

template <template <template <typename, auto...> typename> typename Schema> class Frame;
template <template <template <typename, auto...> typename> typename Schema> class FrameView;
template <template <template <typename, auto...> typename> typename Schema> class NativeFrame;
class NativeFrameStorage;
class FrameFieldWriter;
class FrameFieldView;
class RuntimeFrameViewOutputStorage;
struct FrameReadStorage;
struct FrameColumnReadBinding;
namespace details {
struct NativeFrameLayout;
struct FrameFieldStorage;
struct FrameFieldLayout;
struct FrameViewBinding;
const TimeSeriesType &frame_field_series_type(const ScalarType &, GuaranteeParameter);
void require_flat_frame_schema(const SchemaType &, std::string_view operation);
struct FrameSnapshotOwner;
struct FrameCopyRoute;
struct FrameCopyOwner;
struct FrameCopyPlan;
}

struct FrameSnapshotStorage {
    details::FrameSnapshotOwner *owner{};
};

namespace details {
using frame_series_runtime_factory = std::unique_ptr<TimeSeriesRuntimeType> (*)(const TimeSeriesType &);
const TimeSeriesRuntimeType &canonical_frame_series_runtime_type(const TimeSeriesType &type,
                                                                 frame_series_runtime_factory factory);

inline constexpr auto null_key_hash = std::size_t{0x9e3779b9};

struct NativeFrameFieldLayout {
    using add_function = void (*)(void *, NativeRows &, row_id_t, const void *, allocator);
    using add_batch_function = void (*)(void *, std::span<const row_id_t>, const ColumnBatch<>&, allocator);
    using set_function = void (*)(void *, NativeRows &, row_id_t, const void *, allocator);
    using erase_function = void (*)(void *, row_id_t, row_id_t, allocator);
    using prepare_relocation_function = void (*)(void *, row_id_t, row_id_t, std::uint32_t, allocator);
    using relocate_function = void (*)(void *, row_id_t, row_id_t, std::uint32_t) noexcept;
    using block_end_function = std::uint64_t (*)(const void *, row_id_t) noexcept;
    using reset_function = void (*)(void *);
    using release_function = void (*)(void *, allocator);
    using modified_function = const util::index<> *(*)(const void *) noexcept;
    using bind_identity_function = void (*)(void *, const RowIdentity &) noexcept;
    using bind_storage_function = void (*)(void *, const void *, const NativeRows &, const RowIdentity &) noexcept;
    using copy_column_storage_function = void (*)(void *, const void *) noexcept;
    using construct_function = void (*)(void *) noexcept;
    using destroy_function = void (*)(void *) noexcept;
    using bind_column_view_function = void (*)(const void *, void *);
    using bind_column_series_view_function = void (*)(const void *, void *);
    using update_view_metadata_function = void (*)(void *, RowSet, const util::index<> *, const util::index<> *,
                                                   const util::index<> *, EvaluationTime, const void *) noexcept;
    using invalidate_view_storage_function = void (*)(void *, const util::index<> *, const util::index<> *,
                                                      const util::index<> *, EvaluationTime, const void *);
    using set_slots_function = bool (*)(void *, const NativeRowSlots &, const util::index<> &, row_id_t,
                                        const void *, allocator);
    using set_batch_slots_function = bool (*)(void *, const util::index<> &, std::span<const row_id_t>,
                                              std::span<const row_id_t>, const void *,
                                              std::optional<std::span<const std::size_t>>, std::size_t &, allocator);
    using initialize_copy_readers_function = void (*)(void *, std::span<const details::FrameCopyRoute>,
                                                      std::span<const details::FrameCopyOwner>);
    using add_copy_batch_function = void (*)(void *, std::span<const row_id_t>, const void *, std::size_t,
                                             allocator);
    using set_copy_batch_function = bool (*)(void *, const util::index<>&, std::span<const row_id_t>,
                                             std::span<const row_id_t>, const void *, std::size_t,
                                             std::optional<std::span<const std::size_t>>, std::size_t &, allocator);
    using equal_copy_key_batch_function = bool (*)(const void *, const NativeRows &,
                                                   std::span<const row_id_t>, const void *, std::size_t,
                                                   std::optional<std::span<const std::size_t>>);
    using bind_computed_storage_function = void (*)(void *, const void *, const NativeRowSlots &, RowSet,
                                                    const util::index<> *, const util::index<> *,
                                                    const util::index<> *, EvaluationTime, const void *);
    using read_binding_function = FrameColumnReadBinding (*)(const void *);
    using copy_snapshot_column_function = void *(*)(const FrameColumnReadBinding &, std::size_t, allocator);
    using release_snapshot_column_function = void (*)(void *);
    using release_snapshot_storage_function = void (*)(void *, allocator);
    using install_snapshot_column_function = void (*)(void *, void *);
    using hash_key_value_function = std::size_t (*)(const void *) noexcept;
    using hash_row_key_function = std::size_t (*)(const void *, const NativeRows &, row_id_t) noexcept;
    using equal_row_key_function = bool (*)(const void *, const NativeRows &, row_id_t, const void *) noexcept;
    using equal_rows_function = bool (*)(const void *, const NativeRows &, row_id_t, row_id_t);
    using append_row_key_function = void (*)(const void *, const NativeRows &, row_id_t,
                                              std::pmr::vector<KeyValue> &);
    using hash_erased_key_function = std::size_t (*)(const KeyValue &);
    using equal_erased_row_key_function = bool (*)(const void *, const NativeRows &, row_id_t,
                                                   const KeyValue &);

    const ScalarType *cell_type{};
    const TimeSeriesRuntimeType *column_runtime{};
    std::size_t native_offset{};
    std::size_t child_state_offset{};
    std::size_t column_storage_offset{};
    std::size_t native_size{};
    std::size_t native_alignment{};
    std::size_t child_state_size{};
    std::size_t child_state_alignment{};
    std::size_t column_storage_size{};
    std::size_t column_storage_alignment{};
    add_function add{};
    add_batch_function add_batch{};
    set_function set{};
    erase_function erase{};
    prepare_relocation_function prepare_relocation{};
    relocate_function relocate{};
    block_end_function block_end{};
    reset_function reset{};
    release_function release{};
    modified_function modified{};
    bind_storage_function bind_storage{};
    bind_identity_function bind_identity{};
    copy_column_storage_function copy_column_storage{};
    construct_function construct{};
    destroy_function destroy{};
    construct_function construct_storage{};
    destroy_function destroy_storage{};
    bind_column_view_function bind_column_view{};
    bind_column_series_view_function bind_column_series_view{};
    update_view_metadata_function update_view_metadata{};
    invalidate_view_storage_function invalidate_view_storage{};
    set_slots_function set_slots{};
    set_batch_slots_function set_batch_slots{};
    std::size_t copy_reader_size{};
    std::size_t copy_reader_alignment{};
    initialize_copy_readers_function initialize_copy_readers{};
    add_copy_batch_function add_copy_batch{};
    set_copy_batch_function set_copy_batch{};
    equal_copy_key_batch_function equal_copy_key_batch{};
    bind_computed_storage_function bind_computed_storage{};
    read_binding_function read_binding{};
    copy_snapshot_column_function copy_snapshot_column{};
    release_snapshot_column_function release_snapshot_column{};
    release_snapshot_storage_function release_snapshot_storage{};
    install_snapshot_column_function install_snapshot_column{};
    hash_key_value_function hash_key_value{};
    hash_row_key_function hash_row_key{};
    equal_row_key_function equal_row_key{};
    equal_rows_function equal_rows{};
    append_row_key_function append_row_key{};
    hash_erased_key_function hash_erased_key{};
    equal_erased_row_key_function equal_erased_row_key{};
    const FrameFieldLayout *structure{};
};

struct FrameFieldStorage {
    const FrameFieldLayout *layout{};
    // Compiled graph initialization byte-copies storage; values and their row owners move with this header.
    std::ptrdiff_t value_offset{};
    std::ptrdiff_t rows_offset{};
    std::ptrdiff_t identity_offset{};
    util::index<> modified;

    void *value() const noexcept {
        return const_cast<std::byte *>(reinterpret_cast<const std::byte *>(this)) + value_offset;
    }
    const NativeRows &rows() const noexcept {
        return *reinterpret_cast<const NativeRows *>(reinterpret_cast<const std::byte *>(this) + rows_offset);
    }
    const RowIdentity &identity() const noexcept {
        return *reinterpret_cast<const RowIdentity *>(reinterpret_cast<const std::byte *>(this) + identity_offset);
    }
    void initialize(const FrameFieldLayout &, void *, const NativeRows &, const RowIdentity &) noexcept;
    void initialize_valid(EvaluationTime, allocator);
    void reset(const TimeSeriesState &, EvaluationTime, allocator);
    void copy_snapshot(FrameFieldView, std::size_t, allocator);
    void initialize_view(const FrameFieldLayout &, void *) noexcept;
    void bind_computed(RuntimeFrameViewOutputStorage &) const noexcept;
    void validate_view(FrameFieldView, const FrameReadStorage &, RuntimeFrameViewOutputStorage &, bool) const;
    bool bind_view(FrameFieldView, const FrameReadStorage &, RuntimeFrameViewOutputStorage &,
                   const FrameViewBinding &, util::index<> &, bool, bool, EvaluationTime, allocator);
    void invalidate_view(RuntimeFrameViewOutputStorage &, EvaluationTime, allocator);
};

NativeFrameFieldLayout native_frame_group_layout(const ScalarType &);
NativeFrameFieldLayout native_frame_group_view_layout(const ScalarType &);

struct NativeFrameCellPatch {
    bool changed{};
    const void *value{};
};

struct NativeFrameLayout {
    const hg::Schema *schema{};
    std::size_t size{};
    std::size_t alignment{};
    std::vector<NativeFrameFieldLayout> fields;
    std::vector<std::size_t> key_fields;
    std::size_t key_state_offset{std::numeric_limits<std::size_t>::max()};
    bool has_groups{};

    void require_flat(std::string_view operation) const {
        if (has_groups)
            throw std::invalid_argument{std::string{operation} + " does not support frame column groups"};
    }
};

struct NativeFrameKeyState {
    using KeyTuple = std::pmr::vector<KeyValue>;

    util::hash_dictionary<row_id_t, row_id_t> live_rows;
    util::hash_dictionary<row_id_t, KeyTuple> removed_rows;
    util::hash_dictionary<row_id_t, row_id_t> removed_key_rows;

    void release(allocator memory) noexcept {
        live_rows.release(memory.memory_resource());
        removed_rows.release_with(memory.memory_resource(), [](row_id_t *) noexcept {}, [](KeyTuple *key) noexcept {
            key->~KeyTuple();
        });
        removed_key_rows.release(memory.memory_resource());
    }
};

const NativeFrameLayout &native_frame_layout(const SchemaType &schema);
NativeFrameFieldLayout native_frame_field_layout(const ScalarType &cell_type);

template <template <template <typename, auto...> typename> typename Schema>
const NativeFrameLayout &native_frame_layout() {
    return native_frame_layout(frame_schema_type<Schema>());
}
}

template <template <template <typename, auto...> typename> typename Schema> struct FrameStorage {
    static constexpr bool supports_byte_copy_initialization = true;
    static constexpr auto field_count =
        hg::details::hierarchical_scalar_schema_reflection<Schema>::field_count;
    Schema<ColumnStorage> columns;
    RowSet rows{};
    const void *cycle_start_domain{};
    const util::index<> *added{};
    const util::index<> *removed{};
    const util::index<> *changed{};
    std::array<const util::index<> *, field_count> modified{};
    const util::index<> *changed_columns{};
    EvaluationTime change_time{MIN_DT};
    bool valid{};
    std::size_t size{};
};

// Extension-facing borrowed binding for one resolved frame column. Its payload follows the source owner.
struct FrameColumnReadBinding {
    const ScalarType *cell_type{};
    const void *payload{};
    void (*bind_column_view)(const void *, void *){};
    void (*bind_column_series_view)(const void *, void *){};
    void (*copy_column_storage)(void *, const void *) noexcept{};
    const void *native{};
    const NativeRows *rows{};
    const void *snapshot{};
    RowSet visible_rows{};
    RowSet coverage{};
    const NativeRowSlots *physical_rows{};
};

// Describes one source column and the result positions it supplies. Value and validity buffers are indexed by result
// position and borrowed for the call. Selections combined into one destination use disjoint output positions; the
// caller clears buffers before combining input frames. Positions index source_rows. A position that selects no_row is
// left unchanged and invalid when the buffers were cleared.
// Stored string and symbol values are borrowed from the source; consume them within its lifetime and do not destroy
// or retain the copied handles.
struct FrameColumnGather {
    std::size_t source_field{};
    std::span<const std::size_t> output_positions;
    std::span<std::byte> values;
    std::span<std::uint8_t> validity;
};

// Copies field and batch metadata; the batch values and any source reader remain borrowed for the call.
struct FrameColumnBatch {
    std::size_t field_index{};
    std::variant<ColumnBatch<bool>, ColumnBatch<i64>, ColumnBatch<double>, ColumnBatch<string>, ColumnBatch<symbol>>
        values;
    std::optional<std::span<const std::size_t>> positions{};
};

struct BatchSelection {
    const std::uint64_t *words{};
    std::uint64_t bit_offset{};

    std::uint64_t read_bits(std::size_t position, std::uint32_t count) const noexcept {
        assert(count <= 64);
        if (count == 0)
            return 0;
        const auto mask = count == 64 ? std::numeric_limits<std::uint64_t>::max()
                                      : (std::uint64_t{1} << count) - 1;
        if (words == nullptr)
            return mask;

        const auto bit = bit_offset + position;
        const auto shift = static_cast<std::uint32_t>(bit % 64);
        auto selected = words[bit / 64] >> shift;
        if (shift + count > 64)
            selected |= words[bit / 64 + 1] << (64 - shift);
        return selected & mask;
    }

    bool contains(std::size_t position) const noexcept {
        if (words == nullptr)
            return true;
        const auto bit = bit_offset + position;
        return (words[bit / 64] & (std::uint64_t{1} << (bit % 64))) != 0;
    }
};

struct FrameColumnSource {
    std::uint32_t input{};
    std::uint32_t column{};
};

// Node-provided routes must match the resolved source and output schemas, including cell type and writability.
// prepare_copy binds current storage and assumes this route contract.
struct FrameColumnCopy {
    std::uint32_t column{};
    std::span<const FrameColumnSource> sources;
};

struct FrameCopyBlock {
    std::span<const std::span<const row_id_t>> rows;
    std::span<const BatchSelection> selections;
};

namespace details {

struct FrameCopyOwner {
    std::uint32_t input{};
    const NativeRowSlots *physical_rows{};
    std::array<row_id_t, 256> slots{};
};

struct FrameCopyRoute {
    std::size_t owner{std::numeric_limits<std::size_t>::max()};
    std::uint32_t input{};
    std::uint32_t column{};
    const ScalarType *cell_type{};
    const NativeRowSlots *physical_rows{};
    const void *native{};
};

struct FrameCopyColumnState {
    std::uint32_t column{};
    mutable bool completed_write{};
    const NativeFrameFieldLayout *layout{};
    std::span<const FrameCopyRoute> sources;
    void *source_readers{};
};

template <cell_type Cell> class FrameCopyReader {
  public:
    using accessor = typename NativeColumnData<Cell>::const_accessor;

    struct Source {
        accessor column;
        const row_id_t *slots{};
    };

    explicit FrameCopyReader(std::span<const Source> sources) noexcept : sources_{sources} {}

    bool is_valid(std::size_t position) const noexcept {
        const auto selected = source_at(position);
        return selected.source != no_source && sources_[selected.source].column.is_valid(selected.slot);
    }
    cell_value_t<Cell> value_at(std::size_t position) const noexcept {
        const auto selected = source_at(position);
        return sources_[selected.source].column.value(selected.slot);
    }
    void construct_at(cell_stored_t<Cell> *destination, std::size_t position, allocator &memory) const {
        const auto selected = source_at(position);
        sources_[selected.source].column.construct_at(destination, selected.slot, memory);
    }
    void assign_at(cell_stored_t<Cell> &destination, std::size_t position, allocator &memory) const {
        const auto selected = source_at(position);
        sources_[selected.source].column.assign_at(destination, selected.slot, memory);
    }

  private:
    static constexpr auto no_source = std::numeric_limits<std::size_t>::max();

    struct SelectedSource {
        std::size_t source{no_source};
        row_id_t slot{no_row};
    };

    SelectedSource source_at(std::size_t position) const noexcept {
        for (auto source = std::size_t{}; source != sources_.size(); ++source) {
            const auto *slots = sources_[source].slots;
            if (slots == nullptr)
                continue;
            const auto slot = slots[position];
            if (slot == no_row)
                continue;
            return {source, slot};
        }
        return {};
    }

    std::span<const Source> sources_;
};

}

class FrameCopy;

// Borrows one frame column or column group. The containing frame owns its lifetime.
class FrameFieldView {
  public:
    FrameFieldView() = default;
    FrameFieldView(hg::details::FieldProbe &probe) noexcept { probe.record(this); }
    FrameFieldView(const TimeSeriesRuntimeType &runtime, const void *value, TimeSeriesState state = {}) noexcept
        : runtime_{&runtime}, value_{value}, state_{state} {}
    const TimeSeriesType &type() const { return runtime_->type(); }
    const TimeSeriesRuntimeType &runtime_type() const { return *runtime_; }
    const void *data() const noexcept { return value_; }
    const TimeSeriesState &last_updated() const noexcept { return state_; }
    std::size_t size() const {
        if (type_cast<TimeSeriesBundleType>(&type()) == nullptr &&
            type_cast<TimeSeriesDictionaryType>(&type()) == nullptr)
            throw std::invalid_argument{"frame leaf size requires column<T>().size()"};
        return runtime_->item_count(value_);
    }
    FrameFieldView field(std::size_t index) const;
    FrameFieldView field(util::symbol name) const;
    FrameFieldView field(std::string_view name) const { return field(util::symbol{name}); }
    FrameFieldView at(const ScalarData &key) const;
    template <typename K> FrameFieldView at(const K &key) const {
        using Type = hg::details::canonical_scalar_type_t<K>;
        const auto value = scalar_source_value<Type>(key);
        return at(hg::details::make_scalar_source<Type>(value));
    }
    template <typename K> FrameFieldView at(const Scalar<K> &key) const { return at(hg::details::scalar_data(key)); }
    std::vector<Scalar<>> keys() const;
    void each_key(void *context, void (*visit)(void *, const ScalarData &)) const;
    template <typename Function> void for_each_key(Function &&function) const {
        auto callback = std::ref(function);
        each_key(&callback, [](void *context, const ScalarData &key) {
            std::invoke(*static_cast<decltype(callback) *>(context), key);
        });
    }
    template <cell_type T> ColumnView<T> column() const {
        if (type_cast<TimeSeriesBundleType>(&type()) != nullptr ||
            type_cast<TimeSeriesDictionaryType>(&type()) != nullptr)
            throw std::invalid_argument{"frame field is a column group"};
        const auto &column = static_cast<const ColumnSeriesType &>(type());
        if (&column.cell_type() != &cpp_scalar_type<T>())
            throw std::invalid_argument{"frame field is not a column of the requested type"};
        const auto view = static_cast<const ColumnSeriesRuntimeType<T> &>(*runtime_).input_view(value_);
        return scalar_storage_traits<Column<T>>::read(view.scalar_storage());
    }

  private:
    const TimeSeriesRuntimeType *runtime_{};
    const void *value_{};
    TimeSeriesState state_;
};

// Extension-facing borrowed descriptor. Copies retain no owner; the source owner controls its lifetime. Descriptors
// obtained from node inputs are valid only for that invocation.
struct FrameReadStorage {
    using changed_column_visitor = void (*)(void *, std::size_t);
    using column_binding_function = FrameColumnReadBinding (*)(const void *, std::size_t);

    const hg::Schema *schema{};
    RowSet rows{};
    const RowIdentity *row_identity{};
    const void *cycle_start_domain{};
    bool valid{};
    bool modified{};
    std::size_t size{};
    const util::index<> *added{};
    const util::index<> *removed{};
    const util::index<> *changed{};
    std::span<const util::index<> *const> column_modified;
    const void *column_modified_context{};
    const util::index<> *(*modified_column)(const void *, std::size_t) noexcept{};
    EvaluationTime change_time{MIN_DT};
    EvaluationTime last_updated{MIN_DT};
    const void *columns_context{};
    column_binding_function column_binding{};
    FrameFieldView (*field_binding)(const void *, std::size_t){};
    const void *changed_columns_context{};
    bool (*column_changed)(const void *, std::size_t) noexcept{};
    void (*for_each_changed_column)(const void *, void *, changed_column_visitor){};
    const void *source_owner{};
    const RuntimeType *source_runtime{};

    std::size_t field_index(util::symbol name) const;
    template <template <template <typename, auto...> typename> typename Schema>
    auto field_ordinals() const;
    const util::index<> *modified_at(util::symbol name) const { return modified_at(field_index(name)); }
    FrameColumnReadBinding column(std::size_t index) const;
    FrameFieldView field(std::size_t index) const {
        if (field_binding == nullptr)
            throw std::invalid_argument{"frame representation does not expose column groups"};
        return field_binding(columns_context, index);
    }
    FrameFieldView field(util::symbol name) const { return field(field_index(name)); }
    ColumnView<> generic_column(std::size_t index) const {
        const auto binding = column(index);
        if (binding.cell_type == nullptr || binding.bind_column_view == nullptr)
            throw std::logic_error{"frame column has no readable cell type"};
        if (binding.cell_type == std::addressof(cpp_scalar_type<bool>())) {
            auto result = ColumnView<bool>{};
            binding.bind_column_view(binding.payload, std::addressof(result));
            return ColumnView<>{result};
        }
        if (binding.cell_type == std::addressof(cpp_scalar_type<i64>())) {
            auto result = ColumnView<i64>{};
            binding.bind_column_view(binding.payload, std::addressof(result));
            return ColumnView<>{result};
        }
        if (binding.cell_type == std::addressof(cpp_scalar_type<double>())) {
            auto result = ColumnView<double>{};
            binding.bind_column_view(binding.payload, std::addressof(result));
            return ColumnView<>{result};
        }
        if (binding.cell_type == std::addressof(cpp_scalar_type<string>())) {
            auto result = ColumnView<string>{};
            binding.bind_column_view(binding.payload, std::addressof(result));
            return ColumnView<>{result};
        }
        if (binding.cell_type == std::addressof(cpp_scalar_type<symbol>())) {
            auto result = ColumnView<symbol>{};
            binding.bind_column_view(binding.payload, std::addressof(result));
            return ColumnView<>{result};
        }
        throw std::invalid_argument{"frame column has an unsupported cell type"};
    }
    const util::index<> *modified_at(std::size_t index) const noexcept {
        if (modified_column != nullptr)
            return modified_column(column_modified_context, index);
        return index < column_modified.size() ? column_modified[index] : nullptr;
    }

    template <cell_type T> void bind_column_view(util::symbol name, ColumnView<T> &destination) const;
    template <cell_type T>
    void bind_column_series_view(util::symbol name,
                                 std::optional<ColumnSeriesView<T>> &destination) const;
    template <template <template <typename, auto...> typename> typename Schema>
    FrameStorage<Schema> typed_storage() const;
    template <template <template <typename, auto...> typename> typename Schema, std::size_t Count>
    FrameStorage<Schema> typed_storage(const std::array<std::size_t, Count> &ordinals) const;
    bool has_changed_column(std::size_t index) const noexcept {
        return changed_columns_context != nullptr && column_changed != nullptr &&
               column_changed(changed_columns_context, index);
    }
    void each_changed_column(void *context, changed_column_visitor visit) const {
        if (changed_columns_context != nullptr && for_each_changed_column != nullptr)
            for_each_changed_column(changed_columns_context, context, visit);
    }

};

namespace details {
void validate_frame_key_uniqueness(const FrameReadStorage &source);
}

// Common scalar runtime interface for native, Arrow, and snapshot frame representations.
class FrameScalarRuntimeType : public ScalarRuntimeType {
  public:
    virtual FrameReadStorage read_storage(const ScalarData &source) const = 0;
    virtual details::FrameSnapshotOwner *snapshot_owner(const ScalarData &) const noexcept { return nullptr; }
    const ScalarRuntimeType &runtime_type_for_copy(const ScalarData &source) const override;
    bool equals(const void *value, const ScalarData &other) const override;
    bool equals(ScalarDataMode mode, std::uintptr_t data, const ScalarData &other) const override;
    bool equals_same_type(const void *value, const ScalarData &other) const override;

  protected:
    using ScalarRuntimeType::ScalarRuntimeType;
};

class FrameSeriesRuntimeType;
const ScalarRuntimeType &frame_series_scalar_runtime_type(const FrameSeriesRuntimeType &runtime);
const ScalarRuntimeType &frame_snapshot_runtime_type(const FrameType &type);

class FrameSeriesRuntimeType : public TimeSeriesRuntimeType {
  public:
    virtual FrameReadStorage input_storage(const void *value) const noexcept = 0;
    // Gathers selected columns from a valid native TSF. Each output position indexes source_rows; no_row entries are
    // left unchanged. Value and validity buffers are caller-owned and large enough for source_rows.
    void gather(const void *value, std::span<const row_id_t> source_rows,
                std::span<const FrameColumnGather> columns, std::pmr::memory_resource &scratch) const;
    hg::details::ReferenceSampleFactory reference_sample_factory() const noexcept override;
    const ScalarRuntimeType &scalar_runtime_type() const {
        if (const auto *runtime = scalar_runtime_.load(std::memory_order_acquire))
            return *runtime;
        return frame_series_scalar_runtime_type(*this);
    }
    const ScalarRuntimeType *cached_scalar_runtime_type() const noexcept {
        return scalar_runtime_.load(std::memory_order_acquire);
    }
    void cache_scalar_runtime_type(const ScalarRuntimeType &runtime) const noexcept {
        auto *empty = static_cast<const ScalarRuntimeType *>(nullptr);
        if (!scalar_runtime_.compare_exchange_strong(empty, std::addressof(runtime), std::memory_order_release,
                                                    std::memory_order_relaxed) && empty != std::addressof(runtime))
            std::terminate();
    }

  protected:
    FrameSeriesRuntimeType(const TimeSeriesType &type, std::size_t size, std::size_t alignment,
                           bool uses_variable_memory, bool requires_finalization,
                           bool supports_byte_copy_initialization) noexcept
        : TimeSeriesRuntimeType{type, size, alignment, uses_variable_memory, requires_finalization,
                                supports_byte_copy_initialization} {}

  private:
    mutable std::atomic<const ScalarRuntimeType *> scalar_runtime_{};
};

namespace details {

template <template <template <typename, auto...> typename> typename Schema>
using frame_schema_reflection = hg::details::hierarchical_scalar_schema_reflection<Schema>;

template <typename T, bool Generic = hg::details::scalar_variable<T>> struct FrameViewColumnType {
    using type = ColumnView<T>;
};
template <typename T> struct FrameViewColumnType<T, true> {
    using type = ColumnView<>;
};
template <typename K, typename V> struct FrameViewColumnType<Dict<K, V>, false> {
    using type = FrameFieldView;
};
template <template <template <typename, auto...> typename> typename Schema>
struct FrameViewColumnType<Bundle<Schema>, false> {
    using type = FrameFieldView;
};
template <typename T, auto... Parameters>
using FrameViewColumn = typename FrameViewColumnType<T>::type;

template <template <template <typename, auto...> typename> typename Schema,
          bool RuntimeSchema = hg::details::schema_variable_template<Schema>>
struct FrameViewColumnsType {
    using type = Schema<FrameViewColumn>;
};
template <template <template <typename, auto...> typename> typename Schema>
struct FrameViewColumnsType<Schema, true> {
    using type = Schema<ColumnView>;
};

template <std::size_t Index, template <template <typename, auto...> typename> typename Schema>
using frame_schema_cell_t = typename frame_schema_reflection<Schema>::template field<Index>::scalar_type;

template <typename T, typename Stack = hg::details::hierarchical_scalar_schema_stack<>>
struct FrameFieldSupported : std::bool_constant<cell_type<T> || hg::details::scalar_variable<T>> {};

template <typename K, typename V, typename Stack>
struct FrameFieldSupported<Dict<K, V>, Stack> : FrameFieldSupported<V, Stack> {};

template <template <template <typename, auto...> typename> typename Schema, typename Stack, std::size_t... I>
consteval bool frame_bundle_fields_supported(std::index_sequence<I...>) {
    return (FrameFieldSupported<frame_schema_cell_t<I, Schema>, Stack>::value && ...);
}

template <template <template <typename, auto...> typename> typename Schema, typename... Seen>
struct FrameFieldSupported<Bundle<Schema>, hg::details::hierarchical_scalar_schema_stack<Seen...>> {
    static constexpr auto value = [] {
        if constexpr ((std::same_as<Bundle<Schema>, Seen> || ...))
            return false;
        else if constexpr (hg::details::schema_variable_template<Schema>)
            return false;
        else
            return frame_bundle_fields_supported<Schema,
                hg::details::hierarchical_scalar_schema_stack<Seen..., Bundle<Schema>>>(
                    std::make_index_sequence<frame_schema_reflection<Schema>::field_count>{});
    }();
};

template <typename T> struct FrameFieldDeclaration {
    using series_type = TSC<T>;
    static constexpr auto supported = FrameFieldSupported<T>::value;
};

template <template <typename, auto...> typename Field> struct FrameBundleFields {
    template <typename T, auto... P> using apply = Field<typename FrameFieldDeclaration<T>::series_type, P...>;
};

template <template <template <typename, auto...> typename> typename Source,
          template <typename, auto...> typename Field>
struct FrameBundleSchema : Source<FrameBundleFields<Field>::template apply> {
    using Fields = Source<FrameBundleFields<Field>::template apply>;
    explicit FrameBundleSchema(Fields fields) : Fields{std::move(fields)} {}
};

template <typename K, typename V> struct FrameFieldDeclaration<Dict<K, V>> {
    using series_type = TSD<K, typename FrameFieldDeclaration<V>::series_type>;
    static constexpr auto supported = FrameFieldSupported<Dict<K, V>>::value;
};

template <template <template <typename, auto...> typename> typename Schema>
struct FrameFieldDeclaration<Bundle<Schema>> {
    template <template <typename, auto...> typename Field>
    using SeriesSchema = FrameBundleSchema<Schema, Field>;
    using series_type = TSB<SeriesSchema>;
    static constexpr auto supported = FrameFieldSupported<Bundle<Schema>>::value;
};

template <typename SourceField> struct FrameBundleField {
    using time_series_type = typename FrameFieldDeclaration<typename SourceField::scalar_type>::series_type;
    template <template <typename, auto...> typename Field>
    using rebind = typename SourceField::template rebind<FrameBundleFields<Field>::template apply>;
};

template <typename Base> struct FrameBundleBase { using type = Base; };
template <template <template <typename, auto...> typename> typename Base>
struct FrameBundleBase<hg::details::schema_template<Base>> {
    struct type {
        template <template <typename, auto...> typename Field> using apply = FrameBundleSchema<Base, Field>;
    };
};

template <template <template <typename, auto...> typename> typename Source>
struct FrameBundleReflection : frame_schema_reflection<Source> {
    using SourceReflection = frame_schema_reflection<Source>;
    using base_schema = typename FrameBundleBase<typename SourceReflection::base_schema>::type;
    template <std::size_t Index>
    using direct_field = FrameBundleField<typename SourceReflection::template direct_field<Index>>;
    template <std::size_t Index>
    using field = FrameBundleField<typename SourceReflection::template field<Index>>;
    template <util::compile_time_string Name>
    using field_type = FrameBundleField<typename SourceReflection::template field_type<Name>>;

    template <typename Factory> struct MappedFactory {
        Factory &factory;
        template <typename Field> auto make(std::size_t index) {
            return factory.template make<FrameBundleField<Field>>(index);
        }
    };
    template <template <typename, auto...> typename Field, typename Factory>
    static auto make(Factory &factory) {
        auto mapped = MappedFactory<Factory>{factory};
        auto fields = SourceReflection::template make<FrameBundleFields<Field>::template apply>(mapped);
        return FrameBundleSchema<Source, Field>{std::move(fields)};
    }
    template <template <typename, auto...> typename Field>
    static auto fields(FrameBundleSchema<Source, Field> &schema) {
        return SourceReflection::template fields<FrameBundleFields<Field>::template apply>(schema);
    }
    template <template <typename, auto...> typename Field>
    static auto fields(const FrameBundleSchema<Source, Field> &schema) {
        return SourceReflection::template fields<FrameBundleFields<Field>::template apply>(schema);
    }
};

template <template <template <typename, auto...> typename> typename Schema, std::size_t... Index>
consteval bool frame_schema_fields_generic(std::index_sequence<Index...>) {
    return (false || ... || scalar_declaration_traits<frame_schema_cell_t<Index, Schema>>::generic);
}

template <template <template <typename, auto...> typename> typename Schema, std::size_t... Index>
consteval bool frame_schema_fields_supported(std::index_sequence<Index...>) {
    return (true && ... && FrameFieldDeclaration<frame_schema_cell_t<Index, Schema>>::supported);
}

template <template <template <typename, auto...> typename> typename Schema, std::size_t... Index>
consteval bool frame_schema_fields_structural(std::index_sequence<Index...>) {
    return ((!cell_type<frame_schema_cell_t<Index, Schema>> &&
             !hg::details::scalar_variable<frame_schema_cell_t<Index, Schema>>) || ...);
}

template <template <template <typename, auto...> typename> typename Schema, typename Visitor, std::size_t... Index>
void for_each_frame_schema_field_variable(Visitor &&visitor, std::index_sequence<Index...>) {
    (hg::for_each_declaration_variable<frame_schema_cell_t<Index, Schema>>(visitor), ...);
}

template <template <template <typename, auto...> typename> typename Schema>
struct frame_schema_declaration_traits {
    using Reflection = frame_schema_reflection<Schema>;

    static constexpr auto is_schema_variable = hg::details::schema_variable_template<Schema>;
    static constexpr auto has_generic_fields = [] {
        if constexpr (is_schema_variable)
            return false;
        else
            return frame_schema_fields_generic<Schema>(std::make_index_sequence<Reflection::field_count>{});
    }();
    static constexpr auto fields_supported = [] {
        if constexpr (is_schema_variable)
            return true;
        else
            return frame_schema_fields_supported<Schema>(std::make_index_sequence<Reflection::field_count>{});
    }();
    static constexpr auto has_structural_fields = [] {
        if constexpr (is_schema_variable)
            return false;
        else
            return frame_schema_fields_structural<Schema>(std::make_index_sequence<Reflection::field_count>{});
    }();

    template <typename Visitor> static void for_each(Visitor &&visitor) {
        if constexpr (is_schema_variable) {
            using Declaration = hg::schema_type<Schema>;
            visitor.template operator()<Declaration>(hg::details::schema_variable_instance<Schema>());
        } else {
            for_each_frame_schema_field_variable<Schema>(visitor,
                                                         std::make_index_sequence<Reflection::field_count>{});
        }
    }
};

template <template <template <typename, auto...> typename> typename Schema>
consteval auto frame_schema_field_names() {
    using Reflection = frame_schema_reflection<Schema>;
    return []<std::size_t... Index>(std::index_sequence<Index...>) {
        return std::array<std::string_view, sizeof...(Index)>{Reflection::template field_name<Index>()...};
    }(std::make_index_sequence<Reflection::field_count>{});
}

template <typename T> struct frame_column_storage {
    using scalar_type = void;
};

template <std::size_t Index, util::compile_time_string... Names>
consteval auto frame_column_name(ColumnNames<Names...>) {
    constexpr auto names = std::array{Names...};
    return names[Index];
}

template <std::size_t Index, template <template <typename, auto...> typename> typename Schema>
const util::symbol &frame_declared_field_symbol() {
    static const auto &schema = static_cast<const hg::Schema &>(frame_schema_type<Schema>());
    static const auto name = schema.field(Index).name;
    return name;
}
template <typename T> struct frame_column_storage<ColumnStorage<T>> {
    using scalar_type = Column<T>;
    using cell_type = T;
};

bool frame_column_changed(const void *context, std::size_t index) noexcept;
void frame_for_each_changed_column(const void *context, void *target,
                                   FrameReadStorage::changed_column_visitor visit);

template <cell_type Cell>
void bind_frame_column_view(const void *payload, void *destination) {
    *static_cast<ColumnView<Cell> *>(destination) =
        scalar_storage_traits<Column<Cell>>::read(*static_cast<const ColumnStorage<Cell> *>(payload));
}

template <cell_type Cell>
void bind_frame_column_series_view(const void *payload, void *destination) {
    static_cast<std::optional<ColumnSeriesView<Cell>> *>(destination)->emplace(
        *static_cast<const ColumnStorage<Cell> *>(payload));
}

template <cell_type Cell> void copy_frame_column_storage(void *destination, const void *source) noexcept {
    *static_cast<ColumnStorage<Cell> *>(destination) = *static_cast<const ColumnStorage<Cell> *>(source);
}

template <cell_type Cell> FrameColumnReadBinding frame_column_read_binding(const void *payload) {
    const auto &column = *static_cast<const ColumnStorage<Cell> *>(payload);
    return {std::addressof(cpp_scalar_type<Cell>()), payload, &bind_frame_column_view<Cell>,
            &bind_frame_column_series_view<Cell>, &copy_frame_column_storage<Cell>, column.native,
            column.rows, column.snapshot, column.visible_rows, column.coverage, column.physical_rows};
}

struct FrameViewColumnSource {
    FrameColumnReadBinding binding;
    const util::index<> *modified_rows{};
    bool modified{};
    EvaluationTime last_updated{MIN_DT};
    EvaluationTime change_time{MIN_DT};
};

struct FrameViewBinding {
    RowSet rows;
    bool membership_changed;
};

struct FrameViewColumnInput : FrameViewColumnSource {
    using Storage = std::variant<ColumnStorage<bool>, ColumnStorage<i64>, ColumnStorage<double>,
                                 ColumnStorage<string>, ColumnStorage<symbol>>;
    Storage storage;
};

using FrameViewColumnReadFunction = void (*)(const TimeSeriesInputData &, FrameViewColumnInput &);

template <cell_type Cell>
void read_frame_view_column_input(const TimeSeriesInputData &data, FrameViewColumnInput &destination) {
    auto input = In<TSC<Cell>>{data};
    const auto descriptor = input.extension_descriptor();
    destination.storage = descriptor.storage;
    const auto &storage = std::get<ColumnStorage<Cell>>(destination.storage);
    destination.binding = frame_column_read_binding<Cell>(std::addressof(storage));
    const auto view = ColumnSeriesView<Cell>{storage};
    destination.modified_rows = std::addressof(view.modified());
    destination.modified = data.modified();
    destination.last_updated = data.last_updated();
    destination.change_time = view.change_time();
}

inline FrameViewColumnReadFunction frame_view_column_read_function(const ScalarType &type) {
    return visit_cell_type(type, []<typename Cell>(std::type_identity<Cell>) {
        return &read_frame_view_column_input<Cell>;
    });
}

template <cell_type Cell>
void *copy_frame_snapshot_column(const FrameColumnReadBinding &source, std::size_t size, allocator memory) {
    if (source.cell_type != std::addressof(cpp_scalar_type<Cell>()) || source.bind_column_view == nullptr)
        throw std::invalid_argument{"frame snapshot column type does not match its schema"};
    auto column = ColumnView<Cell>{};
    source.bind_column_view(source.payload, std::addressof(column));
    auto *snapshot = ColumnSnapshot<Cell>::create(memory, size);
    try {
        auto position = std::size_t{};
        column.batches([&](const auto &batch) {
            if (batch.size > size - position)
                throw std::invalid_argument{"frame snapshot column has more rows than its schema"};
            for (auto index = std::size_t{}; index != batch.size; ++index, ++position) {
                if (!batch.is_valid(index))
                    continue;
                snapshot->set_valid(static_cast<row_id_t>(position));
                if constexpr (std::same_as<Cell, bool>)
                    snapshot->set_value(position, batch.value_at(index));
                else if (batch.values != nullptr)
                    snapshot->copy_stored_value(position, batch.values[index]);
                else
                    snapshot->set_value(position, batch.value_at(index));
            }
        });
        if (position != size)
            throw std::invalid_argument{"frame snapshot column has fewer rows than its schema"};
    } catch (...) {
        snapshot->release();
        throw;
    }
    return snapshot;
}

template <cell_type Cell> void release_frame_snapshot_column(void *snapshot) {
    static_cast<ColumnSnapshot<Cell> *>(snapshot)->release();
}

template <cell_type Cell>
void release_frame_snapshot_storage(void *storage, allocator) {
    auto &column = *static_cast<ColumnStorage<Cell> *>(storage);
    if (column.snapshot != nullptr) {
        column.snapshot->release();
        column.snapshot = nullptr;
    }
}

template <cell_type Cell> void install_frame_snapshot_column(void *storage, void *snapshot) {
    *static_cast<ColumnStorage<Cell> *>(storage) =
        ColumnStorage<Cell>{static_cast<ColumnSnapshot<Cell> *>(snapshot)};
}

template <template <template <typename, auto...> typename> typename Schema, std::size_t Index>
FrameColumnReadBinding frame_column_binding(const void *context) {
    using Cell = frame_schema_cell_t<Index, Schema>;
    const auto fields = frame_schema_reflection<Schema>::fields(*static_cast<const Schema<ColumnStorage> *>(context));
    return frame_column_read_binding<Cell>(std::addressof(std::get<Index>(fields)));
}

template <template <template <typename, auto...> typename> typename Schema, std::size_t... Index>
FrameColumnReadBinding frame_column_binding(const void *context, std::size_t index,
                                            std::index_sequence<Index...>) {
    using binding_function = FrameColumnReadBinding (*)(const void *);
    static constexpr std::array<binding_function, sizeof...(Index)> bindings{
        &frame_column_binding<Schema, Index>...};
    return index < bindings.size() ? bindings[index](context) : FrameColumnReadBinding{};
}

template <template <template <typename, auto...> typename> typename Schema>
FrameColumnReadBinding frame_column_binding(const void *context, std::size_t index) {
    return frame_column_binding<Schema>(
        context, index, std::make_index_sequence<frame_schema_reflection<Schema>::field_count>{});
}

template <template <template <typename, auto...> typename> typename Schema, std::size_t Index>
void bind_typed_frame_column(FrameStorage<Schema> &storage, const FrameReadStorage &source,
                             std::size_t source_index) {
    using Cell = frame_schema_cell_t<Index, Schema>;
    const auto binding = source.column(source_index);
    if (binding.cell_type != std::addressof(cpp_scalar_type<Cell>()) || binding.payload == nullptr ||
        binding.copy_column_storage == nullptr)
        throw std::invalid_argument{"frame column type does not match the requested schema"};
    auto target_fields = frame_schema_reflection<Schema>::fields(storage.columns);
    binding.copy_column_storage(std::addressof(std::get<Index>(target_fields)), binding.payload);
    storage.modified[Index] = source.modified_at(source_index);
}

inline bool frame_column_changed(const void *context, std::size_t index) noexcept {
    return static_cast<const util::index<> *>(context)->contains(index);
}

inline void frame_for_each_changed_column(const void *context, void *target,
                                          FrameReadStorage::changed_column_visitor visit) {
    for (const auto index : *static_cast<const util::index<> *>(context))
        visit(target, index);
}

template <template <template <typename, auto...> typename> typename Schema, typename Storage, std::size_t... Index>
auto frame_columns_view(const Storage &storage, std::index_sequence<Index...>) {
    auto result = Schema<ColumnView>{};
    auto source = frame_schema_reflection<Schema>::fields(storage);
    auto destination = frame_schema_reflection<Schema>::fields(result);
    ((std::get<Index>(destination) = scalar_storage_traits<typename frame_column_storage<
          std::remove_cvref_t<decltype(std::get<Index>(source))>>::scalar_type>::read(std::get<Index>(source))),
     ...);
    return result;
}

template <template <template <typename, auto...> typename> typename Schema>
FrameReadStorage frame_read_storage(const FrameStorage<Schema> &storage, const void *owner,
    const RuntimeType *runtime, bool scalar_value = false) {
    static_assert(!hg::details::schema_variable_template<Schema>);
    auto result = FrameReadStorage{};
    result.schema = std::addressof(hg::details::cpp_hierarchical_scalar_schema<Schema>());
    result.rows = storage.rows;
    result.cycle_start_domain = storage.cycle_start_domain == nullptr ? storage.rows.identity
                                                                       : storage.cycle_start_domain;
    result.valid = scalar_value || storage.valid;
    result.size = storage.size;
    result.added = storage.added;
    result.removed = storage.removed;
    result.changed = storage.changed;
    result.column_modified = {storage.modified.data(), storage.modified.size()};
    result.change_time = storage.change_time;
    result.columns_context = std::addressof(storage.columns);
    result.column_binding = &frame_column_binding<Schema>;
    result.changed_columns_context = storage.changed_columns;
    if (storage.changed_columns != nullptr) {
        result.column_changed = &frame_column_changed;
        result.for_each_changed_column = &frame_for_each_changed_column;
    }
    result.source_owner = owner == nullptr ? std::addressof(storage) : owner;
    result.source_runtime = runtime;
    return result;
}

template <util::compile_time_string Name, template <template <typename, auto...> typename> typename Schema>
consteval std::size_t frame_column_index() {
    constexpr auto names = frame_schema_field_names<Schema>();
    for (auto index = std::size_t{}; index != names.size(); ++index) {
        if (names[index] == Name.view())
            return index;
    }
    return names.size();
}

} // namespace details

inline std::size_t FrameReadStorage::field_index(util::symbol name) const {
    if (schema == nullptr)
        throw std::logic_error{"frame read storage has no schema"};
    const auto fields = schema->fields();
    for (auto index = std::size_t{}; index != fields.size(); ++index)
        if (fields[index].name == name)
            return index;
    throw std::invalid_argument{"frame column is absent from the retained schema"};
}

template <template <template <typename, auto...> typename> typename Schema>
auto FrameReadStorage::field_ordinals() const {
    constexpr auto count = details::frame_schema_reflection<Schema>::field_count;
    auto result = std::array<std::size_t, count>{};
    if (schema == std::addressof(hg::details::cpp_hierarchical_scalar_schema<Schema>())) {
        for (auto index = std::size_t{}; index != count; ++index)
            result[index] = index;
        return result;
    }
    [&]<std::size_t... Index>(std::index_sequence<Index...>) {
        ((result[Index] = field_index(details::frame_declared_field_symbol<Index, Schema>())), ...);
    }(std::make_index_sequence<count>{});
    return result;
}

inline FrameColumnReadBinding FrameReadStorage::column(std::size_t index) const {
    if (schema == nullptr || index >= schema->field_count() || column_binding == nullptr)
        throw std::out_of_range{"frame column index"};
    return column_binding(columns_context, index);
}

inline void FrameSeriesRuntimeType::gather(const void *value, std::span<const row_id_t> source_rows,
                                           std::span<const FrameColumnGather> columns,
                                           std::pmr::memory_resource &scratch) const {
    if (columns.empty() || source_rows.empty())
        return;

    struct PreparedColumn {
        ErasedColumnSeriesView view;
        FrameColumnGather selection;
        std::size_t owner_index{};
    };

    const auto source = input_storage(value);
    auto prepared_columns = std::pmr::vector<PreparedColumn>{&scratch};
    auto owners = std::pmr::vector<const NativeRowSlots *>{&scratch};
    prepared_columns.reserve(columns.size());
    owners.reserve(columns.size());

    for (const auto &selection : columns) {
        if (selection.output_positions.empty())
            continue;

        const auto binding = source.column(selection.source_field);
        auto view = visit_cell_type(*binding.cell_type, [&](auto type) {
            using Cell = typename decltype(type)::type;
            auto typed_view = std::optional<ColumnSeriesView<Cell>>{};
            binding.bind_column_series_view(binding.payload, std::addressof(typed_view));
            return ErasedColumnSeriesView{typed_view->scalar_storage()};
        });

        const auto value_bytes = (source_rows.size() * view.value_bits_per_cell() + 7) / 8;
        const auto validity_bytes = (source_rows.size() + 7) / 8;
        assert(selection.values.size() >= value_bytes && selection.validity.size() >= validity_bytes);
        for (const auto output_position : selection.output_positions)
            assert(output_position < source_rows.size());

        const auto owner = std::ranges::find(owners, view.physical_rows());
        auto owner_index = std::size_t{};
        if (owner == owners.end()) {
            owners.push_back(view.physical_rows());
            owner_index = owners.size() - 1;
        } else {
            owner_index = static_cast<std::size_t>(owner - owners.begin());
        }
        prepared_columns.push_back({std::move(view), selection, owner_index});
    }

    const auto mapping_size = source_rows.size() * owners.size();
    auto slots = std::pmr::vector<row_id_t>{mapping_size, &scratch};
    for (auto owner_index = std::size_t{}; owner_index != owners.size(); ++owner_index) {
        auto mapping = std::span<row_id_t>{slots}.subspan(owner_index * source_rows.size(), source_rows.size());
        for (auto position = std::size_t{}; position != source_rows.size(); ++position) {
            const auto id = source_rows[position];
            mapping[position] = id == no_row ? no_row : owners[owner_index]->slot_of(id);
        }
    }

    for (const auto &column : prepared_columns) {
        const auto mapping = std::span<const row_id_t>{slots}.subspan(
            column.owner_index * source_rows.size(), source_rows.size());
        column.view.gather_slots(mapping, column.selection.output_positions, column.selection.values,
                                 column.selection.validity);
    }
}

template <template <template <typename, auto...> typename> typename Schema>
inline FrameStorage<Schema> FrameReadStorage::typed_storage() const {
    return typed_storage<Schema>(field_ordinals<Schema>());
}

template <template <template <typename, auto...> typename> typename Schema, std::size_t Count>
inline FrameStorage<Schema> FrameReadStorage::typed_storage(const std::array<std::size_t, Count> &ordinals) const {
    static_assert(Count == details::frame_schema_reflection<Schema>::field_count);
    auto result = FrameStorage<Schema>{};
    [&]<std::size_t... Index>(std::index_sequence<Index...>) {
        (details::bind_typed_frame_column<Schema, Index>(result, *this, ordinals[Index]), ...);
    }(std::make_index_sequence<Count>{});
    result.rows = rows;
    result.cycle_start_domain = cycle_start_domain == nullptr ? rows.identity : cycle_start_domain;
    result.added = added;
    result.removed = removed;
    result.changed = changed;
    result.change_time = change_time;
    result.valid = valid;
    result.size = size;
    return result;
}

template <cell_type T> void FrameReadStorage::bind_column_view(util::symbol name, ColumnView<T> &destination) const {
    const auto binding = column(field_index(name));
    if (binding.cell_type != std::addressof(cpp_scalar_type<T>()) || binding.bind_column_view == nullptr)
        throw std::invalid_argument{"frame column type does not match the requested cell type"};
    binding.bind_column_view(binding.payload, std::addressof(destination));
}

template <cell_type T>
void FrameReadStorage::bind_column_series_view(util::symbol name,
                                               std::optional<ColumnSeriesView<T>> &destination) const {
    const auto binding = column(field_index(name));
    if (binding.cell_type != std::addressof(cpp_scalar_type<T>()) || binding.bind_column_series_view == nullptr)
        throw std::invalid_argument{"frame column type does not match the requested cell type"};
    binding.bind_column_series_view(binding.payload, std::addressof(destination));
}

template <template <template <typename, auto...> typename> typename Schema> class FrameView {
  public:
    using columns_type = typename details::FrameViewColumnsType<Schema>::type;

    FrameView() = default;
    FrameView(columns_type columns, std::size_t size, ScalarData source = {})
        : columns_{std::move(columns)}, size_{size}, source_{source} {}
    explicit FrameView(const Frame<Schema> &frame);

    std::size_t size() const noexcept { return size_; }
    const columns_type &columns() const noexcept { return columns_; }
    const ScalarData &source_data() const noexcept { return source_; }
    const hg::Schema &schema() const;
    ColumnView<> column(std::size_t index) const;
    ColumnView<> column(util::symbol name) const;
    ColumnView<> column(std::string_view name) const { return column(util::symbol{name}); }
    FrameFieldView field(std::size_t index) const {
        if (source_.empty())
            throw std::logic_error{"frame field access requires a retained runtime descriptor"};
        const auto &runtime = static_cast<const FrameScalarRuntimeType &>(source_.runtime_type());
        return runtime.read_storage(source_).field(index);
    }
    FrameFieldView field(util::symbol name) const {
        if (source_.empty())
            throw std::logic_error{"frame field access requires a retained runtime descriptor"};
        const auto &runtime = static_cast<const FrameScalarRuntimeType &>(source_.runtime_type());
        return runtime.read_storage(source_).field(name);
    }
    FrameFieldView field(std::string_view name) const { return field(util::symbol{name}); }

  private:
    columns_type columns_;
    std::size_t size_{};
    ScalarData source_;
};

template <template <template <typename, auto...> typename> typename Schema> class Frame {
  public:
    using columns_type = Schema<Column>;

    Frame() {
        if constexpr (!hg::details::schema_variable_template<Schema>)
            static_cast<void>(frame_type(schema()));
    }
    explicit Frame(columns_type columns) : columns_{std::move(columns)}, size_{column_size(columns_)} {
        validate_column_sizes();
        bind_storage();
        validate_key_uniqueness();
    }
    Frame(columns_type columns, std::size_t size) : columns_{std::move(columns)}, size_{size} {
        validate_column_sizes();
        bind_storage();
        validate_key_uniqueness();
    }
    Frame(const Frame &other) : columns_{other.columns_}, size_{other.size_} { bind_storage(); }
    Frame(Frame &&other) noexcept : columns_{std::move(other.columns_)}, size_{std::exchange(other.size_, 0)} {
        bind_storage();
        other.storage_ = {};
    }
    Frame &operator=(const Frame &other) {
        if (this != &other) {
            columns_ = other.columns_;
            size_ = other.size_;
            bind_storage();
        }
        return *this;
    }
    Frame &operator=(Frame &&other) noexcept {
        if (this != &other) {
            columns_ = std::move(other.columns_);
            size_ = std::exchange(other.size_, 0);
            bind_storage();
            other.storage_ = {};
        }
        return *this;
    }

    std::size_t size() const noexcept { return size_; }
    const columns_type &columns() const noexcept { return columns_; }
    const FrameStorage<Schema> &scalar_storage() const noexcept { return storage_; }
    const hg::Schema &schema() const { return hg::details::cpp_hierarchical_scalar_schema<Schema>(); }
    ColumnView<> column(std::size_t index) const;
    ColumnView<> column(util::symbol name) const;
    ColumnView<> column(std::string_view name) const { return column(util::symbol{name}); }

  private:
    static std::size_t column_size(const columns_type &columns) {
        if constexpr (details::frame_schema_reflection<Schema>::field_count == 0)
            return 0;
        else {
            const auto members = details::frame_schema_reflection<Schema>::fields(columns);
            return std::get<0>(members).size();
        }
    }
    void validate_column_sizes() const {
        if constexpr (details::frame_schema_reflection<Schema>::field_count != 0) {
            const auto members = details::frame_schema_reflection<Schema>::fields(columns_);
            std::apply(
                [&](const auto &first, const auto &...rest) {
                    if (first.size() != size_ || ((rest.size() != size_) || ...))
                        throw std::invalid_argument{"frame columns have different lengths"};
                },
                members);
        }
    }
    void validate_key_uniqueness() const;
    void bind_storage() {
        auto destination = details::frame_schema_reflection<Schema>::fields(storage_.columns);
        auto source = details::frame_schema_reflection<Schema>::fields(columns_);
        [&]<std::size_t... Index>(std::index_sequence<Index...>) {
            ((std::get<Index>(destination) = std::get<Index>(source).storage()), ...);
        }(std::make_index_sequence<details::frame_schema_reflection<Schema>::field_count>{});
        storage_.size = size_;
    }

    columns_type columns_;
    std::size_t size_{};
    FrameStorage<Schema> storage_;
};

template <template <template <typename, auto...> typename> typename Schema>
FrameView<Schema>::FrameView(const Frame<Schema> &frame) : size_{frame.size()} {
    auto source = details::frame_schema_reflection<Schema>::fields(frame.columns());
    auto destination = details::frame_schema_reflection<Schema>::fields(columns_);
    [&]<std::size_t... Index>(std::index_sequence<Index...>) {
        ((std::get<Index>(destination) = std::get<Index>(source).view()), ...);
    }(std::make_index_sequence<details::frame_schema_reflection<Schema>::field_count>{});
}

namespace details {

template <template <template <typename, auto...> typename> typename Schema, std::size_t Index>
void bind_frame_view_column(const void *payload, void *destination) {
    using Cell = frame_schema_cell_t<Index, Schema>;
    const auto columns = frame_schema_reflection<Schema>::fields(
        *static_cast<const Schema<FrameViewColumn> *>(payload));
    if constexpr (hg::details::scalar_variable<Cell>) {
        *static_cast<ColumnView<Cell> *>(destination) = std::get<Index>(columns).template view<Cell>();
    } else {
        *static_cast<ColumnView<Cell> *>(destination) = std::get<Index>(columns);
    }
}

template <cell_type Cell> void bind_generic_frame_view_column(const void *payload, void *destination) {
    *static_cast<ColumnView<Cell> *>(destination) = static_cast<const ColumnView<> *>(payload)->template view<Cell>();
}

template <template <template <typename, auto...> typename> typename Schema, std::size_t... Index>
FrameColumnReadBinding frame_view_column_binding(const void *context, std::size_t index,
                                                 std::index_sequence<Index...>) {
    using binding_function = FrameColumnReadBinding (*)(const void *);
    static constexpr std::array<binding_function, sizeof...(Index)> bindings{
        +[](const void *payload) -> FrameColumnReadBinding {
            using Cell = frame_schema_cell_t<Index, Schema>;
            if constexpr (hg::details::scalar_variable<Cell>) {
                const auto columns = frame_schema_reflection<Schema>::fields(
                    *static_cast<const Schema<FrameViewColumn> *>(payload));
                const auto &column = std::get<Index>(columns);
                const auto &cell_type = column.cell_type();
                if (std::addressof(cell_type) == std::addressof(cpp_scalar_type<bool>()))
                    return {std::addressof(cell_type), std::addressof(column),
                            &bind_generic_frame_view_column<bool>, nullptr};
                if (std::addressof(cell_type) == std::addressof(cpp_scalar_type<i64>()))
                    return {std::addressof(cell_type), std::addressof(column),
                            &bind_generic_frame_view_column<i64>, nullptr};
                if (std::addressof(cell_type) == std::addressof(cpp_scalar_type<double>()))
                    return {std::addressof(cell_type), std::addressof(column),
                            &bind_generic_frame_view_column<double>, nullptr};
                if (std::addressof(cell_type) == std::addressof(cpp_scalar_type<string>()))
                    return {std::addressof(cell_type), std::addressof(column),
                            &bind_generic_frame_view_column<string>, nullptr};
                if (std::addressof(cell_type) == std::addressof(cpp_scalar_type<symbol>()))
                    return {std::addressof(cell_type), std::addressof(column),
                            &bind_generic_frame_view_column<symbol>, nullptr};
                throw std::invalid_argument{"frame column has an unsupported cell type"};
            } else {
                return {std::addressof(cpp_scalar_type<Cell>()), payload,
                        &bind_frame_view_column<Schema, Index>, nullptr};
            }
        }...};
    return index < bindings.size() ? bindings[index](context) : FrameColumnReadBinding{};
}

template <template <template <typename, auto...> typename> typename Schema>
FrameReadStorage frame_read_storage(const FrameView<Schema> &view, const RuntimeType *runtime) {
    constexpr auto count = frame_schema_reflection<Schema>::field_count;
    auto result = FrameReadStorage{};
    result.schema = std::addressof(hg::details::cpp_hierarchical_scalar_schema<Schema>());
    result.valid = true;
    result.size = view.size();
    result.columns_context = std::addressof(view.columns());
    result.column_binding = [](const void *context, std::size_t index) {
        return frame_view_column_binding<Schema>(context, index, std::make_index_sequence<count>{});
    };
    result.source_owner = std::addressof(view);
    result.source_runtime = runtime;
    return result;
}

} // namespace details

template <template <template <typename, auto...> typename> typename Schema>
void Frame<Schema>::validate_key_uniqueness() const {
    if constexpr (!hg::details::schema_variable_template<Schema>) {
        auto view = FrameView<Schema>{*this};
        details::validate_frame_key_uniqueness(details::frame_read_storage(view, nullptr));
    }
}

template <template <template <typename, auto...> typename> typename Schema>
const hg::Schema &FrameView<Schema>::schema() const {
    if (source_.empty()) {
        if constexpr (hg::details::schema_variable_template<Schema>)
            throw std::logic_error{"runtime-schema frame view has no retained schema"};
        else
            return hg::details::cpp_hierarchical_scalar_schema<Schema>();
    }
    const auto &runtime = static_cast<const FrameScalarRuntimeType &>(source_.runtime_type());
    const auto storage = runtime.read_storage(source_);
    if (storage.schema == nullptr)
        throw std::logic_error{"frame scalar view has no schema"};
    return *storage.schema;
}

template <template <template <typename, auto...> typename> typename Schema>
ColumnView<> FrameView<Schema>::column(std::size_t index) const {
    if (source_.empty())
        return details::frame_read_storage(*this, nullptr).generic_column(index);
    const auto &runtime = static_cast<const FrameScalarRuntimeType &>(source_.runtime_type());
    return runtime.read_storage(source_).generic_column(index);
}

template <template <template <typename, auto...> typename> typename Schema>
ColumnView<> FrameView<Schema>::column(util::symbol name) const {
    if (source_.empty())
        return column(details::frame_read_storage(*this, nullptr).field_index(name));
    const auto &runtime = static_cast<const FrameScalarRuntimeType &>(source_.runtime_type());
    const auto storage = runtime.read_storage(source_);
    return storage.generic_column(storage.field_index(name));
}

template <template <template <typename, auto...> typename> typename Schema>
ColumnView<> Frame<Schema>::column(std::size_t index) const {
    auto storage = details::frame_read_storage(scalar_storage(), this, nullptr, true);
    return storage.generic_column(index);
}

template <template <template <typename, auto...> typename> typename Schema>
ColumnView<> Frame<Schema>::column(util::symbol name) const {
    auto storage = details::frame_read_storage(scalar_storage(), this, nullptr, true);
    return storage.generic_column(storage.field_index(name));
}

namespace details {

template <template <template <typename, auto...> typename> typename Schema>
FrameView<Schema> frame_view(const FrameReadStorage &storage, const ScalarData &source) {
    auto columns = typename FrameView<Schema>::columns_type{};
    if constexpr (!hg::details::schema_variable_template<Schema>) {
        constexpr auto count = frame_schema_reflection<Schema>::field_count;
        const auto ordinals = storage.template field_ordinals<Schema>();
        auto destination = frame_schema_reflection<Schema>::fields(columns);
        [&]<std::size_t... Index>(std::index_sequence<Index...>) {
            (([&] {
                 using Cell = frame_schema_cell_t<Index, Schema>;
                 if constexpr (!cell_type<Cell> && !hg::details::scalar_variable<Cell>) {
                     std::get<Index>(destination) = storage.field(ordinals[Index]);
                 } else if constexpr (hg::details::scalar_variable<Cell>) {
                     const auto binding = storage.column(ordinals[Index]);
                     if (storage.schema == nullptr || binding.cell_type == nullptr ||
                         binding.cell_type != storage.schema->field(ordinals[Index]).type)
                         throw std::invalid_argument{"frame column type does not match the requested schema"};
                     std::get<Index>(destination) = storage.generic_column(ordinals[Index]);
                 } else {
                     const auto binding = storage.column(ordinals[Index]);
                     if (binding.cell_type != std::addressof(cpp_scalar_type<Cell>()) ||
                         binding.bind_column_view == nullptr)
                         throw std::invalid_argument{"frame column type does not match the requested schema"};
                     binding.bind_column_view(binding.payload, std::addressof(std::get<Index>(destination)));
                 }
             }()),
             ...);
        }(std::make_index_sequence<count>{});
    }
    return FrameView<Schema>{std::move(columns), storage.size, source};
}

template <template <template <typename, auto...> typename> typename Schema>
class FrameViewScalarRuntimeType final : public FrameScalarRuntimeType {
  public:
    FrameViewScalarRuntimeType()
        : FrameScalarRuntimeType{frame_type(frame_schema_type<Schema>()), sizeof(FrameView<Schema>),
                                 alignof(FrameView<Schema>), false, false, false} {}

    FrameReadStorage read_storage(const ScalarData &source) const override {
        const auto &view = *static_cast<const FrameView<Schema> *>(source.data());
        if (!view.source_data().empty()) {
            const auto &source_runtime = static_cast<const FrameScalarRuntimeType &>(view.source_data().runtime_type());
            return source_runtime.read_storage(view.source_data());
        }
        return frame_read_storage(view, this);
    }
    void read_value(ScalarDataMode, std::uintptr_t, void *) const override { std::terminate(); }
    void construct_initial_value(void *) const noexcept override { std::terminate(); }
    void copy_construct(void *, const void *, allocator &) const override { std::terminate(); }
    std::size_t hash(const void *) const noexcept override { return 0; }
    void destroy(void *, allocator &) const noexcept override {}
    bool accepts_input(const ScalarRuntimeType &) const noexcept override { return false; }

  protected:
    void do_construct_from_input(void *, const ScalarData &, allocator &) const override { std::terminate(); }
    void do_assign_from_input(void *, const ScalarData &) const override { std::terminate(); }
};

template <template <template <typename, auto...> typename> typename Schema>
const FrameViewScalarRuntimeType<Schema> &frame_view_scalar_runtime_type() {
    static hg::util::static_storage<FrameViewScalarRuntimeType<Schema>> runtime;
    return runtime.get();
}

} // namespace details

class NativeFrameStorage {
  public:
    static constexpr bool supports_byte_copy_initialization = true;
    NativeFrameStorage() noexcept = default;
    NativeFrameStorage(const NativeFrameStorage &) = delete;

    void initialize(const details::NativeFrameLayout &layout) noexcept {
        layout_ = std::addressof(layout);
        auto *bytes = reinterpret_cast<std::byte *>(this);
        if (!layout.key_fields.empty())
            std::construct_at(std::addressof(key_state()));
        for (const auto &field : layout.fields) {
            field.construct(bytes + field.native_offset);
            std::construct_at(reinterpret_cast<TimeSeriesState *>(bytes + field.child_state_offset));
            if (field.structure != nullptr)
                reinterpret_cast<details::FrameFieldStorage *>(bytes + field.native_offset)->initialize(
                    *field.structure, bytes + field.column_storage_offset, rows_, row_identity_);
            else
                field.construct_storage(bytes + field.column_storage_offset);
        }
    }

    const details::NativeFrameLayout &layout() const noexcept { return *layout_; }
    std::size_t size() const noexcept { return rows_.size(); }
    bool valid() const noexcept { return valid_; }
    bool contains(row_id_t id) const noexcept { return rows_.contains(id); }
    row_id_t id_at(std::size_t position) const { return rows_.id_at(position); }
    const void *row_domain() const noexcept { return rows_.identity(); }
    const RowIdentity &row_identity() const noexcept { return row_identity_; }
    const util::index<> &added() const noexcept { return rows_.added(); }
    const util::index<> &removed() const noexcept { return rows_.removed(); }
    EvaluationTime change_time() const noexcept { return rows_.change_time(); }
    const NativeRows &rows() const noexcept { return rows_; }
    const util::index<> &changed_columns() const noexcept { return changed_columns_; }
    const util::index<> &changed() const noexcept { return changed_; }
    void set_field(std::size_t root, std::span<const item_id_t> path, row_id_t id, const ScalarData &value,
                   EvaluationTime time, allocator memory);
    void set_field_batch(std::size_t root, std::span<const item_id_t> path, std::span<const row_id_t> ids,
                         const ScalarType &cell_type, const void *batch, EvaluationTime time, allocator memory);
    std::pair<item_id_t, bool> insert_field_key(std::size_t root, std::span<const item_id_t> path, const ScalarData &key,
                               EvaluationTime time, allocator memory);
    bool erase_field_key(std::size_t root, std::span<const item_id_t> path, const ScalarData &key,
                          EvaluationTime time, allocator memory);
    std::size_t field_index(std::size_t root, std::span<const item_id_t> path, util::symbol name) const;
    bool needs_full_copy(const FrameReadStorage &input) const noexcept {
        return !valid_ || copy_source_domain_ != input.rows.identity;
    }

    HG_FRAME_EXPORT bool copy_from(const FrameReadStorage &input, EvaluationTime time, allocator memory,
                                   ScratchPad &scratch, bool full_copy);
    bool copy_structured(const FrameReadStorage &input, EvaluationTime time, allocator memory, bool full_copy);
    void replay_copy_tick(NativeTickReadContext &reader, EvaluationTime time, allocator memory);
    void replay_copy_tick(WireTickReadContext &reader, EvaluationTime time, allocator memory);

    std::optional<row_id_t> find_key(std::span<const KeyValue> key) const {
        if (key.size() != layout_->key_fields.size())
            throw std::invalid_argument{"frame key width does not match its schema"};
        if (key.empty())
            return std::nullopt;

        const auto hash = hash_key(key);
        const auto *found = key_state().live_rows.find_with(hash, [&](row_id_t id) {
            return key_matches_row(id, key);
        });
        if (found == nullptr)
            return std::nullopt;
        return *found;
    }

    void append_key(row_id_t id, std::pmr::vector<KeyValue> &key) const {
        if (contains(id)) {
            append_row_key(id, key);
            return;
        }
        const auto retained = removed_key(id);
        for (const auto &cell : retained)
            std::visit([&](const auto &value) {
                using Value = std::remove_cvref_t<decltype(value)>;
                if constexpr (std::same_as<Value, ScalarValue<string>>)
                    key.emplace_back(ScalarValue<string>{value.view()});
                else
                    key.emplace_back(value);
            }, cell);
    }

    std::span<const KeyValue> removed_key(row_id_t id) const noexcept {
        if (layout_->key_fields.empty())
            return {};
        const auto *key = key_state().removed_rows.find(id);
        if (key == nullptr)
            return {};
        return *key;
    }

    bool key_changed_this_cycle(std::span<const KeyValue> key) const {
        if (key.size() != layout_->key_fields.size())
            throw std::invalid_argument{"frame key width does not match its schema"};
        if (key.empty())
            return false;

        const auto hash = hash_key(key);
        if (const auto id = find_key(key); id && changed_.contains(*id))
            return true;
        return key_state().removed_key_rows.find_with(hash, [&](row_id_t id) {
            const auto *removed_key = key_state().removed_rows.find(id);
            return removed_key != nullptr && key_values_equal(*removed_key, key);
        }) != nullptr;
    }

    void *native_field(std::size_t index) noexcept {
        return reinterpret_cast<std::byte *>(this) + layout_->fields[index].native_offset;
    }
    const void *native_field(std::size_t index) const noexcept {
        return reinterpret_cast<const std::byte *>(this) + layout_->fields[index].native_offset;
    }
    void *column_storage(std::size_t index) noexcept {
        return reinterpret_cast<std::byte *>(this) + layout_->fields[index].column_storage_offset;
    }
    const void *column_storage(std::size_t index) const noexcept {
        return reinterpret_cast<const std::byte *>(this) + layout_->fields[index].column_storage_offset;
    }
    const util::index<> *modified(std::size_t index) const noexcept {
        return layout_->fields[index].modified(native_field(index));
    }

    row_id_t add(std::span<const void *const> values, EvaluationTime time, allocator memory) {
        if (values.size() != layout_->fields.size())
            throw std::invalid_argument{"frame row field count does not match its schema"};
        reserve_changed_columns(memory);
        begin_cycle(time, memory);
        const auto id = add_unpublished(values, time, memory);
        publish_all_columns(time, memory);
        mark_valid();
        return id;
    }

    bool add_batch(std::span<const ColumnBatch<>> batches, std::span<row_id_t> ids,
                   EvaluationTime time, allocator memory) {
        if (batches.size() != layout_->fields.size())
            throw std::invalid_argument{"frame batch column count does not match its schema"};
        const auto size = batches.empty() ? ids.size() : batches.front().size;
        if (ids.size() != size)
            throw std::invalid_argument{"frame batch length does not match its row IDs"};
        for (std::size_t index = 0; index != batches.size(); ++index) {
            const auto &batch = batches[index];
            const auto &field = layout_->fields[index];
            if (batch.size != size)
                throw std::invalid_argument{"frame batch columns have different lengths"};
            if (field.structure != nullptr) {
                if (batch.value_bits_per_cell != 0 || batch.has_values())
                    throw std::invalid_argument{"frame group addition batches must contain only null cells"};
                for (auto position = std::size_t{}; position != size; ++position)
                    if (batch.is_valid(position))
                        throw std::invalid_argument{"frame group addition batches must contain only null cells"};
                continue;
            }
            const auto expected_bits = column_value_bits(*field.cell_type);
            if (batch.value_bits_per_cell != expected_bits)
                throw std::invalid_argument{"frame batch cell width does not match its schema"};
            if (!batch.has_values())
                for (auto position = std::size_t{}; position != size; ++position)
                    if (batch.is_valid(position))
                        throw std::invalid_argument{"frame batch has valid cells but no values"};
        }
        if (size == 0)
            return false;
        return add_batch_impl(ids, time, memory, [&](std::size_t first, std::span<const row_id_t> destination_slots,
                                                     std::size_t count) {
            for (std::size_t index = 0; index != batches.size(); ++index)
                layout_->fields[index].add_batch(native_field(index), destination_slots,
                                                 batches[index].subspan(first, count), memory);
        });
    }

    bool add_copy_batch(const FrameCopy &copy, FrameCopyBlock block, std::span<row_id_t> ids,
                        EvaluationTime time, allocator memory);
    bool add_copy_batch(const details::FrameCopyPlan &copy, FrameCopyBlock block, std::span<row_id_t> ids,
                        EvaluationTime time, allocator memory);

    bool set(row_id_t id, std::span<const details::NativeFrameCellPatch> patches,
             EvaluationTime time, allocator memory) {
        if (patches.size() != layout_->fields.size())
            throw std::invalid_argument{"frame patch field count does not match its schema"};
        if (!rows_.contains(id))
            throw std::out_of_range{"frame row ID"};
        validate_key_patch(id, patches);
        reserve_changed_columns(memory);
        begin_cycle(time, memory);
        const auto has_change = std::ranges::any_of(patches, &details::NativeFrameCellPatch::changed);
        if (!has_change)
            return false;
        const auto was_changed = changed_.contains(id);
        if (!was_changed)
            changed_.set(id, memory.memory_resource());
        auto remove_empty_change = util::scope_exit{[&]() noexcept {
            if (!was_changed && !any_column_modified(id))
                changed_.reset(id);
        }};
        for (std::size_t index = 0; index != layout_->fields.size(); ++index) {
            if (!patches[index].changed)
                continue;
            const auto &field = layout_->fields[index];
            field.set(native_field(index), rows_, id, patches[index].value, memory);
            publish_column(index, time, memory);
        }
        mark_valid();
        remove_empty_change.release();
        return true;
    }

    void set_cell(std::size_t index, row_id_t id, const void *value, EvaluationTime time, allocator memory) {
        if (index >= layout_->fields.size())
            throw std::out_of_range{"frame column index"};
        if (!rows_.contains(id))
            throw std::out_of_range{"frame row ID"};
        if (std::ranges::find(layout_->key_fields, index) != layout_->key_fields.end() &&
            !layout_->fields[index].equal_row_key(native_field(index), rows_, id, value))
            throw std::invalid_argument{"frame key columns are immutable"};

        reserve_changed_columns(memory);
        begin_cycle(time, memory);
        const auto was_changed = changed_.contains(id);
        if (!was_changed)
            changed_.set(id, memory.memory_resource());
        auto rollback = util::scope_exit{[&]() noexcept {
            if (!was_changed)
                changed_.reset(id);
        }};
        layout_->fields[index].set(native_field(index), rows_, id, value, memory);
        publish_column(index, time, memory);
        mark_valid();
        rollback.release();
    }

    bool set_batch(std::span<const FrameColumnBatch> batches, std::span<const row_id_t> ids,
                   EvaluationTime time, allocator memory) {
        if (batches.empty())
            return false;

        auto selected_fields = util::index<>{};
        auto release_selected_fields = util::scope_exit{[&]() noexcept {
            selected_fields.release(memory.memory_resource());
        }};
        auto row_extent = row_id_t{};
        auto has_selected_positions = false;
        auto has_full_batch = false;
        for (const auto &column : batches) {
            if (column.field_index >= layout_->fields.size())
                throw std::out_of_range{"frame column index"};
            const auto position_count = column.positions ? column.positions->size() : ids.size();
            has_selected_positions = has_selected_positions || position_count != 0;
            has_full_batch = has_full_batch || !column.positions;
            std::visit(
                [&]<cell_type Cell>(const ColumnBatch<Cell> &batch) {
                    if (batch.size != ids.size())
                        throw std::invalid_argument{"frame batch length does not match its row IDs"};
                    if (layout_->fields[column.field_index].cell_type != std::addressof(cpp_scalar_type<Cell>()))
                        throw std::invalid_argument{"frame batch type does not match its schema"};
                    if (column.positions) {
                        for (const auto position : *column.positions) {
                            if (position >= ids.size())
                                throw std::out_of_range{"frame batch position"};
                            if (!batch.has_values() && batch.is_valid(position))
                                throw std::invalid_argument{"frame batch has valid cells but no values"};
                        }
                    } else if (!batch.has_values()) {
                        for (auto position = std::size_t{}; position != position_count; ++position)
                            if (batch.is_valid(position))
                                throw std::invalid_argument{"frame batch has valid cells but no values"};
                    }
                },
                column.values);
            if (position_count != 0)
                selected_fields.set(static_cast<util::index<>::size_type>(column.field_index),
                                     memory.memory_resource());
        }

        std::array<row_id_t, 256> local_slots;
        auto allocated_slots = std::pmr::vector<row_id_t>{std::addressof(memory.memory_resource())};
        auto slots = std::span<row_id_t>{};
        if (has_selected_positions) {
            if (ids.size() > local_slots.size()) {
                allocated_slots.resize(ids.size());
                slots = allocated_slots;
            } else {
                slots = std::span<row_id_t>{local_slots}.first(ids.size());
            }
        }
        for (auto position = std::size_t{}; position != ids.size(); ++position) {
            const auto id = ids[position];
            const auto slot = rows_.slot_of(id);
            if (has_selected_positions)
                slots[position] = slot;
            if (has_full_batch)
                row_extent = std::max(row_extent, static_cast<row_id_t>(id + 1));
        }
        if (!has_selected_positions)
            return false;

        for (const auto &column : batches) {
            if (std::ranges::find(layout_->key_fields, column.field_index) == layout_->key_fields.end())
                continue;
            std::visit(
                [&]<cell_type Cell>(const ColumnBatch<Cell> &batch) {
                    const auto validate_position = [&](std::size_t position) {
                        auto value = std::optional<cell_value_t<Cell>>{};
                        if (batch.is_valid(position))
                            value = batch.value_at(position);
                        if (!layout_->fields[column.field_index].equal_row_key(
                                native_field(column.field_index), rows_, ids[position], std::addressof(value)))
                            throw std::invalid_argument{"frame key columns are immutable"};
                    };
                    if (column.positions) {
                        for (const auto position : *column.positions)
                            validate_position(position);
                    } else {
                        for (auto position = std::size_t{}; position != ids.size(); ++position)
                            validate_position(position);
                    }
                },
                column.values);
        }

        if (!has_full_batch)
            for (const auto &column : batches)
                for (const auto position : *column.positions)
                    row_extent = std::max(row_extent, static_cast<row_id_t>(ids[position] + 1));

        reserve_changed_columns(memory);
        changed_.grow(row_extent, memory.memory_resource());

        begin_cycle(time, memory);
        {
            auto maximum_completed = std::size_t{};
            // Completed dense writes form one prefix shared by all columns, including on failure.
            auto record_completed_rows = util::scope_exit{[&]() noexcept {
                for (const auto id : ids.first(maximum_completed))
                    changed_.set(id, memory.memory_resource());
            }};
            for (const auto &column : batches) {
                auto completed = std::size_t{};
                {
                    auto record_completed = util::scope_exit{[&]() noexcept {
                        if (column.positions) {
                            for (const auto position : column.positions->first(completed))
                                changed_.set(ids[position], memory.memory_resource());
                        } else {
                            maximum_completed = std::max(maximum_completed, completed);
                        }
                        if (completed != 0)
                            changed_columns_.set(static_cast<util::index<>::size_type>(column.field_index),
                                                 memory.memory_resource());
                    }};
                    std::visit(
                        [&]<cell_type Cell>(const ColumnBatch<Cell> &batch) {
                            layout_->fields[column.field_index].set_batch_slots(
                                native_field(column.field_index), rows_.added(), ids, slots, std::addressof(batch),
                                column.positions, completed, memory);
                        },
                        column.values);
                }
            }
        }

        for (const auto index : selected_fields)
            publish_column(index, time, memory);

        mark_valid();
        return true;
    }

    bool set_copy_batch(const FrameCopy &copy, FrameCopyBlock block, std::span<const row_id_t> ids,
                        EvaluationTime time, allocator memory);
    bool set_copy_batch(const details::FrameCopyPlan &copy, FrameCopyBlock block, std::span<const row_id_t> ids,
                        EvaluationTime time, allocator memory);

    bool erase(row_id_t id, EvaluationTime time, allocator memory) {
        return erase_transition(id, time, memory, false);
    }

    bool erase_batch(std::span<const row_id_t> ids, EvaluationTime time, allocator memory) {
        if (ids.empty())
            return false;
        auto has_rows = false;
        for (const auto id : ids)
            has_rows = rows_.contains(id) || has_rows;
        if (!has_rows)
            return false;

        reserve_changed_columns(memory);
        begin_cycle(time, memory);
        auto erased = false;
        for (const auto id : ids)
            erased = erase_row(id, time, memory) || erased;
        if (!erased)
            return false;
        publish_all_columns(time, memory);
        mark_valid();
        return true;
    }

    bool erase_queue(row_id_t id, EvaluationTime time, allocator memory) {
        return erase_transition(id, time, memory, true);
    }

    void compact(allocator memory) {
        rows_.slots().compact(
            memory,
            [&](row_id_t slot) {
                auto end = std::numeric_limits<std::uint64_t>::max();
                for (std::size_t index = 0; index != layout_->fields.size(); ++index)
                    end = std::min(end, layout_->fields[index].block_end(native_field(index), slot));
                return end;
            },
            [&](row_id_t source, row_id_t destination, std::uint32_t count, auto &&commit_mapping) {
                for (std::size_t index = 0; index != layout_->fields.size(); ++index)
                    layout_->fields[index].prepare_relocation(native_field(index), source, destination, count,
                                                              memory);
                for (std::size_t index = 0; index != layout_->fields.size(); ++index)
                    layout_->fields[index].relocate(native_field(index), source, destination, count);
                std::invoke(commit_mapping);
            });
    }

    void clear(EvaluationTime time, allocator memory) {
        copied_rows_.release(memory.memory_resource());
        copy_source_domain_ = nullptr;
        reserve_changed_columns(memory);
        begin_cycle(time, memory);
        const auto was_valid = valid_;
        auto removed_rows = false;
        auto slot_iterator = rows_.live_slots().begin();
        while (slot_iterator != rows_.live_slots().end()) {
            const auto slot = *slot_iterator;
            ++slot_iterator;
            const auto id = rows_.id_at_slot(slot);
            if (!erase_row(id, time, memory))
                std::terminate();
            removed_rows = true;
        }
        if (!was_valid || removed_rows)
            publish_all_columns(time, memory);
        mark_valid();
    }

    void invalidate(EvaluationTime time, allocator memory) {
        clear(time, memory);
        valid_ = false;
    }

    void release(allocator memory) noexcept {
        if (layout_ == nullptr)
            return;
        auto *bytes = reinterpret_cast<std::byte *>(this);
        for (const auto &field : layout_->fields)
            field.release(bytes + field.native_offset, memory);
        rows_.release(memory);
        if (!layout_->key_fields.empty()) {
            key_state().release(memory);
            std::destroy_at(std::addressof(key_state()));
        }
        changed_.release(memory.memory_resource());
        changed_columns_.release(memory.memory_resource());
        copied_rows_.release(memory.memory_resource());
        copy_source_domain_ = nullptr;
        for (const auto &field : layout_->fields) {
            field.destroy_storage(bytes + field.column_storage_offset);
            std::destroy_at(reinterpret_cast<TimeSeriesState *>(bytes + field.child_state_offset));
            field.destroy(bytes + field.native_offset);
        }
        layout_ = nullptr;
        valid_ = false;
    }

    template <typename Function> void for_each_changed(Function &&function) const {
        for (auto id : changed_)
            std::invoke(function, id);
    }

    template <typename Function> void for_each_removed(Function &&function) const {
        for (auto id : rows_.removed())
            std::invoke(function, id);
    }

  private:
    template <typename WriteBatch>
    bool add_batch_impl(std::span<row_id_t> ids, EvaluationTime time, allocator memory, WriteBatch &&write_batch) {
        if (ids.empty())
            return false;

        reserve_changed_columns(memory);
        begin_cycle(time, memory);
        auto added_rows = std::size_t{};
        auto indexed_rows = std::size_t{};
        auto rollback = util::scope_exit{[&]() noexcept {
            while (indexed_rows != 0) {
                const auto id = ids[--indexed_rows];
                const auto key_hash = hash_row(id);
                if (!key_state().live_rows.erase_with(
                        key_hash, [id](row_id_t candidate) { return candidate == id; },
                        memory.memory_resource(), [](row_id_t *) noexcept {}, [](row_id_t *) noexcept {}))
                    std::terminate();
            }
            for (auto position = std::size_t{}; position != added_rows; ++position) {
                const auto id = ids[position];
                const auto slot = rows_.slot_of(id);
                for (std::size_t index = 0; index != layout_->fields.size(); ++index)
                    layout_->fields[index].erase(native_field(index), slot, id, memory);
                changed_.reset(id);
            }
            rows_.rollback_add_batch(ids.first(added_rows));
        }};

        constexpr auto slot_capacity = std::size_t{256};
        auto slots = std::array<row_id_t, slot_capacity>{};
        for (auto first = std::size_t{}; first != ids.size();) {
            const auto count = std::min(slot_capacity, ids.size() - first);
            const auto batch_ids = ids.subspan(first, count);
            auto batch_slots = std::span<row_id_t>{slots}.first(count);
            rows_.add_batch(batch_ids, batch_slots, time, memory);
            added_rows += count;

            auto extent = row_id_t{};
            for (const auto id : batch_ids)
                extent = std::max(extent, static_cast<row_id_t>(id + 1));
            changed_.grow(extent, memory.memory_resource());
            auto position = std::size_t{};
            while (position != count) {
                const auto first_id = batch_ids[position];
                auto run_count = std::size_t{1};
                while (position + run_count != count && batch_ids[position + run_count - 1] != no_row - 1 &&
                       batch_ids[position + run_count] == batch_ids[position + run_count - 1] + 1)
                    ++run_count;
                changed_.set_range(first_id, static_cast<util::index<>::size_type>(run_count),
                                   memory.memory_resource());
                position += run_count;
            }

            std::invoke(write_batch, first, std::span<const row_id_t>{batch_slots}, count);
            first += count;
        }

        if (!layout_->key_fields.empty()) {
            for (const auto id : ids) {
                const auto key_hash = hash_row(id);
                const auto [stored_id, inserted] = key_state().live_rows.try_emplace_with(
                    key_hash, [&](row_id_t candidate) { return key_matches_row_pair(candidate, id); },
                    memory.memory_resource(), [id](row_id_t *destination) { std::construct_at(destination, id); },
                    [](row_id_t *value) noexcept { std::destroy_at(value); },
                    [id](row_id_t *destination) { std::construct_at(destination, id); });
                if (!inserted)
                    throw std::invalid_argument{"frame key is not unique"};
                ++indexed_rows;
                static_cast<void>(stored_id);
            }
        }

        publish_all_columns(time, memory);
        mark_valid();
        rollback.release();
        return true;
    }

    template <typename Encoding, typename Context>
    void replay_copy_tick_impl(Context &reader, EvaluationTime time, allocator memory);

    static std::size_t column_value_bits(const Type &type) {
        return visit_cell_type(type, []<typename Cell>(std::type_identity<Cell>) {
            return packed_column_value<Cell> ? std::size_t{1} : sizeof(cell_stored_t<Cell>) * 8;
        });
    }

    row_id_t add_unpublished(std::span<const void *const> values, EvaluationTime time, allocator memory) {
        const auto key_hash = layout_->key_fields.empty() ? std::size_t{} : hash_row_values(values);
        const auto id = rows_.add(time, memory);
        const auto slot = rows_.slot_of(id);
        auto indexed = false;
        auto added_fields = std::size_t{};
        auto rollback = util::scope_exit{[&]() noexcept {
            if (indexed)
                key_state().live_rows.erase_with(key_hash, [id](row_id_t candidate) { return candidate == id; },
                                                 memory.memory_resource(), [](row_id_t *) noexcept {},
                                                 [](row_id_t *) noexcept {});
            for (std::size_t index = 0; index != added_fields; ++index)
                layout_->fields[index].erase(native_field(index), slot, id, memory);
            changed_.reset(id);
            rows_.rollback_add(id);
        }};
        changed_.set(id, memory.memory_resource());
        if (!layout_->key_fields.empty()) {
            const auto [stored_id, inserted] = key_state().live_rows.try_emplace_with(
                key_hash, [&](row_id_t candidate) { return key_matches_row_values(candidate, values); },
                memory.memory_resource(), [id](row_id_t *destination) { std::construct_at(destination, id); },
                [](row_id_t *value) noexcept { std::destroy_at(value); },
                [id](row_id_t *destination) { std::construct_at(destination, id); });
            if (!inserted)
                throw std::invalid_argument{"frame key is not unique"};
            indexed = true;
            static_cast<void>(stored_id);
        }
        for (std::size_t index = 0; index != layout_->fields.size(); ++index) {
            layout_->fields[index].add(native_field(index), rows_, id, values[index], memory);
            ++added_fields;
        }
        rollback.release();
        return id;
    }

    bool erase_transition(row_id_t id, EvaluationTime time, allocator memory, bool retain_added_key) {
        reserve_changed_columns(memory);
        begin_cycle(time, memory);
        if (!erase_row(id, time, memory, retain_added_key))
            return false;
        publish_all_columns(time, memory);
        mark_valid();
        return true;
    }

    void map_source_row(row_id_t source_id, row_id_t destination_id, allocator memory) {
        const auto inserted = copied_rows_.try_emplace(source_id, memory.memory_resource(), destination_id).second;
        assert(inserted);
        static_cast<void>(inserted);
    }

    bool erase_row(row_id_t id, EvaluationTime time, allocator memory, bool retain_added_key = false) {
        if (!rows_.contains(id))
            return false;
        const auto slot = rows_.slot_of(id);
        const auto key_hash = layout_->key_fields.empty() ? std::size_t{} : hash_row(id);
        auto retained_key = false;
        if (!layout_->key_fields.empty() && (retain_added_key || !rows_.added().contains(id))) {
            auto [key, inserted] = key_state().removed_rows.try_emplace(
                id, memory.memory_resource(),
                std::pmr::polymorphic_allocator<KeyValue>{std::addressof(memory.memory_resource())});
            if (!inserted)
                throw std::logic_error{"removed frame key is already retained"};
            auto remove_partial_key = util::scope_exit{
                [&]() noexcept { key_state().removed_rows.erase(id, memory.memory_resource()); }};
            key->reserve(layout_->key_fields.size());
            append_row_key(id, *key);
            retained_key = true;
            remove_partial_key.release();
        }
        auto indexed_key = false;
        auto remove_retained_key = util::scope_exit{[&]() noexcept {
            if (indexed_key)
                remove_removed_key_index(id, key_hash, memory);
            if (retained_key)
                key_state().removed_rows.erase(id, memory.memory_resource());
        }};
        if (retained_key) {
            indexed_key = index_removed_key(id, key_hash, memory);
        }
        if (!rows_.erase(id, time, memory))
            return false;
        if (!layout_->key_fields.empty()) {
            const auto erased = key_state().live_rows.erase_with(
                key_hash, [id](row_id_t candidate) { return candidate == id; }, memory.memory_resource(),
                [](row_id_t *) noexcept {}, [](row_id_t *) noexcept {});
            if (!erased)
                std::terminate();
        }
        for (std::size_t index = 0; index != layout_->fields.size(); ++index)
            layout_->fields[index].erase(native_field(index), slot, id, memory);
        changed_.reset(id);
        remove_retained_key.release();
        return true;
    }
    details::NativeFrameKeyState &key_state() noexcept {
        return *reinterpret_cast<details::NativeFrameKeyState *>(
            reinterpret_cast<std::byte *>(this) + layout_->key_state_offset);
    }

    const details::NativeFrameKeyState &key_state() const noexcept {
        return *reinterpret_cast<const details::NativeFrameKeyState *>(
            reinterpret_cast<const std::byte *>(this) + layout_->key_state_offset);
    }

    static std::size_t combine_key_hash(std::size_t result, std::size_t value) noexcept {
        constexpr auto constant = std::size_t{0x9e3779b9};
        return result ^ (value + constant + (result << 6) + (result >> 2));
    }

    std::size_t hash_key(std::span<const KeyValue> key) const {
        auto result = std::size_t{};
        for (auto index = std::size_t{}; index != layout_->key_fields.size(); ++index) {
            const auto &field = layout_->fields[layout_->key_fields[index]];
            result = combine_key_hash(result, field.hash_erased_key(key[index]));
        }
        return result;
    }

    std::size_t hash_row(row_id_t id) const noexcept {
        auto result = std::size_t{};
        for (auto index : layout_->key_fields) {
            const auto &field = layout_->fields[index];
            result = combine_key_hash(result, field.hash_row_key(native_field(index), rows_, id));
        }
        return result;
    }

    std::size_t hash_row_values(std::span<const void *const> values) const noexcept {
        auto result = std::size_t{};
        for (auto index : layout_->key_fields) {
            const auto &field = layout_->fields[index];
            result = combine_key_hash(result, field.hash_key_value(values[index]));
        }
        return result;
    }

    bool key_matches_row(row_id_t id, std::span<const KeyValue> key) const {
        for (auto key_index = std::size_t{}; key_index != layout_->key_fields.size(); ++key_index) {
            const auto index = layout_->key_fields[key_index];
            const auto &field = layout_->fields[index];
            if (!field.equal_erased_row_key(native_field(index), rows_, id, key[key_index]))
                return false;
        }
        return true;
    }

    bool index_removed_key(row_id_t id, std::size_t hash, allocator memory) {
        return key_state().removed_key_rows
            .try_emplace_with(hash,
                              [&](row_id_t candidate) {
                                  return key_values_equal(key_state().removed_rows.at(candidate),
                                                          key_state().removed_rows.at(id));
                              },
                              memory.memory_resource(), [id](row_id_t *key) { std::construct_at(key, id); },
                              [](row_id_t *key) noexcept { std::destroy_at(key); },
                              [id](row_id_t *value) { std::construct_at(value, id); })
            .second;
    }

    void remove_removed_key_index(row_id_t id, std::size_t hash, allocator memory) noexcept {
        if (!key_state().removed_key_rows.erase_with(hash, [id](row_id_t candidate) { return candidate == id; },
                                                     memory.memory_resource(), [](row_id_t *) noexcept {},
                                                     [](row_id_t *) noexcept {}))
            std::terminate();
    }

    bool key_matches_row_values(row_id_t id, std::span<const void *const> values) const noexcept {
        for (auto index : layout_->key_fields) {
            const auto &field = layout_->fields[index];
            if (!field.equal_row_key(native_field(index), rows_, id, values[index]))
                return false;
        }
        return true;
    }

    bool key_matches_row_pair(row_id_t left, row_id_t right) const {
        for (auto index : layout_->key_fields) {
            const auto &field = layout_->fields[index];
            if (!field.equal_rows(native_field(index), rows_, left, right))
                return false;
        }
        return true;
    }

    void validate_key_patch(row_id_t id, std::span<const details::NativeFrameCellPatch> patches) const {
        for (auto index : layout_->key_fields) {
            if (patches[index].changed &&
                !layout_->fields[index].equal_row_key(native_field(index), rows_, id, patches[index].value))
                throw std::invalid_argument{"frame key columns are immutable"};
        }
    }

    void append_row_key(row_id_t id, std::pmr::vector<KeyValue> &key) const {
        for (auto index : layout_->key_fields) {
            const auto &field = layout_->fields[index];
            field.append_row_key(native_field(index), rows_, id, key);
        }
    }

    void reserve_changed_columns(allocator memory) {
        if (layout_->fields.size() > std::numeric_limits<util::index<>::size_type>::max())
            throw std::length_error{"frame schema has too many columns"};
        changed_columns_.grow(static_cast<util::index<>::size_type>(layout_->fields.size()),
                              memory.memory_resource());
    }

    void begin_cycle(EvaluationTime time, allocator memory) {
        if (rows_.change_time() != time && !layout_->key_fields.empty()) {
            key_state().removed_rows.release_with(
                memory.memory_resource(), [](row_id_t *) noexcept {},
                [](details::NativeFrameKeyState::KeyTuple *key) noexcept { std::destroy_at(key); });
            key_state().removed_key_rows.release(memory.memory_resource());
        }
        if (!rows_.reset_changes(time))
            return;
        for (const auto index : changed_columns_) {
            if (layout_->fields[index].structure != nullptr)
                static_cast<details::FrameFieldStorage *>(native_field(index))->reset(
                    *reinterpret_cast<const TimeSeriesState *>(reinterpret_cast<const std::byte *>(this) +
                        layout_->fields[index].child_state_offset), time, memory);
            else
                layout_->fields[index].reset(native_field(index));
        }
        changed_.clear();
        changed_columns_.clear();
    }

    void publish_column(std::size_t index, EvaluationTime time, allocator memory) {
        const auto &field = layout_->fields[index];
        auto *state = reinterpret_cast<std::byte *>(this) + field.child_state_offset;
        reinterpret_cast<TimeSeriesState *>(state)->publish(time);
        changed_columns_.set(static_cast<util::index<>::size_type>(index), memory.memory_resource());
    }

    void publish_all_columns(EvaluationTime time, allocator memory) {
        for (std::size_t index = 0; index != layout_->fields.size(); ++index) {
            const auto &field = layout_->fields[index];
            if (field.structure != nullptr &&
                !reinterpret_cast<const TimeSeriesState *>(reinterpret_cast<const std::byte *>(this) +
                    field.child_state_offset)->valid())
                static_cast<details::FrameFieldStorage *>(native_field(index))->initialize_valid(time, memory);
            publish_column(index, time, memory);
        }
    }

    void mark_valid() noexcept {
        if (!valid_)
            bind_column_storage();
        valid_ = true;
    }

    void bind_column_storage() noexcept {
        if (!layout_->key_fields.empty()) {
            row_identity_.keys = {this, layout_};
            row_identity_.cycle_start_keys = row_identity_.keys;
        }
        for (std::size_t index = 0; index != layout_->fields.size(); ++index) {
            const auto &field = layout_->fields[index];
            field.bind_storage(column_storage(index), native_field(index), rows_, row_identity_);
        }
    }

    bool any_column_modified(row_id_t id) const noexcept {
        for (std::size_t index = 0; index != layout_->fields.size(); ++index)
            if (modified(index)->contains(id))
                return true;
        return false;
    }

    const details::NativeFrameLayout *layout_{};
    RowIdentity row_identity_;
    NativeRows rows_;
    util::index<> changed_;
    util::index<> changed_columns_;
    bool valid_{};
    const void *copy_source_domain_{};
    util::hash_dictionary<row_id_t, row_id_t> copied_rows_;
};

namespace details {

struct FrameSnapshotOwner {
    std::atomic_size_t references{1};
    const ScalarRuntimeType *runtime{};
    const NativeFrameLayout *layout{};
    NativeFrameStorage *frame{};
    hg::details::ScalarAllocationPool *allocation_pool{};
    allocator memory{};
    std::size_t size{};

    void retain() noexcept { references.fetch_add(1, std::memory_order_relaxed); }
    void release() noexcept;
    static FrameSnapshotOwner *create(const NativeFrameLayout &layout, const FrameReadStorage &source,
                                      allocator memory);
};

inline FrameSnapshotOwner *frame_snapshot_owner(const ScalarData &source) noexcept {
    if (source.mode() == ScalarDataMode::shared_view || source.mode() == ScalarDataMode::shared_value)
        return reinterpret_cast<FrameSnapshotOwner *>(source.data_word());
    return static_cast<const FrameSnapshotStorage *>(source.data())->owner;
}

inline FrameColumnReadBinding native_frame_column_binding(const void *context, std::size_t index) {
    const auto &frame = *static_cast<const NativeFrameStorage *>(context);
    const auto &field = frame.layout().fields.at(index);
    if (field.structure != nullptr)
        throw std::invalid_argument{"frame field is a column group"};
    return field.read_binding(frame.column_storage(index));
}

inline FrameFieldView native_frame_field_binding(const void *context, std::size_t index) {
    const auto &frame = *static_cast<const NativeFrameStorage *>(context);
    const auto &field = frame.layout().fields.at(index);
    const auto &state = *reinterpret_cast<const TimeSeriesState *>(
        static_cast<const std::byte *>(context) + field.child_state_offset);
    return {*field.column_runtime, frame.column_storage(index), state};
}

inline const util::index<> *native_frame_modified_column(const void *context, std::size_t index) noexcept {
    return static_cast<const NativeFrameStorage *>(context)->modified(index);
}

inline FrameReadStorage frame_read_storage(const NativeFrameStorage &frame, const void *owner,
                                           const RuntimeType *runtime, bool scalar_value = false) {
    auto result = FrameReadStorage{};
    result.schema = frame.layout().schema;
    result.rows = RowSet::native(frame.rows());
    result.row_identity = &frame.row_identity();
    result.cycle_start_domain = result.rows.identity;
    result.valid = scalar_value || frame.valid();
    result.size = frame.size();
    result.added = std::addressof(frame.added());
    result.removed = std::addressof(frame.removed());
    result.changed = std::addressof(frame.changed());
    result.column_modified_context = std::addressof(frame);
    result.modified_column = &native_frame_modified_column;
    result.change_time = frame.change_time();
    result.columns_context = std::addressof(frame);
    result.column_binding = &native_frame_column_binding;
    result.field_binding = &native_frame_field_binding;
    result.changed_columns_context = std::addressof(frame.changed_columns());
    result.column_changed = &frame_column_changed;
    result.for_each_changed_column = &frame_for_each_changed_column;
    result.source_owner = owner == nullptr ? std::addressof(frame) : owner;
    result.source_runtime = runtime;
    return result;
}

inline FrameReadStorage frame_snapshot_read_storage(const NativeFrameStorage &frame, const void *owner,
                                                    const RuntimeType *runtime, std::size_t size) {
    auto result = FrameReadStorage{};
    result.schema = frame.layout().schema;
    result.valid = true;
    result.size = size;
    result.columns_context = std::addressof(frame);
    result.column_binding = &native_frame_column_binding;
    result.field_binding = &native_frame_field_binding;
    result.source_owner = owner == nullptr ? std::addressof(frame) : owner;
    result.source_runtime = runtime;
    return result;
}

inline void release_frame_snapshot_columns(NativeFrameStorage &frame, allocator memory) noexcept {
    for (std::size_t index = 0; index != frame.layout().fields.size(); ++index) {
        const auto &field = frame.layout().fields[index];
        if (field.structure == nullptr)
            field.release_snapshot_storage(frame.column_storage(index), memory);
    }
}

inline void copy_frame_snapshot_columns(NativeFrameStorage &destination, const FrameReadStorage &source,
                                        allocator memory) {
    const auto &layout = destination.layout();
    if (source.schema != layout.schema)
        throw std::invalid_argument{"frame snapshot schema does not match its runtime type"};
    auto snapshots = std::vector<void *>(layout.fields.size());
    auto release_snapshots = util::scope_exit{[&]() noexcept {
        for (std::size_t index = 0; index != snapshots.size(); ++index)
            if (snapshots[index] != nullptr)
                layout.fields[index].release_snapshot_column(snapshots[index]);
    }};
    for (std::size_t index = 0; index != layout.fields.size(); ++index) {
        const auto &field = layout.fields[index];
        if (field.structure != nullptr) {
            static_cast<FrameFieldStorage *>(destination.native_field(index))->copy_snapshot(
                source.field(index), source.size, memory);
        } else {
            snapshots[index] = field.copy_snapshot_column(source.column(index), source.size, memory);
        }
    }

    for (std::size_t index = 0; index != layout.fields.size(); ++index) {
        const auto &field = layout.fields[index];
        if (field.structure != nullptr)
            continue;
        field.release_snapshot_storage(destination.column_storage(index), memory);
        field.install_snapshot_column(destination.column_storage(index), snapshots[index]);
        snapshots[index] = nullptr;
    }
    release_snapshots.release();
}

inline FrameSnapshotOwner *FrameSnapshotOwner::create(const NativeFrameLayout &layout,
                                                      const FrameReadStorage &source, allocator memory) {
    if (source.schema != layout.schema)
        throw std::invalid_argument{"frame snapshot schema does not match its runtime type"};
    auto *allocation_pool = static_cast<hg::details::ScalarAllocationPool *>(nullptr);
    if (const auto *context = hg::details::current_scalar_allocation_owner()) {
        auto pool_memory = context->scalar_allocation_pool->memory();
        if (&memory.memory_resource() == &context->memory.memory_resource() ||
            &memory.memory_resource() == &pool_memory.memory_resource()) {
            allocation_pool = context->scalar_allocation_pool;
        }
    }
    if (allocation_pool != nullptr)
        allocation_pool->retain();
    auto release_allocation_pool = util::scope_exit{[&]() noexcept {
        if (allocation_pool != nullptr)
            allocation_pool->release();
    }};
    if (allocation_pool != nullptr)
        memory = allocation_pool->memory();

    auto *owner_memory = static_cast<FrameSnapshotOwner *>(
        memory.allocate_bytes(sizeof(FrameSnapshotOwner), alignof(FrameSnapshotOwner)));
    auto *owner = owner_memory;
    std::construct_at(owner);
    owner->memory = memory;
    owner->allocation_pool = allocation_pool;
    release_allocation_pool.release();
    try {
        owner->runtime = std::addressof(frame_snapshot_runtime_type(frame_type(*layout.schema)));
        owner->layout = std::addressof(layout);
        auto *allocation = memory.allocate_bytes(layout.size, layout.alignment);
        owner->frame = std::construct_at(reinterpret_cast<NativeFrameStorage *>(allocation));
        owner->frame->initialize(layout);
        copy_frame_snapshot_columns(*owner->frame, source, memory);
        owner->size = source.size;
    } catch (...) {
        if (owner->frame != nullptr)
            owner->layout = std::addressof(layout);
        owner->release();
        throw;
    }
    return owner;
}

inline void FrameSnapshotOwner::release() noexcept {
    if (references.fetch_sub(1, std::memory_order_acq_rel) != 1)
        return;

    auto resource = memory;
    auto *allocation_pool = std::exchange(this->allocation_pool, nullptr);
    if (frame != nullptr) {
        release_frame_snapshot_columns(*frame, resource);
        frame->release(resource);
        std::destroy_at(frame);
        resource.deallocate_bytes(frame, layout->size, layout->alignment);
    }
    std::destroy_at(this);
    resource.deallocate_bytes(this, sizeof(FrameSnapshotOwner), alignof(FrameSnapshotOwner));
    if (allocation_pool != nullptr)
        allocation_pool->release();
}

inline void copy_frame_snapshot_storage(FrameSnapshotStorage &destination, const NativeFrameLayout &layout,
                                        const FrameReadStorage &source, allocator memory) {
    auto *owner = FrameSnapshotOwner::create(layout, source, memory);
    auto *previous = std::exchange(destination.owner, owner);
    if (previous != nullptr)
        previous->release();
}

inline void copy_frame_snapshot_value(FrameSnapshotStorage &destination, const ScalarData &source,
                                      allocator memory) {
    const auto &runtime = static_cast<const FrameScalarRuntimeType &>(source.runtime_type());
    if (auto *owner = runtime.snapshot_owner(source)) {
        owner->retain();
        auto *previous = std::exchange(destination.owner, owner);
        if (previous != nullptr)
            previous->release();
        return;
    }

    const auto input = runtime.read_storage(source);
    if (input.schema == nullptr)
        throw std::invalid_argument{"frame scalar source has no schema"};
    copy_frame_snapshot_storage(destination, native_frame_layout(*input.schema), input, memory);
}

template <cell_type Cell> void bind_runtime_frame_column_view(const void *source, void *destination) {
    *static_cast<ColumnView<Cell> *>(destination) = static_cast<const ColumnView<> *>(source)->view<Cell>();
}

template <cell_type Cell>
void update_frame_view_storage_metadata(void *destination, RowSet visible_rows, const util::index<> *added,
                                        const util::index<> *modified, const util::index<> *removed,
                                        EvaluationTime time, const void *cycle_start_domain) noexcept {
    auto &column = *static_cast<ColumnStorage<Cell> *>(destination);
    column.visible_rows = visible_rows;
    column.coverage = visible_rows;
    column.added = added;
    column.modified = modified;
    column.removed = removed;
    column.change_time = time;
    column.cycle_start_domain = cycle_start_domain;
}

template <cell_type Cell>
void invalidate_frame_view_storage(void *destination, const util::index<> *added, const util::index<> *modified,
                                   const util::index<> *removed, EvaluationTime time,
                                   const void *cycle_start_domain) noexcept {
    auto &column = *static_cast<ColumnStorage<Cell> *>(destination);
    column.native = nullptr;
    column.rows = nullptr;
    column.physical_rows = nullptr;
    column.snapshot = nullptr;
    column.visible_rows = {};
    column.coverage = {};
    column.added = added;
    column.modified = modified;
    column.removed = removed;
    column.change_time = time;
    column.cycle_start_domain = cycle_start_domain;
}

template <cell_type Cell>
void bind_frame_computed_storage(void *destination, const void *native, const NativeRowSlots &physical_rows,
                                RowSet visible_rows, const util::index<> *added,
                                const util::index<> *modified, const util::index<> *removed,
                                EvaluationTime time, const void *cycle_start_domain) {
    *static_cast<ColumnStorage<Cell> *>(destination) = ColumnStorage<Cell>{
        *static_cast<const NativeColumnData<Cell> *>(native), physical_rows, visible_rows,
        *added, *modified, *removed, time, cycle_start_domain};
}

inline FrameColumnReadBinding runtime_frame_column_binding(const ColumnView<> &column) {
    const auto &type = column.cell_type();
    if (std::addressof(type) == std::addressof(cpp_scalar_type<bool>()))
        return {std::addressof(type), std::addressof(column), &bind_runtime_frame_column_view<bool>, nullptr};
    if (std::addressof(type) == std::addressof(cpp_scalar_type<i64>()))
        return {std::addressof(type), std::addressof(column), &bind_runtime_frame_column_view<i64>, nullptr};
    if (std::addressof(type) == std::addressof(cpp_scalar_type<double>()))
        return {std::addressof(type), std::addressof(column), &bind_runtime_frame_column_view<double>, nullptr};
    if (std::addressof(type) == std::addressof(cpp_scalar_type<string>()))
        return {std::addressof(type), std::addressof(column), &bind_runtime_frame_column_view<string>, nullptr};
    if (std::addressof(type) == std::addressof(cpp_scalar_type<symbol>()))
        return {std::addressof(type), std::addressof(column), &bind_runtime_frame_column_view<symbol>, nullptr};
    throw std::invalid_argument{"frame column has an unsupported cell type"};
}

} // namespace details

inline ScalarValue<Frame<hg::SCHEMA>> make_frame_value(allocator &memory, const hg::Schema &schema,
                                                       std::size_t row_count,
                                                       std::span<const ColumnView<>> columns);

inline ScalarValue<Frame<hg::SCHEMA>> make_frame_value(const hg::Schema &schema, std::size_t row_count,
                                                       std::span<const ColumnView<>> columns);

template <template <template <typename, auto...> typename> typename Schema>
class NativeFrame {
  public:
    static constexpr auto field_count = details::frame_schema_reflection<Schema>::field_count;
    using row_type = Row<Schema>;
    using patch_type = RowPatch<Schema>;

    NativeFrame() : layout_{std::addressof(details::native_frame_layout<Schema>())} {
        allocation_ = ::operator new(layout_->size, std::align_val_t{layout_->alignment});
        storage_ = std::construct_at(static_cast<NativeFrameStorage *>(allocation_));
        storage_->initialize(*layout_);
    }
    explicit NativeFrame(void *value) noexcept : storage_{static_cast<NativeFrameStorage *>(value)} {}
    NativeFrame(const NativeFrame &) = delete;
    NativeFrame &operator=(const NativeFrame &) = delete;
    ~NativeFrame() {
        if (allocation_ != nullptr) {
            std::destroy_at(storage_);
            ::operator delete(allocation_, std::align_val_t{layout_->alignment});
        }
    }

    std::size_t size() const noexcept { return storage_->size(); }
    bool valid() const noexcept { return storage_->valid(); }
    bool contains(row_id_t id) const noexcept { return storage_->contains(id); }
    row_id_t id_at(std::size_t position) const { return storage_->id_at(position); }
    const void *row_domain() const noexcept { return storage_->row_domain(); }
    const util::index<> &added() const noexcept { return storage_->added(); }
    const util::index<> &removed() const noexcept { return storage_->removed(); }
    EvaluationTime change_time() const noexcept { return storage_->change_time(); }
    const NativeRows &rows() const noexcept { return storage_->rows(); }
    const util::index<> &changed_columns() const noexcept { return storage_->changed_columns(); }
    NativeFrameStorage &core() const noexcept { return *storage_; }

    template <std::size_t Index> const auto &column() const noexcept {
        using Cell = details::frame_schema_cell_t<Index, Schema>;
        return *static_cast<const NativeColumnData<Cell> *>(storage_->native_field(Index));
    }
    template <std::size_t Index> auto cell(row_id_t id) const { return column<Index>().cell(rows(), id); }
    template <std::size_t Index> const util::index<> &modified() const noexcept {
        return *storage_->modified(Index);
    }

    FrameStorage<Schema> scalar_storage() const {
        return scalar_storage(std::make_index_sequence<field_count>{});
    }

    row_id_t add(const row_type &row, EvaluationTime time, allocator memory) {
        auto structural_values = std::array<ScalarData, field_count>{};
        const auto values = add_values(row, structural_values, std::make_index_sequence<field_count>{});
        return storage_->add(values, time, memory);
    }

    bool set(row_id_t id, const patch_type &patch, EvaluationTime time, allocator memory) {
        const auto fields = details::frame_schema_reflection<Schema>::fields(patch);
        auto structural_values = std::array<ScalarData, field_count>{};
        const auto values = patch_values(fields, structural_values, std::make_index_sequence<field_count>{});
        return storage_->set(id, values, time, memory);
    }

    bool erase(row_id_t id, EvaluationTime time, allocator memory) {
        return storage_->erase(id, time, memory);
    }

    void clear(EvaluationTime time, allocator memory) { storage_->clear(time, memory); }
    void invalidate(EvaluationTime time, allocator memory) { storage_->invalidate(time, memory); }
    void release(allocator memory) noexcept { storage_->release(memory); }

    template <typename Function> void for_each_changed(Function &&function) const {
        storage_->for_each_changed(std::forward<Function>(function));
    }
    template <typename Function> void for_each_removed(Function &&function) const {
        storage_->for_each_removed(std::forward<Function>(function));
    }

  private:
    template <std::size_t Index, typename Field>
    static const void *value_pointer(const Field &field, std::array<ScalarData, field_count> &values) {
        using T = details::frame_schema_cell_t<Index, Schema>;
        if constexpr (cell_type<T>) {
            return &field.value();
        } else {
            values[Index] = field.value() ? hg::details::make_scalar_source<T>(*field.value()) : ScalarData{};
            return &values[Index];
        }
    }

    template <std::size_t... Index>
    auto add_values(const row_type &row, std::array<ScalarData, field_count> &values,
                    std::index_sequence<Index...>) const {
        const auto fields = details::frame_schema_reflection<Schema>::fields(row);
        return std::array<const void *, sizeof...(Index)>{
            value_pointer<Index>(std::get<Index>(fields), values)...};
    }

    template <typename Fields, std::size_t... Index>
    static auto patch_values(const Fields &fields, std::array<ScalarData, field_count> &values,
                              std::index_sequence<Index...>) {
        return std::array<details::NativeFrameCellPatch, sizeof...(Index)>{
            details::NativeFrameCellPatch{std::get<Index>(fields).changed(),
                                          value_pointer<Index>(std::get<Index>(fields), values)}...};
    }

    template <std::size_t... Index> FrameStorage<Schema> scalar_storage(std::index_sequence<Index...>) const {
        auto result = FrameStorage<Schema>{};
        auto destination = details::frame_schema_reflection<Schema>::fields(result.columns);
        ((std::get<Index>(destination) =
              *static_cast<const ColumnStorage<details::frame_schema_cell_t<Index, Schema>> *>(
                  storage_->column_storage(Index))),
         ...);
        result.rows = RowSet::native(storage_->rows());
        result.cycle_start_domain = result.rows.identity;
        result.added = std::addressof(storage_->added());
        result.removed = std::addressof(storage_->removed());
        result.changed = std::addressof(storage_->changed());
        ((result.modified[Index] = storage_->modified(Index)), ...);
        result.changed_columns = std::addressof(storage_->changed_columns());
        result.change_time = storage_->change_time();
        result.valid = storage_->valid();
        result.size = storage_->size();
        return result;
    }

    const details::NativeFrameLayout *layout_{};
    NativeFrameStorage *storage_{};
    void *allocation_{};
};
namespace details {

template <cell_type Cell> NativeFrameFieldLayout make_native_frame_field_layout() {
    const auto &series_type = column_time_series_type<Cell>(TimeSeriesGuarantee::ordinary);
    auto result = NativeFrameFieldLayout{
        .cell_type = std::addressof(cpp_scalar_type<Cell>()),
        .column_runtime = std::addressof(column_view_time_series_runtime_type<Cell>(series_type)),
        .native_size = sizeof(NativeColumnData<Cell>),
        .native_alignment = alignof(NativeColumnData<Cell>),
        .child_state_size = sizeof(TimeSeriesState),
        .child_state_alignment = alignof(TimeSeriesState),
        .column_storage_size = sizeof(ColumnStorage<Cell>),
        .column_storage_alignment = alignof(ColumnStorage<Cell>),
        .add = [](void *field, NativeRows &rows, row_id_t id, const void *value, allocator memory) {
            static_cast<NativeColumnData<Cell> *>(field)->add(
                rows, id, *static_cast<const std::optional<cell_value_t<Cell>> *>(value), memory);
        },
        .add_batch = [](void *field, std::span<const row_id_t> slots, const ColumnBatch<> &batch,
                        allocator memory) {
            static_cast<NativeColumnData<Cell> *>(field)->add_batch(slots, batch.as<Cell>(), memory);
        },
        .set = [](void *field, NativeRows &rows, row_id_t id, const void *value, allocator memory) {
            static_cast<NativeColumnData<Cell> *>(field)->set(
                rows, id, *static_cast<const std::optional<cell_value_t<Cell>> *>(value), memory);
        },
        .erase = [](void *field, row_id_t slot, row_id_t id, allocator memory) {
            static_cast<NativeColumnData<Cell> *>(field)->erase_slot(slot, id, memory);
        },
        .prepare_relocation = [](void *field, row_id_t source, row_id_t destination, std::uint32_t count,
                                 allocator memory) {
            static_cast<NativeColumnData<Cell> *>(field)->prepare_relocation(source, destination, count, memory);
        },
        .relocate = [](void *field, row_id_t source, row_id_t destination, std::uint32_t count) noexcept {
            static_cast<NativeColumnData<Cell> *>(field)->relocate(source, destination, count);
        },
        .block_end = [](const void *storage, row_id_t slot) noexcept {
            return static_cast<const NativeColumnData<Cell> *>(storage)->block_containing_slot(slot).end;
        },
        .reset = [](void *field) { static_cast<NativeColumnData<Cell> *>(field)->reset_changes(); },
        .release = [](void *field, allocator memory) { static_cast<NativeColumnData<Cell> *>(field)->release(memory); },
        .modified = [](const void *field) noexcept -> const util::index<> * {
            return std::addressof(static_cast<const NativeColumnData<Cell> *>(field)->modified());
        },
        .bind_storage = [](void *destination, const void *field, const NativeRows &rows,
                           const RowIdentity &identity) noexcept {
            auto &column = *static_cast<ColumnStorage<Cell> *>(destination);
            column = ColumnStorage<Cell>{*static_cast<const NativeColumnData<Cell> *>(field), rows};
            column.row_identity = &identity;
        },
        .bind_identity = [](void *destination, const RowIdentity &identity) noexcept {
            static_cast<ColumnStorage<Cell> *>(destination)->row_identity = &identity;
        },
        .copy_column_storage = &copy_frame_column_storage<Cell>,
        .construct = [](void *field) noexcept { std::construct_at(static_cast<NativeColumnData<Cell> *>(field)); },
        .destroy = [](void *field) noexcept { std::destroy_at(static_cast<NativeColumnData<Cell> *>(field)); },
        .construct_storage = [](void *storage) noexcept {
            std::construct_at(static_cast<ColumnStorage<Cell> *>(storage));
        },
        .destroy_storage = [](void *storage) noexcept {
            std::destroy_at(static_cast<ColumnStorage<Cell> *>(storage));
        },
        .bind_column_view = &bind_frame_column_view<Cell>,
        .bind_column_series_view = &bind_frame_column_series_view<Cell>,
        .update_view_metadata = &update_frame_view_storage_metadata<Cell>,
        .invalidate_view_storage = &invalidate_frame_view_storage<Cell>,
        .set_slots = [](void *field, const NativeRowSlots &rows, const util::index<> &added, row_id_t id,
                        const void *value, allocator memory) {
            return static_cast<NativeColumnData<Cell> *>(field)->set(
                rows, added, id, *static_cast<const std::optional<cell_value_t<Cell>> *>(value), memory);
        },
        .set_batch_slots = [](void *field, const util::index<> &added,
                              std::span<const row_id_t> ids, std::span<const row_id_t> slots,
                              const void *batch, std::optional<std::span<const std::size_t>> positions,
                              std::size_t &completed, allocator memory) {
            return static_cast<NativeColumnData<Cell> *>(field)->set_batch(
                added, ids, slots, *static_cast<const ColumnBatch<Cell> *>(batch), positions, completed, memory);
        },
        .copy_reader_size = sizeof(typename FrameCopyReader<Cell>::Source),
        .copy_reader_alignment = alignof(typename FrameCopyReader<Cell>::Source),
        .initialize_copy_readers = [](void *readers, std::span<const FrameCopyRoute> sources,
                                      std::span<const FrameCopyOwner> owners) {
            using Source = typename FrameCopyReader<Cell>::Source;
            auto *bound_sources = static_cast<Source *>(readers);
            for (std::size_t index = 0; index != sources.size(); ++index) {
                const auto &route = sources[index];
                auto values = typename NativeColumnData<Cell>::const_accessor{};
                const auto *slots = static_cast<const row_id_t *>(nullptr);
                if (route.native != nullptr) {
                    values = static_cast<const NativeColumnData<Cell> *>(route.native)->accessor();
                    slots = owners[route.owner].slots.data();
                }
                std::construct_at(bound_sources + index, Source{std::move(values), slots});
            }
        },
        .add_copy_batch = [](void *field, std::span<const row_id_t> slots, const void *readers,
                             std::size_t source_count, allocator memory) {
            using Source = typename FrameCopyReader<Cell>::Source;
            const auto sources = std::span<const Source>{static_cast<const Source *>(readers), source_count};
            const auto reader = FrameCopyReader<Cell>{sources};
            static_cast<NativeColumnData<Cell> *>(field)->add_batch(slots, reader, memory);
        },
        .set_copy_batch = [](void *field, const util::index<> &added,
                             std::span<const row_id_t> ids, std::span<const row_id_t> slots,
                             const void *readers, std::size_t source_count,
                             std::optional<std::span<const std::size_t>> positions,
                             std::size_t &completed, allocator memory) {
            using Source = typename FrameCopyReader<Cell>::Source;
            const auto sources = std::span<const Source>{static_cast<const Source *>(readers), source_count};
            const auto reader = FrameCopyReader<Cell>{sources};
            return static_cast<NativeColumnData<Cell> *>(field)->set_batch(
                added, ids, slots, reader, positions, completed, memory);
        },
        .equal_copy_key_batch = [](const void *field, const NativeRows &rows,
                                   std::span<const row_id_t> ids, const void *readers, std::size_t source_count,
                                   std::optional<std::span<const std::size_t>> positions) {
            using Source = typename FrameCopyReader<Cell>::Source;
            const auto sources = std::span<const Source>{static_cast<const Source *>(readers), source_count};
            const auto reader = FrameCopyReader<Cell>{sources};
            const auto count = ids.size();
            const auto equal = [&](std::size_t position) {
                auto value = std::optional<cell_value_t<Cell>>{};
                if (reader.is_valid(position))
                    value = reader.value_at(position);
                return static_cast<const NativeColumnData<Cell> *>(field)->cell(rows, ids[position]) == value;
            };
            if (positions) {
                for (const auto position : *positions)
                    if (!equal(position))
                        return false;
                return true;
            }
            for (auto position = std::size_t{}; position != count; ++position)
                if (!equal(position))
                    return false;
            return true;
        },
        .bind_computed_storage = &bind_frame_computed_storage<Cell>,
        .read_binding = &frame_column_read_binding<Cell>,
        .copy_snapshot_column = &copy_frame_snapshot_column<Cell>,
        .release_snapshot_column = &release_frame_snapshot_column<Cell>,
        .release_snapshot_storage = &release_frame_snapshot_storage<Cell>,
        .install_snapshot_column = &install_frame_snapshot_column<Cell>,
    };

    if constexpr (std::same_as<Cell, i64> || std::same_as<Cell, string> || std::same_as<Cell, symbol>) {
        result.hash_key_value = [](const void *value) noexcept {
            const auto &cell = *static_cast<const std::optional<cell_value_t<Cell>> *>(value);
            return cell ? scalar_storage_traits<Cell>::hash(*cell) : null_key_hash;
        };
        result.hash_row_key = [](const void *field, const NativeRows &rows, row_id_t id) noexcept {
            const auto cell = static_cast<const NativeColumnData<Cell> *>(field)->cell(rows, id);
            return cell ? scalar_storage_traits<Cell>::hash(*cell) : null_key_hash;
        };
        result.equal_row_key = [](const void *field, const NativeRows &rows, row_id_t id,
                                  const void *value) noexcept {
            const auto cell = static_cast<const NativeColumnData<Cell> *>(field)->cell(rows, id);
            const auto &candidate = *static_cast<const std::optional<cell_value_t<Cell>> *>(value);
            return cell == candidate;
        };
        result.equal_rows = [](const void *field, const NativeRows &rows, row_id_t left, row_id_t right) {
            return static_cast<const NativeColumnData<Cell> *>(field)->equal_rows(rows, left, right);
        };
        result.append_row_key = [](const void *field, const NativeRows &rows, row_id_t id,
                                   std::pmr::vector<KeyValue> &key) {
            const auto &column = *static_cast<const NativeColumnData<Cell> *>(field);
            const auto cell = column.cell(rows, id);
            if (!cell) {
                key.emplace_back(std::monostate{});
                return;
            }
            if constexpr (std::same_as<Cell, string>) {
                const auto &stored = column.stored(rows.slots(), id);
                key.emplace_back(ScalarValue<string>{Scalar<string>::from(stored)});
            } else {
                key.emplace_back(*cell);
            }
        };
        result.hash_erased_key = [](const KeyValue &key) {
            return key_value_hash(key);
        };
        result.equal_erased_row_key = [](const void *field, const NativeRows &rows, row_id_t id,
                                         const KeyValue &key) {
            const auto cell = static_cast<const NativeColumnData<Cell> *>(field)->cell(rows, id);
            return std::visit(
                [&](const auto &value) {
                    using Value = std::remove_cvref_t<decltype(value)>;
                    if constexpr (std::same_as<Value, std::monostate>)
                        return !cell.has_value();
                    else if constexpr (std::same_as<Cell, string> &&
                                       std::same_as<Value, ScalarValue<string>>)
                        return cell && scalar_storage_traits<string>::equals(*cell, value.view().value());
                    else if constexpr (std::same_as<Value, cell_value_t<Cell>>)
                        return cell == value;
                    else
                        return false;
                },
                key);
        };
    }

    return result;
}

inline NativeFrameFieldLayout native_frame_field_layout(const ScalarType &cell_type) {
    return visit_cell_type(cell_type, []<typename Cell>(std::type_identity<Cell>) {
        return make_native_frame_field_layout<Cell>();
    });
}

} // namespace details

struct RuntimeFrameViewFieldLayout {
    details::NativeFrameFieldLayout column;
    std::size_t bookkeeping_offset{};
    std::size_t state_offset{};
    std::size_t column_storage_offset{};
    std::size_t native_offset{};
    bool computed{};
};

struct RuntimeFrameViewLayout {
    const hg::Schema *schema{};
    const details::NativeFrameLayout *key_layout{};
    std::span<const std::size_t> key_fields;
    std::size_t size{};
    std::size_t alignment{};
    std::size_t computed_rows_offset{};
    bool has_computed_fields{};
    std::vector<RuntimeFrameViewFieldLayout> fields;
};

class RuntimeFrameViewOutputStorage {
  public:
    static constexpr bool supports_byte_copy_initialization = true;

    struct ColumnMapping {
        const void *native{};
        const NativeRows *rows{};
        const NativeRowSlots *physical_rows{};
        const void *snapshot{};
        const void *visible_context{};
        const void *visible_identity{};
        const void *coverage_context{};
        const void *coverage_identity{};
        friend bool operator==(const ColumnMapping &, const ColumnMapping &) = default;
    };

    struct FieldState {
        ColumnMapping mapping;
        util::index<> modified_rows;
        std::size_t source_index{std::numeric_limits<std::size_t>::max()};
        std::size_t assigned_index{std::numeric_limits<std::size_t>::max()};
    };

    struct SelectedOrderMapping {
        const NativeRowSlots *physical_rows{};
        row_id_t first_slot{};
        std::uint64_t layout_revision{};
    };

    struct AssignedFieldMapping {
        static constexpr auto no_index = std::numeric_limits<std::size_t>::max();

        std::size_t source_index{no_index};
        std::size_t assigned_index{no_index};
        details::FrameViewColumnReadFunction read{};
    };

    const RuntimeFrameViewLayout *layout{};
    RowIdentity row_identity;
    SelectedRows previous_rows;
    SelectedRows selected_rows;
    util::sparse_bunch<row_id_t> selected_order;
    mutable util::contiguous_bunch<SelectedOrderMapping> selected_order_mappings;
    util::contiguous_bunch<AssignedFieldMapping> assigned_fields;
    util::sparse_bunch<row_id_t>::size_type selected_order_size{};
    util::sparse_bunch<row_id_t>::size_type selected_order_initialized{};
    RowSet source_rows{};
    util::index<> changed_columns;
    util::index<> added_rows;
    util::index<> removed_rows;
    util::index<> changed_rows;
    util::index<> predicate_rows;
    EvaluationTime delta_time{MIN_DT};
    const void *cycle_start_domain{};
    bool cycle_started{};
    bool filtering{};
    bool valid{};
    const details::NativeFrameLayout *source_layout{};
    const hg::Schema *bound_source_schema{};
    const RuntimeType *bound_source_runtime{};
    const void *bound_source_owner{};
    const hg::Schema *assigned_source_schema{};
    const TimeSeriesBundleType *assigned_bundle_schema{};

    void record_removed_row(row_id_t id, const void *domain, allocator memory) {
        if (domain == cycle_start_domain) {
            if (!added_rows.reset(id))
                removed_rows.set(id, memory.memory_resource());
        } else {
            added_rows.reset(id);
        }
    }

    void record_added_row(row_id_t id, const void *domain, allocator memory) {
        if (domain == cycle_start_domain) {
            if (!removed_rows.reset(id))
                added_rows.set(id, memory.memory_resource());
        } else {
            added_rows.set(id, memory.memory_resource());
        }
    }

    void begin_cycle(EvaluationTime time, allocator memory) {
        if (cycle_started && delta_time == time)
            return;
        for (const auto index : changed_columns) {
            field_state(this, index).modified_rows.clear();
            if (is_computed(index) && layout->fields[index].column.structure == nullptr)
                layout->fields[index].column.reset(native_field(this, index));
            else if (layout->fields[index].column.structure != nullptr)
                static_cast<details::FrameFieldStorage *>(native_field(this, index))->reset(
                    child_state(this, index), time, memory);
        }
        added_rows.clear();
        removed_rows.clear();
        changed_rows.clear();
        changed_columns.clear();
        delta_time = time;
        if (layout->has_computed_fields)
            computed_rows(this)->reset_changes(time);
        cycle_start_domain = valid ? source_rows.identity : nullptr;
        row_identity.cycle_start_keys = valid ? row_identity.keys : RowKeySource{};
        cycle_started = true;
    }

    void initialize(const RuntimeFrameViewLayout &runtime_layout) noexcept {
        layout = std::addressof(runtime_layout);
        if (layout->has_computed_fields)
            std::construct_at(computed_rows(this));
        for (std::size_t index = 0; index != layout->fields.size(); ++index)
            if (layout->fields[index].computed || layout->fields[index].column.structure != nullptr)
                layout->fields[index].column.construct(native_field(this, index));
    }

    bool is_computed(std::size_t index) const noexcept { return layout->fields[index].computed; }

    void set_field(std::size_t, std::span<const item_id_t>, row_id_t, const ScalarData &, EvaluationTime, allocator);
    void set_field_batch(std::size_t, std::span<const item_id_t>, std::span<const row_id_t>,
                         const ScalarType &, const void *, EvaluationTime, allocator);
    std::pair<item_id_t, bool> insert_field_key(std::size_t, std::span<const item_id_t>, const ScalarData &,
                                               EvaluationTime, allocator);
    bool erase_field_key(std::size_t, std::span<const item_id_t>, const ScalarData &, EvaluationTime, allocator);
    std::size_t field_index(std::size_t, std::span<const item_id_t>, util::symbol) const;
    void publish_field(std::size_t root, EvaluationTime time, allocator memory) {
        changed_columns.set(root, memory.memory_resource());
        child_state(this, root).publish(time);
    }


    void validate_key_mapping(const FrameReadStorage &input, std::span<const std::size_t> source_indices) {
        if (layout->key_fields.empty())
            return;

        const auto &source_keys = source_key_fields(input);
        if (source_keys.size() != layout->key_fields.size())
            throw std::invalid_argument{"keyed TSF view must retain the complete source key tuple"};
        for (std::size_t key_index = 0; key_index != layout->key_fields.size(); ++key_index) {
            const auto target_index = layout->key_fields[key_index];
            if (source_field_index(input, source_indices, target_index) != source_keys[key_index])
                throw std::invalid_argument{"keyed TSF view must preserve all source key fields in order"};
        }
    }

    std::size_t field_index(util::symbol name) const {
        const auto fields = layout->schema->fields();
        for (auto index = std::size_t{}; index != fields.size(); ++index)
            if (fields[index].name == name)
                return index;
        throw std::invalid_argument{"frame view output field is absent from its resolved schema"};
    }

    FieldState &field_state(void *base, std::size_t index) const noexcept {
        auto *bytes = static_cast<std::byte *>(base);
        return *reinterpret_cast<FieldState *>(bytes + layout->fields[index].bookkeeping_offset);
    }
    const FieldState &field_state(const void *base, std::size_t index) const noexcept {
        const auto *bytes = static_cast<const std::byte *>(base);
        return *reinterpret_cast<const FieldState *>(bytes + layout->fields[index].bookkeeping_offset);
    }

    RowSet filter_rows() const noexcept {
        return RowSet{
            .context = this,
            .native_rows = nullptr,
            .identity = source_rows.identity,
            .size = [](const void *context) noexcept {
                return static_cast<std::size_t>(static_cast<const RuntimeFrameViewOutputStorage *>(context)
                                                    ->selected_order_size);
            },
            .contains = [](const void *context, row_id_t id) noexcept {
                const auto &storage = *static_cast<const RuntimeFrameViewOutputStorage *>(context);
                return storage.source_rows.has(id) && storage.selected_rows.contains(id);
            },
            .id_at = [](const void *context, std::size_t position) {
                const auto &storage = *static_cast<const RuntimeFrameViewOutputStorage *>(context);
                if (position >= storage.selected_order_size)
                    throw std::out_of_range{"filtered row position"};
                return storage.selected_order[static_cast<util::sparse_bunch<row_id_t>::size_type>(position)];
            },
            .for_each = [](const void *context, void *target, RowSet::visit_function visit) {
                const auto &storage = *static_cast<const RuntimeFrameViewOutputStorage *>(context);
                for (auto position = util::sparse_bunch<row_id_t>::size_type{};
                     position != storage.selected_order_size; ++position)
                    visit(target, storage.selected_order[position]);
            },
            .for_each_span = [](const void *context, void *target, RowSet::span_visit_function visit) {
                const auto &storage = *static_cast<const RuntimeFrameViewOutputStorage *>(context);
                auto position = util::sparse_bunch<row_id_t>::size_type{};
                auto mapping_index = util::contiguous_bunch<SelectedOrderMapping>::size_type{};
                while (position != storage.selected_order_size) {
                    const auto block = storage.selected_order.block_containing(position);
                    const auto end = static_cast<util::sparse_bunch<row_id_t>::size_type>(
                        std::min<std::uint64_t>(block.end, storage.selected_order_size));
                    const auto count = static_cast<std::size_t>(end - position);
                    const auto *ids = static_cast<const row_id_t *>(block.data) + position - block.first;
                    auto &mapping = storage.selected_order_mappings[mapping_index++];
                    if (mapping.physical_rows != nullptr &&
                        mapping.layout_revision != mapping.physical_rows->layout_revision()) {
                        const auto *physical_rows = mapping.physical_rows;
                        auto contiguous = physical_rows->contains(ids[0]);
                        const auto first_slot = contiguous ? physical_rows->slot_of(ids[0]) : row_id_t{};
                        for (auto offset = std::size_t{1}; contiguous && offset != count; ++offset) {
                            const auto id = ids[offset];
                            contiguous = physical_rows->contains(id) &&
                                         physical_rows->slot_of(id) == static_cast<std::uint64_t>(first_slot) + offset;
                        }
                        mapping.physical_rows = contiguous ? physical_rows : nullptr;
                        mapping.first_slot = contiguous ? first_slot : row_id_t{};
                        mapping.layout_revision = physical_rows->layout_revision();
                    }
                    const auto span = RowSetSpan{std::span<const row_id_t>{ids, count},
                                                 mapping.physical_rows, mapping.first_slot};
                    visit(target, span);
                    position = end;
                }
            }};
    }

    RowSet output_rows() const noexcept { return filtering ? filter_rows() : source_rows; }

    RowSet requested_predicate_rows(RowSet rows) const noexcept {
        return RowSet{
            .context = this,
            .native_rows = nullptr,
            .identity = rows.identity,
            .size = [](const void *context) noexcept {
                return static_cast<std::size_t>(
                    static_cast<const RuntimeFrameViewOutputStorage *>(context)->predicate_rows.size());
            },
            .contains = [](const void *context, row_id_t id) noexcept {
                return static_cast<const RuntimeFrameViewOutputStorage *>(context)->predicate_rows.contains(id);
            },
            .id_at = [](const void *context, std::size_t position) {
                const auto &storage = *static_cast<const RuntimeFrameViewOutputStorage *>(context);
                if (position >= storage.predicate_rows.size())
                    throw std::out_of_range{"filter request row position"};
                auto current = storage.predicate_rows.begin();
                std::ranges::advance(current, position);
                return *current;
            },
            .for_each = [](const void *context, void *target, RowSet::visit_function visit) {
                const auto &storage = *static_cast<const RuntimeFrameViewOutputStorage *>(context);
                for (auto id : storage.predicate_rows)
                    visit(target, id);
            }};
    }

    void rebuild_selected_order(RowSet rows, allocator memory) {
        selected_order_size = 0;
        auto mapping_size = util::contiguous_bunch<SelectedOrderMapping>::size_type{};
        rows.each_span([&](const RowSetSpan &span) {
            for (auto offset = std::size_t{}; offset != span.ids.size(); ++offset) {
                const auto id = span.ids[offset];
                if (!selected_rows.contains(id))
                    continue;

                const auto position = selected_order_size;
                const auto block = selected_order.block_containing(position);
                if (position == selected_order_initialized) {
                    selected_order.emplace_at(position, memory.memory_resource(), id);
                    ++selected_order_initialized;
                } else {
                    selected_order[position] = id;
                }

                if (position == block.first) {
                    const auto mapping = SelectedOrderMapping{
                        span.physical_rows,
                        span.physical_rows == nullptr
                            ? row_id_t{}
                            : static_cast<row_id_t>(static_cast<std::uint64_t>(span.first_slot) + offset),
                        span.physical_rows == nullptr ? 0 : span.physical_rows->layout_revision()};
                    if (mapping_size == selected_order_mappings.size())
                        selected_order_mappings.emplace_back(memory.memory_resource(), mapping);
                    else
                        selected_order_mappings[mapping_size] = mapping;
                    ++mapping_size;
                } else {
                    auto &block_mapping = selected_order_mappings[mapping_size - 1];
                    const auto expected_slot = static_cast<std::uint64_t>(block_mapping.first_slot) +
                                               position - block.first;
                    const auto slot = span.physical_rows == nullptr
                                          ? std::uint64_t{}
                                          : static_cast<std::uint64_t>(span.first_slot) + offset;
                    if (block_mapping.physical_rows == nullptr || span.physical_rows != block_mapping.physical_rows ||
                        slot != expected_slot)
                        block_mapping.physical_rows = nullptr;
                }
                ++selected_order_size;
            }
        });
    }

    void clear_selected_order() noexcept {
        selected_order_size = 0;
    }

    void release_selected_order(allocator memory) noexcept {
        selected_order.release_prefix(selected_order_initialized, memory.memory_resource());
        selected_order_initialized = 0;
        selected_order_mappings.release(memory.memory_resource());
    }
    TimeSeriesState &child_state(void *base, std::size_t index) const noexcept {
        auto *bytes = static_cast<std::byte *>(base);
        return *reinterpret_cast<TimeSeriesState *>(bytes + layout->fields[index].state_offset);
    }
    const TimeSeriesState &child_state(const void *base, std::size_t index) const noexcept {
        const auto *bytes = static_cast<const std::byte *>(base);
        return *reinterpret_cast<const TimeSeriesState *>(bytes + layout->fields[index].state_offset);
    }
    void *column_storage(void *base, std::size_t index) const noexcept {
        return static_cast<std::byte *>(base) + layout->fields[index].column_storage_offset;
    }
    const void *column_storage(const void *base, std::size_t index) const noexcept {
        return static_cast<const std::byte *>(base) + layout->fields[index].column_storage_offset;
    }

    void *native_field(void *base, std::size_t index) const noexcept {
        return static_cast<std::byte *>(base) + layout->fields[index].native_offset;
    }
    const void *native_field(const void *base, std::size_t index) const noexcept {
        return static_cast<const std::byte *>(base) + layout->fields[index].native_offset;
    }
    NativeRows *computed_rows(void *base) const noexcept {
        return reinterpret_cast<NativeRows *>(static_cast<std::byte *>(base) + layout->computed_rows_offset);
    }
    const NativeRows *computed_rows(const void *base) const noexcept {
        return reinterpret_cast<const NativeRows *>(static_cast<const std::byte *>(base) +
                                                        layout->computed_rows_offset);
    }

    void compact(allocator memory) {
        if (!layout->has_computed_fields)
            return;
        auto &rows = computed_rows(this)->slots();
        rows.compact(
            memory,
            [&](row_id_t slot) {
                auto end = std::numeric_limits<std::uint64_t>::max();
                for (std::size_t index = 0; index != layout->fields.size(); ++index)
                    if (is_computed(index))
                        end = std::min(end, layout->fields[index].column.block_end(
                                                native_field(this, index), slot));
                return end;
            },
            [&](row_id_t source, row_id_t destination, std::uint32_t count, auto &&commit_mapping) {
                for (std::size_t index = 0; index != layout->fields.size(); ++index)
                    if (is_computed(index))
                        layout->fields[index].column.prepare_relocation(
                            native_field(this, index), source, destination, count, memory);
                for (std::size_t index = 0; index != layout->fields.size(); ++index)
                    if (is_computed(index))
                        layout->fields[index].column.relocate(
                            native_field(this, index), source, destination, count);
                std::invoke(commit_mapping);
            });
    }

    bool set_computed(std::size_t index, row_id_t id, const void *value, EvaluationTime time, allocator memory) {
        if (!is_computed(index))
            throw std::invalid_argument{"frame output field is not computed"};
        if (!valid || !output_rows().has(id))
            throw std::out_of_range{"computed frame cell row ID"};
        if (value == nullptr)
            throw std::invalid_argument{"computed frame cell value is absent"};
        begin_cycle(time, memory);
        const auto changed = write_computed(index, id, value, memory);
        finish_computed_updates(index, time, changed);
        return changed;
    }

    bool write_computed(std::size_t index, row_id_t id, const void *value, allocator memory) {
        const auto changed = layout->fields[index].column.set_slots(
            native_field(this, index), computed_rows(this)->slots(), added_rows, id, value, memory);
        if (!changed)
            return false;
        changed_rows.set(id, memory.memory_resource());
        changed_columns.set(index, memory.memory_resource());
        return true;
    }

    template <cell_type Cell>
    bool set_computed_batch(std::size_t index, std::span<const row_id_t> ids, const ColumnBatch<Cell> &batch,
                            EvaluationTime time, allocator memory) {
        const auto column = FrameColumnBatch{index, batch};
        return set_computed_batches(std::span<const FrameColumnBatch>{std::addressof(column), 1}, ids, time, memory);
    }

    bool set_computed_batches(std::span<const FrameColumnBatch> batches, std::span<const row_id_t> ids,
                              EvaluationTime time, allocator memory) {
        if (batches.empty())
            return false;
        if (!valid)
            throw std::out_of_range{"computed frame batch row ID"};

        auto selected_fields = util::index<>{};
        auto release_selected_fields = util::scope_exit{[&]() noexcept {
            selected_fields.release(memory.memory_resource());
        }};
        auto field_extent = row_id_t{};
        auto modified_extent = row_id_t{};
        auto has_selected_positions = false;
        auto has_full_batch = false;
        for (const auto &column : batches) {
            if (column.field_index >= layout->fields.size() || !is_computed(column.field_index))
                throw std::invalid_argument{"frame output field is not computed"};
            field_extent = std::max(field_extent, static_cast<row_id_t>(column.field_index + 1));
            const auto position_count = column.positions ? column.positions->size() : ids.size();
            has_selected_positions = has_selected_positions || position_count != 0;
            has_full_batch = has_full_batch || !column.positions;
            std::visit(
                [&]<cell_type Cell>(const ColumnBatch<Cell> &batch) {
                    if (batch.size != ids.size())
                        throw std::invalid_argument{"computed frame batch length does not match its row IDs"};
                    if (layout->fields[column.field_index].column.cell_type !=
                        std::addressof(cpp_scalar_type<Cell>()))
                        throw std::invalid_argument{"computed frame batch type does not match its schema"};
                    if (column.positions) {
                        for (const auto position : *column.positions) {
                            if (position >= ids.size())
                                throw std::out_of_range{"computed frame batch position"};
                            if (!batch.has_values() && batch.is_valid(position))
                                throw std::invalid_argument{"computed frame batch has valid cells but no values"};
                        }
                    } else if (!batch.has_values()) {
                        for (auto position = std::size_t{}; position != position_count; ++position)
                            if (batch.is_valid(position))
                                throw std::invalid_argument{"computed frame batch has valid cells but no values"};
                    }
                },
                column.values);
            if (position_count != 0)
                selected_fields.set(static_cast<util::index<>::size_type>(column.field_index),
                                     memory.memory_resource());
        }

        const auto is_added_in_cycle = [&](row_id_t id) {
            return cycle_started && time == delta_time && added_rows.contains(id);
        };
        const auto rows = output_rows();
        for (const auto id : ids) {
            if (!rows.has(id) || !computed_rows(this)->contains(id))
                throw std::out_of_range{"computed frame batch row ID"};
            if (has_full_batch && !is_added_in_cycle(id))
                modified_extent = std::max(modified_extent, static_cast<row_id_t>(id + 1));
        }
        if (!has_selected_positions)
            return false;

        if (!has_full_batch)
            for (const auto &column : batches)
                for (const auto position : *column.positions) {
                    const auto id = ids[position];
                    if (!is_added_in_cycle(id))
                        modified_extent = std::max(modified_extent, static_cast<row_id_t>(id + 1));
                }

        changed_rows.grow(modified_extent, memory.memory_resource());
        changed_columns.grow(field_extent, memory.memory_resource());

        auto local_slots = std::array<row_id_t, 256>{};
        auto allocated_slots = std::pmr::vector<row_id_t>{std::addressof(memory.memory_resource())};
        auto slots = std::span<row_id_t>{local_slots.data(), std::size_t{}};
        if (ids.size() <= local_slots.size())
            slots = std::span<row_id_t>{local_slots.data(), ids.size()};
        else {
            allocated_slots.resize(ids.size());
            slots = allocated_slots;
        }
        for (auto position = std::size_t{}; position != ids.size(); ++position)
            slots[position] = computed_rows(this)->slot_of(ids[position]);

        begin_cycle(time, memory);
        auto changed = false;
        {
            auto maximum_completed = std::size_t{};
            // Completed dense writes form one prefix shared by all columns, including on failure.
            auto record_completed_rows = util::scope_exit{[&]() noexcept {
                for (const auto id : ids.first(maximum_completed))
                    if (!is_added_in_cycle(id))
                        changed_rows.set(id, memory.memory_resource());
            }};
            for (const auto &column : batches) {
                auto completed = std::size_t{};
                {
                    auto record_completed = util::scope_exit{[&]() noexcept {
                        if (column.positions) {
                            for (const auto position : column.positions->first(completed))
                                if (!is_added_in_cycle(ids[position]))
                                    changed_rows.set(ids[position], memory.memory_resource());
                        } else {
                            maximum_completed = std::max(maximum_completed, completed);
                        }
                        if (completed != 0)
                            changed_columns.set(static_cast<row_id_t>(column.field_index), memory.memory_resource());
                    }};
                    std::visit(
                        [&](const auto &batch) {
                            layout->fields[column.field_index].column.set_batch_slots(
                                native_field(this, column.field_index), added_rows, ids, slots, std::addressof(batch),
                                column.positions, completed, memory);
                        },
                        column.values);
                }
                if (completed != 0) {
                    changed = true;
                }
            }
        }

        for (const auto index : selected_fields)
            finish_computed_updates(index, time, true);
        return changed;
    }

    bool set_computed_copy_batch(const FrameCopy &copy, FrameCopyBlock block,
                                 std::span<const row_id_t> ids, EvaluationTime time, allocator memory);
    bool set_computed_copy_batch(const details::FrameCopyPlan &copy, FrameCopyBlock block,
                                 std::span<const row_id_t> ids, EvaluationTime time, allocator memory);

    void finish_computed_updates(std::size_t index, EvaluationTime time, bool changed) {
        const auto &field = layout->fields[index];
        const auto *native_modified = field.column.modified(native_field(this, index));
        field.column.update_view_metadata(
            column_storage(this, index), output_rows(),
            std::addressof(added_rows), native_modified, std::addressof(removed_rows), time,
            cycle_start_domain);
        if (changed)
            child_state(this, index).publish(time);
    }

    const std::vector<std::size_t> &source_key_fields(const FrameReadStorage &input) {
        if (source_layout == nullptr || source_layout->schema != input.schema)
            source_layout = std::addressof(details::native_frame_layout(*input.schema));
        return source_layout->key_fields;
    }

    std::size_t source_field_index(const FrameReadStorage &input, std::span<const std::size_t> source_indices,
                                   std::size_t target_index) const {
        if (!source_indices.empty())
            return source_indices[target_index];
        if (input.schema == layout->schema)
            return target_index;
        return input.field_index(layout->schema->field(target_index).name);
    }

    void clear_assigned_fields(allocator memory) noexcept {
        assigned_fields.release(memory.memory_resource());
        assigned_source_schema = nullptr;
        assigned_bundle_schema = nullptr;
    }

    void prepare_assigned_fields(const FrameReadStorage &input, const TimeSeriesBundleType &bundle_schema,
                                 allocator memory) {
        if (input.schema == assigned_source_schema && std::addressof(bundle_schema) == assigned_bundle_schema)
            return;

        auto prepared = std::vector<AssignedFieldMapping>(layout->fields.size());
        auto source_indices = std::vector<std::size_t>(layout->fields.size(), AssignedFieldMapping::no_index);
        for (auto bundle_index = std::size_t{}; bundle_index != bundle_schema.item_count(); ++bundle_index) {
            const auto target_index = field_index(bundle_schema.item_name(bundle_index));
            if (std::ranges::find(layout->key_fields, target_index) != layout->key_fields.end())
                throw std::invalid_argument{"frame column binding cannot assign a key field"};
            auto &mapping = prepared[target_index];

            const auto &expected_type = static_cast<const TimeSeriesType &>(
                layout->fields[target_index].column.column_runtime->type());
            const auto &assigned_type = bundle_schema.item_type(bundle_index).dereferenced_type();
            if (!expected_type.accepts(assigned_type))
                throw std::invalid_argument{"frame column binding assignment type does not match its output field"};

            mapping.assigned_index = bundle_index;
            mapping.read = details::frame_view_column_read_function(*layout->fields[target_index].column.cell_type);
        }

        for (auto index = std::size_t{}; index != prepared.size(); ++index) {
            auto &mapping = prepared[index];
            if (mapping.assigned_index != AssignedFieldMapping::no_index)
                continue;
            const auto source_index = input.field_index(layout->schema->field(index).name);
            if (input.schema->field(source_index).type != layout->schema->field(index).type)
                throw std::invalid_argument{"frame column binding source type does not match its output field"};
            mapping.source_index = source_index;
            source_indices[index] = source_index;
        }

        validate_key_mapping(input, source_indices);
        clear_assigned_fields(memory);
        for (const auto &mapping : prepared)
            assigned_fields.emplace_back(memory.memory_resource(), mapping);
        assigned_source_schema = input.schema;
        assigned_bundle_schema = std::addressof(bundle_schema);
    }

    void validate_column_binding(const details::NativeFrameFieldLayout &field, const FieldState &state,
                                  const FrameColumnReadBinding &binding, const FrameReadStorage &input,
                                  bool assigned, bool refresh_all_bindings) const {
        if (binding.cell_type != field.cell_type || binding.payload == nullptr ||
            binding.copy_column_storage == nullptr || binding.native == nullptr ||
            binding.physical_rows == nullptr || binding.visible_rows.identity != input.rows.identity ||
            (binding.rows != nullptr && binding.rows->identity() != input.rows.identity))
            throw std::invalid_argument{"frame view column does not match the resolved schema or row domain"};
        if (assigned) {
            if (binding.visible_rows != input.rows || binding.coverage != input.rows)
                throw std::invalid_argument{"frame binding assigned column must use the source row set"};
            return;
        }
        const auto exact_native_coverage = binding.rows != nullptr &&
                                           std::addressof(binding.rows->slots()) == binding.physical_rows &&
                                           binding.coverage.context == input.rows.context &&
                                           binding.coverage.identity == input.rows.identity;
        if (exact_native_coverage)
            return;
        const auto mapping = column_mapping(binding);
        const auto mapping_changed = !valid || state.mapping != mapping;
        const auto exact_coverage = binding.coverage.context == input.rows.context &&
                                    binding.coverage.identity == input.rows.identity;
        const auto input_delta_current = input.modified && input.change_time == input.last_updated;
        const auto validate_row = [&](row_id_t id) {
            if (!binding.coverage.has(id) || !binding.physical_rows->contains(id))
                throw std::invalid_argument{"frame view column does not cover every source row"};
        };
        if (!exact_coverage || mapping_changed || refresh_all_bindings ||
            (input.modified && (!input_delta_current || input.added == nullptr))) {
            input.rows.each(validate_row);
        } else if (input_delta_current) {
            for (auto id : *input.added)
                if (input.rows.has(id))
                    validate_row(id);
        }
    }

    static ColumnMapping column_mapping(const FrameColumnReadBinding &binding) noexcept {
        return {binding.native, binding.rows, binding.physical_rows, binding.snapshot,
                binding.visible_rows.context, binding.visible_rows.identity,
                binding.coverage.context, binding.coverage.identity};
    }

    template <bool Grouped = false>
    bool bind_column_view(const details::NativeFrameFieldLayout &field, FieldState &state, void *destination,
                          const details::FrameViewColumnSource *source, const details::FrameViewBinding &binding,
                          bool force_copy, allocator memory,
                          util::index<> *group_modified = nullptr) {
        auto &output_modified = state.modified_rows;
        auto mapping_changed = false;
        if (source != nullptr) {
            const auto mapping = column_mapping(source->binding);
            mapping_changed = !valid || state.mapping != mapping;
            state.mapping = mapping;
            if (mapping_changed || (source->modified && source->change_time != source->last_updated)) {
                binding.rows.each([&](row_id_t id) {
                    if (!added_rows.contains(id))
                        output_modified.set(id, memory.memory_resource());
                });
            } else if (source->modified && source->change_time == source->last_updated &&
                       source->modified_rows != nullptr) {
                for (auto id : *source->modified_rows)
                    if (binding.rows.has(id) && !added_rows.contains(id))
                        output_modified.set(id, memory.memory_resource());
            }
        }
        for (const auto id : output_modified) {
            if constexpr (Grouped) {
                if (!binding.rows.has(id)) {
                    output_modified.reset(id);
                    continue;
                }
            }
            if (!changed_rows.contains(id))
                changed_rows.set(id, memory.memory_resource());
            if constexpr (Grouped) {
                if (!group_modified->contains(id))
                    group_modified->set(id, memory.memory_resource());
            }
        }
        if (source != nullptr && (force_copy || mapping_changed)) {
            source->binding.copy_column_storage(destination, source->binding.payload);
            field.bind_identity(destination, row_identity);
        }
        field.update_view_metadata(destination, binding.rows, std::addressof(added_rows),
                                   std::addressof(output_modified), std::addressof(removed_rows), delta_time,
                                   cycle_start_domain);
        return mapping_changed || !output_modified.empty() || binding.membership_changed;
    }

    struct ProjectionOperation {};

    bool bind_projection(const FrameReadStorage &input, std::span<const std::size_t> source_indices,
                         EvaluationTime time, allocator memory) {
        clear_assigned_fields(memory);
        return bind_impl(input, source_indices, false, std::span<const row_id_t>{}, ProjectionOperation{}, time, memory,
                         {});
    }

    template <std::ranges::input_range ChangedRows = std::span<const row_id_t>, typename Evaluator>
    bool bind_filter(const FrameReadStorage &input, std::span<const std::size_t> source_indices,
                     bool rebuild_predicate, const ChangedRows &changed_predicate_rows,
                     Evaluator &&evaluator, EvaluationTime time, allocator memory) {
        clear_assigned_fields(memory);
        return bind_impl(input, source_indices, rebuild_predicate, changed_predicate_rows,
                         std::forward<Evaluator>(evaluator), time, memory, {});
    }

    bool bind_columns(const FrameReadStorage &input, const TimeSeriesInputData &assigned,
                      std::span<details::FrameViewColumnInput> assigned_inputs, EvaluationTime time,
                      allocator memory) {
        if (input.schema == nullptr)
            throw std::logic_error{"TSF view has no resolved source schema"};
        const auto &bundle_schema = static_cast<const TimeSeriesBundleType &>(assigned.runtime_type().type());
        prepare_assigned_fields(input, bundle_schema, memory);
        for (auto index = std::size_t{}; index != layout->fields.size(); ++index) {
            const auto &mapping = assigned_fields[index];
            if (mapping.assigned_index == AssignedFieldMapping::no_index)
                continue;
            const auto item = assigned.runtime_type().item(assigned.data(),
                                                           static_cast<item_id_t>(mapping.assigned_index));
            const auto modified = assigned.modified() && assigned.runtime_type().item_updated(
                                                               assigned.last_updated_ref(), assigned.data(),
                                                               static_cast<item_id_t>(mapping.assigned_index));
            const auto column = TimeSeriesInputData{item.runtime_type, item.last_updated, item.value, modified};
            mapping.read(column, assigned_inputs[mapping.assigned_index]);
        }

        return bind_impl(input, {}, false, std::span<const row_id_t>{}, ProjectionOperation{}, time, memory,
                         assigned_inputs);
    }

    template <std::ranges::input_range ChangedRows = std::span<const row_id_t>, typename Evaluator>
    bool bind_impl(const FrameReadStorage &input, std::span<const std::size_t> source_indices,
                   bool rebuild_requested_predicate, const ChangedRows &changed_predicate_rows,
                   Evaluator &&evaluator, EvaluationTime time, allocator memory,
                   std::span<const details::FrameViewColumnInput> assigned_inputs) {
        constexpr auto filtering = !std::is_same_v<std::remove_cvref_t<Evaluator>, ProjectionOperation>;
        const auto with_columns = !assigned_fields.empty();
        if (layout == nullptr || input.schema == nullptr)
            throw std::logic_error{"TSF view has no resolved schema layout"};
        if (valid && filtering != this->filtering)
            throw std::logic_error{"a TSF view output cannot switch between projection and filtering"};
        if (!source_indices.empty() && source_indices.size() != layout->fields.size())
            throw std::invalid_argument{"frame view column count does not match its output schema"};
        const auto source_index = [&](std::size_t index) {
            if (with_columns)
                return assigned_fields[static_cast<util::contiguous_bunch<AssignedFieldMapping>::size_type>(index)]
                    .source_index;
            return source_field_index(input, source_indices, index);
        };
        const auto assigned_index = [&](std::size_t index) {
            return with_columns
                       ? assigned_fields[static_cast<util::contiguous_bunch<AssignedFieldMapping>::size_type>(index)]
                             .assigned_index
                       : AssignedFieldMapping::no_index;
        };
        validate_key_mapping(input, source_indices);
        const auto previous = previous_rows.source();
        const auto row_domain_changed = valid && previous.identity != input.rows.identity;
        const auto row_set_rebound = !valid || previous.context != input.rows.context;
        const auto input_delta_current = input.modified && input.change_time == input.last_updated;
        const auto source_has_changed_column_metadata = input.changed_columns_context != nullptr &&
                                                        input.column_changed != nullptr;
        const auto complete_changed_column_metadata = source_has_changed_column_metadata &&
                                                       input.for_each_changed_column != nullptr;
        const auto input_rows_changed = input_delta_current &&
                                        ((input.added != nullptr && !input.added->empty()) ||
                                         (input.removed != nullptr && !input.removed->empty()));
        const auto refresh_all_bindings = !valid || bound_source_schema != input.schema ||
                                          bound_source_runtime != input.source_runtime ||
                                          bound_source_owner != input.source_owner || row_domain_changed ||
                                          row_set_rebound || !complete_changed_column_metadata ||
                                          (input.modified && !input_delta_current);
        const auto refresh_binding = [&](std::size_t index, std::size_t source_column,
                                         std::size_t assigned_column) {
            const auto &state = field_state(this, index);
            const auto assigned_changed = assigned_column != AssignedFieldMapping::no_index &&
                                          assigned_inputs[assigned_column].modified;
            const auto source_changed = input.modified && assigned_column == AssignedFieldMapping::no_index &&
                                        source_has_changed_column_metadata &&
                                        input.has_changed_column(source_column);
            return refresh_all_bindings || input_rows_changed || state.source_index != source_column ||
                   state.assigned_index != assigned_column || assigned_changed || source_changed;
        };
        for (std::size_t index = 0; index != layout->fields.size(); ++index) {
            if (is_computed(index))
                continue;
            const auto source_column = source_index(index);
            const auto assigned_column = assigned_index(index);
            if (!refresh_binding(index, source_column, assigned_column))
                continue;
            const auto assigned = assigned_column != AssignedFieldMapping::no_index;
            const auto &field = layout->fields[index].column;
            if (field.structure != nullptr) {
                static_cast<details::FrameFieldStorage *>(native_field(this, index))->validate_view(
                    input.field(source_column), input, *this, refresh_all_bindings || input_rows_changed);
                continue;
            }
            const auto binding = assigned ? assigned_inputs[assigned_column].binding : input.column(source_column);
            const auto &state = field_state(this, index);
            validate_column_binding(field, state, binding, input, assigned,
                                    refresh_all_bindings || state.source_index != source_column ||
                                        state.assigned_index != assigned_column);
        }
        if (row_domain_changed)
            clear_computed_fields(memory);

        const auto new_cycle = !cycle_started || delta_time != time;
        if (new_cycle)
            begin_cycle(time, memory);
        row_identity.keys = layout->key_fields.empty() || input.row_identity == nullptr
                                ? RowKeySource{} : input.row_identity->keys;
        if (row_identity.keys.owner != nullptr)
            row_identity.keys.layout = layout->key_layout;
        const auto rebuild_predicate = filtering &&
                                       (rebuild_requested_predicate || !valid || row_set_rebound ||
                                        row_domain_changed || (input.modified && !input_delta_current));
        auto selected_order_dirty = filtering &&
                                    (!valid || row_set_rebound || row_domain_changed ||
                                     (input.modified && !input_delta_current));
        predicate_rows.clear();

        const auto clear_modified = [&](row_id_t id) {
            for (std::size_t index = 0; index != layout->fields.size(); ++index)
                field_state(this, index).modified_rows.reset(id);
        };
        const auto remove_filter_row = [&](row_id_t id, const void *domain) {
            if (!selected_rows.exclude(id))
                return;
            selected_order_dirty = true;
            remove_computed_row(id, memory);
            record_removed_row(id, domain, memory);
            changed_rows.reset(id);
            clear_modified(id);
        };
        const auto add_filter_row = [&](row_id_t id, const void *domain) {
            if (!selected_rows.include(id, memory))
                return;
            selected_order_dirty = true;
            add_computed_row(id, memory);
            record_added_row(id, domain, memory);
            changed_rows.set(id, memory.memory_resource());
        };
        const auto remove_projection_row = [&](row_id_t id, const void *domain) {
            remove_computed_row(id, memory);
            record_removed_row(id, domain, memory);
            changed_rows.reset(id);
            clear_modified(id);
        };
        const auto add_projection_row = [&](row_id_t id, const void *domain) {
            add_computed_row(id, memory);
            record_added_row(id, domain, memory);
            changed_rows.set(id, memory.memory_resource());
        };

        if (row_domain_changed) {
            if (filtering) {
                selected_rows.for_each_selected(
                    [&](row_id_t id) { remove_filter_row(id, previous.identity); });
                selected_rows.clear();
            } else {
                previous_rows.for_each_selected(
                    [&](row_id_t id) { remove_projection_row(id, previous.identity); });
            }
            added_rows.clear();
            previous_rows.clear();
            input.rows.each([&](row_id_t id) {
                previous_rows.include(id, memory);
                if (!filtering)
                    add_projection_row(id, input.rows.identity);
            });
        } else if (row_set_rebound || (input.modified && !input_delta_current)) {
            previous_rows.for_each_selected([&](row_id_t id) {
                if (!input.rows.has(id))
                    predicate_rows.set(id, memory.memory_resource());
            });
            for (auto id : predicate_rows) {
                if (filtering)
                    remove_filter_row(id, input.rows.identity);
                else
                    remove_projection_row(id, input.rows.identity);
                previous_rows.exclude(id);
            }
            predicate_rows.clear();
            input.rows.each([&](row_id_t id) {
                if (!previous_rows.contains(id) && !filtering)
                    add_projection_row(id, input.rows.identity);
                previous_rows.include(id, memory);
            });
        } else if (input_delta_current) {
            if (input.removed != nullptr)
                for (auto id : *input.removed)
                    if (!input.rows.has(id) && previous_rows.contains(id)) {
                        if (filtering)
                            remove_filter_row(id, input.rows.identity);
                        else
                            remove_projection_row(id, input.rows.identity);
                        previous_rows.exclude(id);
                    }
            if (input.added != nullptr)
                for (auto id : *input.added)
                    if (input.rows.has(id) && !previous_rows.contains(id)) {
                        if (filtering && !rebuild_predicate)
                            predicate_rows.set(id, memory.memory_resource());
                        else if (!filtering)
                            add_projection_row(id, input.rows.identity);
                        previous_rows.include(id, memory);
                    }
        }

        if constexpr (filtering) {
            if (!rebuild_predicate)
                for (const auto id : changed_predicate_rows)
                    if (input.rows.has(id))
                        predicate_rows.set(id, memory.memory_resource());

            selected_rows.bind(input.rows);
            const auto consume_batch = [&](std::span<const row_id_t> ids, const ColumnBatch<bool> &values) {
                for (auto position = std::size_t{}; position != ids.size(); ++position) {
                    if (values.is_valid(position) && values.value_at(position))
                        add_filter_row(ids[position], input.rows.identity);
                    else
                        remove_filter_row(ids[position], input.rows.identity);
                }
            };
            if (rebuild_predicate && input.rows.count() != 0)
                std::invoke(evaluator, input.rows, consume_batch);
            else if (!predicate_rows.empty())
                std::invoke(evaluator, requested_predicate_rows(input.rows), consume_batch);
            if (selected_order_dirty)
                rebuild_selected_order(input.rows, memory);
        }
        previous_rows.bind(input.rows);
        source_rows = input.rows;
        this->filtering = filtering;

        const auto row_binding = details::FrameViewBinding{
            .rows = filtering ? filter_rows() : input.rows,
            .membership_changed = !added_rows.empty() || !removed_rows.empty()};
        auto any_change = !valid || row_domain_changed || row_binding.membership_changed;
        for (std::size_t index = 0; index != layout->fields.size(); ++index) {
            auto &state = field_state(this, index);
            auto &output_modified = state.modified_rows;
            if (is_computed(index)) {
                if (layout->fields[index].column.structure != nullptr) {
                    auto &group = *static_cast<details::FrameFieldStorage *>(native_field(this, index));
                    if (!valid)
                        group.initialize_valid(time, memory);
                    if (!valid || row_domain_changed || row_set_rebound || row_binding.membership_changed)
                        group.bind_computed(*this);
                    if (!valid || row_domain_changed || row_binding.membership_changed) {
                        changed_columns.set(index, memory.memory_resource());
                        child_state(this, index).publish(time);
                        any_change = true;
                    }
                    continue;
                }
                const auto *native_modified = layout->fields[index].column.modified(native_field(this, index));
                if (!valid) {
                    layout->fields[index].column.bind_computed_storage(
                        column_storage(this, index), native_field(this, index), computed_rows(this)->slots(), row_binding.rows,
                        std::addressof(added_rows), native_modified, std::addressof(removed_rows), time,
                        cycle_start_domain);
                    layout->fields[index].column.bind_identity(column_storage(this, index), row_identity);
                }
                if (!new_cycle && changed_columns.contains(index))
                    for (auto id : *native_modified)
                        if (!changed_rows.contains(id))
                            changed_rows.set(id, memory.memory_resource());
                if (!valid || row_domain_changed || (!new_cycle && !native_modified->empty()) ||
                    row_binding.membership_changed) {
                    changed_columns.set(index, memory.memory_resource());
                    child_state(this, index).publish(time);
                    any_change = true;
                }
                if (!valid || row_domain_changed || row_set_rebound || row_binding.membership_changed ||
                    !native_modified->empty())
                    layout->fields[index].column.update_view_metadata(
                        column_storage(this, index), row_binding.rows, std::addressof(added_rows), native_modified,
                        std::addressof(removed_rows), time, cycle_start_domain);
                continue;
            }
            const auto source_column = source_index(index);
            const auto assigned_column = assigned_index(index);
            const auto mapping_index_changed = state.source_index != source_column ||
                                               state.assigned_index != assigned_column;
            const auto should_refresh_binding = refresh_binding(index, source_column, assigned_column);
            if (!should_refresh_binding && !row_binding.membership_changed)
                continue;
            if (layout->fields[index].column.structure != nullptr) {
                const auto changed = static_cast<details::FrameFieldStorage *>(native_field(this, index))->bind_view(
                    input.field(source_column), input, *this, row_binding, output_modified,
                    refresh_all_bindings || mapping_index_changed,
                    row_binding.membership_changed || input_rows_changed, time, memory);
                state.source_index = source_column;
                state.assigned_index = assigned_column;
                if (changed) {
                    changed_columns.set(index, memory.memory_resource());
                    child_state(this, index).publish(time);
                    any_change = true;
                }
                continue;
            }
            const auto assigned = assigned_column != AssignedFieldMapping::no_index;
            const auto binding = should_refresh_binding
                                     ? (assigned ? assigned_inputs[assigned_column].binding : input.column(source_column))
                                     : FrameColumnReadBinding{};
            const auto *source_modified = assigned ? assigned_inputs[assigned_column].modified_rows
                                                   : (input_delta_current ? input.modified_at(source_column) : nullptr);
            const auto source_modified_tick = assigned ? assigned_inputs[assigned_column].modified : input.modified;
            const auto source_delta_time = assigned ? assigned_inputs[assigned_column].change_time : input.change_time;
            const auto source_last_updated = assigned ? assigned_inputs[assigned_column].last_updated : input.last_updated;
            const auto source_column_changed = assigned || !source_has_changed_column_metadata ||
                                               input.has_changed_column(source_column);
            const auto source = details::FrameViewColumnSource{
                .binding = binding, .modified_rows = source_column_changed ? source_modified : nullptr,
                .modified = source_modified_tick, .last_updated = source_last_updated, .change_time = source_delta_time};
            if (bind_column_view(layout->fields[index].column, state, column_storage(this, index),
                                 should_refresh_binding ? &source : nullptr, row_binding,
                                 refresh_all_bindings || mapping_index_changed, memory)) {
                changed_columns.set(index, memory.memory_resource());
                child_state(this, index).publish(time);
                any_change = true;
            }
            state.source_index = source_column;
            state.assigned_index = assigned_column;
        }

        valid = true;
        bound_source_schema = input.schema;
        bound_source_runtime = input.source_runtime;
        bound_source_owner = input.source_owner;
        return any_change;
    }

    void invalidate(EvaluationTime time, allocator memory) {
        if (valid) {
            const auto &output_rows = filtering ? selected_rows : previous_rows;
            const auto new_cycle = !cycle_started || time != delta_time;
            if (new_cycle || source_rows.identity == cycle_start_domain) {
                auto extent = removed_rows.size();
                output_rows.for_each_selected([&](row_id_t id) {
                    extent = std::max(extent, static_cast<util::index<>::size_type>(id + 1));
                });
                removed_rows.grow(extent, memory.memory_resource());
            }
        }
        begin_cycle(time, memory);
        if (valid) {
            if (source_rows.identity == cycle_start_domain) {
                const auto &output_rows = filtering ? selected_rows : previous_rows;
                output_rows.for_each_selected([&](row_id_t id) {
                    if (!added_rows.contains(id))
                        removed_rows.set(id, memory.memory_resource());
                });
            }
            added_rows.clear();
        }
        clear_assigned_fields(memory);
        clear_computed_fields(memory);
        previous_rows.clear();
        previous_rows.bind({});
        selected_rows.clear();
        selected_rows.bind({});
        clear_selected_order();
        source_rows = {};
        row_identity.keys = {};
        changed_rows.clear();
        predicate_rows.clear();
        changed_columns.clear();
        for (std::size_t index = 0; index != layout->fields.size(); ++index) {
            auto &field = field_state(this, index);
            field.modified_rows.clear();
            field.mapping = {};
            field.source_index = std::numeric_limits<std::size_t>::max();
            field.assigned_index = AssignedFieldMapping::no_index;
            if (is_computed(index) && layout->fields[index].column.structure != nullptr) {
                auto &group = *static_cast<details::FrameFieldStorage *>(native_field(this, index));
                group.reset(child_state(this, index), time, memory);
                group.bind_computed(*this);
            } else if (is_computed(index)) {
                layout->fields[index].column.reset(native_field(this, index));
                layout->fields[index].column.update_view_metadata(
                    column_storage(this, index), {}, std::addressof(added_rows),
                    layout->fields[index].column.modified(native_field(this, index)),
                    std::addressof(removed_rows), time, cycle_start_domain);
            } else {
                const auto &column = layout->fields[index].column;
                if (column.structure != nullptr)
                    static_cast<details::FrameFieldStorage *>(native_field(this, index))->invalidate_view(
                        *this, time, memory);
                else
                    column.invalidate_view_storage(
                        column_storage(this, index), std::addressof(added_rows), std::addressof(field.modified_rows),
                        std::addressof(removed_rows), time, cycle_start_domain);
            }
        }
        bound_source_schema = nullptr;
        bound_source_runtime = nullptr;
        bound_source_owner = nullptr;
        valid = false;
    }

    void release(allocator memory) noexcept {
        clear_assigned_fields(memory);
        previous_rows.release(memory);
        selected_rows.release(memory);
        clear_selected_order();
        release_selected_order(memory);
        added_rows.release(memory.memory_resource());
        removed_rows.release(memory.memory_resource());
        changed_rows.release(memory.memory_resource());
        predicate_rows.release(memory.memory_resource());
        changed_columns.release(memory.memory_resource());
        for (std::size_t index = 0; index != layout->fields.size(); ++index) {
            auto &field = field_state(this, index);
            field.modified_rows.release(memory.memory_resource());
            field.mapping = {};
            field.source_index = std::numeric_limits<std::size_t>::max();
            field.assigned_index = AssignedFieldMapping::no_index;
            if (is_computed(index) && layout->fields[index].column.structure == nullptr)
                layout->fields[index].column.release(native_field(this, index), memory);
        }
        if (layout->has_computed_fields)
            computed_rows(this)->release(memory);
        source_rows = {};
        bound_source_schema = nullptr;
        bound_source_runtime = nullptr;
        bound_source_owner = nullptr;
        delta_time = MIN_DT;
        cycle_start_domain = nullptr;
        cycle_started = false;
        valid = false;
    }

    void clear_computed_fields(allocator memory) noexcept {
        if (!layout->has_computed_fields)
            return;
        auto &rows = computed_rows(this)->slots();
        auto slot_iterator = rows.live_slots().begin();
        while (slot_iterator != rows.live_slots().end()) {
            const auto slot = *slot_iterator;
            ++slot_iterator;
            const auto id = rows.id_at_slot(slot);
            for (std::size_t index = 0; index != layout->fields.size(); ++index)
                if (is_computed(index))
                    layout->fields[index].column.erase(native_field(this, index), slot, id, memory);
            rows.erase(id);
        }
    }

    void remove_computed_row(row_id_t id, allocator memory) {
        if (!layout->has_computed_fields)
            return;
        auto &rows = computed_rows(this)->slots();
        if (!rows.contains(id))
            return;
        const auto slot = rows.slot_of(id);
        for (std::size_t index = 0; index != layout->fields.size(); ++index)
            if (is_computed(index))
                layout->fields[index].column.erase(native_field(this, index), slot, id, memory);
        rows.erase(id);
    }

    void add_computed_row(row_id_t id, allocator memory) {
        if (!layout->has_computed_fields)
            return;
        auto &rows = computed_rows(this)->slots();
        if (!rows.contains(id))
            rows.insert(id, memory);
    }
};

namespace details {
FrameCopy prepare_frame_copy(OutputState &output, std::span<const FrameReadStorage> inputs,
                             std::span<const FrameColumnCopy> columns, const NativeFrameLayout &layout);
FrameCopy prepare_frame_copy(OutputState &output, std::span<const FrameReadStorage> inputs,
                             std::span<const FrameColumnCopy> columns, const RuntimeFrameViewLayout &layout);
} // namespace details

namespace details {

// Borrows invocation scratch and source frame storage for batch transfers within one invocation.
struct FrameCopyPlan {
    struct RowMask {
        std::array<std::uint64_t, 4> words{};

        void add_selection(BatchSelection selection, std::size_t first, std::size_t count) noexcept {
            assert(count <= words.size() * 64);
            for (auto position = std::size_t{}; position < count; position += 64) {
                const auto bits = static_cast<std::uint32_t>(std::min<std::size_t>(64, count - position));
                words[position / 64] |= selection.read_bits(first + position, bits);
            }
        }

        void add_completed(std::optional<std::span<const std::size_t>> selected, std::size_t completed) noexcept {
            if (selected) {
                for (const auto position : selected->first(completed))
                    words[position / 64] |= std::uint64_t{1} << (position % 64);
                return;
            }
            add_selection({}, 0, completed);
        }

        bool empty() const noexcept {
            return std::ranges::all_of(words, [](auto word) { return word == 0; });
        }

        template <typename Function> void for_each_set(Function &&function) const {
            for (auto word_index = std::size_t{}; word_index != words.size(); ++word_index) {
                auto selected = words[word_index];
                while (selected != 0) {
                    const auto position = word_index * 64 + std::countr_zero(selected);
                    std::invoke(function, position);
                    selected &= selected - 1;
                }
            }
        }
    };

    FrameCopyPlan(const FrameCopyPlan &) = delete;
    FrameCopyPlan &operator=(const FrameCopyPlan &) = delete;
    FrameCopyPlan(FrameCopyPlan &&other) noexcept
        : computed{std::exchange(other.computed, false)},
          columns{std::exchange(other.columns, std::span<FrameCopyColumnState>{})},
          owners{std::exchange(other.owners, std::span<FrameCopyOwner>{})},
          completed_write{std::exchange(other.completed_write, false)} {}
    FrameCopyPlan &operator=(FrameCopyPlan &&) = delete;

    FrameCopyPlan(bool computed, std::span<FrameCopyColumnState> columns,
                  std::span<FrameCopyOwner> owners) noexcept
        : computed{computed}, columns{columns}, owners{owners} {}

    void map_source_slots(FrameCopyBlock block, std::size_t first, std::size_t count) const {
        for (auto &owner : owners) {
            assert(owner.input < block.rows.size());
            const auto input_rows = block.rows[owner.input];
            assert(input_rows.size() >= first + count);
            for (auto position = std::size_t{}; position != count; ++position) {
                const auto id = input_rows[first + position];
                owner.slots[position] = id != no_row && owner.physical_rows->contains(id)
                                            ? owner.physical_rows->slot_of(id)
                                            : no_row;
            }
        }
    }

    void reset_completed_columns() const noexcept {
        for (const auto &column : columns)
            column.completed_write = false;
    }

    RowMask selected_rows(FrameCopyBlock block, std::size_t first, std::size_t count) const {
        auto selected = RowMask{};
        if (block.selections.empty()) {
            selected.add_selection({}, 0, count);
            return selected;
        }

        assert(block.selections.size() == columns.size());
        for (const auto selection : block.selections) {
            selected.add_selection(selection, first, count);
            if (selection.words == nullptr)
                return selected;
        }
        return selected;
    }

    std::optional<std::span<const std::size_t>> selected_positions(FrameCopyBlock block, std::size_t column,
                                                                   std::size_t first, std::size_t count) const {
        if (block.selections.empty())
            return std::nullopt;
        assert(block.selections.size() == columns.size());
        const auto selection = block.selections[column];
        if (selection.words == nullptr)
            return std::nullopt;
        auto selected = std::size_t{};
        for (auto position = std::size_t{}; position < count; position += 64) {
            const auto bits = static_cast<std::uint32_t>(std::min<std::size_t>(64, count - position));
            auto selected_bits = selection.read_bits(first + position, bits);
            while (selected_bits != 0) {
                const auto selected_position = position + std::countr_zero(selected_bits);
                positions[selected++] = selected_position;
                selected_bits &= selected_bits - 1;
            }
        }
        if (selected == count)
            return std::nullopt;
        return std::span<const std::size_t>{positions}.first(selected);
    }

    template <typename Function> void for_each_completed_column(Function &&function) const {
        for (const auto &column : columns)
            if (column.completed_write)
                std::invoke(function, static_cast<std::size_t>(column.column));
    }

    bool computed{};
    std::span<FrameCopyColumnState> columns;
    std::span<FrameCopyOwner> owners;
    mutable std::array<std::size_t, 256> positions;
    mutable bool completed_write{};
};

} // namespace details

// Borrows one plan and ties it to the output and node invocation that prepared it.
class FrameCopy {
  public:
    FrameCopy(const FrameCopy &) = delete;
    FrameCopy &operator=(const FrameCopy &) = delete;
    FrameCopy(FrameCopy &&other) noexcept
        : output_{std::exchange(other.output_, nullptr)}, plan_{std::move(other.plan_)} {}
    FrameCopy &operator=(FrameCopy &&) = delete;

    bool bound_to(const OutputState &output) const noexcept { return output_ == std::addressof(output); }
    bool has_completed_write() const noexcept { return plan_.completed_write; }
    template <typename Function> void for_each_completed_column(Function &&function) const {
        plan_.for_each_completed_column(std::forward<Function>(function));
    }

  private:
    friend class NativeFrameStorage;
    friend class RuntimeFrameViewOutputStorage;
    friend FrameCopy details::prepare_frame_copy(OutputState &, std::span<const FrameReadStorage>,
                                                  std::span<const FrameColumnCopy>,
                                                  const details::NativeFrameLayout &);
    friend FrameCopy details::prepare_frame_copy(OutputState &, std::span<const FrameReadStorage>,
                                                  std::span<const FrameColumnCopy>,
                                                  const RuntimeFrameViewLayout &);

    FrameCopy(OutputState &output, details::FrameCopyPlan plan) noexcept
        : output_{std::addressof(output)}, plan_{std::move(plan)} {}

    OutputState *output_{};
    details::FrameCopyPlan plan_;
};

inline bool NativeFrameStorage::add_copy_batch(const FrameCopy &copy, FrameCopyBlock block,
                                               std::span<row_id_t> ids, EvaluationTime time, allocator memory) {
    return add_copy_batch(copy.plan_, block, ids, time, memory);
}

inline bool NativeFrameStorage::add_copy_batch(const details::FrameCopyPlan &copy, FrameCopyBlock block,
                                               std::span<row_id_t> ids, EvaluationTime time, allocator memory) {
    assert(!copy.computed);
    assert(copy.columns.size() == layout_->fields.size());
    for (std::size_t column = 0; column != copy.columns.size(); ++column) {
        assert(copy.columns[column].column < layout_->fields.size());
        for (auto previous = std::size_t{}; previous != column; ++previous)
            assert(copy.columns[previous].column != copy.columns[column].column);
    }
    if (!block.selections.empty()) {
        assert(block.selections.size() == copy.columns.size());
        for (const auto selection : block.selections)
            for (auto position = std::size_t{}; position != ids.size(); ++position)
                assert(selection.contains(position));
    }
    if (ids.empty())
        return false;

    return add_batch_impl(ids, time, memory,
                          [&](std::size_t first, std::span<const row_id_t> destination_slots,
                              std::size_t count) {
        copy.map_source_slots(block, first, count);
        for (std::size_t index = 0; index != copy.columns.size(); ++index) {
            const auto &column = copy.columns[index];
            column.layout->add_copy_batch(native_field(column.column), destination_slots, column.source_readers,
                                          column.sources.size(), memory);
        }
    });
}

inline bool NativeFrameStorage::set_copy_batch(const FrameCopy &copy, FrameCopyBlock block,
                                               std::span<const row_id_t> ids, EvaluationTime time,
                                               allocator memory) {
    return set_copy_batch(copy.plan_, block, ids, time, memory);
}

inline bool NativeFrameStorage::set_copy_batch(const details::FrameCopyPlan &copy, FrameCopyBlock block,
                                               std::span<const row_id_t> ids, EvaluationTime time,
                                               allocator memory) {
    assert(!copy.computed);
    copy.completed_write = false;
    if (ids.empty() || copy.columns.empty())
        return false;

    auto row_extent = row_id_t{};
    auto has_selected_positions = false;
    for (const auto id : ids)
        if (!rows_.contains(id))
            throw std::out_of_range{"frame row ID"};

    for (auto first = std::size_t{}; first != ids.size();) {
        const auto count = std::min<std::size_t>(256, ids.size() - first);
        const auto selected_rows = copy.selected_rows(block, first, count);
        if (selected_rows.empty()) {
            first += count;
            continue;
        }
        has_selected_positions = true;
        selected_rows.for_each_set([&](std::size_t position) {
            row_extent = std::max(row_extent, static_cast<row_id_t>(ids[first + position] + 1));
        });
        first += count;
    }
    if (!has_selected_positions)
        return false;

    const auto has_key_column = std::ranges::any_of(copy.columns, [&](const auto &column) {
        return std::ranges::find(layout_->key_fields, column.column) != layout_->key_fields.end();
    });
    std::array<row_id_t, 256> local_slots;
    if (has_key_column) {
        for (auto first = std::size_t{}; first != ids.size();) {
            const auto count = std::min(local_slots.size(), ids.size() - first);
            const auto batch_ids = ids.subspan(first, count);
            copy.map_source_slots(block, first, count);

            for (std::size_t column_index = 0; column_index != copy.columns.size(); ++column_index) {
                const auto &column = copy.columns[column_index];
                if (std::ranges::find(layout_->key_fields, column.column) == layout_->key_fields.end())
                    continue;
                const auto selected = copy.selected_positions(block, column_index, first, count);
                if (selected && selected->empty())
                    continue;
                if (!column.layout->equal_copy_key_batch(native_field(column.column), rows_, batch_ids,
                                                         column.source_readers, column.sources.size(), selected))
                    throw std::invalid_argument{"frame key columns are immutable"};
            }
            first += count;
        }
    }

    reserve_changed_columns(memory);
    changed_.grow(row_extent, memory.memory_resource());
    begin_cycle(time, memory);
    auto changed = false;
    try {
        for (auto first = std::size_t{}; first != ids.size();) {
            const auto count = std::min(local_slots.size(), ids.size() - first);
            const auto batch_ids = ids.subspan(first, count);
            auto slots = std::span<row_id_t>{local_slots}.first(count);
            for (auto position = std::size_t{}; position != count; ++position)
                slots[position] = rows_.slot_of(batch_ids[position]);
            copy.map_source_slots(block, first, count);

            auto completed_rows = details::FrameCopyPlan::RowMask{};
            auto record_completed_rows = util::scope_exit{[&]() noexcept {
                completed_rows.for_each_set([&](std::size_t position) {
                    changed_.set(batch_ids[position], memory.memory_resource());
                });
            }};

            for (std::size_t column_index = 0; column_index != copy.columns.size(); ++column_index) {
                const auto &column = copy.columns[column_index];
                const auto selected = copy.selected_positions(block, column_index, first, count);
                if (selected && selected->empty())
                    continue;
                auto completed = std::size_t{};
                auto record_completed = util::scope_exit{[&]() noexcept {
                    if (completed == 0)
                        return;
                    copy.completed_write = true;
                    changed = true;
                    completed_rows.add_completed(selected, completed);
                    changed_columns_.set(static_cast<util::index<>::size_type>(column.column),
                                         memory.memory_resource());
                }};
                column.layout->set_copy_batch(native_field(column.column), rows_.added(), batch_ids, slots,
                                              column.source_readers, column.sources.size(), selected, completed,
                                              memory);
            }
            first += count;
        }
    } catch (...) {
        if (copy.completed_write) {
            for (const auto index : changed_columns_)
                publish_column(index, time, memory);
            mark_valid();
        }
        throw;
    }

    if (!changed)
        return false;
    for (const auto index : changed_columns_)
        publish_column(index, time, memory);
    mark_valid();
    return true;
}

inline bool RuntimeFrameViewOutputStorage::set_computed_copy_batch(const FrameCopy &copy, FrameCopyBlock block,
                                                                   std::span<const row_id_t> ids,
                                                                   EvaluationTime time, allocator memory) {
    return set_computed_copy_batch(copy.plan_, block, ids, time, memory);
}

inline bool RuntimeFrameViewOutputStorage::set_computed_copy_batch(const details::FrameCopyPlan &copy,
                                                                   FrameCopyBlock block,
                                                                   std::span<const row_id_t> ids,
                                                                   EvaluationTime time, allocator memory) {
    assert(copy.computed);
    copy.completed_write = false;
    copy.reset_completed_columns();
    if (ids.empty() || copy.columns.empty())
        return false;
    if (!valid)
        throw std::out_of_range{"computed frame batch row ID"};

    const auto is_added_in_cycle = [&](row_id_t id) {
        return cycle_started && time == delta_time && added_rows.contains(id);
    };
    const auto rows = output_rows();
    auto modified_extent = row_id_t{};
    auto has_selected_positions = false;
    for (auto first = std::size_t{}; first != ids.size();) {
        const auto count = std::min<std::size_t>(256, ids.size() - first);
        for (const auto id : ids.subspan(first, count))
            if (!rows.has(id) || !computed_rows(this)->contains(id))
                throw std::out_of_range{"computed frame batch row ID"};
        const auto selected_rows = copy.selected_rows(block, first, count);
        if (selected_rows.empty()) {
            first += count;
            continue;
        }
        has_selected_positions = true;
        selected_rows.for_each_set([&](std::size_t position) {
            const auto id = ids[first + position];
            if (!is_added_in_cycle(id))
                modified_extent = std::max(modified_extent, static_cast<row_id_t>(id + 1));
        });
        first += count;
    }
    if (!has_selected_positions)
        return false;

    auto field_extent = row_id_t{};
    for (const auto &column : copy.columns)
        field_extent = std::max(field_extent, static_cast<row_id_t>(column.column + 1));
    changed_rows.grow(modified_extent, memory.memory_resource());
    changed_columns.grow(field_extent, memory.memory_resource());

    auto local_slots = std::array<row_id_t, 256>{};
    begin_cycle(time, memory);
    auto changed = false;
    try {
        for (auto first = std::size_t{}; first != ids.size();) {
            const auto count = std::min(local_slots.size(), ids.size() - first);
            const auto batch_ids = ids.subspan(first, count);
            auto slots = std::span<row_id_t>{local_slots}.first(count);
            for (auto position = std::size_t{}; position != count; ++position)
                slots[position] = computed_rows(this)->slot_of(batch_ids[position]);
            copy.map_source_slots(block, first, count);

            auto completed_rows = details::FrameCopyPlan::RowMask{};
            auto record_completed_rows = util::scope_exit{[&]() noexcept {
                completed_rows.for_each_set([&](std::size_t position) {
                    const auto id = batch_ids[position];
                    if (!is_added_in_cycle(id))
                        changed_rows.set(id, memory.memory_resource());
                });
            }};

            for (std::size_t column_index = 0; column_index != copy.columns.size(); ++column_index) {
                const auto &column = copy.columns[column_index];
                const auto selected = copy.selected_positions(block, column_index, first, count);
                if (selected && selected->empty())
                    continue;
                auto completed = std::size_t{};
                auto record_completed = util::scope_exit{[&]() noexcept {
                    if (completed == 0)
                        return;
                    copy.completed_write = true;
                    column.completed_write = true;
                    changed = true;
                    completed_rows.add_completed(selected, completed);
                    changed_columns.set(column.column, memory.memory_resource());
                }};
                column.layout->set_copy_batch(native_field(this, column.column), added_rows, batch_ids, slots,
                                              column.source_readers, column.sources.size(), selected, completed,
                                              memory);
            }
            first += count;
        }
    } catch (...) {
        copy.for_each_completed_column([&](std::size_t index) { finish_computed_updates(index, time, true); });
        throw;
    }

    if (!changed)
        return false;
    copy.for_each_completed_column([&](std::size_t index) { finish_computed_updates(index, time, true); });
    return true;
}

namespace details {

template <typename GetField, typename IsWritable>
FrameCopyPlan make_frame_copy_plan(ScratchPad &scratch, bool computed, std::span<const FrameReadStorage> inputs,
                                       std::span<const FrameColumnCopy> specifications,
                                       std::size_t output_field_count, GetField &&get_field,
                                       IsWritable &&is_writable) {
    auto route_count = std::size_t{};
    for (const auto &column : specifications)
        route_count += column.sources.size();

    auto column_index = std::size_t{};
    for (const auto &column : specifications) {
        assert(column.column < output_field_count);
        if (std::invoke(get_field, static_cast<std::size_t>(column.column)).structure != nullptr)
            throw std::invalid_argument{"frame column copy does not support column groups"};
        assert(std::invoke(is_writable, static_cast<std::size_t>(column.column)));
        for (auto previous = std::size_t{}; previous != column_index; ++previous)
            assert(specifications[previous].column != column.column);
        for (std::size_t source_index = 0; source_index != column.sources.size(); ++source_index) {
            const auto source = column.sources[source_index];
            assert(source.input < inputs.size());
            const auto &input = inputs[source.input];
            assert(input.schema != nullptr && source.column < input.schema->field_count());
        }
        ++column_index;
    }

    auto *columns = specifications.empty()
                        ? nullptr
                        : static_cast<FrameCopyColumnState *>(scratch.allocate(
                              specifications.size() * sizeof(FrameCopyColumnState), alignof(FrameCopyColumnState)));
    for (std::size_t index = 0; index != specifications.size(); ++index)
        std::construct_at(columns + index);
    auto *routes = route_count == 0
                       ? nullptr
                       : static_cast<FrameCopyRoute *>(
                             scratch.allocate(route_count * sizeof(FrameCopyRoute), alignof(FrameCopyRoute)));
    auto *route_order = route_count == 0
                            ? nullptr
                            : static_cast<std::size_t *>(
                                  scratch.allocate(route_count * sizeof(std::size_t), alignof(std::size_t)));
    auto route_offset = std::size_t{};
    for (std::size_t index = 0; index != specifications.size(); ++index) {
        const auto &specification = specifications[index];
        auto &destination = columns[index];
        destination.column = specification.column;
        destination.layout = std::addressof(std::invoke(get_field, static_cast<std::size_t>(specification.column)));
        destination.sources = {routes == nullptr ? nullptr : routes + route_offset, specification.sources.size()};

        for (std::size_t source_index = 0; source_index != specification.sources.size(); ++source_index) {
            const auto source = specification.sources[source_index];
            auto *route = std::construct_at(routes + route_offset++);
            route->input = source.input;
            route->column = source.column;
            route_order[route_offset - 1] = route_offset - 1;
        }
    }

    if (route_count != 0) {
        std::sort(route_order, route_order + route_count, [&](std::size_t left, std::size_t right) {
            const auto &left_route = routes[left];
            const auto &right_route = routes[right];
            return left_route.input != right_route.input ? left_route.input < right_route.input
                                                         : left_route.column < right_route.column;
        });

        auto previous_route = static_cast<const FrameCopyRoute *>(nullptr);
        for (auto index = std::size_t{}; index != route_count; ++index) {
            auto &route = routes[route_order[index]];
            const auto &input = inputs[route.input];
            if (!input.valid)
                continue;
            if (previous_route != nullptr && previous_route->input == route.input &&
                previous_route->column == route.column) {
                route = *previous_route;
                continue;
            }
            const auto binding = input.column(route.column);
            if (binding.native == nullptr || binding.physical_rows == nullptr)
                throw std::invalid_argument{"frame copy source column has no native storage"};
            route.cell_type = binding.cell_type;
            route.native = binding.native;
            route.physical_rows = binding.physical_rows;
            previous_route = std::addressof(route);
        }

        std::sort(route_order, route_order + route_count, [&](std::size_t left, std::size_t right) {
            const auto &left_route = routes[left];
            const auto &right_route = routes[right];
            if (left_route.input != right_route.input)
                return left_route.input < right_route.input;
            return std::less<const NativeRowSlots *>{}(left_route.physical_rows, right_route.physical_rows);
        });
    }

    auto owner_count = std::size_t{};
    auto previous_route = static_cast<const FrameCopyRoute *>(nullptr);
    for (auto index = std::size_t{}; index != route_count; ++index) {
        auto &route = routes[route_order[index]];
        if (route.native == nullptr)
            continue;
        if (previous_route == nullptr || previous_route->input != route.input ||
            previous_route->physical_rows != route.physical_rows) {
            ++owner_count;
        }
        route.owner = owner_count - 1;
        previous_route = std::addressof(route);
    }

    auto *owners = owner_count == 0
                       ? nullptr
                       : static_cast<FrameCopyOwner *>(
                             scratch.allocate(owner_count * sizeof(FrameCopyOwner), alignof(FrameCopyOwner)));
    for (std::size_t index = 0; index != owner_count; ++index)
        std::construct_at(owners + index);
    auto result_owners = std::span<FrameCopyOwner>{owners, owner_count};
    for (auto &route : std::span<FrameCopyRoute>{routes, route_count}) {
        if (route.native == nullptr)
            continue;
        result_owners[route.owner].input = route.input;
        result_owners[route.owner].physical_rows = route.physical_rows;
    }

    for (auto &column : std::span<FrameCopyColumnState>{columns, specifications.size()}) {
        if (column.sources.empty())
            continue;
        const auto &field = *column.layout;
        for (const auto &route : column.sources)
            assert(route.native == nullptr || route.cell_type == field.cell_type);
        auto *readers = scratch.allocate(column.sources.size() * field.copy_reader_size,
                                         field.copy_reader_alignment);
        field.initialize_copy_readers(readers, column.sources, result_owners);
        column.source_readers = readers;
    }

    return {computed, {columns, specifications.size()}, result_owners};
}

inline FrameCopyPlan prepare_frame_copy_plan(ScratchPad &scratch, const FrameReadStorage &input,
                                             const NativeFrameLayout &layout) {
    auto inputs = std::span<const FrameReadStorage>{std::addressof(input), 1};
    const auto field_count = layout.fields.size();
    auto *sources = field_count == 0 ? nullptr : static_cast<FrameColumnSource *>(
        scratch.allocate(field_count * sizeof(FrameColumnSource), alignof(FrameColumnSource)));
    auto *columns = field_count == 0 ? nullptr : static_cast<FrameColumnCopy *>(
        scratch.allocate(field_count * sizeof(FrameColumnCopy), alignof(FrameColumnCopy)));
    for (std::size_t index = 0; index != field_count; ++index) {
        std::construct_at(sources + index, FrameColumnSource{0, static_cast<std::uint32_t>(index)});
        std::construct_at(columns + index, FrameColumnCopy{
            static_cast<std::uint32_t>(index), std::span<const FrameColumnSource>{sources + index, 1}});
    }
    return make_frame_copy_plan(scratch, false, inputs, {columns, field_count}, field_count,
                                [&](std::size_t index) -> const NativeFrameFieldLayout & {
                                    return layout.fields[index];
                                },
                                [](std::size_t) { return true; });
}

inline FrameCopy prepare_frame_copy(OutputState &output, std::span<const FrameReadStorage> inputs,
                                    std::span<const FrameColumnCopy> columns, const NativeFrameLayout &layout) {
    auto plan = make_frame_copy_plan(
        output.context().scratch(), false, inputs, columns, layout.fields.size(),
        [&](std::size_t index) -> const NativeFrameFieldLayout & {
            return layout.fields[index];
        }, [](std::size_t) { return true; });
    return FrameCopy{output, std::move(plan)};
}

inline FrameCopy prepare_frame_copy(OutputState &output, std::span<const FrameReadStorage> inputs,
                                    std::span<const FrameColumnCopy> columns, const RuntimeFrameViewLayout &layout) {
    auto plan = make_frame_copy_plan(
        output.context().scratch(), true, inputs, columns, layout.fields.size(),
        [&](std::size_t index) -> const NativeFrameFieldLayout & {
            return layout.fields[index].column;
        }, [&](std::size_t index) { return layout.fields[index].computed; });
    return FrameCopy{output, std::move(plan)};
}

} // namespace details

namespace details {
WiringPoint select_frame_column_reference(WiringPoint source, std::size_t index);
WiringPoint select_frame_field(WiringPoint source, util::symbol name);
} // namespace details

template <typename Cell, template <template <typename, auto...> typename> typename Schema, auto... Properties>
auto select_column(wp<TSF<Schema, Properties...>> source, util::symbol name) {
    return details::select_frame_field(source, name)
        .template as<typename details::FrameFieldDeclaration<Cell>::series_type>();
}

template <typename Cell, template <template <typename, auto...> typename> typename Schema, auto... Properties>
auto select_column(wp<TSF<Schema, Properties...>> source, std::size_t index) {
    const auto *frame_type = dynamic_cast<const frame::FrameSeriesType *>(std::addressof(source.type().dereferenced_type()));
    if (frame_type == nullptr)
        throw std::invalid_argument{"frame column selection requires a frame time series"};
    const auto *schema = dynamic_cast<const hg::Schema *>(std::addressof(frame_type->schema_type()));
    if (schema == nullptr)
        throw std::invalid_argument{"frame column selection requires a resolved frame schema"};
    if (index >= schema->field_count())
        throw WiringError{"frame column selection index is outside the resolved schema"};
    return select_column<Cell>(source, schema->field(index).name);
}

template <typename Cell, template <template <typename, auto...> typename> typename Schema,
          auto... Properties, auto... ReferenceProperties, typename Key>
auto select_column(wp<REF<TSF<Schema, Properties...>, ReferenceProperties...>> source, Key key) {
    return select_column<Cell>(source.template as<TSF<Schema, Properties...>>(), key);
}

template <template <template <typename, auto...> typename> typename Schema, auto... Properties,
          typename... Arguments>
    requires(hg::details::graph_code_argument<Arguments> && ...)
wp<> bind_expression(wp<TSF<Schema, Properties...>> source, const Expression &expression,
                     Arguments &&...arguments) {
    auto bindings = hg::details::make_wiring_arguments(std::forward<Arguments>(arguments)...);
    const auto column_resolver = [source](util::symbol name) {
        return WiringArgument{details::select_frame_field(source, name)};
    };
    return wp<>{details::bind_expression(expression, bindings, column_resolver)};
}

template <template <template <typename, auto...> typename> typename Schema, auto... Properties,
          typename... Bindings>
    requires(hg::details::graph_code_argument<Bindings> && ...)
wp<> bind_expression(wp<TSF<Schema, Properties...>> source, wp<> expression, Bindings &&...bindings) {
    auto arguments = hg::details::make_wiring_arguments(std::forward<Bindings>(bindings)...);
    const auto column_resolver = [source](util::symbol name) {
        return WiringArgument{details::select_frame_field(source, name)};
    };
    return wp<>{details::bind_expression(static_cast<WiringPoint>(expression), arguments, column_resolver)};
}

template <template <template <typename, auto...> typename> typename Schema, auto... Properties,
          typename... Bindings>
    requires(hg::details::graph_code_argument<Bindings> && ...)
auto filter(wp<TSF<Schema, Properties...>> source, const Expression &predicate, Bindings &&...bindings) {
    return operators::filter_(bind_expression(source, predicate, std::forward<Bindings>(bindings)...), source)
        .template as<TSF<Schema>>();
}

template <template <template <typename, auto...> typename> typename Schema, auto... Properties,
          typename Predicate, typename... Bindings>
    requires hg::details::graph_code_argument<Predicate> &&
             (hg::details::graph_code_argument<Bindings> && ...) &&
             (!std::same_as<std::remove_cvref_t<Predicate>, Expression>)
auto filter(wp<TSF<Schema, Properties...>> source, Predicate &&predicate, Bindings &&...bindings) {
    if constexpr (hg::details::wiring_point_argument<Predicate>) {
        const auto point = static_cast<WiringPoint>(predicate);
        if (details::is_mixed_expression_bundle_type(point.type())) {
            return operators::filter_(
                       bind_expression(source, wp<>{point}, std::forward<Bindings>(bindings)...), source)
                .template as<TSF<Schema>>();
        }
    }
    if constexpr (sizeof...(Bindings) != 0)
        throw WiringError{"a bound filter predicate cannot receive expression bindings"};
    return operators::filter_(std::forward<Predicate>(predicate), source).template as<TSF<Schema>>();
}

template <auto... Properties, template <template <typename, auto...> typename> typename Schema>
wp<TSF<RESULT>>
with_columns(wp<TSF<Schema, Properties...>> source, std::span<const WiringArgument> assignments) {
    const auto packed = bundle(assignments);
    return wp<TSF<RESULT>>{operators::with_columns(source, packed)};
}

template <template <template <typename, auto...> typename> typename TargetSchema,
          template <template <typename, auto...> typename> typename SourceSchema, auto... Properties>
wp<TSF<TargetSchema>> with_columns(wp<TSF<SourceSchema, Properties...>> source,
                                   std::span<const WiringArgument> assignments) {
    const auto packed = bundle(assignments);
    return wp<TSF<TargetSchema>>{operators::with_columns[type<TSF<TargetSchema>>](source, packed)};
}

template <typename... Assignments, template <template <typename, auto...> typename> typename Schema,
          auto... Properties>
    requires(hg::details::is_named_bundle_wiring_field<Assignments> && ...)
wp<TSF<RESULT>> with_columns(wp<TSF<Schema, Properties...>> source, Assignments &&...assignments) {
    auto fields = std::array<WiringArgument, sizeof...(Assignments)>{
        WiringArgument{std::forward<Assignments>(assignments)}...};
    return with_columns(source, std::span<const WiringArgument>{fields});
}

template <template <template <typename, auto...> typename> typename TargetSchema,
          template <template <typename, auto...> typename> typename SourceSchema, auto... Properties,
          typename... Assignments>
    requires(hg::details::is_named_bundle_wiring_field<Assignments> && ...)
wp<TSF<TargetSchema>> with_columns(wp<TSF<SourceSchema, Properties...>> source, Assignments &&...assignments) {
    auto fields = std::array<WiringArgument, sizeof...(Assignments)>{
        WiringArgument{std::forward<Assignments>(assignments)}...};
    return with_columns<TargetSchema>(source, std::span<const WiringArgument>{fields});
}

namespace details {

template <typename T>
inline constexpr bool frame_column_name_argument = std::same_as<std::remove_cvref_t<T>, util::symbol> ||
                                                   std::convertible_to<T, std::string_view>;

inline util::symbol frame_column_symbol(util::symbol name) { return name; }

inline util::symbol frame_column_symbol(std::string_view name) { return util::symbol{name}; }

} // namespace details

template <template <template <typename, auto...> typename> typename Schema, auto... Properties>
auto group_by(wp<TSF<Schema, Properties...>> source, std::span<const util::symbol> names) {
    const auto keys = ScalarValue<List<symbol>>{names};
    return wp<GroupByExpression>{operators::group_by(source, std::move(keys))};
}

template <template <template <typename, auto...> typename> typename Schema, auto... Properties>
auto group_by(wp<TSF<Schema, Properties...>> source, std::initializer_list<std::string_view> names) {
    auto symbols = std::vector<util::symbol>{};
    symbols.reserve(names.size());
    for (const auto name : names)
        symbols.emplace_back(name);
    return group_by(source, std::span<const util::symbol>{symbols});
}

template <template <template <typename, auto...> typename> typename Schema, auto... Properties,
          typename... Names>
    requires(sizeof...(Names) != 0 && (details::frame_column_name_argument<Names> && ...))
auto group_by(wp<TSF<Schema, Properties...>> source, Names &&...names) {
    const auto symbols = std::array<util::symbol, sizeof...(Names)>{
        details::frame_column_symbol(std::forward<Names>(names))...};
    return group_by(source, std::span<const util::symbol>{symbols});
}

template <template <template <typename, auto...> typename> typename Schema, auto... Properties, typename Range>
    requires std::ranges::input_range<Range> &&
             details::frame_column_name_argument<std::ranges::range_value_t<Range>> &&
             (!details::frame_column_name_argument<Range>)
auto group_by(wp<TSF<Schema, Properties...>> source, Range &&names) {
    auto symbols = std::vector<util::symbol>{};
    for (auto &&name : names)
        symbols.emplace_back(details::frame_column_symbol(name));
    return group_by(source, std::span<const util::symbol>{symbols});
}

template <template <template <typename, auto...> typename> typename Schema,
          auto... Properties, auto... ReferenceProperties, typename... Names>
auto group_by(wp<REF<TSF<Schema, Properties...>, ReferenceProperties...>> source, Names &&...names) {
    return group_by(source.template as<TSF<Schema, Properties...>>(), std::forward<Names>(names)...);
}

template <typename... Arguments> auto join(Arguments &&...arguments) {
    return wp<TSF<RESULT>>{operators::join(std::forward<Arguments>(arguments)...)};
}

// Join input specifications retain the source and column mappings until consumed during wiring.
template <typename Source, typename... Mappings> auto inner(Source source, Mappings &&...mappings) {
    using namespace hg::literals;
    return bundle("source"_n = source, "mode"_n = "inner", std::forward<Mappings>(mappings)...);
}

template <typename Source, typename... Mappings> auto outer(Source source, Mappings &&...mappings) {
    using namespace hg::literals;
    return bundle("source"_n = source, "mode"_n = "outer", std::forward<Mappings>(mappings)...);
}

template <template <template <typename, auto...> typename> typename Schema, auto... Properties>
auto select(wp<TSF<Schema, Properties...>> source, std::span<const util::symbol> names) {
    auto selections = std::vector<WiringArgument>{};
    selections.reserve(names.size());
    for (const auto name : names) {
        selections.emplace_back(name, details::select_frame_field(source, name));
    }
    const auto packed = bundle(std::span<const WiringArgument>{selections});
    return wp<TSF<RESULT>>{operators::select(source, packed)};
}

template <template <template <typename, auto...> typename> typename Schema, auto... Properties>
auto select(wp<TSF<Schema, Properties...>> source) {
    return select(source, std::span<const util::symbol>{});
}

template <template <template <typename, auto...> typename> typename Schema, auto... Properties>
auto select(wp<TSF<Schema, Properties...>> source, std::initializer_list<std::string_view> names) {
    auto selected = std::vector<util::symbol>{};
    selected.reserve(names.size());
    for (const auto name : names)
        selected.emplace_back(name);
    return select(source, std::span<const util::symbol>{selected});
}

template <template <template <typename, auto...> typename> typename Schema, auto... Properties,
          typename... Arguments>
    requires(sizeof...(Arguments) != 0 &&
             ((details::frame_column_name_argument<Arguments> ||
               hg::details::is_named_bundle_wiring_field<std::remove_cvref_t<Arguments>>) && ...))
auto select(wp<TSF<Schema, Properties...>> source, Arguments &&...arguments) {
    auto selections = std::vector<WiringArgument>{};
    selections.reserve(sizeof...(Arguments));
    const auto append = [&](auto &&argument) {
        if constexpr (details::frame_column_name_argument<decltype(argument)>) {
            const auto name = details::frame_column_symbol(std::forward<decltype(argument)>(argument));
            selections.emplace_back(name, details::select_frame_field(source, name));
        } else {
            selections.emplace_back(std::forward<decltype(argument)>(argument));
        }
    };
    (append(std::forward<Arguments>(arguments)), ...);
    const auto packed = bundle(std::span<const WiringArgument>{selections});
    return wp<TSF<RESULT>>{operators::select(source, packed)};
}

template <template <template <typename, auto...> typename> typename Schema, auto... Properties, typename Range>
    requires std::ranges::input_range<Range> &&
             details::frame_column_name_argument<std::ranges::range_value_t<Range>> &&
             (!details::frame_column_name_argument<Range>)
auto select(wp<TSF<Schema, Properties...>> source, Range &&names) {
    auto selected = std::vector<util::symbol>{};
    for (auto &&name : names)
        selected.emplace_back(details::frame_column_symbol(name));
    return select(source, std::span<const util::symbol>{selected});
}

template <template <template <typename, auto...> typename> typename Schema, auto... Properties>
auto rename(wp<TSF<Schema, Properties...>> source,
            std::span<const std::pair<util::symbol, util::symbol>> mappings) {
    auto fields = std::vector<WiringArgument>{};
    fields.reserve(mappings.size());
    for (const auto &[old_name, new_name] : mappings)
        fields.emplace_back(old_name, new_name);
    const auto packed = bundle(std::span<const WiringArgument>{fields});
    return wp<TSF<RESULT>>{operators::rename(source, packed)};
}

template <template <template <typename, auto...> typename> typename Schema, auto... Properties, typename Range>
    requires std::ranges::input_range<Range> && requires(std::ranges::range_reference_t<Range> mapping) {
        mapping.first;
        mapping.second;
    }
auto rename(wp<TSF<Schema, Properties...>> source, Range &&mappings) {
    auto renamed = std::vector<std::pair<util::symbol, util::symbol>>{};
    for (auto &&mapping : mappings)
        renamed.emplace_back(details::frame_column_symbol(mapping.first),
                             details::frame_column_symbol(mapping.second));
    return rename(source, std::span<const std::pair<util::symbol, util::symbol>>{renamed});
}

template <template <template <typename, auto...> typename> typename Schema, auto... Properties>
auto rename(wp<TSF<Schema, Properties...>> source,
            std::initializer_list<std::pair<std::string_view, std::string_view>> mappings) {
    auto renamed = std::vector<std::pair<util::symbol, util::symbol>>{};
    renamed.reserve(mappings.size());
    for (const auto &[old_name, new_name] : mappings)
        renamed.emplace_back(util::symbol{old_name}, util::symbol{new_name});
    return rename(source, std::span<const std::pair<util::symbol, util::symbol>>{renamed});
}

template <template <template <typename, auto...> typename> typename Schema, auto... Properties>
auto drop(wp<TSF<Schema, Properties...>> source, std::span<const util::symbol> names) {
    auto packed = ScalarValue<List<symbol>>{names};
    return wp<TSF<RESULT>>{operators::drop(source, packed)};
}

template <template <template <typename, auto...> typename> typename Schema, auto... Properties>
auto drop(wp<TSF<Schema, Properties...>> source, std::initializer_list<std::string_view> names) {
    auto removed = std::vector<util::symbol>{};
    removed.reserve(names.size());
    for (const auto name : names)
        removed.emplace_back(name);
    return drop(source, std::span<const util::symbol>{removed});
}

template <template <template <typename, auto...> typename> typename Schema, auto... Properties,
          typename... Names>
    requires(sizeof...(Names) != 0 && (details::frame_column_name_argument<Names> && ...))
auto drop(wp<TSF<Schema, Properties...>> source, Names &&...names) {
    auto removed = std::array<util::symbol, sizeof...(Names)>{
        details::frame_column_symbol(std::forward<Names>(names))...};
    return drop(source, std::span<const util::symbol>{removed});
}

template <template <template <typename, auto...> typename> typename Schema, auto... Properties, typename Range>
    requires std::ranges::input_range<Range> &&
             details::frame_column_name_argument<std::ranges::range_value_t<Range>> &&
             (!details::frame_column_name_argument<Range>)
auto drop(wp<TSF<Schema, Properties...>> source, Range &&names) {
    auto removed = std::vector<util::symbol>{};
    for (auto &&name : names)
        removed.emplace_back(details::frame_column_symbol(name));
    return drop(source, std::span<const util::symbol>{removed});
}

template <std::size_t Index, template <template <typename, auto...> typename> typename Schema, auto... Properties>
auto select_column(wp<TSF<Schema, Properties...>> source) {
    if constexpr (hg::details::schema_variable_template<Schema>) {
        return select_column<SCALAR>(source, Index);
    } else {
        static_assert(Index < details::frame_schema_reflection<Schema>::field_count,
                      "frame column index is outside the declared schema");
        using Cell = details::frame_schema_cell_t<Index, Schema>;
        return select_column<Cell>(source, details::frame_declared_field_symbol<Index, Schema>());
    }
}

template <util::compile_time_string Name,
          template <template <typename, auto...> typename> typename Schema, auto... Properties>
auto select_column(wp<TSF<Schema, Properties...>> source) {
    if constexpr (hg::details::schema_variable_template<Schema>) {
        return select_column<SCALAR>(source, util::symbol{Name.view()});
    } else {
        constexpr auto index = details::frame_column_index<Name, Schema>();
        static_assert(index < details::frame_schema_reflection<Schema>::field_count,
                      "unknown frame column name");
        return select_column<index>(source);
    }
}

namespace details {

class NativeFrameSeriesRuntimeType final : public hg::frame::FrameSeriesRuntimeType {
  public:
    using ItemLayout = TimeSeriesRuntimeType::ItemLayout;
    using ConstItem = TimeSeriesRuntimeType::ConstItem;
    using MutableItem = TimeSeriesRuntimeType::MutableItem;
    using ItemIdFunction = TimeSeriesRuntimeType::ItemIdFunction;
    using ModifiedItemFunction = TimeSeriesRuntimeType::ModifiedItemFunction;

    explicit NativeFrameSeriesRuntimeType(const TimeSeriesType &type)
        : hg::frame::FrameSeriesRuntimeType{
              type,
              native_frame_layout(static_cast<const FrameSeriesType &>(type).schema_type()).size,
              native_frame_layout(static_cast<const FrameSeriesType &>(type).schema_type()).alignment, true, true,
              true},
          layout_{std::addressof(native_frame_layout(static_cast<const FrameSeriesType &>(type).schema_type()))} {
        fields_.reserve(layout_->fields.size());
        for (const auto &field : layout_->fields)
            fields_.emplace_back(*field.column_runtime, field.child_state_offset, field.column_storage_offset);
    }

    const NativeFrameLayout &layout() const noexcept { return *layout_; }

    std::optional<ItemLayout> try_item_layout(item_id_t id) const override { return fields_.at(id); }
    std::size_t item_count(const void *) const override { return fields_.size(); }
    ConstItem item(const void *value, item_id_t id) const override {
        const auto &field = fields_.at(id);
        const auto *bytes = static_cast<const std::byte *>(value);
        return {field.runtime_type, *reinterpret_cast<const TimeSeriesState *>(bytes + field.last_updated_offset),
                bytes + field.value_offset};
    }
    MutableItem item(void *value, item_id_t id) const override {
        const auto &field = fields_.at(id);
        auto *bytes = static_cast<std::byte *>(value);
        return {field.runtime_type, *reinterpret_cast<TimeSeriesState *>(bytes + field.last_updated_offset),
                bytes + field.value_offset};
    }
    void for_each_item_id(const void *, void *context, ItemIdFunction function) const override {
        for (auto id = item_id_t{}; id < fields_.size(); ++id)
            function(context, id);
    }
    bool item_updated(const TimeSeriesState &last_updated, const void *value, item_id_t id) const noexcept override {
        const auto &frame = *static_cast<const NativeFrameStorage *>(value);
        return last_updated.valid() && frame.change_time() == last_updated.time() &&
               frame.changed_columns().contains(id);
    }
    void for_each_updated_item(const TimeSeriesState &last_updated, const void *value, void *context,
                               ItemIdFunction function) const override {
        const auto &frame = *static_cast<const NativeFrameStorage *>(value);
        if (!last_updated.valid() || frame.change_time() != last_updated.time())
            return;
        for (auto id : frame.changed_columns())
            function(context, id);
    }
    void for_each_modified_item(const TimeSeriesState &last_updated, const void *value, EvaluationTime evaluation_time,
                                void *context, ModifiedItemFunction function) const override {
        const auto &frame = *static_cast<const NativeFrameStorage *>(value);
        const auto *bytes = static_cast<const std::byte *>(value);
        const auto publish = [&](item_id_t id) {
            const auto &field = fields_[id];
            function(context, {id, &field.runtime_type,
                               reinterpret_cast<const TimeSeriesState *>(bytes + field.last_updated_offset),
                               bytes + field.value_offset});
        };
        if (!last_updated.valid()) {
            for (auto id = item_id_t{}; id < fields_.size(); ++id)
                publish(id);
            return;
        }
        if (frame.change_time() != evaluation_time)
            return;
        for (auto id : frame.changed_columns()) {
            publish(id);
        }
    }
    bool collection_valid(const void *value) const noexcept override {
        return static_cast<const NativeFrameStorage *>(value)->valid();
    }

    void copy(const TimeSeriesInputData &input, OutputState &output) const override {
        if (!input.valid()) {
            output.invalidate();
            return;
        }
        const auto &source_runtime = static_cast<const FrameSeriesRuntimeType &>(input.runtime_type());
        auto &destination = *static_cast<NativeFrameStorage *>(output.mutable_data());
        auto source = source_runtime.input_storage(input.data());
        source.last_updated = input.last_updated();
        source.modified = input.modified();
        destination.copy_from(source, output.evaluation_time(), output.allocator(), output.context().scratch(), true);
        output.publish();
    }

    void copy_tick(const TimeSeriesInputData &input, OutputState &output) const override {
        if (!input.modified() || input.last_updated() != output.evaluation_time())
            return;
        if (!input.valid()) {
            output.invalidate();
            return;
        }
        const auto &source_runtime = static_cast<const FrameSeriesRuntimeType &>(input.runtime_type());
        auto &destination = *static_cast<NativeFrameStorage *>(output.mutable_data());
        auto source = source_runtime.input_storage(input.data());
        source.last_updated = input.last_updated();
        source.modified = input.modified();
        const auto full_copy = destination.needs_full_copy(source);
        if (!destination.copy_from(source, output.evaluation_time(), output.allocator(), output.context().scratch(),
                                   full_copy))
            return;
        output.publish();
    }

    FrameReadStorage input_storage(const void *value) const noexcept override {
        return frame_read_storage(*static_cast<const NativeFrameStorage *>(value), value, this);
    }

    void construct_initial_value(void *destination) const noexcept override {
        auto *frame = std::construct_at(static_cast<NativeFrameStorage *>(destination));
        frame->initialize(*layout_);
    }
    void destroy_value(void *value, allocator &memory) const noexcept override {
        auto *frame = static_cast<NativeFrameStorage *>(value);
        frame->release(memory);
        std::destroy_at(frame);
    }
    void invalidate_output(const OutputState &output) const override {
        auto *frame = static_cast<NativeFrameStorage *>(output.mutable_data());
        frame->invalidate(output.context().evaluation_time(), output.allocator());
        this->invalidate_output_items(output);
        this->invalidate_output_value(output);
    }

  private:
    const NativeFrameLayout *layout_;
    std::vector<ItemLayout> fields_;
};

class RuntimeSchemaFrameViewSeriesRuntimeType final : public FrameSeriesRuntimeType {
  public:
    using Storage = RuntimeFrameViewOutputStorage;
    using ItemLayout = TimeSeriesRuntimeType::ItemLayout;
    using ConstItem = TimeSeriesRuntimeType::ConstItem;
    using MutableItem = TimeSeriesRuntimeType::MutableItem;
    using ItemIdFunction = TimeSeriesRuntimeType::ItemIdFunction;
    using ModifiedItemFunction = TimeSeriesRuntimeType::ModifiedItemFunction;

    explicit RuntimeSchemaFrameViewSeriesRuntimeType(const TimeSeriesType &type,
                                                     std::vector<std::size_t> computed_fields = {})
        : FrameSeriesRuntimeType{type, make_layout(type, computed_fields).size,
                                 make_layout(type, computed_fields).alignment, true, true, true},
          layout_{make_layout(type, computed_fields)}, computed_fields_{std::move(computed_fields)} {
        for (const auto &field : layout_.fields)
            fields_.emplace_back(*field.column.column_runtime, field.state_offset, field.column_storage_offset);
    }

    std::optional<ItemLayout> try_item_layout(item_id_t id) const override { return fields_.at(id); }
    std::size_t item_count(const void *) const override { return fields_.size(); }
    ConstItem item(const void *value, item_id_t id) const override {
        const auto &field = fields_.at(id);
        const auto *bytes = static_cast<const std::byte *>(value);
        return {field.runtime_type, *reinterpret_cast<const TimeSeriesState *>(bytes + field.last_updated_offset),
                bytes + field.value_offset};
    }
    MutableItem item(void *value, item_id_t id) const override {
        const auto &field = fields_.at(id);
        auto *bytes = static_cast<std::byte *>(value);
        return {field.runtime_type, *reinterpret_cast<TimeSeriesState *>(bytes + field.last_updated_offset),
                bytes + field.value_offset};
    }
    void for_each_item_id(const void *, void *context, ItemIdFunction function) const override {
        for (auto id = item_id_t{}; id < fields_.size(); ++id)
            function(context, id);
    }
    bool item_updated(const TimeSeriesState &last_updated, const void *value, item_id_t id) const noexcept override {
        const auto &storage = *static_cast<const Storage *>(value);
        return last_updated.valid() && storage.delta_time == last_updated.time() &&
               storage.changed_columns.contains(id);
    }
    void for_each_updated_item(const TimeSeriesState &last_updated, const void *value, void *context,
                               ItemIdFunction function) const override {
        const auto &storage = *static_cast<const Storage *>(value);
        if (!last_updated.valid() || storage.delta_time != last_updated.time())
            return;
        for (auto id : storage.changed_columns)
            function(context, id);
    }
    void for_each_modified_item(const TimeSeriesState &last_updated, const void *value,
                                EvaluationTime evaluation_time, void *context,
                                ModifiedItemFunction function) const override {
        const auto &storage = *static_cast<const Storage *>(value);
        const auto *bytes = static_cast<const std::byte *>(value);
        const auto publish = [&](item_id_t id) {
            const auto &field = fields_[id];
            function(context, {id, &field.runtime_type,
                               reinterpret_cast<const TimeSeriesState *>(bytes + field.last_updated_offset),
                               bytes + field.value_offset});
        };
        if (!last_updated.valid()) {
            for (auto id = item_id_t{}; id < fields_.size(); ++id)
                publish(id);
            return;
        }
        if (storage.delta_time != evaluation_time)
            return;
        for (auto id : storage.changed_columns)
            publish(id);
    }
    bool collection_valid(const void *value) const noexcept override {
        return static_cast<const Storage *>(value)->valid;
    }
    FrameReadStorage input_storage(const void *value) const noexcept override {
        const auto &storage = *static_cast<const Storage *>(value);
        auto result = FrameReadStorage{};
        result.schema = layout_.schema;
        result.rows = storage.valid
                          ? (storage.filtering ? storage.filter_rows() : storage.source_rows)
                          : RowSet{};
        result.cycle_start_domain = storage.cycle_start_domain;
        result.row_identity = &storage.row_identity;
        result.valid = storage.valid;
        result.modified = storage.delta_time != MIN_DT && !storage.changed_columns.empty();
        result.size = result.rows.count();
        result.added = std::addressof(storage.added_rows);
        result.removed = std::addressof(storage.removed_rows);
        result.changed = std::addressof(storage.changed_rows);
        result.column_modified_context = std::addressof(storage);
        result.modified_column = &modified_column;
        result.change_time = storage.delta_time;
        result.last_updated = storage.delta_time;
        result.columns_context = value;
        result.column_binding = &column_binding;
        result.field_binding = &field_binding;
        result.changed_columns_context = std::addressof(storage.changed_columns);
        result.column_changed = &frame_column_changed;
        result.for_each_changed_column = &frame_for_each_changed_column;
        result.source_owner = value;
        result.source_runtime = this;
        return result;
    }
    void construct_initial_value(void *destination) const noexcept override {
        auto *storage = std::construct_at(static_cast<Storage *>(destination));
        storage->initialize(layout_);
        for (std::size_t index = 0; index != layout_.fields.size(); ++index) {
            const auto &field = layout_.fields[index].column;
            auto *bytes = static_cast<std::byte *>(destination);
            std::construct_at(reinterpret_cast<Storage::FieldState *>(bytes + layout_.fields[index].bookkeeping_offset));
            std::construct_at(reinterpret_cast<TimeSeriesState *>(bytes + layout_.fields[index].state_offset));
            if (field.structure != nullptr) {
                auto &group = *static_cast<FrameFieldStorage *>(storage->native_field(destination, index));
                if (storage->is_computed(index))
                    group.initialize(*field.structure, bytes + layout_.fields[index].column_storage_offset,
                                     *storage->computed_rows(destination), storage->row_identity);
                else {
                    field.column_runtime->construct_initial_value(bytes + layout_.fields[index].column_storage_offset);
                    group.initialize_view(*field.structure, bytes + layout_.fields[index].column_storage_offset);
                }
            } else {
                field.construct_storage(bytes + layout_.fields[index].column_storage_offset);
            }
        }
    }
    void destroy_value(void *value, allocator &memory) const noexcept override {
        auto &storage = *static_cast<Storage *>(value);
        storage.release(memory);
        auto *bytes = static_cast<std::byte *>(value);
        for (std::size_t index = layout_.fields.size(); index != 0; --index) {
            const auto &field = layout_.fields[index - 1];
            if (field.column.structure != nullptr) {
                field.column.column_runtime->destroy_value(bytes + field.column_storage_offset, memory);
                static_cast<FrameFieldStorage *>(storage.native_field(value, index - 1))->modified.release(
                    memory.memory_resource());
                field.column.destroy(storage.native_field(value, index - 1));
            } else {
                field.column.destroy_storage(bytes + field.column_storage_offset);
            }
            std::destroy_at(reinterpret_cast<TimeSeriesState *>(bytes + field.state_offset));
            std::destroy_at(reinterpret_cast<Storage::FieldState *>(bytes + field.bookkeeping_offset));
        }
        std::destroy_at(&storage);
    }
    void invalidate_output(const OutputState &output) const override {
        auto &storage = *static_cast<Storage *>(output.mutable_data());
        storage.invalidate(output.context().evaluation_time(), output.allocator());
        this->invalidate_output_items(output);
        this->invalidate_output_value(output);
    }

  private:
    static RuntimeFrameViewLayout make_layout(const TimeSeriesType &type,
                                              std::span<const std::size_t> computed_fields) {
        const auto *series = dynamic_cast<const FrameSeriesType *>(std::addressof(type));
        if (series == nullptr || !series->is_resolved() ||
            series->guarantee().value() != TimeSeriesGuarantee::ordinary)
            throw std::invalid_argument{"runtime-schema TSF view requires a resolved ordinary type"};
        const auto &native = native_frame_layout(series->schema_type());
        auto result = RuntimeFrameViewLayout{};
        result.schema = native.schema;
        result.key_layout = &native;
        result.key_fields = native.key_fields;
        result.alignment = alignof(Storage);
        auto offset = sizeof(Storage);
        result.has_computed_fields = !computed_fields.empty();
        if (result.has_computed_fields) {
            result.alignment = std::max(result.alignment, alignof(NativeRows));
            offset = (offset + alignof(NativeRows) - 1) / alignof(NativeRows) * alignof(NativeRows);
            result.computed_rows_offset = offset;
            offset += sizeof(NativeRows);
        }
        result.fields.reserve(native.fields.size());
        for (std::size_t index = 0; index != native.fields.size(); ++index) {
            const auto is_computed = std::ranges::find(computed_fields, index) != computed_fields.end();
            const auto column = is_computed || native.fields[index].structure == nullptr ? native.fields[index]
                : native_frame_group_view_layout(static_cast<const ScalarType &>(*native.schema->field(index).type));
            if (is_computed && std::ranges::find(native.key_fields, index) != native.key_fields.end())
                throw WiringError{"a computed TSF output cannot own a key field"};
            const auto align = [&](std::size_t alignment) {
                result.alignment = std::max(result.alignment, alignment);
                offset = (offset + alignment - 1) / alignment * alignment;
            };
            auto native_offset = std::size_t{};
            if (is_computed || column.structure != nullptr) {
                align(column.native_alignment);
                native_offset = offset;
                offset += column.native_size;
            }
            align(alignof(Storage::FieldState));
            const auto bookkeeping_offset = offset;
            offset += sizeof(Storage::FieldState);
            align(alignof(TimeSeriesState));
            const auto state_offset = offset;
            offset += sizeof(TimeSeriesState);
            align(column.column_storage_alignment);
            const auto column_storage_offset = offset;
            offset += column.column_storage_size;
            result.fields.push_back(
                {column, bookkeeping_offset, state_offset, column_storage_offset, native_offset, is_computed});
        }
        result.size = (offset + result.alignment - 1) / result.alignment * result.alignment;
        return result;
    }

    static const util::index<> *modified_column(const void *context, std::size_t index) noexcept {
        const auto &storage = *static_cast<const Storage *>(context);
        if (index >= storage.layout->fields.size())
            return nullptr;
        const auto &field = storage.layout->fields[index];
        if (field.column.structure != nullptr)
            return nullptr;
        if (field.computed)
            return field.column.modified(storage.native_field(context, index));
        return std::addressof(storage.field_state(context, index).modified_rows);
    }
    static FrameColumnReadBinding column_binding(const void *context, std::size_t index) {
        const auto &storage = *static_cast<const Storage *>(context);
        const auto &field = storage.layout->fields.at(index).column;
        const auto *bytes = static_cast<const std::byte *>(context);
        if (field.structure != nullptr)
            throw std::invalid_argument{"frame field is a column group"};
        return field.read_binding(storage.column_storage(bytes, index));
    }

    static FrameFieldView field_binding(const void *context, std::size_t index) {
        const auto &storage = *static_cast<const Storage *>(context);
        const auto &field = storage.layout->fields.at(index);
        return {*field.column.column_runtime, storage.column_storage(context, index), storage.child_state(context, index)};
    }

    RuntimeFrameViewLayout layout_;
    std::vector<std::size_t> computed_fields_;
    std::vector<ItemLayout> fields_;

  public:
    const std::vector<std::size_t> &computed_fields() const noexcept { return computed_fields_; }
};

class FrameSeriesScalarRuntimeType final : public FrameScalarRuntimeType {
  public:
    FrameSeriesScalarRuntimeType(const FrameSeriesRuntimeType &series_runtime, const FrameType &frame_type)
        : FrameScalarRuntimeType{frame_type, series_runtime.value_size(), series_runtime.value_alignment(), false,
                                 false, false},
          series_runtime_{std::addressof(series_runtime)} {}

    FrameReadStorage read_storage(const ScalarData &source) const override {
        return series_runtime_->input_storage(source.data());
    }
    void read_value(ScalarDataMode, std::uintptr_t, void *) const override { std::terminate(); }
    void construct_initial_value(void *) const noexcept override { std::terminate(); }
    void copy_construct(void *, const void *, allocator &) const override { std::terminate(); }
    std::size_t hash(const void *) const noexcept override { return 0; }
    void destroy(void *, allocator &) const noexcept override {}
    bool accepts_input(const ScalarRuntimeType &) const noexcept override { return false; }

  protected:
    void do_construct_from_input(void *, const ScalarData &, allocator &) const override { std::terminate(); }
    void do_assign_from_input(void *, const ScalarData &) const override { std::terminate(); }

  private:
    const FrameSeriesRuntimeType *series_runtime_;
};

class FrameSnapshotRuntimeType final : public FrameScalarRuntimeType {
  public:
    explicit FrameSnapshotRuntimeType(const FrameType &type)
        : FrameScalarRuntimeType{type, sizeof(FrameSnapshotStorage), alignof(FrameSnapshotStorage), false, true,
                                 true, shared_handle_flag} {}

    FrameReadStorage read_storage(const ScalarData &source) const override {
        const auto *owner = frame_snapshot_owner(source);
        if (owner == nullptr || owner->frame == nullptr)
            throw std::logic_error{"frame scalar snapshot has no value"};
        return frame_snapshot_read_storage(*owner->frame, owner->frame, owner->runtime, owner->size);
    }
    FrameSnapshotOwner *snapshot_owner(const ScalarData &source) const noexcept override {
        return frame_snapshot_owner(source);
    }
    void read_value(ScalarDataMode, std::uintptr_t, void *) const override { std::terminate(); }
    void construct_initial_value(void *destination) const noexcept override {
        std::construct_at(static_cast<FrameSnapshotStorage *>(destination));
    }
    void copy_construct(void *destination, const void *source, allocator &memory) const override {
        const auto input = ScalarData{*this, source};
        do_construct_from_input(destination, input, memory);
    }
    std::size_t hash(const void *) const noexcept override { return 0; }
    void destroy(void *value, allocator &memory) const noexcept override {
        static_cast<void>(memory);
        auto *storage = static_cast<FrameSnapshotStorage *>(value);
        if (auto *owner = std::exchange(storage->owner, nullptr))
            owner->release();
        std::destroy_at(storage);
    }
    const ScalarRuntimeType *retain_shared(const ScalarData &source, std::uintptr_t &data) const noexcept override {
        auto *owner = frame_snapshot_owner(source);
        if (owner == nullptr)
            return nullptr;
        owner->retain();
        data = reinterpret_cast<std::uintptr_t>(owner);
        return owner->runtime;
    }
    void release_shared(std::uintptr_t data) const noexcept override {
        if (auto *owner = reinterpret_cast<FrameSnapshotOwner *>(data))
            owner->release();
    }
    bool accepts_input(const ScalarRuntimeType &source) const noexcept override {
        return type().accepts(source.type());
    }

  protected:
    void do_construct_from_input(void *destination, const ScalarData &source, allocator &memory) const override {
        auto *storage = std::construct_at(static_cast<FrameSnapshotStorage *>(destination));
        try {
            copy_frame_snapshot_value(*storage, source, memory);
        } catch (...) {
            if (auto *owner = std::exchange(storage->owner, nullptr))
                owner->release();
            std::destroy_at(storage);
            throw;
        }
    }
    void do_assign_from_input(void *destination, const ScalarData &source) const override {
        copy_frame_snapshot_value(*static_cast<FrameSnapshotStorage *>(destination), source,
                                  hg::details::current_scalar_allocator());
    }

    ScalarData borrow_shared(const void *value) const noexcept override {
        auto *owner = static_cast<const FrameSnapshotStorage *>(value)->owner;
        if (owner == nullptr)
            return ScalarData{*this, value};
        return ScalarData{*owner->runtime, reinterpret_cast<std::uintptr_t>(owner), ScalarDataMode::shared_view};
    }
};

} // namespace details

template <template <template <typename, auto...> typename> typename Schema>
const TimeSeriesType &frame_time_series_type(TimeSeriesGuarantee guarantee) {
    if (guarantee != TimeSeriesGuarantee::ordinary)
        throw std::invalid_argument{"TSF requires ordinary"};
    const auto &type = frame_series_type(frame_schema_type<Schema>(), guarantee);
    if (type.is_resolved()) {
        const auto &runtime = details::canonical_frame_series_runtime_type(
            type,
            [](const TimeSeriesType &series_type) -> std::unique_ptr<TimeSeriesRuntimeType> {
                return std::make_unique<details::NativeFrameSeriesRuntimeType>(series_type);
            });
        register_time_series_runtime_type(runtime);
        const auto &frame_runtime = static_cast<const FrameSeriesRuntimeType &>(runtime);
        frame_series_scalar_runtime_type(frame_runtime);
    }
    return type;
}

template <template <template <typename, auto...> typename> typename Schema>
const TimeSeriesRuntimeType &frame_time_series_runtime_type(const TimeSeriesType &type) {
    const auto *frame_type = dynamic_cast<const FrameSeriesType *>(std::addressof(type));
    if (frame_type == nullptr || !frame_type->is_resolved() ||
        frame_type->guarantee().value() != TimeSeriesGuarantee::ordinary)
        throw std::invalid_argument{"TSF runtime requires a resolved ordinary frame series type"};
    const auto &runtime = details::canonical_frame_series_runtime_type(
        type, [](const TimeSeriesType &series_type) -> std::unique_ptr<TimeSeriesRuntimeType> {
            return std::make_unique<details::NativeFrameSeriesRuntimeType>(series_type);
        });
    register_time_series_runtime_type(runtime);
    const auto &frame_runtime = static_cast<const FrameSeriesRuntimeType &>(runtime);
    frame_series_scalar_runtime_type(frame_runtime);
    return runtime;
}

namespace details {
const TimeSeriesRuntimeType &canonical_frame_view_runtime_type(const TimeSeriesType &type,
                                                               std::vector<std::size_t> computed_fields);
}

template <template <template <typename, auto...> typename> typename Schema>
const TimeSeriesRuntimeType &frame_view_time_series_runtime_type(const TimeSeriesType &type) {
    const auto *series = dynamic_cast<const FrameSeriesType *>(std::addressof(type));
    if (series == nullptr || !series->is_resolved() ||
        series->guarantee().value() != TimeSeriesGuarantee::ordinary)
        throw std::invalid_argument{"TSF view runtime requires a resolved ordinary type"};
    return details::canonical_frame_view_runtime_type(type, {});
}

namespace details {

inline const TimeSeriesRuntimeType &canonical_frame_view_runtime_type(
    const TimeSeriesType &type, std::vector<std::size_t> computed_fields) {
    struct Key {
        const TimeSeriesType *type;
        std::vector<std::size_t> computed_fields;

        bool operator==(const Key &) const = default;
    };
    struct Hash {
        std::size_t operator()(const Key &key) const noexcept {
            auto result = std::hash<const TimeSeriesType *>{}(key.type);
            for (const auto field : key.computed_fields) {
                result ^= std::hash<std::size_t>{}(field) + 0x9e3779b9 + (result << 6) + (result >> 2);
            }
            return result;
        }
    };

    auto key = Key{std::addressof(type), std::move(computed_fields)};
    const auto &runtime = RuntimeTypeRegistry::instance().get_or_create<RuntimeSchemaFrameViewSeriesRuntimeType, Key,
                                                                        Hash>(
        std::move(key),
        [&] { return std::make_unique<RuntimeSchemaFrameViewSeriesRuntimeType>(type, key.computed_fields); });
    frame_series_scalar_runtime_type(runtime);
    return runtime;
}

} // namespace details

inline const TimeSeriesRuntimeType &frame_computed_time_series_runtime_type(
    const TimeSeriesType &type, std::span<const util::symbol> names) {
    const auto *series = dynamic_cast<const FrameSeriesType *>(std::addressof(type));
    if (series == nullptr || !series->is_resolved() ||
        series->guarantee().value() != TimeSeriesGuarantee::ordinary)
        throw std::invalid_argument{"computed TSF runtime requires a resolved ordinary type"};
    const auto &schema = static_cast<const hg::Schema &>(series->schema_type());
    auto indices = std::vector<std::size_t>{};
    indices.reserve(names.size());
    for (const auto name : names) {
        auto index = std::size_t{};
        while (index != schema.field_count() && schema.field(index).name != name)
            ++index;
        if (index == schema.field_count())
            throw std::invalid_argument{"computed frame field name '" + std::string{name.text()} +
                                        "' is absent from its resolved schema"};
        if (std::ranges::find(indices, index) != indices.end())
            throw std::invalid_argument{"computed frame field name '" + std::string{name.text()} + "' is duplicated"};
        indices.push_back(index);
    }
    std::ranges::sort(indices);
    return details::canonical_frame_view_runtime_type(type, std::move(indices));
}

template <template <template <typename, auto...> typename> typename Schema,
          util::compile_time_string... Names>
const TimeSeriesRuntimeType &frame_computed_time_series_runtime_type(const TimeSeriesType &type,
                                                                     computed_option<Names...>) {
    const auto names = std::array<util::symbol, sizeof...(Names)>{util::symbol{Names.view()}...};
    return frame_computed_time_series_runtime_type(type, std::span<const util::symbol>{names});
}

namespace details {

template <typename Option> struct ComputedFrameRuntime;

template <util::compile_time_string... Names> struct ComputedFrameRuntime<computed_option<Names...>> {
    template <template <template <typename, auto...> typename> typename Schema>
    static const TimeSeriesRuntimeType &get(const TimeSeriesType &type) {
        if constexpr (sizeof...(Names) == 0) {
            throw WiringError{"computed<> TSF output requires an output_runtime_type hook"};
        } else {
            return frame_computed_time_series_runtime_type<Schema>(type, computed_option<Names...>{});
        }
    }
};

} // namespace details

} // namespace hg::frame

namespace hg {

namespace details {
template <template <template <typename, auto...> typename> typename Source>
struct bundle_schema_provider<frame::details::FrameBundleSchema<Source, schema_identity_field>> {
    using reflection = frame::details::FrameBundleReflection<Source>;
    template <typename Scope, TimeSeriesTypeRole Role>
    static const Schema &schema(GuaranteeParameter guarantee) {
        const auto &series = frame::details::frame_field_series_type(cpp_scalar_type<Bundle<Source>>(), guarantee);
        return static_cast<const TimeSeriesBundleType &>(series).schema();
    }
};
} // namespace details

template <template <template <typename, auto...> typename> typename Schema, auto... SeriesProperties,
          auto... Properties>
class In<frame::TSF<Schema, SeriesProperties...>, Properties...>
    : public InputActivityControl<InputProperties<Properties...>::dynamic_activity> {
    using ParsedProperties = InputProperties<Properties...>;
    using ActivityControl = InputActivityControl<ParsedProperties::dynamic_activity>;

  public:
    explicit In(const TimeSeriesInputData &data, bool *activity = nullptr)
        : ActivityControl{activity}, data_{data},
          field_ordinals_{extension_descriptor().template field_ordinals<Schema>()} {}

    bool valid() const noexcept { return data_.valid(); }
    bool all_valid() const noexcept { return data_.valid() && data_.runtime_type().all_valid(data_); }
    bool became_valid() const noexcept { return data_.became_valid(); }
    bool became_invalid() const noexcept { return data_.became_invalid(); }
    bool modified() const noexcept { return data_.modified(); }
    EvaluationTime last_updated() const noexcept { return data_.last_updated(); }
    const TimeSeriesInputData &input_data() const noexcept { return data_; }
    std::size_t size() const { return valid() ? extension_descriptor().size : 0; }
    bool contains(frame::row_id_t id) const { return valid() && extension_descriptor().rows.has(id); }
    const hg::Schema &schema() const {
        const auto input = extension_descriptor();
        if (input.schema == nullptr)
            throw std::logic_error{"frame input has no schema"};
        return *input.schema;
    }
    In<frame::TSC<SCALAR>> column(std::size_t index) const {
        const auto &resolved_schema = schema();
        if (index >= resolved_schema.field_count() ||
            index > static_cast<std::size_t>(std::numeric_limits<item_id_t>::max()))
            throw std::out_of_range{"frame column index"};
        if (type_cast<DictScalarType>(resolved_schema.field(index).type) != nullptr ||
            type_cast<HierarchicalScalarType>(resolved_schema.field(index).type) != nullptr)
            throw std::invalid_argument{"frame field is a column group"};
        return In<frame::TSC<SCALAR>>{data_.item(static_cast<item_id_t>(index))};
    }
    In<TS_T> field(std::size_t index) const { return In<TS_T>{data_.item(static_cast<item_id_t>(index))}; }
    In<TS_T> field(util::symbol name) const { return field(extension_descriptor().field_index(name)); }
    In<TS_T> field(std::string_view name) const { return field(util::symbol{name}); }
    template <std::size_t Index> auto field() const {
        using Field = typename frame::details::FrameFieldDeclaration<
            frame::details::frame_schema_cell_t<Index, Schema>>::series_type;
        return In<Field>{data_.item(static_cast<item_id_t>(field_ordinals_[Index]))};
    }
    In<frame::TSC<SCALAR>> column(util::symbol name) const {
        return column(extension_descriptor().field_index(name));
    }
    In<frame::TSC<SCALAR>> column(std::string_view name) const { return column(util::symbol{name}); }
    template <std::size_t Index>
        requires(Index < frame::details::frame_schema_reflection<Schema>::field_count &&
                 frame::cell_type<frame::details::frame_schema_cell_t<Index, Schema>>)
    auto cell(frame::row_id_t id) const {
        using Cell = frame::details::frame_schema_cell_t<Index, Schema>;
        auto input = extension_descriptor();
        auto column = std::optional<frame::ColumnSeriesView<Cell>>{};
        const auto binding = input.column(field_ordinals_[Index]);
        if (binding.cell_type != std::addressof(cpp_scalar_type<Cell>()) || binding.bind_column_series_view == nullptr)
            throw std::invalid_argument{"frame column type does not match the requested cell type"};
        binding.bind_column_series_view(binding.payload, std::addressof(column));
        return column->cell(id);
    }
    const void *row_domain() const { return valid() ? extension_descriptor().rows.identity : nullptr; }
    bool has_row_id_remapping() const noexcept {
        return !row_id_remappings().empty();
    }
    std::span<const frame::RowIdRemapping> row_id_remappings() const noexcept {
        const auto input = extension_descriptor();
        if (!changes_current(input) || input.row_identity == nullptr)
            return {};
        return input.row_identity->remappings;
    }
    template <typename Function> void for_each_row_id_remapping(Function &&function) const {
        for (const auto [old_id, new_id] : row_id_remappings())
            std::invoke(function, old_id, new_id);
    }
    Scalar<frame::Frame<Schema>> value_view() const {
        const auto &series_runtime = static_cast<const frame::FrameSeriesRuntimeType &>(data_.runtime_type());
        return Scalar<frame::Frame<Schema>>::from(series_runtime.scalar_runtime_type(), data_.data());
    }
    template <typename Function> void for_each_row(Function &&function) const {
        if (!valid())
            return;
        auto position = std::size_t{};
        extension_descriptor().rows.each([&](frame::row_id_t id) { std::invoke(function, id, position++); });
    }
    frame::RowChanges changes() const noexcept {
        const auto input = extension_descriptor();
        if (!changes_current(input))
            return {};
        return {input.added, input.changed, input.removed};
    }
    template <typename Function> void for_each_changed(Function &&function) const {
        const auto input = extension_descriptor();
        if (!changes_current(input) || input.changed == nullptr)
            return;
        for (auto id : *input.changed)
            std::invoke(function, id);
    }
    template <typename Function> void for_each_updated(Function &&function) const {
        if (!modified())
            return;
        data_.runtime_type().for_each_updated_item(
            data_.last_updated_ref(), data_.data(), std::addressof(function),
            [](void *context, item_id_t id) {
                std::invoke(*static_cast<std::remove_reference_t<Function> *>(context), id);
            });
    }
    template <typename Function> void for_each_removed(Function &&function) const {
        const auto input = extension_descriptor();
        if (!changes_current(input) || input.removed == nullptr)
            return;
        for (auto id : *input.removed)
            std::invoke(function, id);
    }
    template <std::size_t Index, typename Function>
        requires(Index < frame::details::frame_schema_reflection<Schema>::field_count)
    void for_each_modified(Function &&function) const {
        const auto input = extension_descriptor();
        const auto *modified_rows = changes_current(input)
                                        ? input.modified_at(field_ordinals_[Index])
                                        : nullptr;
        if (modified_rows == nullptr)
            return;
        for (auto id : *modified_rows)
            std::invoke(function, id);
    }
    frame::FrameReadStorage extension_descriptor() const noexcept {
        auto result = frame::FrameReadStorage{};
        if (data_.data() == nullptr) {
            const auto &type = static_cast<const frame::FrameSeriesType &>(runtime_type().type());
            result.schema = &static_cast<const hg::Schema &>(type.schema_type());
        } else {
            result = static_cast<const frame::FrameSeriesRuntimeType &>(data_.runtime_type())
                         .input_storage(data_.data());
        }
        result.valid = valid();
        result.modified = modified();
        result.last_updated = last_updated();
        return result;
    }
    const TimeSeriesRuntimeType &runtime_type() const noexcept { return data_.runtime_type(); }

    template <typename... Functions> decltype(auto) visit(Functions &&...functions) const {
        return In<TS_T>{data_}.visit(std::forward<Functions>(functions)...);
    }

    static constexpr auto name = ParsedProperties::name;
    static constexpr auto activity = ParsedProperties::activity;
    static constexpr auto validity = ParsedProperties::validity;
    static constexpr auto dynamic_binding = ParsedProperties::dynamic_binding;
    static constexpr auto dynamic_activity = ParsedProperties::dynamic_activity;

    using time_series_type = frame::TSF<Schema, SeriesProperties...>;

  private:
    bool changes_current(const frame::FrameReadStorage &input) const {
        return modified() && input.change_time == last_updated();
    }
    TimeSeriesInputData data_;
    std::array<std::size_t, frame::details::frame_schema_reflection<Schema>::field_count> field_ordinals_;
};

} // namespace hg

namespace hg::frame {

// A frame-owned mutation path. Leaf writes cannot change row membership.
class FrameFieldWriter {
  public:
    FrameFieldWriter(OutputState &output, std::size_t root) noexcept
        : FrameFieldWriter{output, root, *static_cast<NativeFrameStorage *>(output.mutable_data())} {}
    template <typename Storage>
    FrameFieldWriter(OutputState &output, std::size_t root, Storage &storage) noexcept
        : output_{&output}, owner_{&storage}, operations_{&operations<Storage>()}, root_{root} {}
    std::span<const item_id_t> path() const noexcept { return path_; }
    FrameFieldWriter field(std::size_t index) const {
        auto result = *this;
        result.path_.push_back(static_cast<item_id_t>(index));
        return result;
    }
    FrameFieldWriter field(util::symbol name) const { return field(operations_->field_index(owner_, root_, path_, name)); }
    FrameFieldWriter field(std::string_view name) const { return field(util::symbol{name}); }
    FrameFieldWriter insert(const ScalarData &key) const {
        const auto [id, inserted] = operations_->insert(owner_, root_, path_, key, output_->evaluation_time(),
                                                               output_->allocator());
        if (inserted)
            output_->publish();
        return field(id);
    }
    template <typename K> FrameFieldWriter insert(const K &key) const {
        using Type = hg::details::canonical_scalar_type_t<K>;
        const auto value = scalar_source_value<Type>(key);
        return insert(hg::details::make_scalar_source<Type>(value));
    }
    template <typename K> FrameFieldWriter insert(const Scalar<K> &key) const {
        return insert(hg::details::scalar_data(key));
    }
    bool erase(const ScalarData &key) const {
        const auto erased = operations_->erase(owner_, root_, path_, key, output_->evaluation_time(),
                                                       output_->allocator());
        if (erased)
            output_->publish();
        return erased;
    }
    template <typename K> bool erase(const K &key) const {
        using Type = hg::details::canonical_scalar_type_t<K>;
        const auto value = scalar_source_value<Type>(key);
        return erase(hg::details::make_scalar_source<Type>(value));
    }
    template <typename K> bool erase(const Scalar<K> &key) const { return erase(hg::details::scalar_data(key)); }
    void set(row_id_t id, const ScalarData &value) const {
        operations_->set(owner_, root_, path_, id, value, output_->evaluation_time(), output_->allocator());
        output_->publish();
    }
    void set(row_id_t id, const std::optional<Scalar<>> &value) const {
        set(id, value ? hg::details::scalar_data(*value) : ScalarData{});
    }
    template <cell_type T> void set(row_id_t id, std::optional<cell_value_t<T>> value) const {
        const auto source = value ? hg::details::make_scalar_source<T>(*value) : ScalarData{};
        set(id, source);
    }
    template <cell_type T>
    void set_batch(std::span<const row_id_t> ids, const ColumnBatch<T> &batch) const {
        operations_->set_batch(owner_, root_, path_, ids, cpp_scalar_type<T>(), &batch, output_->evaluation_time(),
                                   output_->allocator());
        if (!ids.empty())
            output_->publish();
    }

  private:
    struct Operations {
        void (*set)(void *, std::size_t, std::span<const item_id_t>, row_id_t, const ScalarData &, EvaluationTime, allocator);
        void (*set_batch)(void *, std::size_t, std::span<const item_id_t>, std::span<const row_id_t>,
                          const ScalarType &, const void *, EvaluationTime, allocator);
        std::pair<item_id_t, bool> (*insert)(void *, std::size_t, std::span<const item_id_t>, const ScalarData &,
                                            EvaluationTime, allocator);
        bool (*erase)(void *, std::size_t, std::span<const item_id_t>, const ScalarData &, EvaluationTime, allocator);
        std::size_t (*field_index)(void *, std::size_t, std::span<const item_id_t>, util::symbol);
    };
    template <typename Storage> static const Operations &operations() {
        static const auto value = Operations{
            [](void *owner, std::size_t root, auto path, row_id_t id, const ScalarData &value, auto time, auto memory) {
                static_cast<Storage *>(owner)->set_field(root, path, id, value, time, memory);
            },
            [](void *owner, std::size_t root, auto path, auto ids, const ScalarType &type,
               const void *batch, auto time, auto memory) {
                static_cast<Storage *>(owner)->set_field_batch(root, path, ids, type, batch, time, memory);
            },
            [](void *owner, std::size_t root, auto path, const ScalarData &key, auto time, auto memory) {
                return static_cast<Storage *>(owner)->insert_field_key(root, path, key, time, memory);
            },
            [](void *owner, std::size_t root, auto path, const ScalarData &key, auto time, auto memory) {
                return static_cast<Storage *>(owner)->erase_field_key(root, path, key, time, memory);
            },
            [](void *owner, std::size_t root, auto path, util::symbol name) {
                return static_cast<Storage *>(owner)->field_index(root, path, name);
            }};
        return value;
    }
    OutputState *output_;
    void *owner_;
    const Operations *operations_;
    std::size_t root_;
    std::vector<item_id_t> path_;
};

} // namespace hg::frame

namespace hg {

template <template <template <typename, auto...> typename> typename Schema, auto... Properties>
class Out<frame::TSF<Schema, Properties...>> {
  public:
    explicit Out(TimeSeriesOutputBinding binding) noexcept : binding_{std::move(binding)} {}
    frame::FrameFieldWriter field(std::size_t index) const {
        if (index >= schema().field_count())
            throw std::out_of_range{"frame field index"};
        return {binding_.get(), index};
    }
    frame::FrameFieldWriter field(util::symbol name) const { return field(schema_field_index(schema(), name)); }
    frame::FrameFieldWriter field(std::string_view name) const { return field(util::symbol{name}); }

    // Extension-facing lookup in an owned frame's keyed index.
    std::optional<frame::row_id_t> find_key(std::span<const frame::KeyValue> key) const {
        return native_storage().find_key(key);
    }

    frame::FrameCopy prepare_copy(std::span<const frame::FrameReadStorage> inputs,
                                  std::span<const frame::FrameColumnCopy> columns) const {
        return frame::details::prepare_frame_copy(binding_.get(), inputs, columns, native_storage().layout());
    }

    void add_batch(frame::FrameCopy &copy, frame::FrameCopyBlock block,
                   std::span<frame::row_id_t> ids) const {
        assert(copy.bound_to(binding_.get()));
        if (native_storage().add_copy_batch(copy, block, ids, binding_->context().evaluation_time(),
                                            binding_->allocator()))
            binding_->publish();
    }

    void set_batch(const frame::FrameCopy &copy, frame::FrameCopyBlock block,
                   std::span<const frame::row_id_t> ids) const {
        assert(copy.bound_to(binding_.get()));
        try {
            if (native_storage().set_copy_batch(copy, block, ids, binding_->context().evaluation_time(),
                                                binding_->allocator()))
                binding_->publish();
        } catch (...) {
            if (copy.has_completed_write())
                binding_->publish();
            throw;
        }
    }

    void apply(const literal::TimeSeriesLiteral &literal) const {
        frame::details::apply_series_literal(literal, binding_.get());
    }

    const hg::Schema &schema() const {
        return static_cast<const hg::Schema &>(
            static_cast<const frame::FrameSeriesType &>(binding_->runtime_type().type()).schema_type());
    }

    frame::row_id_t add(const frame::Row<Schema> &row) const
        requires(!hg::details::schema_variable_template<Schema> &&
                 frame::details::frame_schema_declaration_traits<Schema>::fields_supported)
    {
        const auto id = [&] {
            if constexpr (frame::details::frame_schema_declaration_traits<Schema>::has_generic_fields ||
                          frame::details::frame_schema_declaration_traits<Schema>::has_structural_fields)
                return add_typed_row<Schema>(row);
            else
                return storage().add(row, binding_->context().evaluation_time(), binding_->allocator());
        }();
        binding_->publish();
        return id;
    }

    frame::row_id_t add(std::span<const std::optional<Scalar<>>> row) const {
        const auto &fields = schema();
        if (row.size() != fields.field_count())
            throw std::invalid_argument{"frame row field count does not match its schema"};

        auto cell_values = std::vector<CellValue>(row.size());
        auto values = std::vector<const void *>(row.size());
        for (auto index = std::size_t{}; index != row.size(); ++index) {
            values[index] = decode_cell(row[index], *fields.field(index).type, cell_values[index]);
        }

        const auto id = native_storage().add(values, binding_->context().evaluation_time(), binding_->allocator());
        binding_->publish();
        return id;
    }

    void add_batch(std::span<const frame::ColumnBatch<>> batches, std::span<frame::row_id_t> ids) const {
        if (native_storage().add_batch(batches, ids, binding_->context().evaluation_time(), binding_->allocator()))
            binding_->publish();
    }

    template <template <template <typename, auto...> typename> typename SourceSchema>
        requires(!hg::details::schema_variable_template<SourceSchema> &&
                 frame::details::frame_schema_declaration_traits<SourceSchema>::fields_supported)
    frame::row_id_t add(const frame::Row<SourceSchema> &row) const {
        const auto id = add_typed_row<SourceSchema>(row);
        binding_->publish();
        return id;
    }

    template <template <template <typename, auto...> typename> typename SourceSchema>
        requires(!hg::details::schema_variable_template<SourceSchema> &&
                 frame::details::frame_schema_declaration_traits<SourceSchema>::fields_supported)
    frame::row_id_t add(const frame::RowPatch<SourceSchema> &row) const {
        const auto id = [&] {
            if constexpr (!frame::details::frame_schema_declaration_traits<SourceSchema>::has_generic_fields &&
                          !frame::details::frame_schema_declaration_traits<SourceSchema>::has_structural_fields &&
                          std::is_same_v<frame::RowPatch<SourceSchema>, frame::RowPatch<Schema>>) {
                const auto fields = frame::details::frame_schema_reflection<SourceSchema>::fields(row);
                constexpr auto field_count = frame::details::frame_schema_reflection<SourceSchema>::field_count;
                const auto values = row_value_pointers(fields, std::make_index_sequence<field_count>{});
                return native_storage().add(values, binding_->context().evaluation_time(), binding_->allocator());
            } else {
                return add_typed_row<SourceSchema>(row);
            }
        }();
        binding_->publish();
        return id;
    }

    void set(frame::row_id_t id, const frame::RowPatch<Schema> &patch) const
        requires(!hg::details::schema_variable_template<Schema> &&
                 frame::details::frame_schema_declaration_traits<Schema>::fields_supported)
    {
        const auto changed = [&] {
            if constexpr (frame::details::frame_schema_declaration_traits<Schema>::has_generic_fields ||
                          frame::details::frame_schema_declaration_traits<Schema>::has_structural_fields)
                return set_typed_patch<Schema>(id, patch);
            else
                return storage().set(id, patch, binding_->context().evaluation_time(), binding_->allocator());
        }();
        if (changed)
            binding_->publish();
    }

    void set(frame::row_id_t id,
             std::span<const std::pair<util::symbol, std::optional<Scalar<>>>> patch) const {
        const auto &fields = schema();
        auto cell_values = std::vector<CellValue>(fields.field_count());
        auto patches = std::vector<frame::details::NativeFrameCellPatch>(fields.field_count());
        for (const auto &[name, value] : patch) {
            const auto index = schema_field_index(fields, name);
            if (patches[index].changed)
                throw std::invalid_argument{"frame patch contains a duplicate field name"};
            patches[index] = {true, decode_cell(value, *fields.field(index).type, cell_values[index])};
        }

        if (native_storage().set(id, patches, binding_->context().evaluation_time(), binding_->allocator()))
            binding_->publish();
    }

    void set_batch(std::span<const frame::FrameColumnBatch> batches,
                   std::span<const frame::row_id_t> ids) const {
        if (native_storage().set_batch(batches, ids, binding_->context().evaluation_time(), binding_->allocator()))
            binding_->publish();
    }

    void set(std::size_t index, frame::row_id_t id, const std::optional<Scalar<>> &value) const {
        const auto &fields = schema();
        if (index >= fields.field_count())
            throw std::out_of_range{"frame column index"};

        auto cell_value = CellValue{};
        const auto *decoded = decode_cell(value, *fields.field(index).type, cell_value);
        native_storage().set_cell(index, id, decoded, binding_->context().evaluation_time(), binding_->allocator());
        binding_->publish();
    }

    template <template <template <typename, auto...> typename> typename SourceSchema>
        requires(!hg::details::schema_variable_template<SourceSchema> &&
                 frame::details::frame_schema_declaration_traits<SourceSchema>::fields_supported)
    void set(frame::row_id_t id, const frame::RowPatch<SourceSchema> &patch) const {
        if (set_typed_patch<SourceSchema>(id, patch))
            binding_->publish();
    }
    bool erase(frame::row_id_t id) const {
        const auto erased = storage().erase(id, binding_->context().evaluation_time(), binding_->allocator());
        if (erased)
            binding_->publish();
        return erased;
    }
    bool erase_batch(std::span<const frame::row_id_t> ids) const {
        const auto erased = native_storage().erase_batch(ids, binding_->context().evaluation_time(),
                                                         binding_->allocator());
        if (erased)
            binding_->publish();
        return erased;
    }
    void clear() const {
        if (!binding_->valid() || storage().size() != 0) {
            storage().clear(binding_->context().evaluation_time(), binding_->allocator());
            binding_->publish();
        }
    }
    void invalidate() const { binding_->invalidate(); }
    bool valid() const noexcept { return binding_->valid(); }
    EvaluationTime last_updated() const noexcept { return binding_->last_updated(); }
    const TimeSeriesRuntimeType &runtime_type() const noexcept { return binding_->runtime_type(); }

    template <typename Input, auto... InputProperties>
    void copy(const In<Input, InputProperties...> &input) const {
        binding_->runtime_type().copy(input.input_data(), binding_.get());
    }

    template <typename Input, auto... InputProperties>
    void copy_tick(const In<Input, InputProperties...> &input) const {
        binding_->runtime_type().copy_tick(input.input_data(), binding_.get());
    }

    template <typename... Functions> decltype(auto) visit(Functions &&...functions) const {
        auto output = details::output_factory::make<Out<TS_T>>(binding_.get());
        return output.visit(std::forward<Functions>(functions)...);
    }

    using time_series_type = frame::TSF<Schema, Properties...>;

  private:
    using CellValue = std::variant<std::optional<bool>, std::optional<i64>, std::optional<double>,
                                   std::optional<std::string_view>, std::optional<symbol>, ScalarData>;

    static const void *decode_cell(const std::optional<Scalar<>> &source, const Type &cell_type,
                                   CellValue &destination) {
        if (type_cast<DictScalarType>(&cell_type) != nullptr ||
            type_cast<HierarchicalScalarType>(&cell_type) != nullptr) {
            if (source && &source->type() != &cell_type)
                throw std::invalid_argument{"frame group value type does not match its schema"};
            return &destination.emplace<ScalarData>(source ? hg::details::scalar_data(*source) : ScalarData{});
        }
        return frame::visit_cell_type(cell_type, [&]<typename Cell>(std::type_identity<Cell>) -> const void * {
            auto &value = destination.emplace<std::optional<frame::cell_value_t<Cell>>>();
            if (source) {
                if (std::addressof(source->type()) != std::addressof(cpp_scalar_type<Cell>()))
                    throw std::invalid_argument{"frame cell type does not match its schema"};
                value = Scalar<Cell>::from(*source).value();
            }
            return std::addressof(value);
        });
    }

    template <template <template <typename, auto...> typename> typename SourceSchema>
    auto typed_schema_mapping() const {
        constexpr auto field_count = frame::details::frame_schema_reflection<SourceSchema>::field_count;
        const auto &source_schema = static_cast<const hg::Schema &>(frame::frame_schema_type<SourceSchema>());
        const auto &target_schema = schema();
        if (source_schema.field_count() != field_count || source_schema.field_count() != target_schema.field_count())
            throw std::invalid_argument{"typed frame row schema does not match the output schema"};

        auto target_indices = std::array<std::size_t, field_count>{};
        auto type_map = TypeMap{};
        for (std::size_t index = 0; index != source_schema.field_count(); ++index) {
            const auto &source_field = source_schema.field(index);
            const auto target_index = schema_field_index(target_schema, source_field.name);
            const auto &target_field = target_schema.field(target_index);
            auto matches = false;
            if constexpr (frame::details::frame_schema_declaration_traits<SourceSchema>::has_generic_fields ||
                          frame::details::frame_schema_declaration_traits<SourceSchema>::has_structural_fields)
                matches = source_field.type->match(*target_field.type, type_map);
            else
                matches = source_field.type == target_field.type;
            if (!matches)
                throw std::invalid_argument{"typed frame row schema does not match the output schema"};
            target_indices[index] = target_index;
        }
        return target_indices;
    }

    template <template <template <typename, auto...> typename> typename SourceSchema, std::size_t Index,
              typename Fields, std::size_t FieldCount>
    const void *typed_cell_value(const Fields &fields, const std::array<std::size_t, FieldCount> &target_indices,
                                 std::array<CellValue, FieldCount> &cell_values) const {
        using SourceCell = frame::details::frame_schema_cell_t<Index, SourceSchema>;
        const auto &source = std::get<Index>(fields).value();
        if constexpr (hg::details::scalar_variable<SourceCell>) {
            const auto target = target_indices[Index];
            return decode_cell(source, *schema().field(target).type, cell_values[Index]);
        } else if constexpr (!frame::cell_type<SourceCell>) {
            return &cell_values[Index].template emplace<ScalarData>(
                source ? hg::details::make_scalar_source<SourceCell>(*source) : ScalarData{});
        } else {
            return std::addressof(source);
        }
    }

    template <template <template <typename, auto...> typename> typename SourceSchema, typename Fields,
              std::size_t FieldCount, std::size_t... Index>
    auto typed_row_values(const Fields &fields, const std::array<std::size_t, FieldCount> &target_indices,
                          std::array<CellValue, FieldCount> &cell_values,
                          std::index_sequence<Index...>) const {
        return std::array<const void *, sizeof...(Index)>{
            typed_cell_value<SourceSchema, Index>(fields, target_indices, cell_values)...};
    }

    template <template <template <typename, auto...> typename> typename SourceSchema, typename RowType>
    frame::row_id_t add_typed_row(const RowType &row) const {
        constexpr auto field_count = frame::details::frame_schema_reflection<SourceSchema>::field_count;
        const auto fields = frame::details::frame_schema_reflection<SourceSchema>::fields(row);
        if constexpr (frame::details::frame_schema_declaration_traits<SourceSchema>::has_generic_fields ||
                          frame::details::frame_schema_declaration_traits<SourceSchema>::has_structural_fields) {
            const auto target_indices = typed_schema_mapping<SourceSchema>();
            auto cell_values = std::array<CellValue, field_count>{};
            const auto source_values = typed_row_values<SourceSchema>(
                fields, target_indices, cell_values, std::make_index_sequence<field_count>{});
            auto values = std::array<const void *, field_count>{};
            for (auto index = std::size_t{}; index != field_count; ++index)
                values[target_indices[index]] = source_values[index];
            return native_storage().add(values, binding_->context().evaluation_time(), binding_->allocator());
        } else {
            const auto target_indices = typed_schema_mapping<SourceSchema>();
            const auto source_values = row_value_pointers(fields, std::make_index_sequence<field_count>{});
            auto values = std::array<const void *, field_count>{};
            for (auto index = std::size_t{}; index != field_count; ++index)
                values[target_indices[index]] = source_values[index];
            return native_storage().add(values, binding_->context().evaluation_time(), binding_->allocator());
        }
    }

    template <template <template <typename, auto...> typename> typename SourceSchema, std::size_t Index,
              typename Fields, std::size_t FieldCount>
    frame::details::NativeFrameCellPatch typed_patch_value(
        const Fields &fields, const std::array<std::size_t, FieldCount> &target_indices,
        std::array<CellValue, FieldCount> &cell_values) const {
        const auto &source = std::get<Index>(fields);
        if (!source.changed())
            return {};
        return {true, typed_cell_value<SourceSchema, Index>(fields, target_indices, cell_values)};
    }

    template <template <template <typename, auto...> typename> typename SourceSchema, typename Fields,
              std::size_t FieldCount, std::size_t... Index>
    auto typed_patch_values(const Fields &fields, const std::array<std::size_t, FieldCount> &target_indices,
                            std::array<CellValue, FieldCount> &cell_values,
                            std::index_sequence<Index...>) const {
        return std::array<frame::details::NativeFrameCellPatch, sizeof...(Index)>{
            typed_patch_value<SourceSchema, Index>(fields, target_indices, cell_values)...};
    }

    template <template <template <typename, auto...> typename> typename SourceSchema, typename RowPatchType>
    bool set_typed_patch(frame::row_id_t id, const RowPatchType &patch) const {
        constexpr auto field_count = frame::details::frame_schema_reflection<SourceSchema>::field_count;
        const auto target_indices = typed_schema_mapping<SourceSchema>();
        const auto fields = frame::details::frame_schema_reflection<SourceSchema>::fields(patch);
        if constexpr (frame::details::frame_schema_declaration_traits<SourceSchema>::has_generic_fields ||
                          frame::details::frame_schema_declaration_traits<SourceSchema>::has_structural_fields) {
            auto cell_values = std::array<CellValue, field_count>{};
            const auto source_patches = typed_patch_values<SourceSchema>(
                fields, target_indices, cell_values, std::make_index_sequence<field_count>{});
            auto patches = std::array<frame::details::NativeFrameCellPatch, field_count>{};
            for (auto index = std::size_t{}; index != field_count; ++index)
                patches[target_indices[index]] = source_patches[index];
            return native_storage().set(id, patches, binding_->context().evaluation_time(), binding_->allocator());
        } else {
            const auto source_patches = row_patch_pointers(fields, std::make_index_sequence<field_count>{});
            auto patches = std::array<frame::details::NativeFrameCellPatch, field_count>{};
            for (auto index = std::size_t{}; index != field_count; ++index)
                patches[target_indices[index]] = source_patches[index];
            return native_storage().set(id, patches, binding_->context().evaluation_time(), binding_->allocator());
        }
    }

    template <typename Fields, std::size_t... Index>
    static auto row_value_pointers(const Fields &fields, std::index_sequence<Index...>) {
        return std::array<const void *, sizeof...(Index)>{
            static_cast<const void *>(std::addressof(std::get<Index>(fields).value()))...};
    }

    template <typename Fields, std::size_t... Index>
    static auto row_patch_pointers(const Fields &fields, std::index_sequence<Index...>) {
        return std::array<frame::details::NativeFrameCellPatch, sizeof...(Index)>{
            frame::details::NativeFrameCellPatch{std::get<Index>(fields).changed(),
                                                  std::addressof(std::get<Index>(fields).value())}...};
    }

    static std::size_t schema_field_index(const hg::Schema &fields, util::symbol name) {
        for (auto index = std::size_t{}; index != fields.field_count(); ++index)
            if (fields.field(index).name == name)
                return index;
        throw std::out_of_range{"unknown frame field name"};
    }

    frame::NativeFrame<Schema> storage() const noexcept {
        return frame::NativeFrame<Schema>{binding_->mutable_data()};
    }
    frame::NativeFrameStorage &native_storage() const noexcept {
        return *static_cast<frame::NativeFrameStorage *>(binding_->mutable_data());
    }
    TimeSeriesOutputBinding binding_;
};

namespace frame::details {

class FrameViewOutputImplementation {
  public:
    explicit FrameViewOutputImplementation(TimeSeriesOutputBinding binding) noexcept : binding_{std::move(binding)} {}

    ::hg::frame::FrameCopy prepare_copy(std::span<const ::hg::frame::FrameReadStorage> inputs,
                                        std::span<const ::hg::frame::FrameColumnCopy> columns) const {
        return ::hg::frame::details::prepare_frame_copy(binding_.get(), inputs, columns,
                                                        *runtime_storage().layout);
    }

    const hg::Schema &schema() const {
        return static_cast<const hg::Schema &>(
            static_cast<const ::hg::frame::FrameSeriesType &>(binding_->runtime_type().type()).schema_type());
    }

    void invalidate() const { binding_->invalidate(); }
    bool valid() const noexcept { return binding_->valid(); }
    EvaluationTime last_updated() const noexcept { return binding_->last_updated(); }
    const TimeSeriesRuntimeType &runtime_type() const noexcept { return binding_->runtime_type(); }

    template <typename Function> void for_each_added(Function &&function) const {
        const auto &output = runtime_storage();
        if (!output.valid || output.delta_time != binding_->context().evaluation_time())
            return;
        for (auto id : output.added_rows)
            std::invoke(function, static_cast<::hg::frame::row_id_t>(id));
    }

    template <typename... Functions> decltype(auto) visit(Functions &&...functions) const {
        auto output = hg::details::output_factory::make<Out<TS_T>>(binding_.get());
        return output.visit(std::forward<Functions>(functions)...);
    }

    template <template <template <typename, auto...> typename> typename SourceSchema,
              auto... SeriesProperties, auto... InputProperties>
    bool bind_projection(
        const In<::hg::frame::TSF<SourceSchema, SeriesProperties...>, InputProperties...> &source,
        std::span<const std::size_t> source_indices) const {
        const auto input = source.extension_descriptor();
        auto &output = runtime_storage();
        if (input.schema == nullptr)
            throw std::logic_error{"TSF view has no resolved source schema"};
        if (!source_indices.empty() && source_indices.size() != output.layout->fields.size())
            throw std::invalid_argument{"frame view projection column count does not match its output schema"};
        for (auto index = std::size_t{}; index != source_indices.size(); ++index) {
            if (output.is_computed(index))
                continue;
            const auto source_index = source_indices[index];
            if (source_index >= input.schema->field_count())
                throw std::out_of_range{"frame view projection source column index"};
            if (input.schema->field(source_index).type != output.layout->schema->field(index).type)
                throw std::invalid_argument{"frame view projection column type does not match its output schema"};
        }
        if (!input.valid) {
            output.validate_key_mapping(input, source_indices);
            if (output.valid)
                binding_->invalidate();
            return false;
        }
        const auto changed = output.bind_projection(input, source_indices,
                                                    binding_->context().evaluation_time(), binding_->allocator());
        if (changed) {
            for (auto index : output.changed_columns)
                binding_->publish_item(
                    static_cast<item_id_t>(index), output.child_state(std::addressof(output), index));
            binding_->publish();
        }
        return changed;
    }

    template <template <template <typename, auto...> typename> typename SourceSchema,
              auto... SeriesProperties, auto... InputProperties,
              std::ranges::input_range ChangedRows = std::span<const ::hg::frame::row_id_t>,
              typename Evaluator>
    bool bind_filter(
        const In<::hg::frame::TSF<SourceSchema, SeriesProperties...>, InputProperties...> &source,
        std::span<const std::size_t> source_indices, bool rebuild_predicate,
        const ChangedRows &changed_predicate_rows, Evaluator &&evaluator) const {
        const auto input = source.extension_descriptor();
        auto &output = runtime_storage();
        if (input.schema == nullptr)
            throw std::logic_error{"TSF view has no resolved source schema"};
        if (!input.valid) {
            output.validate_key_mapping(input, source_indices);
            if (output.valid)
                binding_->invalidate();
            return false;
        }
        const auto changed = output.bind_filter(input, source_indices, rebuild_predicate, changed_predicate_rows,
                                                std::forward<Evaluator>(evaluator),
                                                binding_->context().evaluation_time(), binding_->allocator());
        if (changed) {
            for (auto index : output.changed_columns)
                binding_->publish_item(
                    static_cast<item_id_t>(index), output.child_state(std::addressof(output), index));
            binding_->publish();
        }
        return changed;
    }

  protected:
    template <template <template <typename, auto...> typename> typename SourceSchema,
              auto... SeriesProperties, auto... InputProperties>
    bool bind_source(const In<::hg::frame::TSF<SourceSchema, SeriesProperties...>, InputProperties...> &source) const {
        return bind_projection(source, {});
    }

    template <::hg::frame::cell_type Cell>
    void set_computed_cell(std::size_t index, ::hg::frame::row_id_t id,
                           std::optional<::hg::frame::cell_value_t<Cell>> value) const {
        auto &output = runtime_storage();
        if (index >= output.layout->fields.size() || !output.is_computed(index))
            throw std::invalid_argument{"frame output field is not declared computed"};
        if (output.layout->schema->field(index).type != std::addressof(cpp_scalar_type<Cell>()))
            throw std::invalid_argument{"computed frame cell type does not match its schema"};
        if (output.set_computed(index, id, std::addressof(value), binding_->context().evaluation_time(),
                                binding_->allocator())) {
            binding_->publish_item(
                static_cast<item_id_t>(index), output.child_state(std::addressof(output), index));
            binding_->publish();
        }
    }

    void set_computed_null(std::size_t index, ::hg::frame::row_id_t id) const {
        auto &output = runtime_storage();
        if (index >= output.layout->fields.size() || !output.is_computed(index))
            throw std::invalid_argument{"frame output field is not declared computed"};
        auto value = std::variant<std::optional<bool>, std::optional<i64>, std::optional<double>,
                                  std::optional<std::string_view>, std::optional<symbol>>{};
        const void *cell = nullptr;
        if (output.layout->schema->field(index).type == std::addressof(cpp_scalar_type<bool>()))
            cell = std::addressof(value.emplace<0>());
        else if (output.layout->schema->field(index).type == std::addressof(cpp_scalar_type<i64>()))
            cell = std::addressof(value.emplace<1>());
        else if (output.layout->schema->field(index).type == std::addressof(cpp_scalar_type<double>()))
            cell = std::addressof(value.emplace<2>());
        else if (output.layout->schema->field(index).type == std::addressof(cpp_scalar_type<string>()))
            cell = std::addressof(value.emplace<3>());
        else if (output.layout->schema->field(index).type == std::addressof(cpp_scalar_type<symbol>()))
            cell = std::addressof(value.emplace<4>());
        else
            throw std::invalid_argument{"computed frame schema has an unsupported cell type"};
        if (output.set_computed(index, id, cell, binding_->context().evaluation_time(), binding_->allocator())) {
            binding_->publish_item(
                static_cast<item_id_t>(index), output.child_state(std::addressof(output), index));
            binding_->publish();
        }
    }

    template <::hg::frame::cell_type Cell>
    void set_computed_batch(std::size_t index, std::span<const ::hg::frame::row_id_t> ids,
                            const ::hg::frame::ColumnBatch<Cell> &batch) const {
        auto &output = runtime_storage();
        const auto time = binding_->context().evaluation_time();
        if (output.set_computed_batch(index, ids, batch, time, binding_->allocator())) {
            binding_->publish_item(static_cast<item_id_t>(index), output.child_state(std::addressof(output), index));
            binding_->publish();
        }
    }

    void set_computed_batches(std::span<const ::hg::frame::FrameColumnBatch> batches,
                              std::span<const ::hg::frame::row_id_t> ids) const {
        auto &output = runtime_storage();
        const auto time = binding_->context().evaluation_time();
        auto memory = binding_->allocator();
        auto selected_fields = util::index<>{};
        auto release_selected_fields = util::scope_exit{[&]() noexcept {
            selected_fields.release(memory.memory_resource());
        }};
        selected_fields.grow(static_cast<util::index<>::size_type>(output.layout->fields.size()),
                             memory.memory_resource());
        if (!output.set_computed_batches(batches, ids, time, memory))
            return;
        for (const auto &column : batches)
            if ((!column.positions && !ids.empty()) || (column.positions && !column.positions->empty()))
                selected_fields.set(static_cast<util::index<>::size_type>(column.field_index),
                                     memory.memory_resource());
        for (const auto index : selected_fields)
            binding_->publish_item(static_cast<item_id_t>(index), output.child_state(std::addressof(output), index));
        binding_->publish();
    }

    void set_computed_copy_batch(const ::hg::frame::FrameCopy &copy,
                                 ::hg::frame::FrameCopyBlock block,
                                 std::span<const ::hg::frame::row_id_t> ids) const {
        assert(copy.bound_to(binding_.get()));
        auto &output = runtime_storage();
        const auto time = binding_->context().evaluation_time();
        const auto memory = binding_->allocator();
        try {
            if (!output.set_computed_copy_batch(copy, block, ids, time, memory))
                return;
        } catch (...) {
            if (copy.has_completed_write()) {
                copy.for_each_completed_column([&](std::size_t index) {
                    binding_->publish_item(static_cast<item_id_t>(index),
                                           output.child_state(std::addressof(output), index));
                });
                binding_->publish();
            }
            throw;
        }
        copy.for_each_completed_column([&](std::size_t index) {
            binding_->publish_item(static_cast<item_id_t>(index), output.child_state(std::addressof(output), index));
        });
        binding_->publish();
    }

    ::hg::frame::RuntimeFrameViewOutputStorage &runtime_storage() const noexcept {
        return *static_cast<::hg::frame::RuntimeFrameViewOutputStorage *>(binding_->mutable_data());
    }

    TimeSeriesOutputBinding binding_;
};

} // namespace frame::details

template <template <template <typename, auto...> typename> typename Schema, auto... Properties>
class Out<frame::TSF<Schema, Properties...>, frame::view>
    : private frame::details::FrameViewOutputImplementation {
    using Base = frame::details::FrameViewOutputImplementation;

  public:
    using Base::Base;
    using Base::invalidate;
    using Base::runtime_type;
    using Base::schema;
    using Base::valid;
    using Base::visit;
    using Base::bind_projection;
    using Base::bind_filter;

    template <template <template <typename, auto...> typename> typename SourceSchema,
              auto... SeriesProperties, auto... InputProperties, util::compile_time_string... Names>
    bool bind_projection(
        const In<frame::TSF<SourceSchema, SeriesProperties...>, InputProperties...> &source,
        frame::ColumnNames<Names...>) const {
        const auto input = source.extension_descriptor();
        const auto source_indices = std::array<std::size_t, sizeof...(Names)>{
            input.field_index(util::symbol{Names.view()})...};
        return bind_projection(source, std::span<const std::size_t>{source_indices});
    }

    template <template <template <typename, auto...> typename> typename SourceSchema,
              auto... SeriesProperties, auto... InputProperties>
    bool bind_projection(
        const In<frame::TSF<SourceSchema, SeriesProperties...>, InputProperties...> &source,
        std::span<const util::symbol> source_names) const {
        const auto input = source.extension_descriptor();
        if (source_names.size() != schema().field_count())
            throw std::invalid_argument{"frame view projection column count does not match its output schema"};
        auto source_indices = std::vector<std::size_t>{};
        source_indices.reserve(source_names.size());
        for (const auto name : source_names)
            source_indices.push_back(input.field_index(name));
        return bind_projection(source, std::span<const std::size_t>{source_indices});
    }

    template <template <template <typename, auto...> typename> typename SourceSchema,
              auto... SeriesProperties, auto... SourceProperties,
              template <template <typename, auto...> typename> typename AssignedSchema,
              auto... BundleProperties, auto... AssignedProperties>
    bool bind_columns(const In<frame::TSF<SourceSchema, SeriesProperties...>, SourceProperties...> &source,
                      const In<TSB<AssignedSchema, BundleProperties...>, AssignedProperties...> &assigned) const {
        const auto input = source.extension_descriptor();
        auto &output = runtime_storage();
        if (input.schema == nullptr)
            throw std::logic_error{"TSF view has no resolved source schema"};
        if (!input.valid || !assigned.runtime_type().all_valid(assigned.input_data())) {
            if (output.valid)
                binding_->invalidate();
            return false;
        }
        const auto &bundle_type = static_cast<const TimeSeriesBundleType &>(assigned.runtime_type().type());
        const auto count = bundle_type.item_count();
        auto *column_inputs = count == 0
                                  ? nullptr
                                  : static_cast<frame::details::FrameViewColumnInput *>(
                                        binding_->context().scratch().allocate(
                                            count * sizeof(frame::details::FrameViewColumnInput),
                                            alignof(frame::details::FrameViewColumnInput)));
        for (auto index = std::size_t{}; index != count; ++index)
            std::construct_at(column_inputs + index);
        auto destroy_column_inputs = util::scope_exit{[&]() noexcept {
            for (auto index = count; index != 0; --index)
                std::destroy_at(column_inputs + index - 1);
        }};
        const auto changed = output.bind_columns(
            input, assigned.input_data(), std::span<frame::details::FrameViewColumnInput>{column_inputs, count},
            binding_->context().evaluation_time(), binding_->allocator());
        if (changed) {
            for (auto index : output.changed_columns)
                binding_->publish_item(
                    static_cast<item_id_t>(index), output.child_state(std::addressof(output), index));
            binding_->publish();
        }
        return changed;
    }

    template <template <template <typename, auto...> typename> typename SourceSchema,
              auto... SeriesProperties, auto... InputProperties,
              std::ranges::input_range ChangedRows = std::span<const frame::row_id_t>,
              typename Evaluator>
    bool bind_filter(const In<frame::TSF<SourceSchema, SeriesProperties...>, InputProperties...> &source,
                     bool rebuild_predicate, const ChangedRows &changed_predicate_rows,
                     Evaluator &&evaluator) const {
        return Base::bind_filter(source, {}, rebuild_predicate, changed_predicate_rows,
                                 std::forward<Evaluator>(evaluator));
    }

    using time_series_type = frame::TSF<Schema, Properties...>;

  private:
    using Base::binding_;
    using Base::runtime_storage;
};

template <template <template <typename, auto...> typename> typename Schema, auto... Properties, auto Option>
    requires frame::is_computed_option<std::remove_cv_t<decltype(Option)>>::value
class Out<frame::TSF<Schema, Properties...>, Option>
    : private frame::details::FrameViewOutputImplementation {
    using Base = frame::details::FrameViewOutputImplementation;

  public:
    frame::FrameFieldWriter field(std::size_t index) const {
        return {this->binding_.get(), index, this->runtime_storage()};
    }
    frame::FrameFieldWriter field(util::symbol name) const {
        return field(this->runtime_storage().field_index(name));
    }
    frame::FrameFieldWriter field(std::string_view name) const { return field(util::symbol{name}); }

    using Base::Base;
    using Base::invalidate;
    using Base::runtime_type;
    using Base::schema;
    using Base::valid;
    using Base::visit;
    using Base::bind_projection;
    using Base::bind_filter;
    using Base::for_each_added;
    using Base::prepare_copy;
    using time_series_type = frame::TSF<Schema, Properties...>;

    template <template <template <typename, auto...> typename> typename SourceSchema,
              auto... SeriesProperties, auto... InputProperties>
    bool bind(const In<frame::TSF<SourceSchema, SeriesProperties...>, InputProperties...> &source) const {
        return this->bind_source(source);
    }

    void set_batch(std::span<const frame::FrameColumnBatch> columns,
                   std::span<const frame::row_id_t> ids) const {
        this->set_computed_batches(columns, ids);
    }

    void set_batch(const frame::FrameCopy &copy, frame::FrameCopyBlock block,
                   std::span<const frame::row_id_t> ids) const {
        this->set_computed_copy_batch(copy, block, ids);
    }

    template <util::compile_time_string Name, frame::cell_type Cell>
        requires std::same_as<Cell, frame::cell_value_t<Cell>>
    void set(frame::row_id_t id, std::optional<Cell> value) const {
        this->template set_computed_cell<Cell>(this->runtime_storage().field_index(util::symbol{Name.view()}), id,
                                               std::move(value));
    }

    template <util::compile_time_string Name, frame::cell_type Cell>
        requires(!std::same_as<Cell, frame::cell_value_t<Cell>>)
    void set(frame::row_id_t id, std::optional<frame::cell_value_t<Cell>> value) const {
        this->template set_computed_cell<Cell>(this->runtime_storage().field_index(util::symbol{Name.view()}), id,
                                               std::move(value));
    }

    template <util::compile_time_string Name, frame::cell_type Cell>
        requires std::same_as<Cell, frame::cell_value_t<Cell>>
    void set(frame::row_id_t id, Cell value) const {
        set<Name, Cell>(id, std::optional<Cell>{std::move(value)});
    }

    template <util::compile_time_string Name, frame::cell_type Cell>
        requires(!std::same_as<Cell, frame::cell_value_t<Cell>>)
    void set(frame::row_id_t id, frame::cell_value_t<Cell> value) const {
        set<Name, Cell>(id, std::optional<frame::cell_value_t<Cell>>{std::move(value)});
    }

    template <util::compile_time_string Name>
    void set(frame::row_id_t id, std::nullopt_t) const {
        this->set_computed_null(this->runtime_storage().field_index(util::symbol{Name.view()}), id);
    }

    template <util::compile_time_string Name, frame::cell_type Cell>
    void set_batch(std::span<const frame::row_id_t> ids, const frame::ColumnBatch<Cell> &batch) const {
        this->set_computed_batch(this->runtime_storage().field_index(util::symbol{Name.view()}), ids, batch);
    }

    template <frame::cell_type Cell>
        requires std::same_as<Cell, frame::cell_value_t<Cell>>
    void set(util::symbol name, frame::row_id_t id, std::optional<Cell> value) const {
        this->template set_computed_cell<Cell>(this->runtime_storage().field_index(name), id, std::move(value));
    }

    template <frame::cell_type Cell>
        requires(!std::same_as<Cell, frame::cell_value_t<Cell>>)
    void set(util::symbol name, frame::row_id_t id, std::optional<frame::cell_value_t<Cell>> value) const {
        this->template set_computed_cell<Cell>(this->runtime_storage().field_index(name), id, std::move(value));
    }

    template <frame::cell_type Cell>
        requires std::same_as<Cell, frame::cell_value_t<Cell>>
    void set(util::symbol name, frame::row_id_t id, Cell value) const {
        set<Cell>(name, id, std::optional<Cell>{std::move(value)});
    }

    template <frame::cell_type Cell>
        requires(!std::same_as<Cell, frame::cell_value_t<Cell>>)
    void set(util::symbol name, frame::row_id_t id, frame::cell_value_t<Cell> value) const {
        set<Cell>(name, id, std::optional<frame::cell_value_t<Cell>>{std::move(value)});
    }

    void set(util::symbol name, frame::row_id_t id, std::nullopt_t) const {
        this->set_computed_null(this->runtime_storage().field_index(name), id);
    }

    template <frame::cell_type Cell>
        requires std::same_as<Cell, frame::cell_value_t<Cell>>
    void set(std::size_t index, frame::row_id_t id, std::optional<Cell> value) const {
        this->template set_computed_cell<Cell>(index, id, std::move(value));
    }

    template <frame::cell_type Cell>
        requires(!std::same_as<Cell, frame::cell_value_t<Cell>>)
    void set(std::size_t index, frame::row_id_t id, std::optional<frame::cell_value_t<Cell>> value) const {
        this->template set_computed_cell<Cell>(index, id, std::move(value));
    }

    template <frame::cell_type Cell>
        requires std::same_as<Cell, frame::cell_value_t<Cell>>
    void set(std::size_t index, frame::row_id_t id, Cell value) const {
        set<Cell>(index, id, std::optional<Cell>{std::move(value)});
    }

    template <frame::cell_type Cell>
        requires(!std::same_as<Cell, frame::cell_value_t<Cell>>)
    void set(std::size_t index, frame::row_id_t id, frame::cell_value_t<Cell> value) const {
        set<Cell>(index, id, std::optional<frame::cell_value_t<Cell>>{std::move(value)});
    }

    void set(std::size_t index, frame::row_id_t id, std::nullopt_t) const {
        this->set_computed_null(index, id);
    }

    template <frame::cell_type Cell>
    void set_batch(util::symbol name, std::span<const frame::row_id_t> ids,
                   const frame::ColumnBatch<Cell> &batch) const {
        this->set_computed_batch(this->runtime_storage().field_index(name), ids, batch);
    }

    template <frame::cell_type Cell>
    void set_batch(std::size_t index, std::span<const frame::row_id_t> ids,
                   const frame::ColumnBatch<Cell> &batch) const {
        this->set_computed_batch(index, ids, batch);
    }
};

template <template <template <typename, auto...> typename> typename Schema, auto... Properties>
struct time_series_type_traits<frame::TSF<Schema, Properties...>> {
    using semantic_type = TimeSeriesType;
    static constexpr bool generic = frame::details::frame_schema_declaration_traits<Schema>::is_schema_variable ||
                                    frame::details::frame_schema_declaration_traits<Schema>::has_generic_fields;
    static constexpr bool supported = frame::details::frame_schema_declaration_traits<Schema>::fields_supported;

    template <typename Scope, std::size_t Index, TimeSeriesTypeRole Role>
    static const TimeSeriesType &get(GuaranteeParameter guarantee) {
        if (!guarantee.is_resolved()) {
            return frame::frame_series_type(frame::frame_schema_type<Schema>(), guarantee);
        }
        return frame::frame_time_series_type<Schema>(*guarantee.value());
    }
};

template <template <template <typename, auto...> typename> typename Schema>
struct scalar_declaration_traits<frame::Frame<Schema>> {
    static constexpr bool generic = frame::details::frame_schema_declaration_traits<Schema>::is_schema_variable ||
                                    frame::details::frame_schema_declaration_traits<Schema>::has_generic_fields;
    static constexpr bool is_collection = false;
    static constexpr bool supports_implicit_argument = false;
    static constexpr bool supports_time_series = frame::details::frame_schema_declaration_traits<Schema>::fields_supported;
};

template <template <template <typename, auto...> typename> typename Schema>
struct declaration_variable_traits<frame::Frame<Schema>> {
    template <typename Visitor> static void for_each(Visitor &&visitor) {
        frame::details::frame_schema_declaration_traits<Schema>::for_each(std::forward<Visitor>(visitor));
    }
};

template <template <template <typename, auto...> typename> typename Schema, auto... Properties>
struct declaration_variable_traits<frame::TSF<Schema, Properties...>> {
    template <typename Visitor> static void for_each(Visitor &&visitor) {
        frame::details::frame_schema_declaration_traits<Schema>::for_each(visitor);
        TimeSeriesDeclarationProperties<Properties...>::for_each_variable(std::forward<Visitor>(visitor));
    }
};

template <template <template <typename, auto...> typename> typename Schema, auto... Properties>
struct time_series_runtime_traits<frame::TSF<Schema, Properties...>> {
    static const TimeSeriesRuntimeType &get(const TimeSeriesType &type) {
        return frame::frame_time_series_runtime_type<Schema>(type);
    }
};

template <template <template <typename, auto...> typename> typename Schema, auto... Properties>
struct output_declaration_traits<Out<frame::TSF<Schema, Properties...>, frame::view>> {
    using time_series_type = frame::TSF<Schema, Properties...>;
    static const TimeSeriesRuntimeType &runtime(const TimeSeriesType &type) {
        return frame::frame_view_time_series_runtime_type<Schema>(type);
    }
};

template <template <template <typename, auto...> typename> typename Schema, auto... Properties, auto Option>
    requires frame::is_computed_option<std::remove_cv_t<decltype(Option)>>::value
struct output_declaration_traits<Out<frame::TSF<Schema, Properties...>, Option>> {
    using time_series_type = frame::TSF<Schema, Properties...>;
    static const TimeSeriesRuntimeType &runtime(const TimeSeriesType &type) {
        return frame::details::ComputedFrameRuntime<std::remove_cv_t<decltype(Option)>>::template get<Schema>(type);
    }
};

} // namespace hg

namespace hg::frame {

template <template <template <typename, auto...> typename> typename TargetSchema,
          util::compile_time_string... Names,
          template <template <typename, auto...> typename> typename SourceSchema, auto... Properties>
auto project(wp<TSF<SourceSchema, Properties...>> source) {
    const auto &target_schema = static_cast<const Schema &>(frame_schema_type<TargetSchema>());
    if (target_schema.field_count() != sizeof...(Names))
        throw WiringError{"frame::project target schema has a different number of columns"};

    const auto source_names = std::array<util::symbol, sizeof...(Names)>{util::symbol{Names.view()}...};
    auto selections = std::vector<WiringArgument>{};
    selections.reserve(sizeof...(Names));
    for (auto index = std::size_t{}; index != sizeof...(Names); ++index) {
        auto expression = col(source_names[index]);
        selections.emplace_back(target_schema.field(index).name,
                                ScalarValue<>{ScalarValue<Expression>{std::move(expression)}});
    }
    const auto packed = bundle(std::span<const WiringArgument>{selections});
    return wp<TSF<TargetSchema>>{operators::select[type<TSF<TargetSchema>>](source, packed)};
}

} // namespace hg::frame

namespace hg {

template <template <template <typename, auto...> typename> typename Schema>
struct scalar_type_traits<frame::Frame<Schema>> {
    static const ScalarType &type() {
        const auto &type = frame::frame_type(frame::frame_schema_type<Schema>());
        if (type.is_resolved())
            frame::frame_snapshot_runtime_type(type);
        return type;
    }
};

template <template <template <typename, auto...> typename> typename Schema>
struct scalar_storage_traits<frame::Frame<Schema>> {
    using stored_type = frame::FrameSnapshotStorage;
    using value_type = frame::FrameView<Schema>;
    static constexpr bool supports_byte_copy_initialization = true;
    static constexpr bool supports_equality = true;
    static constexpr bool supports_hash = false;
    static constexpr bool supports_alternative_layouts = true;
    static constexpr bool uses_variable_memory = true;
    static constexpr bool requires_finalization = true;
    static constexpr bool assign_uses_memory_resource = true;

    static const ScalarRuntimeType &runtime_type(const ScalarType &type) {
        return frame::frame_snapshot_runtime_type(static_cast<const frame::FrameType &>(type));
    }

    static value_type read(const stored_type &source) {
        const auto input = cpp_scalar_runtime_type<frame::Frame<Schema>>().borrow(std::addressof(source));
        return read_value(input);
    }

    static value_type read_value(const ScalarData &source) {
        const auto &runtime = static_cast<const frame::FrameScalarRuntimeType &>(source.runtime_type());
        return frame::details::frame_view<Schema>(runtime.read_storage(source), source);
    }

    static ScalarData borrow_value(const value_type &value) noexcept {
        if (!value.source_data().empty())
            return value.source_data();
        return frame::details::frame_view_scalar_runtime_type<Schema>().borrow(std::addressof(value));
    }

    static bool equals(value_type left, value_type right) { return borrow_value(left).equals(borrow_value(right)); }

    static const ScalarRuntimeType &runtime_type_for_copy(const ScalarData &source) {
        const auto &runtime = static_cast<const frame::FrameScalarRuntimeType &>(source.runtime_type());
        const auto storage = runtime.read_storage(source);
        if (storage.schema == nullptr)
            throw std::invalid_argument{"frame scalar source has no schema"};
        return frame::frame_snapshot_runtime_type(frame::frame_type(*storage.schema));
    }

    static void construct(stored_type *destination, value_type source, allocator &memory) {
        std::construct_at(destination);
        try {
            copy_value(*destination, borrow_value(source), memory);
        } catch (...) {
            if (auto *owner = std::exchange(destination->owner, nullptr))
                owner->release();
            std::destroy_at(destination);
            throw;
        }
    }

    static void copy_construct(stored_type *destination, const stored_type &source, allocator &memory) {
        static_cast<void>(memory);
        auto *owner = source.owner;
        if (owner != nullptr)
            owner->retain();
        std::construct_at(destination, stored_type{owner});
    }

    static void assign(stored_type &destination, value_type source, allocator &memory) {
        auto replacement = stored_type{};
        construct(std::addressof(replacement), std::move(source), memory);
        auto *previous = std::exchange(destination.owner, std::exchange(replacement.owner, nullptr));
        if (previous != nullptr)
            previous->release();
        std::destroy_at(std::addressof(replacement));
    }

    static void destroy(stored_type *value, allocator &) noexcept {
        if (auto *owner = std::exchange(value->owner, nullptr))
            owner->release();
        std::destroy_at(value);
    }

  private:
    static void copy_value(stored_type &destination, const ScalarData &source, allocator &memory) {
        frame::details::copy_frame_snapshot_value(destination, source, memory);
    }
};

} // namespace hg

namespace hg::frame {

inline ScalarValue<Frame<hg::SCHEMA>> make_frame_value(allocator &memory, const hg::Schema &schema,
                                                       std::size_t row_count,
                                                       std::span<const ColumnView<>> columns) {
    if (!schema.is_resolved())
        throw std::invalid_argument{"frame value requires a resolved schema"};
    if (schema.field_count() != columns.size())
        throw std::invalid_argument{"frame column count does not match the schema"};

    for (auto index = std::size_t{}; index != columns.size(); ++index) {
        const auto &field = schema.field(index);
        if (field.optional)
            throw std::invalid_argument{"frame schema columns must be present"};
        const auto &column = columns[index];
        const auto binding = details::runtime_frame_column_binding(column);
        if (field.type != binding.cell_type)
            throw std::invalid_argument{"frame column type does not match the schema"};
        if (column.size() != row_count)
            throw std::invalid_argument{"frame columns have different lengths"};
    }

    auto source = FrameReadStorage{};
    source.schema = std::addressof(schema);
    source.valid = true;
    source.size = row_count;
    source.columns_context = std::addressof(columns);
    source.column_binding = [](const void *context, std::size_t index) {
        const auto &values = *static_cast<const std::span<const ColumnView<> > *>(context);
        return details::runtime_frame_column_binding(values[index]);
    };
    details::validate_frame_key_uniqueness(source);

    auto staged = FrameSnapshotStorage{};
    details::copy_frame_snapshot_storage(staged, details::native_frame_layout(schema), source, memory);
    auto release_staged = util::scope_exit{[&]() noexcept {
        if (auto *owner = std::exchange(staged.owner, nullptr))
            owner->release();
    }};
    const auto &runtime = frame_snapshot_runtime_type(frame_type(schema));
    const auto borrowed = Scalar<Frame<hg::SCHEMA>>::from(runtime, std::addressof(staged));
    return ScalarValue<Frame<hg::SCHEMA>>{borrowed, memory};
}

inline ScalarValue<Frame<hg::SCHEMA>> make_frame_value(const hg::Schema &schema, std::size_t row_count,
                                                       std::span<const ColumnView<>> columns) {
    auto memory = hg::details::current_scalar_allocator();
    return make_frame_value(memory, schema, row_count, columns);
}

} // namespace hg::frame
