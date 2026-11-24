#pragma once

#include <hg/node/input_fwd.hpp>
#include <hg/node/details/output_factory.hpp>
#include <hg/literal/time_series_literal.hpp>
#include <hg/literal/sentinel.hpp>
#include <hg/scalar/scalar.hpp>
#include <hg/scalar/storage_traits.hpp>
#include <hg/time_series/output_binding.hpp>
#include <hg/time_series/tsw/tsw_runtime_type.hpp>
#include <hg/time_series/tsw/tsw_type.hpp>

#include <ddv/serial_visitor.h>
#include <ddv/visitable.h>

#include <stdexcept>
#include <concepts>
#include <optional>
#include <utility>

namespace hg {

template <typename Item, WindowPeriodArgument Period, WindowPeriodArgument Minimum, auto... Properties>
class Out<TSW<Item, Period, Minimum, Properties...>> {
  public:
    explicit Out(TimeSeriesOutputBinding state) noexcept : state_{std::move(state)} {}
    Out(Out &&) noexcept = default;
    Out(const Out &) = delete;

    bool valid() const noexcept { return state_->valid(); }
    EvaluationTime last_updated() const noexcept { return state_->last_updated(); }
    const TimeSeriesRuntimeType &runtime_type() const noexcept { return state_->runtime_type(); }
    OutputState &output_state() const noexcept { return state_.get(); }
    const Out *operator->() const noexcept { return this; }

    void push(const Scalar<Item> &value) const
        requires(Period.is_count() || Period.is_variable())
    {
        window_runtime().push(state_.get(), details::scalar_data(value));
    }

    template <typename Value>
    void push(ScalarValue<Value> value) const
        requires(Period.is_count() || Period.is_variable())
    {
        window_runtime().push(state_.get(), ScalarValue<>{std::move(value)});
    }

    template <typename Value>
        requires((Period.is_count() || Period.is_variable()) && details::scalar_exposes_value<Item> &&
                 std::constructible_from<typename scalar_storage_traits<Item>::value_type, Value &&>)
    void push(Value &&value) const {
        push(ScalarValue<Item>{std::forward<Value>(value), state_->allocator()});
    }

    void clear() const
        requires(Period.is_count() || Period.is_variable())
    {
        require_count_period();
        window_runtime().clear(state_.get());
    }

    template <typename Input, auto... InputProperties>
    void copy_tick(const In<Input, InputProperties...> &input) const
        requires(Period.is_count() || Period.is_variable())
    {
        state_->runtime_type().copy_tick(input.input_data(), state_.get());
    }

    template <typename Input, auto... InputProperties>
    void copy(const In<Input, InputProperties...> &input) const
        requires(Period.is_count() || Period.is_variable())
    {
        state_->runtime_type().copy(input.input_data(), state_.get());
    }

    void apply(const literal::TimeSeriesLiteral &literal) const
        requires(Period.is_count() || Period.is_variable())
    {
        require_count_period();
        if (const auto *sentinel = literal::Sentinel::from(literal)) {
            if (sentinel == &literal::SKIP) {
                return;
            }
            if (sentinel == &literal::INVALID) {
                invalidate();
                return;
            }
            if (sentinel == &literal::CLEAR) {
                clear();
                return;
            }
        }

        const auto &runtime_type = window_runtime();
        if (const auto tagged = literal::TaggedLiteral::from(literal)) {
            if (&tagged->sentinel != &literal::CLEAR) {
                throw std::invalid_argument{"this time-series window does not support the literal sentinel"};
            }
            auto value = ScalarValue<>::from_literal(runtime_type.item_runtime_type(), tagged->argument,
                                                     state_->allocator());
            clear();
            push(std::move(value));
            return;
        }

        push(ScalarValue<>::from_literal(runtime_type.item_runtime_type(), literal, state_->allocator()));
    }

    void invalidate() const
        requires(Period.is_count() || Period.is_variable())
    {
        state_->invalidate();
    }

    template <typename Visitor, typename... Arguments>
        requires ddv::SerialVisitorType<std::remove_cvref_t<Visitor>>
    auto visit(Visitor &&visitor, Arguments &&...arguments) const;

    template <typename Function, typename... Functions>
    decltype(auto) visit(Function &&function, Functions &&...functions) const {
        return visit(ddv::serial{std::forward<Function>(function), std::forward<Functions>(functions)...});
    }

    using time_series_type = TSW<Item, Period, Minimum, Properties...>;
    using item_type = Item;

  private:
    void require_count_period() const {
        const auto period = window_runtime().window_type().period().value();
        if (!period || !period->is_count()) {
            throw std::invalid_argument{"only count time series windows can be mutated through Out"};
        }
    }

    const TimeSeriesWindowRuntimeType &window_runtime() const noexcept {
        return static_cast<const TimeSeriesWindowRuntimeType &>(state_->runtime_type());
    }

    TimeSeriesOutputBinding state_;
};

template <typename Item, WindowPeriodArgument Period, WindowPeriodArgument Minimum, auto... Properties>
template <typename Visitor, typename... Arguments>
    requires ddv::SerialVisitorType<std::remove_cvref_t<Visitor>>
auto Out<TSW<Item, Period, Minimum, Properties...>>::visit(Visitor &&visitor, Arguments &&...arguments) const {
    using WindowOutputs = ddv::mux<Out<TSW<SCALAR, PERIOD, MIN_PERIOD>>>;
    auto dispatch = ddv::make_visitable_visitor<WindowOutputs>(
        std::forward_as_tuple(std::forward<Arguments>(arguments)...), std::forward<Visitor>(visitor));
    auto &types = static_cast<WindowOutputs &>(dispatch);
    auto output = details::output_factory::make<Out<TSW<SCALAR, PERIOD, MIN_PERIOD>>>(state_.get());
    types.visit(&output);

    if constexpr (!decltype(dispatch)::is_result_void) {
        return *dispatch;
    }
}

} // namespace hg
