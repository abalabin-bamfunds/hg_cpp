#pragma once

#include <hg/node/details/input_properties.hpp>
#include <hg/node/input_fwd.hpp>
#include <hg/node/input_properties.hpp>
#include <hg/scalar/scalar.hpp>
#include <hg/time_series/details/input_data.hpp>
#include <hg/time_series/time_series_input.hpp>
#include <hg/time_series/tsw/tsw_runtime_type.hpp>
#include <hg/time_series/tsw/tsw_type.hpp>

#include <ddv/serial_visitor.h>
#include <ddv/visitable.h>

#include <functional>
#include <string_view>
#include <utility>

namespace hg {

template <typename Item, WindowPeriodArgument Period, WindowPeriodArgument Minimum, auto... TimeSeriesProperties,
          auto... Properties>
class In<TSW<Item, Period, Minimum, TimeSeriesProperties...>, Properties...>
    : public details::input_activity_control<details::input_properties<Properties...>::dynamic_activity> {
    using ParsedProperties = details::input_properties<Properties...>;
    using activity_control = details::input_activity_control<ParsedProperties::dynamic_activity>;
    using RuntimeType = TimeSeriesWindowRuntimeType;

    static_assert(ParsedProperties::valid);
    static_assert(!ParsedProperties::valid_items, "valid_items applies only to TSD inputs");

  public:
    In() noexcept
        requires(!details::generic_time_series<TSW<Item, Period, Minimum, TimeSeriesProperties...>>)
        : activity_control{},
          data_{cpp_time_series_runtime_type<TSW<Item, Period, Minimum, TimeSeriesProperties...>>(),
                initial_time_series_state, nullptr} {}

    explicit In(const TimeSeriesInputData &data, bool *activity = nullptr) noexcept
        : activity_control{activity}, data_{data} {}

    bool valid() const noexcept { return data_.valid(); }
    bool all_valid() const noexcept { return valid() && runtime_type().ready(data_.data()); }
    bool became_valid() const noexcept { return data_.became_valid(); }
    bool became_invalid() const noexcept { return data_.became_invalid(); }
    bool modified() const noexcept { return data_.modified(); }
    EvaluationTime last_updated() const noexcept { return data_.last_updated(); }
    std::size_t size() const noexcept { return runtime_type().observation_count(data_.data()); }
    const TimeSeriesInputData &input_data() const noexcept { return data_; }
    const TimeSeriesRuntimeType &runtime_type_base() const noexcept { return data_.runtime_type(); }
    const RuntimeType &runtime_type() const noexcept { return static_cast<const RuntimeType &>(data_.runtime_type()); }
    bool cleared() const noexcept { return modified() && runtime_type().cleared(data_.data()); }
    EvaluationTime warmup_start() const noexcept { return runtime_type().warmup_start(data_.data()); }
    bool warmup_complete() const noexcept { return runtime_type().ready(data_.data()); }

    Scalar<Item> operator[](std::size_t index) const {
        const auto value = runtime_type().observation(data_.data(), index);
        return Scalar<Item>::from(value.runtime_type(), value.data());
    }

    EvaluationTime time_at(std::size_t index) const { return runtime_type().observation_time(data_.data(), index); }

    template <typename Function> void for_each_value(Function &&function) const {
        for (auto index = std::size_t{}; index < size(); ++index) {
            std::invoke(function, (*this)[index]);
        }
    }

    template <typename Function> void for_each_indexed_value(Function &&function) const {
        for (auto index = std::size_t{}; index < size(); ++index) {
            std::invoke(function, index, time_at(index), (*this)[index]);
        }
    }

    template <typename Function> void for_each_time_value(Function &&function) const {
        for_each_indexed_value([&](std::size_t, EvaluationTime time, Scalar<Item> value) {
            std::invoke(function, time, value);
        });
    }

    template <typename Function> void for_each_added_value(Function &&function) const {
        if (!modified()) {
            return;
        }
        for (auto index = std::size_t{}; index < runtime_type().added_count(data_.data()); ++index) {
            const auto value = runtime_type().added_observation(data_.data(), index);
            std::invoke(function, Scalar<Item>::from(value.runtime_type(), value.data()));
        }
    }

    template <typename Function> void for_each_added_time_value(Function &&function) const {
        if (!modified()) {
            return;
        }
        for (auto index = std::size_t{}; index < runtime_type().added_count(data_.data()); ++index) {
            const auto data = runtime_type().added_observation(data_.data(), index);
            const auto value = Scalar<Item>::from(data.runtime_type(), data.data());
            std::invoke(function, runtime_type().added_time(data_.data(), index), value);
        }
    }

    template <typename Function> void for_each_removed_value(Function &&function) const {
        if (!modified()) {
            return;
        }
        for (auto index = std::size_t{}; index < runtime_type().removed_count(data_.data()); ++index) {
            const auto value = runtime_type().removed_observation(data_.data(), index);
            std::invoke(function, Scalar<Item>::from(value.runtime_type(), value.data()));
        }
    }

    template <typename Function> void for_each_removed_time_value(Function &&function) const {
        if (!modified()) {
            return;
        }
        for (auto index = std::size_t{}; index < runtime_type().removed_count(data_.data()); ++index) {
            const auto data = runtime_type().removed_observation(data_.data(), index);
            const auto value = Scalar<Item>::from(data.runtime_type(), data.data());
            std::invoke(function, runtime_type().removed_time(data_.data(), index), value);
        }
    }

    template <typename Visitor, typename... Arguments>
        requires ddv::SerialVisitorType<std::remove_cvref_t<Visitor>>
    auto visit(Visitor &&visitor, Arguments &&...arguments) const {
        using WindowInputs = ddv::mux<In<TSW<SCALAR, PERIOD, MIN_PERIOD>>>;
        auto dispatch = ddv::make_visitable_visitor<WindowInputs>(
            std::forward_as_tuple(std::forward<Arguments>(arguments)...), std::forward<Visitor>(visitor));
        auto &types = static_cast<WindowInputs &>(dispatch);
        auto input = In<TSW<SCALAR, PERIOD, MIN_PERIOD>>{data_};
        types.visit(&input);

        if constexpr (!decltype(dispatch)::is_result_void) {
            return *dispatch;
        }
    }

    template <typename Function, typename... Functions>
    decltype(auto) visit(Function &&function, Functions &&...functions) const {
        return visit(ddv::serial{std::forward<Function>(function), std::forward<Functions>(functions)...});
    }

    using time_series_type = TSW<Item, Period, Minimum, TimeSeriesProperties...>;
    using value_type = Item;

    static constexpr std::string_view name = ParsedProperties::name;
    static constexpr InputActivity activity = ParsedProperties::activity;
    static constexpr InputValidity validity = ParsedProperties::validity;
    static constexpr bool dynamic_binding = ParsedProperties::dynamic_binding;
    static constexpr bool dynamic_activity = ParsedProperties::dynamic_activity;

  private:
    details::TimeSeriesInputData data_;
};

} // namespace hg
