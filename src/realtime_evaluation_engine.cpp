#include <hg/realtime_evaluation_engine.hpp>

#include <hg/details/evaluation_scratch.hpp>
#include <hg/details/periodic_callback_runner.hpp>
#include <hg/details/engine_wakeup.hpp>
#include <hg/evaluation_context.hpp>
#include <hg/evaluation_profile.hpp>
#include <hg/graph/runtime_graph.hpp>
#include <hg/graph/runtime_graph_evaluator.hpp>
#include <hg/time_series/time_series_state.hpp>
#include <hg/util/scope_exit.hpp>
#include <hg/wall_clock.hpp>

#include <algorithm>
#include <stdexcept>

namespace hg {

void RealtimeEvaluationEngine::run(RuntimeGraph &runtime_graph, EvaluationTime start_time,
                                   std::stop_token stop_token,
                                   const PeriodicCallback &periodic_callback,
                                   std::optional<EvaluationTime> stop_time) const {
    run(runtime_graph, start_time, nullptr, stop_token, periodic_callback, stop_time);
}

void RealtimeEvaluationEngine::run(RuntimeGraph &runtime_graph, EvaluationTime start_time,
                                   EvaluationProfile &profile, std::stop_token stop_token,
                                   const PeriodicCallback &periodic_callback,
                                   std::optional<EvaluationTime> stop_time) const {
    run(runtime_graph, start_time, &profile, stop_token, periodic_callback, stop_time);
}

void RealtimeEvaluationEngine::run(RuntimeGraph &runtime_graph, EvaluationTime start_time,
                                   EvaluationProfile *profile, std::stop_token stop_token,
                                   const PeriodicCallback &periodic_callback,
                                   std::optional<EvaluationTime> stop_time) const {
    if (stop_time && *stop_time <= start_time) {
        throw std::invalid_argument{"stop_time must be later than start_time"};
    }

    if (stop_token.stop_requested()) {
        return;
    }
    auto callback_runner = details::PeriodicCallbackRunner{periodic_callback};
    if (!TimeSeriesState::can_represent(start_time)) {
        throw std::invalid_argument{"evaluation time cannot be represented by a time series"};
    }

    callback_runner.run_now();

    auto wakeup = details::EngineWakeup{};
    auto wake_on_stop = std::stop_callback{stop_token, [&wakeup]() noexcept { wakeup.notify(); }};
    const auto &wall_clock = SystemWallClock::instance();
    const auto wait_until = [&](EvaluationTime deadline) {
        if (!callback_runner.enabled()) {
            wakeup.wait_until(deadline);
            return;
        }

        const auto remaining = std::chrono::duration<long double>{deadline.time_since_epoch()} -
                               std::chrono::duration<long double>{wall_clock.now().time_since_epoch()};
        const auto steady_now = std::chrono::steady_clock::now();
        const auto until_callback = std::chrono::duration<long double>{
            callback_runner.next_run().time_since_epoch() - steady_now.time_since_epoch()};
        auto wake_deadline = callback_runner.next_run();
        if (remaining <= std::chrono::duration<long double>::zero()) {
            wake_deadline = steady_now;
        } else if (remaining < until_callback) {
            const auto bounded_remaining = std::chrono::duration_cast<std::chrono::steady_clock::duration>(remaining);
            wake_deadline = steady_now + bounded_remaining;
        }
        wakeup.wait_until(wake_deadline);
    };
    while (!stop_token.stop_requested() && wall_clock.now() < start_time) {
        callback_runner.run_if_due();
        if (stop_token.stop_requested() || wall_clock.now() >= start_time) {
            break;
        }
        wait_until(start_time);
        callback_runner.run_if_due();
    }
    if (stop_token.stop_requested()) {
        return;
    }

    runtime_graph.bind_queue_wakeup(wakeup);
    auto close_queue = util::scope_exit{[&]() noexcept { runtime_graph.close_queue(); }};

    auto scratch = details::EvaluationScratch{runtime_graph.allocation().memory_resource()};
    auto global_context = runtime_graph.make_global_evaluation_context(runtime_graph.global_state(), scratch,
                                                                       wall_clock, profile);
    auto stop_graph = util::scope_exit{[&]() noexcept {
        auto context = EvaluationContext{global_context, runtime_graph.evaluation_time(), runtime_graph};
        runtime_graph.stop(context);
    }};

    auto start_context = EvaluationContext{global_context, start_time, runtime_graph};
    runtime_graph.start(start_context);

    const auto evaluate = [&](EvaluationTime evaluation_time) {
        auto context = EvaluationContext{global_context, evaluation_time, runtime_graph};
        if (!runtime_graph.evaluate(context)) {
            throw std::logic_error{"a pending evaluation escaped the outer graph"};
        }
    };
    evaluate(start_time);
    callback_runner.poll_after_cycle();

    auto &root_evaluator = *global_context.root_runtime_graph_evaluator;
    while (!global_context.stop_requested) {
        if (stop_token.stop_requested()) {
            break;
        }

        const auto now = wall_clock.now();
        const auto exact_time = root_evaluator.next_scheduled_time();
        const auto wall_time = runtime_graph.next_wall_clock_time();
        const auto wall_timer_ready = wall_time && *wall_time <= now;
        const auto external_ready = runtime_graph.has_committed_queue_messages() || wall_timer_ready;

        auto cycle_time = exact_time;
        if (external_ready) {
            const auto external_time =
                std::max(now, runtime_graph.evaluation_time() + EvaluationTime::duration{1});
            if (!cycle_time || external_time < *cycle_time) {
                cycle_time = external_time;
            }
        }

        if (cycle_time && *cycle_time <= now && (!stop_time || *cycle_time < *stop_time)) {
            evaluate(*cycle_time);
            callback_runner.poll_after_cycle();
            continue;
        }
        if (stop_time && now >= *stop_time) {
            break;
        }

        auto deadline = cycle_time;
        if (wall_time && *wall_time > now && (!deadline || *wall_time < *deadline)) {
            deadline = wall_time;
        }
        if (stop_time && (!deadline || *stop_time < *deadline)) {
            deadline = stop_time;
        }
        if (callback_runner.run_if_due()) {
            continue;
        }
        if (stop_token.stop_requested()) {
            break;
        }

        if (deadline) {
            wait_until(*deadline);
        } else if (callback_runner.enabled()) {
            wakeup.wait_until(callback_runner.next_run());
        } else {
            wakeup.wait();
        }
        callback_runner.run_if_due();
    }

    callback_runner.run_now();
    auto stop_context = EvaluationContext{global_context, runtime_graph.evaluation_time(), runtime_graph};
    runtime_graph.stop(stop_context);
    stop_graph.release();
    close_queue.release();
}

} // namespace hg
