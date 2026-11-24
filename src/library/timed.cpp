#include "registration.hpp"

#include <hg/evaluation_context.hpp>
#include <hg/graph.hpp>
#include <hg/graph/runtime_graph.hpp>
#include <hg/library/operators.hpp>
#include <hg/node.hpp>
#include <hg/overload.hpp>
#include <hg/time_series/tick_serializer.hpp>
#include <hg/time_series/time_series_state.hpp>
#include <hg/time_series/tsb/tsb_type.hpp>
#include <hg/time_series/tsd/tsd_type.hpp>
#include <hg/time_series/tsl/tsl_type.hpp>
#include <hg/type/time_series_type.hpp>
#include <hg/util/buffer.hpp>

#include <algorithm>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <memory_resource>
#include <optional>
#include <stdexcept>
#include <utility>

namespace hg::operators::details {
namespace {

inline constexpr auto TIME_INPUT_G = guarantee_variable<"TIME_INPUT_G">;
inline constexpr auto ELAPSED_G = guarantee_variable<"ELAPSED_G">;

struct timed_overloads {
    // Expose the evaluation time of the latest input change.
    overload<last_modified_time> last_modified_time_impl{
        eval = [](In<TS_T::with<TIME_INPUT_G>> value, Out<TS<date_time_t, TIME_INPUT_G>> output) {
            output.set(value.last_updated());
        }};

    // Report wall-clock time on each source change. Simulation uses evaluation time as its wall clock.
    struct last_modified_wall_clock_time_impl {
        In<SIGNAL, optional> value;
        Out<TS<date_time_t>> output;

        void evaluate(EvaluationContext *context) const {
            output.set(context->wall_clock().now());
        }
    };

    overload<last_modified_wall_clock_time, last_modified_wall_clock_time_impl> last_modified_wall_clock_time_impl;

    // Publish a live pulse for updates and invalidations, then reset it at the next evaluation time.
    struct modified_impl {
        static constexpr bool uses_timed_scheduling = true;

        In<SIGNAL, optional> value;
        State<ScheduleHandle> reset_timer;
        Out<TS<bool>> output;

        void start() const { output.set(false); }

        void evaluate(EvaluationContext *context) const {
            if (value.modified()) {
                if (*reset_timer) {
                    context->cancel(*reset_timer);
                }
                *reset_timer = context->schedule_at(context->evaluation_time() + timedelta_t{1});
                output.set(true);
                return;
            }

            if (!*reset_timer || !context->timer_fired(*reset_timer)) {
                return;
            }

            *reset_timer = {};
            output.set(false);
        }
    };

    overload<modified, modified_impl> modified_impl;

    // Report the interval between consecutive valid input changes.
    struct elapsed_impl {
        In<TS_T::with<TIME_INPUT_G>> value;
        State<std::optional<EvaluationTime>> previous;
        Out<TS<timedelta_t, ELAPSED_G>> output;

        static TimeSeriesGuarantee resolve(decltype(ELAPSED_G), const WiringArguments &arguments) {
            const auto &value_type = type_cast<TimeSeriesType>(arguments.resolved_type("value"));
            return weakest(*value_type.guarantee().value(), TimeSeriesGuarantee::final);
        }

        void evaluate() const {
            const auto current = value.last_updated();
            if (!*previous) {
                *previous = current;
                return;
            }

            output.set(current - **previous);
            *previous = current;
        }

        void on_invalidation() const {
            *previous = std::nullopt;
            output.invalidate();
        }
    };

    overload<elapsed, elapsed_impl> elapsed_impl;

    // Delay retains each changed input tick until its due evaluation time.
    template <typename Duration> struct delay_node {
        struct retained_ticks {
            retained_ticks(util::buffer buffer, allocator memory, const TimeSeriesType &type)
                : writer{buffer, memory}, reader{std::move(buffer), type}, due_times{&memory.memory_resource()} {}

            TimeSeriesTickWriter writer;
            TimeSeriesTickReader reader;
            std::pmr::deque<EvaluationTime> due_times;
        };

        static constexpr bool uses_timed_scheduling = true;

        In<TS_T, optional> value;
        Duration duration;
        State<retained_ticks *> retained;
        Out<OUT> output;

        static const TimeSeriesType *resolve(OUT, const WiringArguments &arguments) {
            const auto &value_type = type_cast<TimeSeriesType>(arguments.resolved_type("value"));
            return &value_type.dereferenced_type().with_guarantee_limit(TimeSeriesGuarantee::final);
        }

        void evaluate(EvaluationContext *context) const {
            const auto now = context->evaluation_time();
            auto has_current_tick = value.modified();
            auto current_duration = timedelta_t{};
            if (has_current_tick) {
                if constexpr (!std::same_as<Duration, Scalar<timedelta_t>>) {
                    has_current_tick = duration.valid();
                }
                if (has_current_tick) {
                    current_duration = duration.value();
                    if constexpr (!std::same_as<Duration, Scalar<timedelta_t>>) {
                        if (current_duration < timedelta_t{}) {
                            throw std::invalid_argument{"delay duration must be nonnegative"};
                        }
                    }
                }
            }

            if (*retained == nullptr) {
                if (!has_current_tick) {
                    return;
                }
                auto memory = context->runtime_graph().allocation();
                auto buffer = util::buffer::chain(256, memory);
                *retained = memory.new_object<retained_ticks>(std::move(buffer), memory, value.runtime_type().type());
            }

            auto &ticks = **retained;
            auto replayed = false;
            while (!ticks.due_times.empty() && ticks.due_times.front() <= now) {
                ticks.reader.replay(output);
                ticks.due_times.pop_front();
                replayed = true;
            }

            const auto had_retained_ticks = !ticks.due_times.empty();
            if (has_current_tick) {
                auto due = now + current_duration;
                if constexpr (!std::same_as<Duration, Scalar<timedelta_t>>) {
                    if (!ticks.due_times.empty()) {
                        due = std::max(due, ticks.due_times.back() + timedelta_t{1});
                    } else if (replayed) {
                        due = std::max(due, now + timedelta_t{1});
                    }
                }
                if (ticks.writer.write(value, now)) {
                    ticks.due_times.push_back(due);
                    if constexpr (!std::same_as<Duration, Scalar<timedelta_t>>) {
                        if (due == now) {
                            ticks.reader.replay(output);
                            ticks.due_times.pop_front();
                            replayed = true;
                        }
                    }
                }
            }

            if (replayed || !had_retained_ticks) {
                if (!ticks.due_times.empty()) {
                    context->schedule_at(ticks.due_times.front());
                }
            }
        }

        void stop(EvaluationContext *context) const noexcept {
            if (*retained == nullptr) {
                return;
            }
            auto memory = context->runtime_graph().allocation();
            memory.delete_object(*retained);
            *retained = nullptr;
        }
    };

    struct delay_graph {
        wp<TS_T> value;
        timedelta_t duration;

        static const TimeSeriesType *resolve(OUT, const WiringArguments &arguments) {
            const auto &value_type = type_cast<TimeSeriesType>(arguments.resolved_type("value"));
            const auto duration = scalar_cast<timedelta_t>(*arguments.scalar("duration")).value();
            if (duration == timedelta_t{}) {
                return &value_type;
            }
            return &value_type.dereferenced_type().with_guarantee_limit(TimeSeriesGuarantee::final);
        }

        wp<OUT> wire() const {
            if (duration < timedelta_t{}) {
                throw WiringError{"delay duration must be nonnegative"};
            }
            if (duration == timedelta_t{}) {
                return wp<OUT>{value};
            }

            static const auto delay = node<delay_node<Scalar<timedelta_t>>>();
            return delay(value, duration);
        }
    };

    overload<delay> delay_impl{graph<delay_graph>()};

    overload<delay> delay_series_impl{graph([](wp<TS_T> value, wp<TS<timedelta_t>> duration) -> wp<OUT> {
        static const auto delay = node<delay_node<In<TS<timedelta_t>, optional, passive>>>();
        return delay(value, duration);
    })};

    // Schedule emits a bounded sequence of true ticks.
    struct schedule_node {
        static constexpr bool uses_timed_scheduling = true;

        Scalar<timedelta_t> period;
        Scalar<bool> initial_delay;
        Scalar<i64> max_ticks;
        State<i64> emitted;
        Out<TS<bool>> output;

        void start(EvaluationContext *context) const {
            if (max_ticks.value() == 0) {
                return;
            }
            if (!initial_delay.value()) {
                output.set(true);
                ++*emitted;
            }
            schedule_next(*context);
        }

        void evaluate(EvaluationContext *context) const {
            output.set(true);
            ++*emitted;
            schedule_next(*context);
        }

      private:
        void schedule_next(EvaluationContext &context) const {
            if (*emitted >= max_ticks.value()) {
                return;
            }
            context.schedule_at(context.evaluation_time() + period.value());
        }
    };

    overload<schedule> schedule_impl{graph([](timedelta_t period, std::optional<bool> initial_delay,
                                              std::optional<i64> max_ticks) -> wp<TS<bool>> {
        if (period <= timedelta_t{}) {
            throw WiringError{"period must be positive"};
        }
        if (max_ticks && *max_ticks < 0) {
            throw WiringError{"max_ticks must be nonnegative"};
        }
        static const auto schedule = node<schedule_node>();
        return schedule(period, initial_delay.value_or(true),
                        max_ticks.value_or(std::numeric_limits<i64>::max()));
    })};

    // Throttle emits the latest input state at each active period boundary.
    struct throttle_node {
        static constexpr bool uses_timed_scheduling = true;

        In<TS_T, optional> value;
        Scalar<timedelta_t> period;
        Scalar<bool> delay_first_tick;
        State<bool> pending;
        State<EvaluationTime> deadline;
        Out<OUT> output;

        static const TimeSeriesType *resolve(OUT, const WiringArguments &arguments) {
            const auto &value_type = type_cast<TimeSeriesType>(arguments.resolved_type("value"));
            return &value_type.dereferenced_type().with_guarantee_limit(TimeSeriesGuarantee::final);
        }

        void evaluate(EvaluationContext *context) const {
            const auto now = context->evaluation_time();
            const auto input_changed = value.modified();
            const auto active_period = *deadline != MIN_DT;
            const auto at_deadline = active_period && *deadline <= now;

            if (input_changed) {
                if (!active_period) {
                    if (delay_first_tick.value()) {
                        *pending = true;
                        start_period(*context, now);
                        return;
                    }
                    output.copy(value);
                    start_period(*context, now);
                    return;
                }
                *pending = true;
            }

            if (!at_deadline) {
                return;
            }

            *deadline = MIN_DT;
            if (!*pending) {
                return;
            }

            output.copy(value);
            *pending = false;
            start_period(*context, now);
        }

      private:
        void start_period(EvaluationContext &context, EvaluationTime now) const {
            *deadline = now + period.value();
            context.schedule_at(*deadline);
        }
    };

    struct throttle_graph {
        wp<TS_T> value;
        timedelta_t period;
        std::optional<bool> delay_first_tick;

        static const TimeSeriesType *resolve(OUT, const WiringArguments &arguments) {
            return throttle_node::resolve(OUT{}, arguments);
        }

        wp<OUT> wire() const {
            if (period <= timedelta_t{}) {
                throw WiringError{"period must be positive"};
            }
            static const auto throttle = node<throttle_node>();
            return throttle(value, period, delay_first_tick.value_or(false));
        }
    };

    overload<throttle> throttle_impl{graph<throttle_graph>()};

    // Debounce publishes the latest input after a period without events.
    struct debounce_impl {
        static constexpr bool uses_timed_scheduling = true;

        In<TS_T, optional> value;
        Scalar<timedelta_t> period;
        State<ScheduleHandle> timer;
        Out<OUT> output;

        static const TimeSeriesType *resolve(OUT, const WiringArguments &arguments) {
            const auto &value_type = type_cast<TimeSeriesType>(arguments.resolved_type("value"));
            return &value_type.dereferenced_type().with_guarantee_limit(TimeSeriesGuarantee::final);
        }

        static RequirementResult require(const WiringArguments &arguments) {
            const auto period = scalar_cast<timedelta_t>(*arguments.scalar("period")).value();
            return period <= timedelta_t{} ? reject("debounce period must be positive") : accept;
        }

        void evaluate(EvaluationContext *context) const {
            if (value.modified()) {
                if (*timer) {
                    context->cancel(*timer);
                }
                *timer = context->schedule_at(context->evaluation_time() + period.value());
                return;
            }

            if (!*timer || !context->timer_fired(*timer)) {
                return;
            }

            *timer = {};
            output.copy(value);
        }
    };

    overload<debounce, debounce_impl> debounce_impl;

    // Publish true once after an input event has been quiet for one period.
    struct timeout_impl {
        static constexpr bool uses_timed_scheduling = true;

        In<TS_T, optional> value;
        Scalar<timedelta_t> period;
        State<ScheduleHandle> timer;
        Out<TS<bool>> output;

        static RequirementResult require(const WiringArguments &arguments) {
            const auto period = scalar_cast<timedelta_t>(*arguments.scalar("period")).value();
            return period <= timedelta_t{} ? reject("timeout period must be positive") : accept;
        }

        void evaluate(EvaluationContext *context) const {
            if (value.modified()) {
                if (*timer) {
                    context->cancel(*timer);
                }
                *timer = context->schedule_at(context->evaluation_time() + period.value());
                return;
            }

            if (!*timer || !context->timer_fired(*timer)) {
                return;
            }

            *timer = {};
            output.set(true);
        }
    };

    overload<timeout, timeout_impl> timeout_impl;

    struct resample_graph {
        wp<TS_T> value;
        timedelta_t period;

        static const TimeSeriesType *resolve(OUT, const WiringArguments &arguments) {
            const auto &value_type = type_cast<TimeSeriesType>(arguments.resolved_type("value"));
            return &value_type.with_guarantee_limit(TimeSeriesGuarantee::ordinary);
        }

        wp<OUT> wire() const { return wp<OUT>{operators::sample(operators::schedule(period), value)}; }
    };

    overload<resample> resample_impl{graph<resample_graph>()};
};

} // namespace

void register_timed_operators() { register_overloads<timed_overloads>(); }

} // namespace hg::operators::details
