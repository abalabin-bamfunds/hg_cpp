#pragma once

#include <hg/frame/frame.hpp>
#include <hg/frame/tsc.hpp>
#include <hg/graph.hpp>
#include <hg/scalar/list/scalar.hpp>
#include <hg/time_series/tsb/details/wiring.hpp>
#include "expression_evaluation.hpp"
#include <algorithm>
#include <memory_resource>
#include <unordered_map>
#include <variant>

namespace hg::frame::details {

using GroupKey = std::pmr::vector<KeyValue>;

struct GroupKeyHash {
    std::size_t operator()(std::span<const KeyValue> key) const {
        auto hash = std::size_t{};
        for (const auto &cell : key)
            hash ^= key_value_hash(cell) + std::size_t{0x9e3779b9} + (hash << 6) + (hash >> 2);
        return hash;
    }
};

struct GroupKeyEqual {
    bool operator()(std::span<const KeyValue> left, std::span<const KeyValue> right) const {
        return key_values_equal(left, right);
    }
};

struct GroupingColumn {
    std::size_t field_index{};
    ErasedColumnSeriesView (*read)(const TimeSeriesInputData &);
    RowChanges (*changes)(const TimeSeriesInputData &);
    void (*append)(GroupKey &, const ColumnBatch<> &, std::size_t, allocator);
};

struct AggregationOperandGroup {
    CompiledExpressionOwner expression;
    std::vector<std::size_t> aggregations;
    AggregationInputRetention input_retention{};
};

using OperandIdentity = std::variant<const void *, const hg::details::WiringRecord *>;
using OperandCache = std::unordered_map<OperandIdentity, WiringPoint>;

struct PublicationColumn {
    std::size_t value_alignment{};
    std::size_t value_bits{};
    std::size_t byte_prefix{};
    std::size_t bit_prefix{};
    void (*store)(void *, std::size_t, Scalar<>, allocator &){};
    void (*construct_frame_batch)(FrameColumnBatch *, std::size_t, std::size_t, const void *,
                                  const std::uint8_t *, std::span<const std::size_t>){};
    void (*finalize)(void *, std::size_t, const std::uint8_t *, allocator &) noexcept{};
    void (*publish)(const FrameFieldWriter &, std::span<const row_id_t>, const ColumnBatch<> &){};
};

template <cell_type Cell> PublicationColumn publication_column() {
    using Traits = scalar_storage_traits<Cell>;
    using Stored = cell_stored_t<Cell>;
    auto finalize = static_cast<void (*)(void *, std::size_t, const std::uint8_t *, allocator &) noexcept>(nullptr);
    if constexpr (Traits::requires_finalization)
        finalize = [](void *values, std::size_t size, const std::uint8_t *validity, allocator &memory) noexcept {
            for (auto position = std::size_t{}; position != size; ++position)
                if ((validity[position / 8] & (std::uint8_t{1} << (position % 8))) != 0)
                    Traits::destroy(static_cast<Stored *>(values) + position, memory);
        };
    return {
        .value_alignment = alignof(Stored),
        .value_bits = packed_column_value<Cell> ? std::size_t{1} : sizeof(Stored) * 8,
        .store = [](void *values, std::size_t position, Scalar<> value, allocator &memory) {
            const auto typed = Scalar<Cell>::from(value);
            if constexpr (std::same_as<Cell, bool>) {
                auto *bits = static_cast<std::uint8_t *>(values);
                const auto mask = std::uint8_t{1} << (position % 8);
                if (typed.value())
                    bits[position / 8] |= mask;
                else
                    bits[position / 8] &= static_cast<std::uint8_t>(~mask);
            } else {
                auto *destination = static_cast<Stored *>(values) + position;
                const auto &source = *static_cast<const Stored *>(typed.data());
                if constexpr (requires { Traits::copy_construct(destination, source, memory); })
                    Traits::copy_construct(destination, source, memory);
                else
                    Traits::construct(destination, Traits::read(source), memory);
            }
        },
        .construct_frame_batch = [](FrameColumnBatch *destination, std::size_t column, std::size_t size,
                                    const void *values, const std::uint8_t *validity,
                                    std::span<const std::size_t> positions) {
            auto selected_positions = std::optional<std::span<const std::size_t>>{};
            if (positions.size() != size)
                selected_positions = positions;
            std::construct_at(destination, column,
                              ColumnBatch<Cell>{0, size, static_cast<typename ColumnValueTraits<Cell>::pointer>(values),
                                                0, ColumnBatchValidity::from_bitmap(validity, 0)},
                              selected_positions);
        },
        .finalize = finalize,
        .publish = [](const FrameFieldWriter &writer, std::span<const row_id_t> ids, const ColumnBatch<> &batch) {
            writer.set_batch<Cell>(ids, batch.as<Cell>());
        }};
}

inline PublicationColumn publication_column(const Type &type) {
    return visit_cell_type(type, []<typename Cell>(std::type_identity<Cell>) { return publication_column<Cell>(); });
}

struct AggregationPublicationLayout {
    std::size_t position_counts{};
    std::size_t set_batches{};
    std::size_t add_batches{};
    std::size_t positions{};
    std::size_t value_byte_stride{};
    std::size_t value_bit_count{};
    std::size_t alignment{std::max({alignof(std::size_t), alignof(FrameColumnBatch), alignof(ColumnBatch<>)})};

    static std::size_t align_offset(std::size_t offset, std::size_t alignment) noexcept {
        return (offset + alignment - 1) & ~(alignment - 1);
    }

    template <typename T> static std::size_t add_array(std::size_t &size, std::size_t count) noexcept {
        size = align_offset(size, alignof(T));
        const auto offset = size;
        size += count * sizeof(T);
        return offset;
    }

    void compile(std::span<PublicationColumn> columns) noexcept {
        auto offset = std::size_t{};
        position_counts = add_array<std::size_t>(offset, columns.size());
        set_batches = add_array<FrameColumnBatch>(offset, columns.size());
        add_batches = add_array<ColumnBatch<>>(offset, columns.size());
        positions = align_offset(offset, alignof(std::size_t));

        for (auto &column : columns) {
            alignment = std::max(alignment, column.value_alignment);
            if (column.value_bits == 1) {
                column.bit_prefix = value_bit_count++;
                continue;
            }
            value_byte_stride = align_offset(value_byte_stride, column.value_alignment);
            column.byte_prefix = value_byte_stride;
            value_byte_stride += column.value_bits / 8;
        }
        value_byte_stride = align_offset(value_byte_stride, alignment);
        for (auto &column : columns)
            if (column.value_bits == 1)
                column.byte_prefix = value_byte_stride;
    }
};

class AggregationPublicationBuffer {
  public:
    AggregationPublicationBuffer(std::span<const PublicationColumn> columns, const AggregationPublicationLayout &layout,
                             std::size_t capacity, std::pmr::memory_resource &scratch, allocator memory)
        : columns_{columns}, layout_{layout}, capacity_{capacity}, scratch_{scratch}, memory_{memory} {
        if (columns_.empty())
            return;

        validity_bytes_ = (capacity_ + 7) / 8;
        const auto position_bytes = columns_.size() * capacity_ * sizeof(std::size_t);
        const auto validity_offset = layout_.positions + position_bytes;
        const auto values_offset = AggregationPublicationLayout::align_offset(
            validity_offset + columns_.size() * validity_bytes_, layout_.alignment);
        const auto value_bytes = layout_.value_byte_stride * capacity_ + layout_.value_bit_count * validity_bytes_;
        storage_size_ = values_offset + value_bytes;
        storage_ = static_cast<std::byte *>(scratch_.allocate(storage_size_, layout_.alignment));
        position_counts_ = reinterpret_cast<std::size_t *>(storage_ + layout_.position_counts);
        set_batches_ = reinterpret_cast<FrameColumnBatch *>(storage_ + layout_.set_batches);
        add_batches_ = reinterpret_cast<ColumnBatch<> *>(storage_ + layout_.add_batches);
        positions_ = reinterpret_cast<std::size_t *>(storage_ + layout_.positions);
        validity_ = reinterpret_cast<std::uint8_t *>(storage_ + validity_offset);
        values_ = storage_ + values_offset;

        const auto validity_size = columns_.size() * validity_bytes_;
        std::uninitialized_value_construct_n(validity_, validity_size);
        if (layout_.value_bit_count != 0)
            std::uninitialized_value_construct_n(
                reinterpret_cast<std::uint8_t *>(values_ + layout_.value_byte_stride * capacity_),
                layout_.value_bit_count * validity_bytes_);
    }

    AggregationPublicationBuffer(const AggregationPublicationBuffer &) = delete;
    AggregationPublicationBuffer &operator=(const AggregationPublicationBuffer &) = delete;

    ~AggregationPublicationBuffer() {
        finish_batch(false);
        clear_batch_descriptors();
        if (storage_ != nullptr)
            scratch_.deallocate(storage_, storage_size_, layout_.alignment);
    }

    void begin_batch(std::size_t size) noexcept {
        finish_batch(true);
        clear_batch_descriptors();
        for (auto column = std::size_t{}; column != columns_.size(); ++column)
            std::construct_at(position_counts_ + column, std::size_t{});
        active_size_ = size;
    }

    void store(std::size_t column, std::size_t position, Scalar<> value) {
        columns_[column].store(values(column), position, value, memory_);
        validity(column)[position / 8] |= std::uint8_t{1} << (position % 8);
    }

    void add_position(std::size_t column, std::size_t position) noexcept {
        std::construct_at(positions_ + column * capacity_ + position_counts_[column]++, position);
    }

    std::span<const std::size_t> positions(std::size_t column) const noexcept {
        return {positions_ + column * capacity_, position_counts_[column]};
    }

    ColumnBatch<> batch(std::size_t column, std::size_t size) const noexcept {
        return {0, size, values(column), 0, columns_[column].value_bits,
                ColumnBatchValidity::from_bitmap(validity(column), 0)};
    }

    void add_batch(std::size_t column, std::size_t size) {
        std::construct_at(add_batches_ + add_batch_count_, batch(column, size));
        ++add_batch_count_;
    }

    void set_batch(std::size_t column, std::size_t size) {
        columns_[column].construct_frame_batch(set_batches_ + set_batch_count_, column, size, values(column),
                                               validity(column), positions(column));
        ++set_batch_count_;
    }

    std::span<const FrameColumnBatch> set_batches() const noexcept {
        return {set_batches_, set_batch_count_};
    }

    std::span<const ColumnBatch<>> add_batches() const noexcept {
        return {add_batches_, add_batch_count_};
    }

  private:
    void finish_batch(bool reset) noexcept {
        if (active_size_ == 0)
            return;
        const auto bytes = (active_size_ + 7) / 8;
        for (auto column = std::size_t{}; column != columns_.size(); ++column) {
            if (columns_[column].finalize != nullptr)
                columns_[column].finalize(values(column), active_size_, validity(column), memory_);
            if (reset) {
                std::ranges::fill_n(validity(column), bytes, std::uint8_t{});
                if (columns_[column].value_bits == 1)
                    std::ranges::fill_n(static_cast<std::byte *>(values(column)), bytes, std::byte{});
            }
        }
        active_size_ = 0;
    }

    void clear_batch_descriptors() noexcept {
        if (set_batch_count_ != 0)
            std::destroy_n(set_batches_, set_batch_count_);
        if (add_batch_count_ != 0)
            std::destroy_n(add_batches_, add_batch_count_);
        set_batch_count_ = 0;
        add_batch_count_ = 0;
    }

    void *values(std::size_t column) noexcept {
        const auto &layout = columns_[column];
        return values_ + layout.byte_prefix * capacity_ + layout.bit_prefix * validity_bytes_;
    }
    const void *values(std::size_t column) const noexcept {
        const auto &layout = columns_[column];
        return values_ + layout.byte_prefix * capacity_ + layout.bit_prefix * validity_bytes_;
    }
    std::uint8_t *validity(std::size_t column) noexcept {
        return validity_ + column * validity_bytes_;
    }
    const std::uint8_t *validity(std::size_t column) const noexcept {
        return validity_ + column * validity_bytes_;
    }

    std::span<const PublicationColumn> columns_;
    const AggregationPublicationLayout &layout_;
    std::size_t capacity_{};
    std::size_t active_size_{};
    std::pmr::memory_resource &scratch_;
    allocator memory_;
    std::size_t storage_size_{};
    std::size_t validity_bytes_{};
    std::byte *storage_{};
    std::byte *values_{};
    std::uint8_t *validity_{};
    std::size_t *positions_{};
    std::size_t *position_counts_{};
    FrameColumnBatch *set_batches_{};
    ColumnBatch<> *add_batches_{};
    std::size_t set_batch_count_{};
    std::size_t add_batch_count_{};
};

inline const Schema &resolved_frame_schema(WiringPoint source) {
    const auto *frame_type = dynamic_cast<const FrameSeriesType *>(std::addressof(source.type().dereferenced_type()));
    if (frame_type == nullptr)
        throw WiringError{"frame::group_by requires a TSF input"};
    const auto *schema = dynamic_cast<const Schema *>(std::addressof(frame_type->schema_type()));
    if (schema == nullptr || !schema->is_resolved())
        throw WiringError{"frame::group_by requires a resolved source schema"};
    return *schema;
}

inline WiringArgument bundle_argument(WiringPoint bundle, util::symbol name) {
    const auto &type = static_cast<const TimeSeriesBundleType &>(bundle.type().dereferenced_type());
    const auto index = type.find_item_index(name);
    if (!index)
        throw WiringError{"frame group expression is missing a required field"};
    return hg::details::time_series_bundle_argument(bundle, *index);
}

inline std::vector<WiringArgument> bundle_arguments(WiringPoint bundle) {
    const auto &type = static_cast<const TimeSeriesBundleType &>(bundle.type().dereferenced_type());
    auto arguments = std::vector<WiringArgument>{};
    arguments.reserve(type.item_count());
    for (auto index = std::size_t{}; index != type.item_count(); ++index) {
        auto argument = hg::details::time_series_bundle_argument(bundle, index);
        argument.set_name(type.item_name(index));
        arguments.push_back(std::move(argument));
    }
    return arguments;
}

struct BoundAggregation {
    WiringPoint operand;
    AggregationFunctionAdapter kernel;
};

inline const ScalarType &aggregation_operand_type(WiringPoint operand) {
    const auto &type = operand.type().dereferenced_type();
    if (const auto *column = dynamic_cast<const ColumnSeriesType *>(&type))
        return column->cell_type();
    return static_cast<const TimeSeriesValueType &>(type).value_type();
}

inline WiringPoint bind_aggregation_operand(WiringPoint source, const WiringArgument &argument,
                                               OperandCache &operand_cache) {
    const auto typed_source = wp<TSF<SCHEMA>>{source};
    return [&]() -> WiringPoint {
        if (argument.is_scalar() && &argument.type() == &scalar_type_traits<Expression>::type()) {
            const auto scalar = argument.scalar();
            const auto expression = Scalar<Expression>::from(scalar).value();
            const auto identity = OperandIdentity{expression.identity()};
            if (const auto found = operand_cache.find(identity); found != operand_cache.end())
                return found->second;
            auto bound = bind_expression(typed_source, expression);
            operand_cache.emplace(identity, bound);
            return bound;
        }
        if (argument.is_time_series() && is_mixed_expression_bundle_type(argument.time_series().type())) {
            const auto mixed = argument.time_series();
            const auto *identity = mixed.record()->source_identity();
            const auto key = OperandIdentity{identity};
            if (const auto found = operand_cache.find(key); found != operand_cache.end())
                return found->second;
            auto bound = bind_expression(typed_source, wp<>{mixed});
            operand_cache.emplace(key, bound);
            return bound;
        }
        throw WiringError{"aggregation requires a wiring-time Expression or a mixed column expression"};
    }();
}

inline BoundAggregation bind_aggregation(WiringPoint source, const WiringArgument &descriptor, OperandCache &operand_cache) {
    if (!descriptor.is_time_series() || !AggregationExpression::type().accepts(descriptor.time_series().type()))
        throw WiringError{"frame::agg requires aggregation expressions"};
    const auto point = descriptor.time_series();
    const auto operation = bundle_argument(point, util::symbol{"operation"});
    if (!operation.is_scalar() || &operation.type() != &scalar_type_traits<AggregationOperation>::type())
        throw WiringError{"aggregation operation must be available during wiring"};
    const auto operation_value = operation.scalar();
    const auto &kernels = *Scalar<AggregationOperation>::from(operation_value).value();
    const auto argument = bundle_argument(point, util::symbol{"operand"});
    const auto operand = bind_aggregation_operand(source, argument, operand_cache);
    const auto &cell = aggregation_operand_type(operand);
    const auto *kernel = kernels.find(cell);
    if (kernel == nullptr)
        throw WiringError{"aggregation has no kernel for its operand cell type"};
    return {operand, *kernel};
}

inline GroupingColumn grouping_column(const Schema &schema, util::symbol name) {
    const auto *field = schema.find(name);
    const auto index = static_cast<std::size_t>(field - schema.fields().data());
    return visit_cell_type(static_cast<const ScalarType &>(*field->type),
        [&]<typename Cell>(std::type_identity<Cell>) -> GroupingColumn {
            if constexpr (std::same_as<Cell, i64> || std::same_as<Cell, date_t> ||
                          std::same_as<Cell, date_time_t> || std::same_as<Cell, string> ||
                          std::same_as<Cell, symbol>) {
                return {
                    index,
                    [](const TimeSeriesInputData &data) {
                        return ErasedColumnSeriesView{In<TSC<Cell>>{data}.extension_descriptor().storage};
                    },
                    [](const TimeSeriesInputData &data) { return In<TSC<Cell>>{data}.changes(); },
                    [](GroupKey &key, const ColumnBatch<> &batch, std::size_t position, allocator memory) {
                        if (!batch.is_valid(position)) {
                            key.emplace_back();
                            return;
                        }
                        const auto &value = static_cast<const cell_stored_t<Cell> *>(batch.values)[position];
                        if constexpr (std::same_as<Cell, string>)
                            key.emplace_back(ScalarValue<string>{Scalar<string>::from(value), memory});
                        else
                            key.emplace_back(scalar_storage_traits<Cell>::read(value));
                    }};
            } else {
                throw WiringError{"unsupported grouping cell type"};
            }
        });
}


inline std::pair<WiringPoint, WiringPoint> compile_aggregation_operands(
    std::span<const BoundAggregation> bound, std::vector<AggregationOperandGroup> &expressions) {
    auto column_arguments = std::vector<WiringArgument>{};
    auto parameter_arguments = std::vector<WiringArgument>{};
    auto identities = std::unordered_map<const void *, std::size_t>{};
    for (auto index = std::size_t{}; index != bound.size(); ++index) {
        const auto *identity = bound[index].operand.record()->source_identity();
        const auto [found, inserted] = identities.try_emplace(identity, expressions.size());
        const auto expression_index = found->second;
        if (inserted) {
            auto inputs = compile_column_expression(bound[index].operand, column_arguments.size());
            expressions.push_back({inputs.expression.view().value(), {}});
            for (auto column : bundle_arguments(inputs.columns)) {
                column.set_name(util::symbol{"c" + std::to_string(column_arguments.size())});
                column_arguments.push_back(std::move(column));
            }
            parameter_arguments.emplace_back(util::symbol{"p" + std::to_string(expression_index)}, inputs.parameters);
        }
        auto &expression = expressions[expression_index];
        expression.aggregations.push_back(index);
        expression.input_retention = std::max(expression.input_retention, bound[index].kernel.input_retention);
    }
    return {bundle(std::span<const WiringArgument>{column_arguments}),
            bundle(std::span<const WiringArgument>{parameter_arguments})};
}

} // namespace hg::frame::details
