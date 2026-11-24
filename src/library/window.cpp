#include "registration.hpp"

#include <hg/evaluation_context.hpp>
#include <hg/graph.hpp>
#include <hg/library/operators.hpp>
#include <hg/node.hpp>
#include <hg/overload.hpp>
#include <hg/scalar/runtime_type.hpp>
#include <hg/time_series/tsw/tsw_input.hpp>
#include <hg/time_series/tsw/tsw_output.hpp>
#include <hg/time_series/tsw/tsw_runtime_type.hpp>
#include <hg/type/time_series_value_type.hpp>
#include <hg/type/time_series_window_type.hpp>
#include <hg/type/window_period.hpp>

#include <cstdint>
#include <optional>
#include <string_view>
#include <type_traits>

namespace hg::operators::details {
namespace {

using namespace hg::literals;

inline constexpr auto WINDOW_PERIOD = window_period_variable<"TO_WINDOW_PERIOD">;
inline constexpr auto WINDOW_MINIMUM = window_period_variable<"TO_WINDOW_MINIMUM">;

template <typename Period>
Period period_argument(const WiringArguments &arguments, std::string_view name) {
    const auto value = arguments.scalar(name);
    if (!value) {
        throw WiringError{"to_window requires a period"};
    }
    return scalar_cast<Period>(*value).value();
}

template <typename Period>
WindowPeriod window_period_argument(const WiringArguments &arguments, std::string_view name) {
    return WindowPeriod{period_argument<Period>(arguments, name)};
}

template <typename Period>
Period minimum_argument(const WiringArguments &arguments, Period period) {
    const auto value = arguments.scalar("minimum");
    return value ? scalar_cast<Period>(*value).value() : period;
}

template <typename Period>
RequirementResult require_window_periods(const WiringArguments &arguments) {
    const auto period = period_argument<Period>(arguments, "period");
    const auto minimum = minimum_argument(arguments, period);
    if (period <= Period{}) {
        return reject("window period must be positive");
    }
    if (minimum < (std::same_as<Period, i64> ? Period{1} : Period{}) || minimum > period) {
        return reject("window minimum is outside the period");
    }
    return accept;
}

template <typename Period>
const TimeSeriesType *resolve_window_type(const WiringArguments &arguments) {
    const auto &source = type_cast<TimeSeriesValueType>(arguments.resolved_type("value"));
    const auto period = period_argument<Period>(arguments, "period");
    const auto minimum = minimum_argument(arguments, period);
    return &time_series_window_type(source.value_type(), WindowPeriod{period}, WindowPeriod{minimum},
                                    TimeSeriesGuarantee::ordinary);
}

void evaluate_window(EvaluationContext *context, const In<TS<SCALAR>, optional> &value,
                     const In<SIGNAL, optional> *reset, const State<ScheduleHandle> &timer,
                     const Out<TSW<SCALAR, WINDOW_PERIOD, WINDOW_MINIMUM>> &output) {
    const auto &runtime = static_cast<const TimeSeriesWindowRuntimeType &>(output.runtime_type());
    auto &state = output.output_state();
    const auto timer_fired = *timer && context->timer_fired(*timer);
    if (timer_fired) {
        *timer = {};
    }

    if (reset != nullptr && reset->modified()) {
        runtime.clear(state);
    }
    if (timer_fired) {
        runtime.expire(state);
    }
    if (value.valid() && value.modified()) {
        runtime.append_at(state, hg::details::scalar_data(value.value_view()), context->evaluation_time());
    }

    runtime.update_readiness(state);

    if (*timer) {
        context->cancel(*timer);
        *timer = {};
    }
    if (const auto deadline = runtime.next_deadline(state)) {
        *timer = context->schedule_at(*deadline);
    }
}

void stop_window(EvaluationContext *context, const State<ScheduleHandle> &timer) noexcept {
    if (!*timer) {
        return;
    }
    context->cancel(*timer);
    *timer = {};
}

template <typename Period, bool HasReset> struct to_window_node;

template <typename Period> struct to_window_node<Period, false> {
    static constexpr bool uses_timed_scheduling = std::same_as<Period, timedelta_t>;

    In<TS<SCALAR>, optional> value;
    Scalar<Period> period;
    Scalar<Period> minimum;
    State<ScheduleHandle> timer;
    Out<TSW<SCALAR, WINDOW_PERIOD, WINDOW_MINIMUM>> output;

    static WindowPeriod resolve(decltype(WINDOW_PERIOD), const WiringArguments &arguments) {
        return window_period_argument<Period>(arguments, "period");
    }
    static WindowPeriod resolve(decltype(WINDOW_MINIMUM), const WiringArguments &arguments) {
        return window_period_argument<Period>(arguments, "minimum");
    }

    void evaluate(EvaluationContext *context) const { evaluate_window(context, value, nullptr, timer, output); }
    void stop(EvaluationContext *context) const noexcept { stop_window(context, timer); }
};

template <typename Period> struct to_window_node<Period, true> {
    static constexpr bool uses_timed_scheduling = std::same_as<Period, timedelta_t>;

    In<TS<SCALAR>, optional> value;
    Scalar<Period> period;
    Scalar<Period> minimum;
    In<SIGNAL, optional> reset;
    State<ScheduleHandle> timer;
    Out<TSW<SCALAR, WINDOW_PERIOD, WINDOW_MINIMUM>> output;

    static WindowPeriod resolve(decltype(WINDOW_PERIOD), const WiringArguments &arguments) {
        return window_period_argument<Period>(arguments, "period");
    }
    static WindowPeriod resolve(decltype(WINDOW_MINIMUM), const WiringArguments &arguments) {
        return window_period_argument<Period>(arguments, "minimum");
    }

    void evaluate(EvaluationContext *context) const { evaluate_window(context, value, &reset, timer, output); }
    void stop(EvaluationContext *context) const noexcept { stop_window(context, timer); }
};

template <typename Period> struct to_window_graph_without_reset {
    wp<TS<SCALAR>> value;
    Period period;
    std::optional<Period> minimum;

    static RequirementResult require(const WiringArguments &arguments) {
        return require_window_periods<Period>(arguments);
    }
    static const TimeSeriesType *resolve(OUT, const WiringArguments &arguments) {
        return resolve_window_type<Period>(arguments);
    }

    wp<OUT> wire() const {
        const auto minimum_value = minimum.value_or(period);
        static const auto implementation = node<to_window_node<Period, false>>();
        return implementation(value, period, minimum_value).template as<OUT>();
    }
};

template <typename Period> struct to_window_graph_with_reset {
    wp<TS<SCALAR>> value;
    Period period;
    std::optional<Period> minimum;
    wp<SIGNAL> reset;

    static RequirementResult require(const WiringArguments &arguments) {
        return require_window_periods<Period>(arguments);
    }
    static const TimeSeriesType *resolve(OUT, const WiringArguments &arguments) {
        return resolve_window_type<Period>(arguments);
    }

    wp<OUT> wire() const {
        const auto minimum_value = minimum.value_or(period);
        static const auto implementation = node<to_window_node<Period, true>>();
        return implementation("value"_n = value, "period"_n = period, "minimum"_n = minimum_value,
                              "reset"_n = reset)
            .template as<OUT>();
    }
};

struct window_overloads {
    overload<to_window> count_without_reset{graph<to_window_graph_without_reset<i64>>()};
    overload<to_window> count_with_reset{graph<to_window_graph_with_reset<i64>>()};
    overload<to_window> duration_without_reset{graph<to_window_graph_without_reset<timedelta_t>>()};
    overload<to_window> duration_with_reset{graph<to_window_graph_with_reset<timedelta_t>>()};
};

} // namespace

void register_window_operators() { register_overloads<window_overloads>(); }

} // namespace hg::operators::details
