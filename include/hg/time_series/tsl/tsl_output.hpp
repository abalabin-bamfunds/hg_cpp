#pragma once

#include <hg/evaluation_context.hpp>
#include <hg/node/details/output_factory.hpp>
#include <hg/time_series/output_binding.hpp>
#include <hg/time_series/details/output_state.hpp>
#include <hg/time_series/details/contained_time_series_layout.hpp>
#include <hg/time_series/details/scalar_literal.hpp>
#include <hg/time_series/time_series_output.hpp>
#include <hg/time_series/tsl/tsl_input.hpp>
#include <hg/time_series/tsl/tsl_runtime_type.hpp>
#include <hg/time_series/tsl/tsl_storage.hpp>
#include <hg/time_series/tsl/tsl_type.hpp>

#include <stdexcept>
#include <utility>

namespace hg {

template <typename Item, auto Size, auto... Properties> class Out<TSL<Item, Size, Properties...>> {
  public:
    using storage_type = details::time_series_list_storage;

    static constexpr bool sparse_declaration = []() consteval {
        if constexpr (details::size_variable_declaration<decltype(Size)>) {
            return false;
        } else {
            return Size == std::dynamic_extent;
        }
    }();

  public:
    explicit Out(TimeSeriesOutputBinding state) noexcept : state_(std::move(state)) {}
    Out(TimeSeriesState &last_updated, storage_type &value, EvaluationContext &context)
        requires(!details::generic_time_series<TSL<Item, Size, Properties...>> &&
                 !details::size_variable_declaration<decltype(Size)> && Size != std::dynamic_extent)
        : state_{last_updated,
                 &value,
                 cpp_time_series_runtime_type<TSL<Item, Size, Properties...>, TimeSeriesTypeRole::output>(),
                 context} {}

    Out(TimeSeriesState &last_updated, storage_type &value, const TimeSeriesRuntimeType &runtime_type,
        EvaluationContext &context)
        requires(!details::generic_time_series<TSL<Item, Size, Properties...>> &&
                 !details::size_variable_declaration<decltype(Size)> && Size != std::dynamic_extent)
        : state_{last_updated, &value, runtime_type, context} {}

    Out(TimeSeriesState &last_updated, details::sparse_time_series_list_storage &value,
        EvaluationContext &context)
        requires(!details::generic_time_series<TSL<Item, Size, Properties...>> && sparse_declaration)
        : state_{last_updated,
                 &value,
                 cpp_time_series_runtime_type<TSL<Item, Size, Properties...>, TimeSeriesTypeRole::output>(),
                 context} {}

    Out(TimeSeriesState &last_updated, details::sparse_time_series_list_storage &value,
        const TimeSeriesRuntimeType &runtime_type, EvaluationContext &context)
        requires(!details::generic_time_series<TSL<Item, Size, Properties...>> && sparse_declaration)
        : state_{last_updated, &value, runtime_type, context} {}

    Out(Out &&) noexcept = default;
    Out(const Out &) = delete;

    bool valid() const noexcept { return state_->valid(); }
    EvaluationTime last_updated() const noexcept { return state_->last_updated(); }
    const TimeSeriesRuntimeType &runtime_type() const noexcept { return state_->runtime_type(); }
    std::size_t size() const noexcept {
        if (is_sparse()) {
            return valid() ? state_->runtime_type().item_count(state_->data()) : 0;
        }
        return state_->runtime_type().item_count(state_->data());
    }

    void apply(const literal::TimeSeriesLiteral &literal) const {
        const auto sentinel = literal::Sentinel::from(literal);
        if (sentinel) {
            if (*sentinel == literal::SKIP) {
                return;
            }
            if (*sentinel == literal::INVALID) {
                invalidate();
                return;
            }
        }
        apply_values(details::scalar_literal::sequence(literal));
    }

    Out<Item> operator[](std::size_t index) const {
        if (!std::in_range<item_id_t>(index) || index == key_set_item_id) {
            throw std::out_of_range{"time series list item index is out of range"};
        }
        const auto id = static_cast<item_id_t>(index);
        if (is_sparse()) {
            auto &value = sparse_storage();
            const auto &runtime_type = state_->runtime_type();
            const auto &item_runtime_type = runtime_type.item_runtime_type(id);
            const auto item_layout = details::contained_time_series_layout(item_runtime_type);
            const auto item_value_offset = details::contained_time_series_value_offset(item_runtime_type);
            const auto inserted = value.ensure_item(id, item_runtime_type, item_layout, item_value_offset,
                                                    state_->evaluation_time(), details::current_scalar_allocator());
            if (inserted) {
                state_->publish();
            }
        }
        const auto item = state_->runtime_type().item(state_->mutable_data(), id);
        auto *path = state_->add_path(state_->runtime_type(), id);
        return details::output_factory::make<Out<Item>>(item.last_updated, item.value, item.runtime_type, path);
    }

    void invalidate() const { state_->invalidate(); }

    bool erase(std::size_t index) const
        requires(sparse_declaration || details::generic_time_series<TSL<Item, Size, Properties...>>) {
        if (!is_sparse()) {
            throw std::logic_error{"a fixed time series list cannot erase an item"};
        }
        return erase_sparse_item(index);
    }

    void clear() const
        requires(sparse_declaration || details::generic_time_series<TSL<Item, Size, Properties...>>) {
        if (!is_sparse()) {
            throw std::logic_error{"a fixed time series list cannot clear its items"};
        }
        clear_sparse();
    }

    template <typename InputItem, auto... InputTimeSeriesProperties, auto... InputProperties>
    void copy_tick(const In<TSL<InputItem, Size, InputTimeSeriesProperties...>, InputProperties...> &input) const {
        if (input.last_updated() != state_->evaluation_time() || !input.modified()) {
            return;
        }
        if (!input.valid()) {
            invalidate();
            return;
        }

        if (is_sparse()) {
            if (!valid()) {
                clear_sparse();
            }
            input.for_each_added([&](item_id_t id) { (*this)[id].copy(input[id]); });
            input.for_each_updated([&](item_id_t id) { (*this)[id].copy_tick(input[id]); });
            input.for_each_removed([&](item_id_t id) { (void)erase_sparse_item(id); });
            return;
        }
        input.for_each_updated([&](item_id_t id) { (*this)[id].copy_tick(input[id]); });
    }

    template <typename InputItem, auto... InputTimeSeriesProperties, auto... InputProperties>
    void copy(const In<TSL<InputItem, Size, InputTimeSeriesProperties...>, InputProperties...> &input) const {
        if (!input.valid()) {
            invalidate();
            return;
        }

        if (is_sparse()) {
            if (!valid()) {
                clear_sparse();
            }
            auto &value = sparse_storage();
            auto id = value.next_live(0);
            while (id != util::occupancy_index::npos) {
                const auto next = value.next_live(id + 1);
                if (!input.contains(id)) {
                    (void)erase_sparse_item(id);
                }
                id = next;
            }
            input.for_each_id([&](item_id_t id) { (*this)[id].copy(input[id]); });
            return;
        }
        for (auto index = std::size_t{}; index < size(); ++index) {
            (*this)[index].copy(input[index]);
        }
    }

    const Out *operator->() const noexcept { return this; }

    template <typename... Functions> decltype(auto) visit(Functions &&...functions) const {
        auto output = details::output_factory::make<Out<TS_T>>(state_.get());
        return output.visit(std::forward<Functions>(functions)...);
    }

    using time_series_type = TSL<Item, Size, Properties...>;
    using item_type = Item;

  private:
    bool is_sparse() const noexcept {
        return static_cast<const TimeSeriesListType &>(state_->runtime_type().type()).item_count() ==
               std::dynamic_extent;
    }

    details::sparse_time_series_list_storage &sparse_storage() const noexcept {
        return *static_cast<details::sparse_time_series_list_storage *>(state_->mutable_data());
    }

    bool erase_sparse_item(std::size_t index) const {
        if (!is_sparse() || !std::in_range<item_id_t>(index) || index == key_set_item_id) {
            return false;
        }
        auto &value = sparse_storage();
        const auto &runtime_type = state_->runtime_type();
        const auto &item_runtime_type = runtime_type.item_runtime_type(static_cast<item_id_t>(index));
        const auto item_layout = details::contained_time_series_layout(item_runtime_type);
        const auto item_value_offset = details::contained_time_series_value_offset(item_runtime_type);
        if (!value.erase_item(static_cast<item_id_t>(index), item_runtime_type, item_layout, item_value_offset,
                              state_->evaluation_time(), details::current_scalar_allocator())) {
            return false;
        }
        state_->publish();
        return true;
    }

    void clear_sparse() const {
        if (!is_sparse()) {
            return;
        }
        const auto was_valid = valid();
        const auto size_before = size();
        auto &value = sparse_storage();
        const auto &runtime_type = state_->runtime_type();
        const auto &item_runtime_type = runtime_type.item_runtime_type(0);
        const auto item_layout = details::contained_time_series_layout(item_runtime_type);
        const auto item_value_offset = details::contained_time_series_value_offset(item_runtime_type);
        value.clear(state_->evaluation_time(), item_runtime_type, item_layout, item_value_offset,
                    details::current_scalar_allocator());
        if (!was_valid || size_before != 0) {
            state_->publish();
        }
    }

    void apply_values(std::span<const literal::ScalarLiteral> values) const {
        const auto sparse = is_sparse();
        if (values.empty()) {
            if (sparse && !valid()) {
                clear_sparse();
            }
            return;
        }

        for (auto position = std::size_t{}; position < values.size(); ++position) {
            const auto current = details::scalar_literal::pair(
                values[position], "a TSL update entry requires an index and a value");
            const auto index = details::scalar_literal::list_index(*current.first);
            if (!std::in_range<item_id_t>(index) || index == key_set_item_id || (!sparse && index >= size())) {
                throw std::invalid_argument{"a TSL update index is out of range"};
            }
            for (auto previous = std::size_t{}; previous < position; ++previous) {
                const auto prior = details::scalar_literal::pair(
                    values[previous], "a TSL update entry requires an index and a value");
                if (details::scalar_literal::list_index(*prior.first) == index) {
                    throw std::invalid_argument{"a TSL update contains a duplicate index"};
                }
            }
        }

        for (const auto &value : values) {
            const auto current = details::scalar_literal::pair(
                value, "a TSL update entry requires an index and a value");
            const auto index = details::scalar_literal::list_index(*current.first);
            if (const auto sentinel = literal::Sentinel::from(*current.second)) {
                if (*sentinel == literal::SKIP) {
                    continue;
                }
                if (*sentinel == literal::REMOVE) {
                    if (!sparse) {
                        throw std::invalid_argument{"REMOVE requires a sparse TSL"};
                    }
                    (void)erase_sparse_item(index);
                    continue;
                }
            }
            details::apply_time_series_literal((*this)[index], *current.second);
        }
    }
    TimeSeriesOutputBinding state_;
};

} // namespace hg
