#include <hg/graph.hpp>
#include <hg/library.hpp>
#include <hg/node.hpp>
#include <hg/run_graph.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <optional>
#include <stdexcept>

using namespace hg;
using namespace hg::literals;

TEST_CASE("assert with a time-series message reacts to condition changes only",
          "[feature:operator][feature:validity][transition:invalidation][transition:revalidation]") {
    const auto tested = [](wp<TS<bool>> condition, wp<TS<string>> message, wp<TS<i64>> value) {
        operators::assert_(condition, message);
        return value;
    };

    CHECK(hg::run_graph(tested, {false, literal::SKIP}, {literal::INVALID, "late message"}, {1, 2})
              .equals<i64>({1, 2}));
    CHECK_THROWS_AS(hg::run_graph(tested, {false}, {"condition is false"}, {1}), std::runtime_error);
}

TEST_CASE("null_sink accepts input updates and invalidation",
          "[feature:operator][feature:validity][transition:invalidation][transition:revalidation]") {
    const auto tested = [](wp<TS<i64>> value) {
        operators::null_sink(value);
        return operators::valid(value);
    };

    CHECK(hg::run_graph(tested, {1, literal::INVALID, 2}).equals<bool>({true, false, true}));
}

TEST_CASE("stop_engine finishes the current cycle and stops later timed work",
          "[feature:operator][feature:timed-scheduling][transition:stop]") {
    auto trailing_evaluations = 0;
    auto timer_evaluations = 0;
    const auto trailing = node([&](In<TS<bool>> value) {
        ++trailing_evaluations;
        return value.value();
    });
    const auto observe_timer = node([&](In<TS<bool>>) {
        ++timer_evaluations;
    });
    const auto tested = [&](wp<TS<bool>> signal) {
        operators::stop_engine(signal, "test stop");
        (void)observe_timer(operators::schedule(timedelta_t{1}, false, i64{5}));
        return trailing(signal);
    };

    CHECK(hg::run_graph(tested, {true, true, true}).equals<bool>({true, std::nullopt, std::nullopt}));
    CHECK(trailing_evaluations == 1);
    CHECK(timer_evaluations == 1);

    trailing_evaluations = 0;
    timer_evaluations = 0;
    CHECK(hg::run_graph(tested,
                        GraphRunOptions{.engine = EvaluationEngine::realtime,
                                        .run_time = std::chrono::milliseconds{100}},
                        {true, true, true})
              .equals<bool>({true, std::nullopt, std::nullopt}));
    CHECK(trailing_evaluations == 1);
    CHECK(timer_evaluations == 1);
}

TEST_CASE("stop_engine in a nested graph stops the outer graph",
          "[feature:operator][feature:nested-graph][feature:switch][transition:stop]") {
    const auto stop_branch = [](wp<TS<i64>> signal) {
        operators::stop_engine(signal);
        return signal;
    };
    const auto pass_branch = [](wp<TS<i64>> signal) { return signal; };
    const auto tested = [&](wp<TS<bool>> select_stop, wp<TS<i64>> signal) {
        return switch_(select_stop, cases{case_(true, stop_branch), case_(false, pass_branch)}, signal);
    };

    CHECK(hg::run_graph(tested, {true, false}, {10, 20}).equals<i64>({10, std::nullopt}));
}

namespace {

struct request_stop_on_start {
    static constexpr bool schedule_on_start = true;

    Out<TS<i64>> output;

    void start(EvaluationContext *context) const { context->request_stop(); }
    void evaluate() const { output.set(1); }
    void stop() const noexcept { ++stop_count; }

    inline static auto stop_count = 0;
};

} // namespace

TEST_CASE("a stop request from start runs the first cycle and normal stop callback",
          "[feature:operator][feature:lifecycle][transition:stop]") {
    request_stop_on_start::stop_count = 0;
    const auto source = node<request_stop_on_start>();

    CHECK(hg::run_graph([&] { return source(); }).equals<i64>({1}));
    CHECK(request_stop_on_start::stop_count == 1);
}
