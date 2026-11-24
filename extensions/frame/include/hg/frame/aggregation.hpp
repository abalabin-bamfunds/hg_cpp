#pragma once

#include <hg/frame/column.hpp>
#include <hg/frame/export.hpp>
#include <hg/scalar/dispatch.hpp>
#include <hg/scalar/opaque.hpp>
#include <hg/scalar/scalar.hpp>
#include <hg/operator.hpp>

#include <concepts>
#include <memory>
#include <optional>
#include <span>
#include <type_traits>
#include <utility>

namespace hg::frame {

// Extension-facing row membership. The aggregation node owns the mapping and updates it before applying kernels.
// Row IDs and group positions are independent. This view is valid only during the result call.
struct AggregationRows {
    using group_size_function = std::size_t (*)(const void *, std::uint32_t);

    RowSet rows;
    const void *context{};
    std::uint32_t (*group_at)(const void *, row_id_t){};
    group_size_function group_size_at{};

    std::uint32_t group(row_id_t id) const { return group_at(context, id); }
    std::size_t group_size(std::uint32_t index) const { return group_size_at(context, index); }
};

enum class AggregationInputRetention { none, validity, values };

// Borrowed input retained by the aggregation node. Requested validity and values remain readable until all
// receiving states have consumed the previous batch. value(id) requires is_valid(id).
template <cell_type ARG> struct AggregationInput {
    const util::index<> *valid_rows{};
    const ColumnValueStorage<ARG> *storage{};

    bool is_valid(row_id_t id) const noexcept { return valid_rows->contains(id); }
    cell_value_t<ARG> value(row_id_t id) const noexcept { return storage->value(id); }
};

namespace details {

// Returns the length of the initial consecutive-ID run in a nonempty span.
inline auto consecutive_row_count(std::span<const row_id_t> rows) noexcept {
    auto count = std::size_t{1};
    while (count != rows.size() && rows[count] == std::uint64_t{rows.front()} + count)
        ++count;
    return count;
}

class AggregationInputCache {
  public:
    virtual ~AggregationInputCache() = default;
    virtual const util::index<> &valid_rows() const noexcept = 0;
    virtual void remove(std::span<const row_id_t> rows) = 0;
    virtual void update(std::span<const row_id_t> rows, const ColumnBatch<> &values) = 0;
};

class AggregationValidityCache final : public AggregationInputCache {
  public:
    explicit AggregationValidityCache(allocator memory) : memory_{memory} {}
    ~AggregationValidityCache() override { valid_rows_.release(memory_.memory_resource()); }

    const util::index<> &valid_rows() const noexcept override { return valid_rows_; }
    void remove(std::span<const row_id_t> rows) override {
        for (const auto id : rows)
            valid_rows_.reset(id);
    }
    void update(std::span<const row_id_t> rows, const ColumnBatch<> &values) override {
        auto position = std::size_t{};
        while (position != rows.size()) {
            const auto end = position + consecutive_row_count(rows.subspan(position));
            while (position != end) {
                const auto batch = values.subspan(position, end - position);
                const auto count = batch.valid.first_invalid(batch.first_slot, batch.size);
                if (count == 0) {
                    valid_rows_.reset(rows[position]);
                    ++position;
                    continue;
                }
                valid_rows_.set_range(rows[position], static_cast<std::uint32_t>(count), memory_.memory_resource());
                position += count;
            }
        }
    }

  private:
    allocator memory_;
    util::index<> valid_rows_;
};

template <cell_type ARG> class AggregationValueCache final : public AggregationInputCache {
  public:
    explicit AggregationValueCache(allocator memory) : memory_{memory} {}
    ~AggregationValueCache() override {
        values_.release(valid_rows_, memory_);
        valid_rows_.release(memory_.memory_resource());
    }

    const util::index<> &valid_rows() const noexcept override { return valid_rows_; }
    const ColumnValueStorage<ARG> &values() const noexcept { return values_; }
    void remove(std::span<const row_id_t> rows) override {
        for (const auto id : rows) {
            if (!valid_rows_.contains(id))
                continue;
            values_.clear(id, memory_);
            valid_rows_.reset(id);
        }
    }
    void update(std::span<const row_id_t> rows, const ColumnBatch<> &erased_values) override {
        const auto values = erased_values.template as<ARG>();
        auto &memory = memory_.memory_resource();
        auto position = std::size_t{};
        while (position != rows.size()) {
            const auto block = values_.block_containing(rows[position]);
            const auto remaining = std::min<std::uint64_t>(rows.size() - position, block.end - rows[position]);
            const auto end = position + consecutive_row_count(rows.subspan(position, remaining));
            auto valid_end = position;
            while (position != end) {
                const auto id = rows[position];
                if (position >= valid_end) {
                    const auto batch = values.subspan(position, end - position);
                    const auto count = batch.valid.first_invalid(batch.first_slot, batch.size);
                    if (count == 0) {
                        if (valid_rows_.contains(id)) {
                            values_.clear(id, memory_);
                            valid_rows_.reset(id);
                        }
                        ++position;
                        continue;
                    }
                    valid_end = position + count;
                }

                const auto existing_end = valid_rows_.first_unset(
                    id, static_cast<row_id_t>(std::uint64_t{id} + valid_end - position));
                if (existing_end != id) {
                    const auto count = existing_end - id;
                    values_.assign_run(id, count, values, position, memory_);
                    position += count;
                    continue;
                }
                if constexpr (std::same_as<ARG, bool>) {
                    valid_rows_.grow(id + 1, memory);
                    values_.set_from(id, values, position, memory_);
                    valid_rows_.set(id, memory);
                    ++position;
                } else {
                    auto count = std::size_t{1};
                    while (position + count != valid_end && !valid_rows_.contains(rows[position + count]))
                        ++count;
                    valid_rows_.grow(static_cast<row_id_t>(std::uint64_t{id} + count), memory);
                    values_.set_run(id, static_cast<std::uint32_t>(count), [&](auto *stored, std::size_t offset) {
                        values.construct_at(stored, position + offset, memory_);
                    }, memory_);
                    valid_rows_.set_range(id, static_cast<std::uint32_t>(count), memory);
                    position += count;
                }
            }
        }
    }

  private:
    allocator memory_;
    ColumnValueStorage<ARG> values_;
    util::index<> valid_rows_;
};

// Erased state consumed by the aggregation node. Registration generates its typed implementation adapter.
class AggregationState {
  public:
    virtual ~AggregationState() = default;
    virtual void add_group(std::uint32_t group) = 0;
    virtual void erase_group(std::uint32_t group) = 0;
    virtual void remove(std::span<const row_id_t> rows, std::span<const std::uint32_t> groups) = 0;
    virtual void move(std::span<const row_id_t> rows, std::span<const std::uint32_t> previous_groups,
                      std::span<const std::uint32_t> groups) = 0;
    virtual void update(std::span<const row_id_t> rows, std::span<const std::uint32_t> groups,
                        const ColumnBatch<> &values) = 0;
    virtual std::optional<Scalar<>> result(std::uint32_t group, const AggregationRows &membership) = 0;
};

} // namespace details

// Wiring selects this adapter from the operation's registry. Evaluation constructs one state per aggregation.
struct AggregationFunctionAdapter {
    const ScalarType *result_type{};
    AggregationInputRetention input_retention{};
    std::unique_ptr<details::AggregationInputCache> (*create_input)(AggregationInputRetention, allocator){};
    std::unique_ptr<details::AggregationState> (*create)(allocator, const details::AggregationInputCache *){};
};

namespace details {

template <cell_type RESULT, cell_type ARG, typename STATE>
class AggregationFunctionAdapterFactory final : public AggregationState {
    using Result = decltype(std::declval<STATE &>().result(std::uint32_t{}, std::declval<const AggregationRows &>()));
    static_assert(std::same_as<Result, cell_value_t<RESULT>> ||
                  std::same_as<Result, std::optional<cell_value_t<RESULT>>>,
                  "aggregation result must match its registered result cell type");

  public:
    AggregationFunctionAdapterFactory(allocator memory, AggregationInput<ARG> input)
        : memory_{memory}, state_{memory, input} {}
    ~AggregationFunctionAdapterFactory() override {
        scalar_storage_traits<RESULT>::destroy(&result_, memory_);
    }

    static std::unique_ptr<AggregationInputCache> create_input(AggregationInputRetention retention, allocator memory) {
        if (retention == AggregationInputRetention::none)
            return nullptr;
        if (retention == AggregationInputRetention::validity)
            return std::make_unique<AggregationValidityCache>(memory);
        return std::make_unique<AggregationValueCache<ARG>>(memory);
    }
    static std::unique_ptr<AggregationState> create(allocator memory, const AggregationInputCache *cache) {
        auto input = AggregationInput<ARG>{};
        if constexpr (STATE::input_retention != AggregationInputRetention::none)
            input.valid_rows = &cache->valid_rows();
        if constexpr (STATE::input_retention == AggregationInputRetention::values)
            input.storage = &static_cast<const AggregationValueCache<ARG> *>(cache)->values();
        return std::make_unique<AggregationFunctionAdapterFactory>(memory, input);
    }

    void add_group(std::uint32_t group) override { state_.add_group(group); }
    void erase_group(std::uint32_t group) override { state_.erase_group(group); }
    void remove(std::span<const row_id_t> rows, std::span<const std::uint32_t> groups) override {
        state_.remove(rows, groups);
    }
    void move(std::span<const row_id_t> rows, std::span<const std::uint32_t> previous_groups,
              std::span<const std::uint32_t> groups) override {
        state_.move(rows, previous_groups, groups);
    }
    void update(std::span<const row_id_t> rows, std::span<const std::uint32_t> groups,
                const ColumnBatch<> &values) override {
        state_.update(rows, groups, values.template as<ARG>());
    }
    std::optional<Scalar<>> result(std::uint32_t group, const AggregationRows &membership) override {
        const auto value = std::optional<cell_value_t<RESULT>>{state_.result(group, membership)};
        if (!value)
            return std::nullopt;
        scalar_storage_traits<RESULT>::assign(result_, *value, memory_);
        return Scalar<>::from<RESULT>(result_);
    }

  private:
    allocator memory_;
    STATE state_;
    cell_stored_t<RESULT> result_{};
};

} // namespace details

// Extension-facing registration. STATE declares static constexpr input_retention and is constructed with
// allocator and AggregationInput<ARG>. It owns group state and any operation-specific contributions.
// It supplies add_group, erase_group, remove, move, update(..., const ColumnBatch<ARG>&), and
// result(group, membership), returning cell_value_t<RESULT> or its optional form. Row and group spans have equal
// lengths; IDs are unique within each call and update values are aligned with them. Input batches are borrowed
// for the call. Retained input remains unchanged across all receiving states' remove, move and update calls;
// the node clears removed IDs after all removals and replaces a batch after all updates. result sees current
// retained input. Validity retention permits is_valid; value retention also permits value. The adapter owns its
// published result storage until its next result call or destruction. Dispatch and type erasure occur once per block.
// Registration returns true when it inserts a handler. A duplicate ARG registration returns false and keeps the
// existing handler.
template <cell_type RESULT, cell_type ARG, typename STATE>
[[nodiscard]] bool register_aggregation_function(ScalarDispatch<AggregationFunctionAdapter> &functions) {
    using Factory = details::AggregationFunctionAdapterFactory<RESULT, ARG, STATE>;
    return functions.add(cpp_scalar_type<ARG>(),
                         AggregationFunctionAdapter{&cpp_scalar_type<RESULT>(), STATE::input_retention,
                                                    &Factory::create_input, &Factory::create});
}

// An aggregation expression retains this registry as an ordinary scalar. Wiring selects its operand kernel.
using AggregationOperation = Opaque<const ScalarDispatch<AggregationFunctionAdapter> *>;

HG_FRAME_EXPORT const ScalarDispatch<AggregationFunctionAdapter> &sum_aggregation_kernels();
HG_FRAME_EXPORT const ScalarDispatch<AggregationFunctionAdapter> &count_non_null_aggregation_kernels();
HG_FRAME_EXPORT const ScalarDispatch<AggregationFunctionAdapter> &row_count_aggregation_kernels();
HG_FRAME_EXPORT const ScalarDispatch<AggregationFunctionAdapter> &mean_aggregation_kernels();
HG_FRAME_EXPORT const ScalarDispatch<AggregationFunctionAdapter> &min_aggregation_kernels();
HG_FRAME_EXPORT const ScalarDispatch<AggregationFunctionAdapter> &max_aggregation_kernels();

extern HG_FRAME_EXPORT operator_<OUT, auto(TS_T) -> OUT> count_non_null;

} // namespace hg::frame
