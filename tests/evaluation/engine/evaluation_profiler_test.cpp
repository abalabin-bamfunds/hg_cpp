#include <hg/evaluation_profiler.hpp>
#include <hg/evaluation_context.hpp>
#include <hg/evaluation_engine.hpp>
#include <hg/global_state.hpp>
#include <hg/graph/compiled_graph.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/runtime_graph.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/node.hpp>
#include <hg/run_graph.hpp>
#include <hg/service_catalogue.hpp>
#include <hg/wall_clock.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

using namespace hg;

static_assert(std::ranges::forward_range<EvaluationProfilerNodeRange>);
static_assert(std::ranges::forward_range<EvaluationProfilerGraphRange>);

namespace {

EvaluationTime minute(i64 index) {
    return EvaluationTime{std::chrono::minutes{index}};
}

EvaluationProfileCycle cycle(GraphInstanceId graph_id, EvaluationProfileCycle::Boundary boundary,
                             EvaluationTime wall_time, std::uint64_t checkpoint, i64 steady_nanoseconds = 0) {
    return {graph_id, boundary, wall_time, wall_time, checkpoint, steady_nanoseconds};
}

struct profiler_source {
    Out<TS<i64>> output;

    void start(EvaluationContext *context) const { context->schedule_now(); }
    void evaluate() const { output.set(1); }
};

struct ReportSnapshot {
    EvaluationTime start;
    EvaluationTime end;
    bool final;
    std::size_t graphs;
    std::uint64_t evaluations;
    std::uint64_t node_evaluations;
};

ReportSnapshot snapshot(const EvaluationProfilerInterval &interval) {
    auto result = ReportSnapshot{interval.start(), interval.end(), interval.final(), 0, 0, 0};
    for (const auto graph : interval.graphs()) {
        ++result.graphs;
        result.evaluations += graph.evaluations();
        for (const auto node : graph.nodes()) {
            result.node_evaluations += node.evaluations();
        }
    }
    return result;
}

} // namespace

TEST_CASE("evaluation profiler retains compact node periods and releases stopped node totals",
          "[evaluation][profile][feature:profiling]") {
    const auto source = hg::node([](Out<TS<i64>> output) { output.set(1); });

    const auto sink = hg::node([](In<TS<i64>>) {});
    auto wiring = GraphWiring{};
    {
        auto context = WiringContext{wiring};
        sink(source());
    }
    wiring.finalize();
    const auto compiled = CompiledGraph{wiring};
    REQUIRE(compiled.node_count() == 2);

    auto profiler = EvaluationProfiler{};
    const auto graph_id = GraphInstanceId{9};
    profiler.consume(EvaluationProfileGraph{graph_id, &compiled, {}, UINT32_MAX, std::nullopt});

    profiler.consume(
        cycle(graph_id, EvaluationProfileCycle::Boundary::start, minute(0) + std::chrono::seconds{10}, 100));
    profiler.consume(EvaluationProfileNode{graph_id, 0, 110});
    profiler.consume(EvaluationProfileNode{graph_id, 1, 120});
    profiler.consume(EvaluationProfileNode{graph_id, 0, 125});
    profiler.consume(cycle(graph_id, EvaluationProfileCycle::Boundary::end, minute(0) + std::chrono::seconds{11}, 130));

    profiler.consume(
        cycle(graph_id, EvaluationProfileCycle::Boundary::start, minute(0) + std::chrono::seconds{20}, 200));
    profiler.consume(EvaluationProfileNode{graph_id, 1, 220});
    profiler.consume(cycle(graph_id, EvaluationProfileCycle::Boundary::end, minute(0) + std::chrono::seconds{21}, 230));

    REQUIRE(profiler.node_totals(graph_id, 0));
    CHECK(profiler.node_totals(graph_id, 0)->evaluations == 2);
    CHECK(profiler.node_totals(graph_id, 0)->checkpoint_ticks == 15);
    CHECK_FALSE(profiler.node_period(graph_id, 0, minute(0)));

    profiler.advance_to(minute(1));
    REQUIRE(profiler.node_period(graph_id, 0, minute(0)));
    CHECK(profiler.node_period(graph_id, 0, minute(0))->evaluations == 2);
    CHECK(profiler.node_period(graph_id, 0, minute(0))->checkpoint_ticks == 15);
    REQUIRE(profiler.node_period(graph_id, 1, minute(0)));
    CHECK(profiler.node_period(graph_id, 1, minute(0))->evaluations == 2);
    CHECK(profiler.node_period(graph_id, 1, minute(0))->checkpoint_ticks == 30);
    REQUIRE(profiler.graph_period(graph_id, minute(0)));
    CHECK(profiler.graph_period(graph_id, minute(0))->evaluations == 2);
    CHECK(profiler.graph_period(graph_id, minute(0))->checkpoint_ticks == 60);

    profiler.consume(
        cycle(graph_id, EvaluationProfileCycle::Boundary::start, minute(1) + std::chrono::seconds{2}, 300));
    profiler.consume(EvaluationProfileNode{graph_id, 1, 310});
    profiler.consume(cycle(graph_id, EvaluationProfileCycle::Boundary::end, minute(1) + std::chrono::seconds{3}, 320));
    profiler.consume(EvaluationProfileGraphStop{graph_id});
    CHECK_FALSE(profiler.node_totals(graph_id, 1));
    REQUIRE(profiler.graph(graph_id));
    CHECK_FALSE(profiler.graph(graph_id)->active);

    profiler.consume(EvaluationProfileGraph{graph_id, &compiled, {}, UINT32_MAX, std::nullopt});
    REQUIRE(profiler.graph(graph_id));
    CHECK(profiler.graph(graph_id)->active);
    CHECK(profiler.graph(graph_id)->totals.evaluations == 3);
    profiler.consume(
        cycle(graph_id, EvaluationProfileCycle::Boundary::start, minute(1) + std::chrono::seconds{4}, 400));
    profiler.consume(EvaluationProfileNode{graph_id, 1, 410});
    profiler.consume(cycle(graph_id, EvaluationProfileCycle::Boundary::end, minute(1) + std::chrono::seconds{5}, 420));
    CHECK(profiler.node_totals(graph_id, 1)->evaluations == 1);
    profiler.consume(EvaluationProfileGraphStop{graph_id});
    profiler.advance_to(minute(2));
    REQUIRE(profiler.node_period(graph_id, 1, minute(1)));
    CHECK(profiler.node_period(graph_id, 1, minute(1))->evaluations == 2);
    CHECK(profiler.node_period(graph_id, 1, minute(1))->checkpoint_ticks == 20);
    const auto nodes = profiler.node_periods(graph_id, minute(1));
    REQUIRE(nodes.size() == 1);
    CHECK(nodes.front().node_index == 1);
    CHECK(nodes.front().totals.evaluations == 2);
    REQUIRE(profiler.graph_period(graph_id, minute(1)));
    CHECK(profiler.graph_period(graph_id, minute(1))->evaluations == 2);
    CHECK(profiler.graph_period(graph_id, minute(1))->checkpoint_ticks == 40);

    profiler.advance_to(minute(30));
    REQUIRE(profiler.node_period(graph_id, 0, minute(0)));
    profiler.advance_to(minute(31));
    CHECK_FALSE(profiler.node_period(graph_id, 0, minute(0)));
    CHECK(profiler.graph(graph_id) != nullptr);
    profiler.advance_to(minute(32));
    CHECK(profiler.graph(graph_id) == nullptr);
}

TEST_CASE("evaluation profiler excludes nested graph work from parent node checkpoints",
          "[evaluation][profile][feature:profiling][shape:nested]") {
    const auto source = hg::node([](Out<TS<i64>> output) { output.set(1); });
    auto wiring = GraphWiring{};
    {
        auto context = WiringContext{wiring};
        (void)source();
    }
    wiring.finalize();
    const auto compiled = CompiledGraph{wiring};

    auto profiler = EvaluationProfiler{};
    const auto parent = GraphInstanceId{1};
    const auto child = GraphInstanceId{2};
    profiler.consume(EvaluationProfileGraph{parent, &compiled, {}, UINT32_MAX, std::nullopt});
    profiler.consume(EvaluationProfileGraph{child, &compiled, parent, 0, std::nullopt});
    REQUIRE(profiler.graph(child));
    CHECK(profiler.graph(child)->parent_graph_id == parent);

    profiler.consume(cycle(parent, EvaluationProfileCycle::Boundary::start, minute(0), 100));
    profiler.consume(EvaluationProfileGraphEntry{child, 110});
    profiler.consume(EvaluationProfileNode{child, 0, 115});
    profiler.consume(EvaluationProfileGraphExit{child, 120});
    profiler.consume(EvaluationProfileNode{parent, 0, 125});
    profiler.consume(cycle(parent, EvaluationProfileCycle::Boundary::end, minute(0), 130));

    REQUIRE(profiler.node_totals(parent, 0));
    CHECK(profiler.node_totals(parent, 0)->checkpoint_ticks == 15);
    REQUIRE(profiler.node_totals(child, 0));
    CHECK(profiler.node_totals(child, 0)->checkpoint_ticks == 5);
    CHECK(profiler.graph(parent)->totals.checkpoint_ticks == 30);
    CHECK(profiler.graph(child)->totals.checkpoint_ticks == 10);
}

TEST_CASE("evaluation profiler closes and retains configurable periods",
          "[evaluation][profile][feature:profiling]") {
    const auto source = hg::node([](Out<TS<i64>> output) { output.set(1); });
    auto wiring = GraphWiring{};
    {
        auto context = WiringContext{wiring};
        (void)source();
    }
    wiring.finalize();
    const auto compiled = CompiledGraph{wiring};

    auto profiler = EvaluationProfiler{{.node_period = std::chrono::seconds{10}, .retained_node_periods = 2}};
    const auto graph_id = GraphInstanceId{17};
    profiler.consume(EvaluationProfileGraph{graph_id, &compiled, {}, UINT32_MAX, std::nullopt});

    profiler.consume(
        cycle(graph_id, EvaluationProfileCycle::Boundary::start, EvaluationTime{std::chrono::seconds{9}}, 100));
    profiler.consume(EvaluationProfileNode{graph_id, 0, 105});
    profiler.consume(
        cycle(graph_id, EvaluationProfileCycle::Boundary::end, EvaluationTime{std::chrono::seconds{11}}, 110));
    CHECK_FALSE(profiler.node_period(graph_id, 0, EvaluationTime{}));

    profiler.consume(
        cycle(graph_id, EvaluationProfileCycle::Boundary::start, EvaluationTime{std::chrono::seconds{20}}, 200));
    REQUIRE(profiler.node_period(graph_id, 0, EvaluationTime{}));
    CHECK(profiler.node_period(graph_id, 0, EvaluationTime{})->evaluations == 1);
    CHECK(profiler.node_period(graph_id, 0, EvaluationTime{})->checkpoint_ticks == 5);
    profiler.consume(
        cycle(graph_id, EvaluationProfileCycle::Boundary::end, EvaluationTime{std::chrono::seconds{21}}, 210));
    profiler.consume(EvaluationProfileGraphStop{graph_id});

    CHECK(profiler.node_period(graph_id, 0, EvaluationTime{}));
    profiler.advance_to(EvaluationTime{std::chrono::seconds{30}});
    CHECK_FALSE(profiler.node_period(graph_id, 0, EvaluationTime{}));

    profiler.consume(EvaluationProfileGraph{graph_id, &compiled, {}, UINT32_MAX, std::nullopt});
    profiler.consume(
        cycle(graph_id, EvaluationProfileCycle::Boundary::start, EvaluationTime{std::chrono::seconds{31}}, 300));
    profiler.consume(
        cycle(graph_id, EvaluationProfileCycle::Boundary::end, EvaluationTime{std::chrono::seconds{32}}, 310));
    profiler.consume(EvaluationProfileGraphStop{graph_id});

    profiler.advance_to(EvaluationTime{std::chrono::seconds{40}});
    CHECK(profiler.graph(graph_id) != nullptr);
    profiler.advance_to(EvaluationTime{std::chrono::seconds{50}});
    CHECK(profiler.graph(graph_id) != nullptr);
    profiler.advance_to(EvaluationTime{std::chrono::seconds{60}});
    CHECK(profiler.graph(graph_id) == nullptr);
}

TEST_CASE("evaluation profiler retains fine outer-cycle timing independently of node periods",
          "[evaluation][profile][feature:profiling]") {
    const auto source = hg::node([](Out<TS<i64>> output) { output.set(1); });
    auto wiring = GraphWiring{};
    {
        auto context = WiringContext{wiring};
        (void)source();
    }
    wiring.finalize();
    const auto compiled = CompiledGraph{wiring};

    auto profiler = EvaluationProfiler{{.node_period = std::chrono::minutes{1},
                                        .retained_node_periods = 2,
                                        .outer_period = std::chrono::seconds{1},
                                        .retained_outer_periods = 3}};
    const auto graph_id = GraphInstanceId{23};
    profiler.consume(EvaluationProfileGraph{graph_id, &compiled, {}, UINT32_MAX, std::nullopt});

    const auto first = EvaluationTime{std::chrono::milliseconds{200}};
    const auto second = EvaluationTime{std::chrono::milliseconds{700}};
    const auto third = EvaluationTime{std::chrono::milliseconds{1200}};
    profiler.consume(cycle(graph_id, EvaluationProfileCycle::Boundary::start, first, 100, 1000));
    profiler.consume(EvaluationProfileNode{graph_id, 0, 110});
    profiler.consume(cycle(graph_id, EvaluationProfileCycle::Boundary::end, first, 120, 1130));
    profiler.consume(cycle(graph_id, EvaluationProfileCycle::Boundary::start, second, 200, 2000));
    profiler.consume(cycle(graph_id, EvaluationProfileCycle::Boundary::end, second, 220, 2040));
    profiler.consume(cycle(graph_id, EvaluationProfileCycle::Boundary::start, third, 300, 3000));
    profiler.consume(cycle(graph_id, EvaluationProfileCycle::Boundary::end, third, 320, 3090));

    const auto totals = profiler.outer_totals();
    CHECK(totals.cycles == 3);
    CHECK(totals.total_nanoseconds == 260);
    CHECK(totals.min_nanoseconds == 40);
    CHECK(totals.max_nanoseconds == 130);
    REQUIRE(profiler.outer_period(EvaluationTime{}));
    CHECK(profiler.outer_period(EvaluationTime{})->cycles == 2);
    CHECK(profiler.outer_period(EvaluationTime{})->total_nanoseconds == 170);
    CHECK_FALSE(profiler.outer_period(EvaluationTime{std::chrono::seconds{1}}));

    profiler.advance_to(EvaluationTime{std::chrono::seconds{2}});
    const auto periods = profiler.outer_periods();
    REQUIRE(periods.size() == 2);
    CHECK(periods[0].start == EvaluationTime{});
    CHECK(periods[1].start == EvaluationTime{std::chrono::seconds{1}});
    CHECK(periods[1].timing.max_nanoseconds == 90);
    CHECK(profiler.node_period_starts().empty());
    CHECK(profiler.graph_ids() == std::vector<GraphInstanceId>{graph_id});
    CHECK(profiler.report(1).find("Outer graph: 3 cycles") != std::string::npos);
    CHECK(profiler.report(1).find("1970-01-01T00:00:01Z:") != std::string::npos);

    profiler.advance_to(EvaluationTime{std::chrono::seconds{4}});
    CHECK_FALSE(profiler.outer_period(EvaluationTime{}));
    CHECK(profiler.outer_totals().cycles == 3);

    auto fractional = EvaluationProfiler{{.outer_period = std::chrono::milliseconds{500}}};
    fractional.consume(EvaluationProfileGraph{graph_id, &compiled, {}, UINT32_MAX, std::nullopt});
    fractional.consume(cycle(graph_id, EvaluationProfileCycle::Boundary::start, second, 100, 1000));
    fractional.consume(cycle(graph_id, EvaluationProfileCycle::Boundary::end, second, 110, 1040));
    fractional.advance_to(EvaluationTime{std::chrono::seconds{1}});
    CHECK(fractional.report().find("1970-01-01T00:00:00.500000Z:") != std::string::npos);
}

TEST_CASE("evaluation profiler aligns negative times and validates its configuration",
          "[evaluation][profile][feature:profiling]") {
    CHECK_THROWS_AS(EvaluationProfiler({.node_period = std::chrono::microseconds{0}}), std::invalid_argument);
    CHECK_THROWS_AS(EvaluationProfiler({.retained_node_periods = 0}), std::invalid_argument);
    CHECK_THROWS_AS(EvaluationProfiler({.outer_period = std::chrono::microseconds{0}}), std::invalid_argument);
    CHECK_THROWS_AS(EvaluationProfiler({.retained_outer_periods = 0}), std::invalid_argument);

    const auto source = hg::node([](Out<TS<i64>> output) { output.set(1); });
    auto wiring = GraphWiring{};
    {
        auto context = WiringContext{wiring};
        (void)source();
    }
    wiring.finalize();
    const auto compiled = CompiledGraph{wiring};

    auto profiler = EvaluationProfiler{{.node_period = std::chrono::seconds{10}, .retained_node_periods = 1}};
    const auto graph_id = GraphInstanceId{18};
    profiler.consume(EvaluationProfileGraph{graph_id, &compiled, {}, UINT32_MAX, std::nullopt});

    profiler.consume(
        cycle(graph_id, EvaluationProfileCycle::Boundary::start, EvaluationTime{std::chrono::seconds{-1}}, 100));
    profiler.consume(EvaluationProfileNode{graph_id, 0, 105});
    profiler.consume(
        cycle(graph_id, EvaluationProfileCycle::Boundary::end, EvaluationTime{std::chrono::seconds{-1}}, 110));
    profiler.advance_to(EvaluationTime{});
    REQUIRE(profiler.node_period(graph_id, 0, EvaluationTime{std::chrono::seconds{-10}}));
    CHECK(profiler.node_period(graph_id, 0, EvaluationTime{std::chrono::seconds{-10}})->evaluations == 1);
}

TEST_CASE("evaluation profiler consumes committed runtime records",
          "[evaluation][profile][feature:profiling][shape:single-node]") {
    const auto source = hg::node<profiler_source>();
    auto wiring = GraphWiring{};
    {
        auto context = WiringContext{wiring};
        (void)source();
    }
    wiring.finalize();

    const auto compiled = CompiledGraph{wiring};
    auto global_state = GlobalState{};
    auto runtime = RuntimeGraph{compiled, global_state};
    auto profile = EvaluationProfile{};
    runtime.start(minute(0) + std::chrono::microseconds{1}, profile);
    runtime.evaluate(minute(0) + std::chrono::microseconds{2}, profile);
    runtime.stop(profile);
    profile.finish();

    auto reader = EvaluationProfileReader{profile.take_recording()};
    CHECK(reader.nanoseconds_per_tick() > 0);
    auto profiler = EvaluationProfiler{};
    CHECK(profiler.poll(reader) > 0);
    CHECK(profiler.poll(reader) == 0);
    REQUIRE(profiler.graph(runtime.instance_id()));
    CHECK(profiler.graph(runtime.instance_id())->totals.evaluations == 1);
    REQUIRE(profiler.graph(runtime.instance_id())->last_updated);
    const auto recorded_minute =
        std::chrono::floor<std::chrono::minutes>(*profiler.graph(runtime.instance_id())->last_updated);
    profiler.advance_to(recorded_minute + std::chrono::minutes{1});
    REQUIRE(profiler.node_period(runtime.instance_id(), 0, recorded_minute));
    CHECK(profiler.node_period(runtime.instance_id(), 0, recorded_minute)->evaluations == 1);
}

TEST_CASE("run_graph records a completed profile", "[evaluation][profile][feature:profiling]") {
    const auto source = hg::node<profiler_source>();
    auto profiler = EvaluationProfiler{};
    auto global_state = GlobalState{};
    auto services = ServiceCatalogue{};

    hg::run_graph(
        [&] { (void)source(); },
        GraphRunOptions{.global_state = &global_state, .services = &services, .recorder = profiler.recorder()});

    const auto root = profiler.root_graph_id();
    REQUIRE(root);
    const auto *graph = profiler.graph(*root);
    REQUIRE(graph);
    CHECK_FALSE(graph->active);
    CHECK(graph->totals.evaluations == 1);
    REQUIRE(graph->last_updated);
    const auto period = std::chrono::floor<std::chrono::minutes>(*graph->last_updated);
    REQUIRE(profiler.graph_period(*root, period));
    CHECK(profiler.graph_period(*root, period)->evaluations == 1);
    REQUIRE(profiler.node_period(*root, 0, period));
    CHECK(profiler.node_period(*root, 0, period)->evaluations == 1);
    CHECK(profiler.outer_totals().cycles == 1);
    REQUIRE(profiler.outer_periods().size() == 1);
    CHECK(profiler.outer_periods().front().timing.cycles == 1);
    CHECK(profiler.graph_ids() == std::vector<GraphInstanceId>{*root});
    REQUIRE(profiler.node_period_starts().size() == 1);
    const auto nodes = profiler.node_periods(*root, period);
    REQUIRE(nodes.size() == 1);
    CHECK(nodes.front().node_index == 0);
    CHECK(nodes.front().totals.evaluations == 1);
    CHECK(profiler.report().find("1 cycle") != std::string::npos);
}

TEST_CASE("evaluation profiler delivers independent intervals for reused graph IDs",
          "[evaluation][profile][feature:profiling]") {
    const auto source = hg::node([](Out<TS<i64>> output) { output.set(1); });
    auto wiring = GraphWiring{};
    {
        auto context = WiringContext{wiring};
        (void)source();
    }
    wiring.finalize();
    const auto compiled = CompiledGraph{wiring};

    auto profiler = EvaluationProfiler{};
    auto short_reports = std::vector<ReportSnapshot>{};
    auto long_reports = std::vector<ReportSnapshot>{};
    profiler.add_report(std::chrono::seconds{1}, [&](const auto &interval) {
        short_reports.push_back(snapshot(interval));
    });
    profiler.add_report(std::chrono::seconds{2}, [&](const auto &interval) {
        long_reports.push_back(snapshot(interval));
    });

    const auto graph_id = GraphInstanceId{31};
    const auto graph_record = [&] {
        return EvaluationProfileGraph{graph_id, &compiled, {}, UINT32_MAX, std::nullopt};
    };
    profiler.consume(graph_record());
    profiler.consume(cycle(graph_id, EvaluationProfileCycle::Boundary::start, EvaluationTime{}, 100, 100));
    profiler.consume(EvaluationProfileNode{graph_id, 0, 101});
    profiler.consume(cycle(graph_id, EvaluationProfileCycle::Boundary::end, EvaluationTime{}, 102, 110));
    profiler.consume(EvaluationProfileGraphStop{graph_id});

    // Reused graph IDs aggregate into the interval row and rebuild the released node lookup.
    profiler.consume(graph_record());
    const auto half_second = EvaluationTime{std::chrono::milliseconds{500}};
    profiler.consume(cycle(graph_id, EvaluationProfileCycle::Boundary::start, half_second, 200, 200));
    profiler.consume(EvaluationProfileNode{graph_id, 0, 201});
    profiler.consume(cycle(graph_id, EvaluationProfileCycle::Boundary::end, half_second, 202, 210));

    const auto one_second = EvaluationTime{std::chrono::seconds{1}};
    profiler.consume(cycle(graph_id, EvaluationProfileCycle::Boundary::start, one_second, 300, 300));
    profiler.consume(EvaluationProfileNode{graph_id, 0, 301});
    profiler.consume(cycle(graph_id, EvaluationProfileCycle::Boundary::end, one_second, 302, 310));

    const auto two_seconds = EvaluationTime{std::chrono::seconds{2}};
    profiler.consume(cycle(graph_id, EvaluationProfileCycle::Boundary::start, two_seconds, 400, 400));
    profiler.consume(EvaluationProfileNode{graph_id, 0, 401});
    profiler.consume(cycle(graph_id, EvaluationProfileCycle::Boundary::end, two_seconds, 402, 410));
    profiler.consume(EvaluationProfileGraphStop{graph_id});

    REQUIRE(short_reports.size() == 2);
    CHECK(short_reports[0].start == EvaluationTime{});
    CHECK(short_reports[0].end == one_second);
    CHECK_FALSE(short_reports[0].final);
    CHECK(short_reports[0].graphs == 1);
    CHECK(short_reports[0].evaluations == 2);
    CHECK(short_reports[0].node_evaluations == 2);
    CHECK(short_reports[1].start == one_second);
    CHECK(short_reports[1].end == two_seconds);
    CHECK(short_reports[1].evaluations == 1);
    CHECK(short_reports[1].node_evaluations == 1);

    REQUIRE(long_reports.size() == 1);
    CHECK(long_reports[0].start == EvaluationTime{});
    CHECK(long_reports[0].end == two_seconds);
    CHECK(long_reports[0].evaluations == 3);
    CHECK(long_reports[0].node_evaluations == 3);
}

TEST_CASE("evaluation profiler reports validate registration and require registration before profiling",
          "[evaluation][profile][feature:profiling]") {
    const auto callback = [](const auto &) {};
    auto validation = EvaluationProfiler{};
    CHECK_THROWS_AS(validation.add_report(std::chrono::microseconds{0}, callback), std::invalid_argument);
    CHECK_THROWS_AS(validation.add_report(std::chrono::microseconds{1}, {}), std::invalid_argument);

    const auto source = hg::node([](Out<TS<i64>> output) { output.set(1); });
    auto wiring = GraphWiring{};
    {
        auto context = WiringContext{wiring};
        (void)source();
    }
    wiring.finalize();
    const auto compiled = CompiledGraph{wiring};

    auto consumed = EvaluationProfiler{};
    consumed.consume(EvaluationProfileGraph{GraphInstanceId{1}, &compiled, {}, UINT32_MAX, std::nullopt});
    CHECK_THROWS_AS(consumed.add_report(std::chrono::microseconds{1}, callback), std::logic_error);

    auto polled = EvaluationProfiler{};
    auto profile = EvaluationProfile{};
    auto reader = EvaluationProfileReader{profile.take_recording()};
    CHECK(polled.poll(reader) == 0);
    CHECK_THROWS_AS(polled.add_report(std::chrono::microseconds{1}, callback), std::logic_error);
}

TEST_CASE("run_graph delivers final profiler reports and propagates callback failures after cleanup",
          "[evaluation][profile][feature:profiling]") {
    const auto source = hg::node<profiler_source>();
    auto profiler = EvaluationProfiler{};
    auto reports = std::vector<ReportSnapshot>{};
    profiler.add_report(std::chrono::seconds{1}, [&](const auto &interval) { reports.push_back(snapshot(interval)); });
    auto global_state = GlobalState{};
    auto services = ServiceCatalogue{};

    hg::run_graph([&] { (void)source(); }, GraphRunOptions{.global_state = &global_state,
                                                           .services = &services,
                                                           .recorder = profiler.recorder()});

    REQUIRE(reports.size() == 1);
    CHECK(reports.front().final);
    CHECK(reports.front().graphs == 1);
    CHECK(reports.front().evaluations == 1);
    CHECK(reports.front().node_evaluations == 1);

    auto failing_profiler = EvaluationProfiler{};
    failing_profiler.add_report(std::chrono::seconds{1}, [](const auto &) {
        throw std::runtime_error{"report callback failure"};
    });
    auto healthy_calls = 0;
    auto report_thread = std::thread::id{};
    const auto calling_thread = std::this_thread::get_id();
    failing_profiler.add_report(std::chrono::seconds{1}, [&](const auto &) {
        ++healthy_calls;
        report_thread = std::this_thread::get_id();
    });
    const auto options = GraphRunOptions{.recorder = failing_profiler.recorder()};
    CHECK_THROWS_AS(hg::run_graph([&] { (void)source(); }, options), std::runtime_error);
    CHECK(healthy_calls == 1);
    CHECK(report_thread != calling_thread);
    const auto root = failing_profiler.root_graph_id();
    REQUIRE(root);
    REQUIRE(failing_profiler.graph(*root));
    CHECK_FALSE(failing_profiler.graph(*root)->active);
}

namespace {
struct profiled_realtime_source {
    static constexpr bool uses_timed_scheduling = true;

    Out<TS<i64>> output;

    void start(EvaluationContext *context) const { context->schedule_now(); }

    void evaluate(EvaluationContext *context) const {
        ++calls;
        observed_time = context->evaluation_time();
        used_global_state = &context->global_state() == global_state;
        output.set(1);
        if (calls == 1) {
            context->schedule_at(context->evaluation_time() + std::chrono::seconds{1});
        }
        stop_source->request_stop();
    }

    inline static int calls{};
    inline static EvaluationTime observed_time{};
    inline static bool used_global_state{};
    inline static GlobalState *global_state{};
    inline static std::stop_source *stop_source{};
};
} // namespace

TEST_CASE("run_graph records realtime evaluation", "[evaluation][feature:profiling][feature:realtime]") {
    auto stop_source = std::stop_source{};
    auto global_state = GlobalState{};
    auto services = ServiceCatalogue{};
    profiled_realtime_source::calls = 0;
    profiled_realtime_source::observed_time = {};
    profiled_realtime_source::used_global_state = false;
    profiled_realtime_source::global_state = &global_state;
    profiled_realtime_source::stop_source = &stop_source;

    const auto source = hg::node<profiled_realtime_source>();
    auto profiler = EvaluationProfiler{};
    const auto start_time = SystemWallClock::instance().now() - std::chrono::seconds{1};

    hg::run_graph([&] { (void)source(); }, GraphRunOptions{.global_state = &global_state,
                                                           .services = &services,
                                                           .recorder = profiler.recorder(),
                                                           .engine = EvaluationEngine::realtime,
                                                           .start_time = start_time,
                                                           .stop_token = stop_source.get_token()});

    const auto root = profiler.root_graph_id();
    REQUIRE(root);
    const auto *graph = profiler.graph(*root);
    REQUIRE(graph);
    CHECK_FALSE(graph->active);
    CHECK(graph->totals.evaluations == 1);
    CHECK(profiled_realtime_source::calls == 1);
    CHECK(profiled_realtime_source::observed_time == start_time);
    CHECK(profiled_realtime_source::used_global_state);
}

TEST_CASE("run_graph joins the profile reader after graph failure", "[evaluation][profile][feature:profiling]") {
    const auto failing = hg::node([](Out<TS<i64>>) { throw std::runtime_error{"graph failure"}; });
    auto profiler = EvaluationProfiler{};

    const auto options = GraphRunOptions{.recorder = profiler.recorder()};
    CHECK_THROWS_AS(hg::run_graph([&] { (void)failing(); }, options), std::runtime_error);
    CHECK_THROWS_AS(hg::run_graph([&] { (void)failing(); }, options), std::logic_error);
}

struct profiler_failing_after_tick {
    static constexpr bool uses_timed_scheduling = true;

    State<std::size_t> calls;
    Out<TS<i64>> output;

    void start(EvaluationContext *context) const { context->schedule_now(); }

    void evaluate(EvaluationContext *context) const {
        if ((*calls)++ == 0) {
            output.set(1);
            context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
            return;
        }
        throw std::runtime_error{"graph failure"};
    }
};

TEST_CASE("run_graph releases compiled metadata after a later-cycle failure",
          "[evaluation][profile][feature:profiling]") {
    const auto failing = hg::node<profiler_failing_after_tick>();
    auto profiler = EvaluationProfiler{};

    CHECK_THROWS_AS(hg::run_graph([&] { (void)failing(); }, GraphRunOptions{.recorder = profiler.recorder()}),
                    std::runtime_error);

    const auto root = profiler.root_graph_id();
    REQUIRE(root);
    const auto *graph = profiler.graph(*root);
    REQUIRE(graph);
    CHECK_FALSE(graph->active);
    CHECK(graph->compiled_graph == nullptr);
    REQUIRE(graph->last_updated);
    const auto period = std::chrono::floor<std::chrono::minutes>(*graph->last_updated);
    REQUIRE(profiler.graph_period(*root, period));
    CHECK(profiler.graph_period(*root, period)->evaluations == 1);
}

TEST_CASE("evaluation profiler preserves graph errors when a report callback also fails",
          "[evaluation][profile][feature:profiling]") {
    const auto failing = hg::node<profiler_failing_after_tick>();
    auto profiler = EvaluationProfiler{};
    profiler.add_report(std::chrono::microseconds{1}, [](const auto &) {
        throw std::runtime_error{"report callback failure"};
    });

    CHECK_THROWS_WITH(hg::run_graph([&] { (void)failing(); }, GraphRunOptions{.recorder = profiler.recorder()}),
                      "graph failure");
}
