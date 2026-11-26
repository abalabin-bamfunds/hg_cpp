#pragma once

#include <hg/time_series/time_series_input.hpp>
#include <hg/node/details/input_properties.hpp>
#include <hg/node/input_fwd.hpp>
#include <hg/node/input_properties.hpp>
#include <hg/time_series/details/input_data.hpp>
#include <hg/time_series/ref/ref_input.hpp>
#include <hg/time_series/ts/ts_input.hpp>
#include <hg/time_series/tsl/details/wiring.hpp>
#include <hg/time_series/tsl/tsl_runtime_type.hpp>
#include <hg/time_series/tsl/tsl_storage.hpp>
#include <hg/time_series/tsl/tsl_type.hpp>
#include <hg/util/occupancy_index.hpp>

#include <functional>
#include <string_view>
#include <utility>

namespace hg {

template <typename Item, auto Size, auto... TimeSeriesProperties, auto... Properties>
class In<TSL<Item, Size, TimeSeriesProperties...>, Properties...>
    : public details::input_activity_control<details::basic_input_properties<true, Properties...>::dynamic_activity> {
    using ParsedProperties = details::basic_input_properties<true, Properties...>;
    using activity_control = details::input_activity_control<ParsedProperties::dynamic_activity>;
    static_assert(ParsedProperties::valid);
    static_assert(!ParsedProperties::valid_items, "valid_items applies only to TSD inputs");

  public:
    using storage_type = details::time_series_list_storage;

    In() noexcept
        requires(!details::size_variable_declaration<decltype(Size)>)
        : activity_control{},
          data_{cpp_time_series_runtime_type<TSL<Item, Size, TimeSeriesProperties...>>(), initial_time_series_state, nullptr} {}

    In(const TimeSeriesState &last_updated, const void *value, const TimeSeriesRuntimeType &runtime_type,
       bool modified = false, bool *activity = nullptr) noexcept
        : activity_control{activity}, data_{runtime_type, last_updated, value, modified} {}

    explicit In(const TimeSeriesInputData &data, bool *activity = nullptr) noexcept
        : activity_control{activity}, data_{data} {}

    bool valid() const noexcept { return data_.valid(); }
    bool all_valid() const noexcept {
        return data_.valid() && data_.runtime_type().all_valid(data_.last_updated_ref(), data_.data());
    }
    bool became_valid() const noexcept { return data_.became_valid(); }
    bool became_invalid() const noexcept { return data_.became_invalid(); }
    bool modified() const noexcept { return data_.modified(); }
    EvaluationTime last_updated() const noexcept { return data_.last_updated(); }
    const TimeSeriesInputData &input_data() const noexcept { return data_; }
    std::size_t size() const noexcept {
        if (is_sparse()) {
            return valid() ? data_.runtime_type().item_count(data_.data()) : 0;
        }
        return data_.runtime_type().item_count(data_.data());
    }

    bool is_sparse() const noexcept {
        return static_cast<const TimeSeriesListType &>(data_.runtime_type().type()).item_count() ==
               std::dynamic_extent;
    }

    In<Item> operator[](std::size_t index) const {
        if (!std::in_range<item_id_t>(index) || index == key_set_item_id) {
            throw std::out_of_range{"time series list item index is out of range"};
        }
        if (is_sparse() && !contains(index)) {
            return In<Item>{TimeSeriesInputData{data_.runtime_type().item_runtime_type(static_cast<item_id_t>(index)),
                                                initial_time_series_state, nullptr}};
        }
        return In<Item>{data_.item(static_cast<item_id_t>(index))};
    }

    bool contains(std::size_t index) const noexcept {
        if (!std::in_range<item_id_t>(index) || index == key_set_item_id) {
            return false;
        }
        if (is_sparse()) {
            return valid() && sparse_runtime_type().contains_item_id(data_.data(), static_cast<item_id_t>(index));
        }
        return index < data_.runtime_type().item_count(data_.data());
    }

    item_id_t next_item_id(item_id_t start) const {
        if (is_sparse()) {
            if (!valid()) {
                return util::occupancy_index::npos;
            }
            return sparse_runtime_type().next_item_id(data_.last_updated_ref(), data_.data(),
                                                      details::SparseTimeSeriesListRuntimeType::ItemRange::current,
                                                      start);
        }
        const auto item_count = data_.runtime_type().item_count(data_.data());
        return start < item_count ? start : util::occupancy_index::npos;
    }

    bool item_updated(std::size_t index) const noexcept {
        if (!modified()) {
            return false;
        }
        if (is_sparse()) {
            if (!std::in_range<item_id_t>(index) || index == key_set_item_id) {
                return false;
            }
            return sparse_runtime_type().item_in_range(data_.last_updated_ref(), data_.data(),
                                                       details::SparseTimeSeriesListRuntimeType::ItemRange::updated,
                                                       static_cast<item_id_t>(index));
        }
        return data_.runtime_type().item_updated(data_.last_updated_ref(), data_.data(), static_cast<item_id_t>(index));
    }

    template <typename Function> void for_each_updated(Function &&function) const {
        if (!modified()) {
            return;
        }
        if (is_sparse()) {
            for_each_sparse_range(details::SparseTimeSeriesListRuntimeType::ItemRange::updated,
                                  std::forward<Function>(function));
            return;
        }
        data_.runtime_type().for_each_updated_item(
            data_.last_updated_ref(), data_.data(), std::addressof(function),
            [](void *context, item_id_t id) { (*static_cast<std::remove_reference_t<Function> *>(context))(id); });
    }

    template <typename Function> void for_each_added(Function &&function) const {
        if (!modified()) {
            return;
        }
        if (!is_sparse()) {
            return;
        }
        for_each_sparse_range(details::SparseTimeSeriesListRuntimeType::ItemRange::added,
                              std::forward<Function>(function));
    }

    template <typename Function> void for_each_removed(Function &&function) const {
        if (!modified() || !is_sparse()) {
            return;
        }
        for_each_sparse_range(details::SparseTimeSeriesListRuntimeType::ItemRange::removed,
                              std::forward<Function>(function));
    }

    template <typename Function> void for_each_modified(Function &&function) const {
        if (!modified()) {
            return;
        }
        if (is_sparse()) {
            for_each_sparse_range(details::SparseTimeSeriesListRuntimeType::ItemRange::modified,
                                  std::forward<Function>(function));
            return;
        }
        for_each_updated(std::forward<Function>(function));
    }

    template <typename Function> void for_each_id(Function &&function) const {
        if (!valid()) {
            return;
        }
        data_.runtime_type().for_each_item_id(
            data_.data(), std::addressof(function),
            [](void *context, item_id_t id) { std::invoke(*static_cast<std::remove_reference_t<Function> *>(context), id); });
    }

    template <typename Function> void for_each_value(Function &&function) const {
        for_each_id([&](item_id_t id) { std::invoke(function, (*this)[id]); });
    }

    template <typename Function> void for_each_id_value(Function &&function) const {
        for_each_id([&](item_id_t id) { std::invoke(function, id, (*this)[id]); });
    }

    template <typename Function> void for_each_added_value(Function &&function) const {
        for_each_added([&](item_id_t id) { std::invoke(function, (*this)[id]); });
    }

    template <typename Function> void for_each_updated_value(Function &&function) const {
        for_each_updated([&](item_id_t id) { std::invoke(function, (*this)[id]); });
    }

    template <typename Function> void for_each_modified_value(Function &&function) const {
        for_each_modified([&](item_id_t id) { std::invoke(function, (*this)[id]); });
    }

    template <typename Function> void for_each_removed_value(Function &&function) const {
        for_each_removed([&](item_id_t id) { std::invoke(function, In<Item>{data_.item(id)}); });
    }

    template <typename Function> void for_each_added_id_value(Function &&function) const {
        for_each_added([&](item_id_t id) { std::invoke(function, id, (*this)[id]); });
    }

    template <typename Function> void for_each_updated_id_value(Function &&function) const {
        for_each_updated([&](item_id_t id) { std::invoke(function, id, (*this)[id]); });
    }

    template <typename Function> void for_each_modified_id_value(Function &&function) const {
        for_each_modified([&](item_id_t id) { std::invoke(function, id, (*this)[id]); });
    }

    template <typename Function> void for_each_removed_id_value(Function &&function) const {
        for_each_removed([&](item_id_t id) { std::invoke(function, id, In<Item>{data_.item(id)}); });
    }

    const TimeSeriesRuntimeType &runtime_type() const noexcept { return data_.runtime_type(); }
    const void *data() const noexcept { return data_.data(); }
    const In *operator->() const noexcept { return this; }

    template <typename... Functions> decltype(auto) visit(Functions &&...functions) const {
        return details::visit_time_series_input(data_, std::forward<Functions>(functions)...);
    }

    using time_series_type = TSL<Item, Size, TimeSeriesProperties...>;
    using item_type = Item;

    static constexpr std::string_view name = ParsedProperties::name;
    static constexpr InputActivity activity = ParsedProperties::activity;
    static constexpr InputValidity validity = ParsedProperties::validity;
    static constexpr bool dynamic_binding = ParsedProperties::dynamic_binding;
    static constexpr bool dynamic_activity = ParsedProperties::dynamic_activity;
    static constexpr auto variadic_mode = details::variadic_mode<Properties...>();

  private:
    const details::SparseTimeSeriesListRuntimeType &sparse_runtime_type() const noexcept {
        return static_cast<const details::SparseTimeSeriesListRuntimeType &>(data_.runtime_type());
    }

    template <typename Function>
    void for_each_sparse_range(details::SparseTimeSeriesListRuntimeType::ItemRange range, Function &&function) const {
        const auto &runtime_type = sparse_runtime_type();
        for (auto id = runtime_type.next_item_id(data_.last_updated_ref(), data_.data(), range, 0);
             id != util::occupancy_index::npos;
             id = runtime_type.next_item_id(data_.last_updated_ref(), data_.data(), range, id + 1)) {
            std::invoke(function, id);
        }
    }

    details::TimeSeriesInputData data_;
};

} // namespace hg
