#include <hg/evaluation_profiler.hpp>
#include <hg/evaluation_profiler_report.hpp>
#include <hg/graph/compiled_graph.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/node.hpp>
#include <hg/time_series/ts/ts_output.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace hg;

EvaluationTime second(std::int64_t value) { return EvaluationTime{std::chrono::seconds{value}}; }

EvaluationProfileCycle cycle(GraphInstanceId graph_id, EvaluationProfileCycle::Boundary boundary,
                             EvaluationTime wall_time, std::uint64_t checkpoint) {
    return {graph_id, boundary, wall_time, wall_time, checkpoint, 0};
}

EvaluationProfileGraph graph(GraphInstanceId graph_id, const CompiledGraph &compiled_graph,
                             GraphInstanceId parent_graph_id, std::uint32_t owner_node_index,
                             std::optional<std::string_view> label = std::nullopt) {
    auto value = std::optional<ScalarValue<>>{};
    if (label) {
        const auto label_value = symbol{*label};
        value.emplace(Scalar<symbol>::from(label_value));
    }
    return {graph_id, &compiled_graph, parent_graph_id, owner_node_index, std::move(value)};
}

EvaluationProfileGraph graph(GraphInstanceId graph_id, const CompiledGraph &compiled_graph,
                             GraphInstanceId parent_graph_id, std::uint32_t owner_node_index, ScalarValue<> label) {
    return {graph_id, &compiled_graph, parent_graph_id, owner_node_index,
            std::optional<ScalarValue<>>{std::move(label)}};
}

} // namespace

TEST_CASE("evaluation profiler report owns a nested wiring tree and groups runtime labels",
          "[evaluation][profile][feature:profiling][shape:nested]") {
    const auto source = hg::node([](Out<TS<i64>> output) { output.set(1); });
    const auto sink = hg::node([](In<TS<i64>> input, Out<TS<i64>> output) { output.set(*input + 1); });

    auto wiring = GraphWiring{};
    const auto scope = WiringPath{nullptr, symbol{"outer"}, symbol{"static-label"}};
    {
        auto context = WiringContext{wiring, scope};
        (void)sink(source());
    }
    wiring.finalize();

    auto merged = std::optional<EvaluationProfilerReport>{};
    auto separated = std::optional<EvaluationProfilerReport>{};
    auto profiler = EvaluationProfiler{EvaluationProfilerConfig{.node_period = std::chrono::microseconds{1},
                                                               .retained_node_periods = 1}};
    profiler.add_report(std::chrono::microseconds{1}, [&](const auto &interval) {
        if (!merged) {
            merged.emplace(interval, EvaluationProfilerReportOptions{.nested_labels = false});
        }
    });
    profiler.add_report(std::chrono::microseconds{1}, [&](const auto &interval) {
        if (!separated) {
            separated.emplace(interval, EvaluationProfilerReportOptions{.nested_labels = true});
        }
    });

    {
        const auto compiled = CompiledGraph{wiring};
        REQUIRE(compiled.node_count() == 2);

        const auto root = GraphInstanceId{1};
        const auto child_a = GraphInstanceId{0x100000002};
        const auto child_b = GraphInstanceId{0x200000002};
        const auto grandchild = GraphInstanceId{0x300000003};

        profiler.consume(graph(root, compiled, {}, UINT32_MAX));
        profiler.consume(cycle(root, EvaluationProfileCycle::Boundary::start, second(0), 100));

        profiler.consume(graph(child_a, compiled, root, 1, "alpha"));
        profiler.consume(EvaluationProfileGraphEntry{child_a, 110});
        profiler.consume(graph(grandchild, compiled, child_a, 1, R"(nest"ed\path)"));
        profiler.consume(EvaluationProfileGraphEntry{grandchild, 115});
        profiler.consume(EvaluationProfileNode{grandchild, 0, 120});
        profiler.consume(EvaluationProfileGraphExit{grandchild, 125});
        profiler.consume(EvaluationProfileGraphStop{grandchild});
        profiler.consume(EvaluationProfileNode{child_a, 1, 135});
        profiler.consume(EvaluationProfileGraphExit{child_a, 140});
        profiler.consume(EvaluationProfileGraphStop{child_a});

        profiler.consume(graph(child_b, compiled, root, 1, "beta"));
        profiler.consume(EvaluationProfileGraphEntry{child_b, 145});
        profiler.consume(EvaluationProfileNode{child_b, 1, 160});
        profiler.consume(EvaluationProfileGraphExit{child_b, 165});
        profiler.consume(EvaluationProfileGraphStop{child_b});

        profiler.consume(EvaluationProfileNode{root, 1, 180});
        profiler.consume(cycle(root, EvaluationProfileCycle::Boundary::end, second(0), 190));

        profiler.consume(EvaluationProfileGraphStop{root});

        // The next cycle advances far enough to expire the stopped graph before the report callback.
        const auto next_root = GraphInstanceId{4};
        profiler.consume(graph(next_root, compiled, {}, UINT32_MAX));
        profiler.consume(cycle(next_root, EvaluationProfileCycle::Boundary::start, second(1), 200));
        profiler.consume(cycle(next_root, EvaluationProfileCycle::Boundary::end, second(1), 210));
        profiler.consume(EvaluationProfileGraphStop{next_root});
    }

    REQUIRE(merged);
    REQUIRE(separated);
    const auto sink_name = wiring.nodes()[1].path().name;
    const auto source_name = wiring.nodes()[0].path().name;
    constexpr auto nested_branch_path = R"(branch["nest\"ed\\path"])";

    const auto merged_sink = std::ranges::find_if(merged->rows(), [&](const auto &row) {
        return row.name == sink_name && row.evaluations == 1 && row.path.find("branch[") == std::string::npos;
    });
    REQUIRE(merged_sink != merged->rows().end());
    CHECK(merged_sink->name == wiring.nodes()[1].path().name);
    CHECK(merged_sink->name.text().data() == wiring.nodes()[1].path().name.text().data());
    CHECK(merged_sink->total_nanoseconds == 80);
    CHECK(merged_sink->own_nanoseconds == 30);

    const auto merged_child = std::ranges::find_if(merged->rows(), [&](const auto &row) {
        return row.name == sink_name && row.evaluations == 2;
    });
    REQUIRE(merged_child != merged->rows().end());
    CHECK(merged_child->total_nanoseconds == 40);
    CHECK(merged_child->own_nanoseconds == 30);
    CHECK(merged_child->path.find("branch[") == std::string::npos);

    const auto alpha_owner = std::ranges::find_if(separated->rows(), [&](const auto &row) {
        return row.name == sink_name && row.evaluations == 1 &&
               row.path.find("branch[\"alpha\"]") == std::string::npos &&
               row.path.find(nested_branch_path) == std::string::npos;
    });
    REQUIRE(alpha_owner != separated->rows().end());
    CHECK(alpha_owner->own_nanoseconds == 30);

    const auto alpha_child = std::ranges::find_if(separated->rows(), [&](const auto &row) {
        return row.name == sink_name && row.evaluations == 1 && row.path.find("branch[\"alpha\"]") != std::string::npos &&
               row.path.find(nested_branch_path) == std::string::npos;
    });
    REQUIRE(alpha_child != separated->rows().end());
    CHECK(alpha_child->total_nanoseconds == 25);
    CHECK(alpha_child->own_nanoseconds == 15);

    const auto beta_child = std::ranges::find_if(separated->rows(), [&](const auto &row) {
        return row.name == sink_name && row.evaluations == 1 && row.path.find("branch[\"beta\"]") != std::string::npos;
    });
    REQUIRE(beta_child != separated->rows().end());
    CHECK(beta_child->total_nanoseconds == 15);
    CHECK(beta_child->own_nanoseconds == 15);

    const auto grandchild_row = std::ranges::find_if(separated->rows(), [&](const auto &row) {
        return row.name == source_name && row.evaluations == 1 &&
               row.path.find(nested_branch_path) != std::string::npos;
    });
    REQUIRE(grandchild_row != separated->rows().end());
    CHECK(grandchild_row->total_nanoseconds == 5);
    CHECK(grandchild_row->own_nanoseconds == 5);

    constexpr auto csv_header = "path,total_nanoseconds,own_nanoseconds,evaluations\n";
    CHECK(merged->text().starts_with(csv_header));
    CHECK(separated->text().starts_with(csv_header));
    auto stream = std::ostringstream{};
    stream << std::hex << std::showbase;
    separated->write(stream);
    CHECK(stream.str() == separated->text());
    CHECK(stream.str().find("\"\"") != std::string::npos);
    CHECK(std::ranges::none_of(separated->rows(), [](const auto &row) {
        return row.path.find("[]") != std::string::npos;
    }));
    const auto scope_row = std::ranges::find_if(merged->rows(), [](const auto &row) {
        return row.path == "outer[static-label]";
    });
    REQUIRE(scope_row != merged->rows().end());
    const auto scope_index = static_cast<std::size_t>(scope_row - merged->rows().begin());
    CHECK(std::ranges::any_of(merged->rows(), [scope_index](const auto &row) {
        return row.parent_index == scope_index;
    }));
}

TEST_CASE("evaluation profiler report separates numeric and symbol labels with the same text",
          "[evaluation][profile][feature:profiling][shape:nested]") {
    const auto source = hg::node([](Out<TS<i64>> output) { output.set(1); });
    auto wiring = GraphWiring{};
    {
        auto context = WiringContext{wiring};
        (void)source();
    }
    wiring.finalize();

    const auto compiled = CompiledGraph{wiring};
    auto report = std::optional<EvaluationProfilerReport>{};
    auto profiler = EvaluationProfiler{EvaluationProfilerConfig{.node_period = std::chrono::microseconds{1},
                                                               .retained_node_periods = 1}};
    profiler.add_report(std::chrono::microseconds{1}, [&](const auto &interval) {
        report.emplace(interval, EvaluationProfilerReportOptions{.nested_labels = true});
    });

    const auto root = GraphInstanceId{1};
    const auto symbol_branch = GraphInstanceId{2};
    const auto numeric_branch = GraphInstanceId{3};
    const auto empty_symbol_branch = GraphInstanceId{4};
    profiler.consume(graph(root, compiled, {}, UINT32_MAX));
    profiler.consume(cycle(root, EvaluationProfileCycle::Boundary::start, second(0), 100));

    profiler.consume(graph(symbol_branch, compiled, root, 0, ScalarValue<>{symbol{"1"}}));
    profiler.consume(EvaluationProfileGraphEntry{symbol_branch, 101});
    profiler.consume(EvaluationProfileNode{symbol_branch, 0, 102});
    profiler.consume(EvaluationProfileGraphExit{symbol_branch, 103});
    profiler.consume(EvaluationProfileGraphStop{symbol_branch});

    profiler.consume(graph(numeric_branch, compiled, root, 0, ScalarValue<>{i64{1}}));
    profiler.consume(EvaluationProfileGraphEntry{numeric_branch, 104});
    profiler.consume(EvaluationProfileNode{numeric_branch, 0, 105});
    profiler.consume(EvaluationProfileGraphExit{numeric_branch, 106});
    profiler.consume(EvaluationProfileGraphStop{numeric_branch});

    profiler.consume(graph(empty_symbol_branch, compiled, root, 0,
                           std::optional<std::string_view>{std::string_view{}}));
    profiler.consume(EvaluationProfileGraphEntry{empty_symbol_branch, 107});
    profiler.consume(EvaluationProfileNode{empty_symbol_branch, 0, 108});
    profiler.consume(EvaluationProfileGraphExit{empty_symbol_branch, 109});
    profiler.consume(EvaluationProfileGraphStop{empty_symbol_branch});

    profiler.consume(EvaluationProfileNode{root, 0, 110});
    profiler.consume(cycle(root, EvaluationProfileCycle::Boundary::end, second(0), 111));
    profiler.consume(EvaluationProfileGraphStop{root});

    const auto next_root = GraphInstanceId{5};
    profiler.consume(graph(next_root, compiled, {}, UINT32_MAX));
    profiler.consume(cycle(next_root, EvaluationProfileCycle::Boundary::start, second(1), 120));
    profiler.consume(cycle(next_root, EvaluationProfileCycle::Boundary::end, second(1), 121));
    profiler.consume(EvaluationProfileGraphStop{next_root});

    REQUIRE(report);
    const auto symbol_branch_row = std::ranges::find_if(report->rows(), [](const auto &row) {
        return row.path.find(R"(branch["1"])") != std::string::npos;
    });
    const auto numeric_branch_row = std::ranges::find_if(report->rows(), [](const auto &row) {
        return row.path.find("branch[1]") != std::string::npos;
    });
    REQUIRE(symbol_branch_row != report->rows().end());
    REQUIRE(numeric_branch_row != report->rows().end());
    CHECK(symbol_branch_row->path != numeric_branch_row->path);
    CHECK(std::ranges::none_of(report->rows(), [](const auto &row) {
        return row.path.find("[]") != std::string::npos;
    }));
    CHECK(std::ranges::any_of(report->rows(), [](const auto &row) {
        return row.path.find(R"(branch[""])") != std::string::npos;
    }));
}

TEST_CASE("evaluation profiler report preserves parent rows when graph IDs are reused",
          "[evaluation][profile][feature:profiling][shape:nested]") {
    const auto source = hg::node([](Out<TS<i64>> output) { output.set(1); });
    const auto sink = hg::node([](In<TS<i64>> input, Out<TS<i64>> output) { output.set(*input + 1); });
    auto wiring = GraphWiring{};
    {
        auto context = WiringContext{wiring};
        (void)sink(source());
    }
    wiring.finalize();
    const auto compiled = CompiledGraph{wiring};

    auto report = std::optional<EvaluationProfilerReport>{};
    auto graph_ids = std::vector<std::uint64_t>{};
    auto profiler = EvaluationProfiler{};
    profiler.add_report(std::chrono::seconds{1}, [&](const auto &interval) {
        for (const auto graph_view : interval.graphs()) {
            graph_ids.push_back(graph_view.graph_id().value);
        }
        report.emplace(interval, EvaluationProfilerReportOptions{.nested_labels = true});
    });

    const auto root = GraphInstanceId{1};
    const auto parent = GraphInstanceId{2};
    const auto child = GraphInstanceId{3};
    profiler.consume(graph(root, compiled, {}, UINT32_MAX));
    profiler.consume(cycle(root, EvaluationProfileCycle::Boundary::start, second(0), 100));

    profiler.consume(graph(parent, compiled, root, 1, "parent-a"));
    profiler.consume(EvaluationProfileGraphEntry{parent, 101});
    profiler.consume(graph(child, compiled, parent, 1, "child-a"));
    profiler.consume(EvaluationProfileGraphEntry{child, 110});
    profiler.consume(EvaluationProfileNode{child, 0, 120});
    profiler.consume(EvaluationProfileGraphExit{child, 125});
    profiler.consume(EvaluationProfileGraphStop{child});
    profiler.consume(EvaluationProfileNode{parent, 1, 135});
    profiler.consume(EvaluationProfileGraphExit{parent, 140});
    profiler.consume(EvaluationProfileGraphStop{parent});

    profiler.consume(graph(parent, compiled, root, 1, "parent-b"));
    profiler.consume(EvaluationProfileGraphEntry{parent, 145});
    profiler.consume(graph(child, compiled, parent, 1, "child-b"));
    profiler.consume(EvaluationProfileGraphEntry{child, 150});
    profiler.consume(EvaluationProfileNode{child, 0, 160});
    profiler.consume(EvaluationProfileGraphExit{child, 165});
    profiler.consume(EvaluationProfileGraphStop{child});
    profiler.consume(EvaluationProfileNode{parent, 1, 175});
    profiler.consume(EvaluationProfileGraphExit{parent, 180});
    profiler.consume(EvaluationProfileGraphStop{parent});

    profiler.consume(graph(parent, compiled, root, 1, "parent-a"));
    profiler.consume(EvaluationProfileGraphEntry{parent, 185});
    profiler.consume(graph(child, compiled, parent, 1, "child-a"));
    profiler.consume(EvaluationProfileGraphEntry{child, 190});
    profiler.consume(EvaluationProfileNode{child, 0, 200});
    profiler.consume(EvaluationProfileGraphExit{child, 205});
    profiler.consume(EvaluationProfileGraphStop{child});
    profiler.consume(EvaluationProfileNode{parent, 1, 210});
    profiler.consume(EvaluationProfileGraphExit{parent, 215});
    profiler.consume(EvaluationProfileGraphStop{parent});

    profiler.consume(EvaluationProfileNode{root, 1, 225});
    profiler.consume(cycle(root, EvaluationProfileCycle::Boundary::end, second(0), 230));
    profiler.consume(EvaluationProfileGraphStop{root});

    const auto next_root = GraphInstanceId{4};
    profiler.consume(graph(next_root, compiled, {}, UINT32_MAX));
    profiler.consume(cycle(next_root, EvaluationProfileCycle::Boundary::start, second(1), 300));
    profiler.consume(cycle(next_root, EvaluationProfileCycle::Boundary::end, second(1), 310));
    profiler.consume(EvaluationProfileGraphStop{next_root});

    REQUIRE(report);
    CHECK(std::ranges::count(graph_ids, parent.value) == 2);
    CHECK(std::ranges::count(graph_ids, child.value) == 2);
    const auto sink_name = wiring.nodes()[1].path().name;
    const auto parent_a = std::ranges::find_if(report->rows(), [&](const auto &row) {
        return row.name == sink_name && row.path.find(R"(branch["parent-a"])") != std::string::npos &&
               row.path.find("child-") == std::string::npos;
    });
    const auto parent_b = std::ranges::find_if(report->rows(), [&](const auto &row) {
        return row.name == sink_name && row.path.find(R"(branch["parent-b"])") != std::string::npos &&
               row.path.find("child-") == std::string::npos;
    });
    REQUIRE(parent_a != report->rows().end());
    REQUIRE(parent_b != report->rows().end());
    CHECK(parent_a->evaluations == 2);
    CHECK(parent_a->total_nanoseconds - parent_a->own_nanoseconds == 30);
    CHECK(parent_b->evaluations == 1);
    CHECK(parent_b->total_nanoseconds - parent_b->own_nanoseconds == 15);

    CHECK(std::ranges::any_of(report->rows(), [&](const auto &row) {
        return row.path.find(R"(branch["parent-a"])") != std::string::npos &&
               row.path.find(R"(branch["child-a"])") != std::string::npos;
    }));
    CHECK(std::ranges::any_of(report->rows(), [&](const auto &row) {
        return row.path.find(R"(branch["parent-b"])") != std::string::npos &&
               row.path.find(R"(branch["child-b"])") != std::string::npos;
    }));
}

TEST_CASE("evaluation profiler report rebuilds active parent rows after interval rollover",
          "[evaluation][profile][feature:profiling][shape:nested]") {
    const auto source = hg::node([](Out<TS<i64>> output) { output.set(1); });
    auto wiring = GraphWiring{};
    {
        auto context = WiringContext{wiring};
        (void)source();
    }
    wiring.finalize();
    const auto compiled = CompiledGraph{wiring};

    auto reports = std::vector<EvaluationProfilerReport>{};
    auto profiler = EvaluationProfiler{};
    profiler.add_report(std::chrono::seconds{1}, [&](const auto &interval) {
        reports.emplace_back(interval, EvaluationProfilerReportOptions{.nested_labels = true});
    });

    const auto root = GraphInstanceId{1};
    const auto child = GraphInstanceId{2};
    profiler.consume(graph(root, compiled, {}, UINT32_MAX));
    profiler.consume(graph(child, compiled, root, 0, "active"));

    profiler.consume(cycle(root, EvaluationProfileCycle::Boundary::start, second(0), 100));
    profiler.consume(EvaluationProfileGraphEntry{child, 101});
    profiler.consume(EvaluationProfileNode{child, 0, 105});
    profiler.consume(EvaluationProfileGraphExit{child, 110});
    profiler.consume(EvaluationProfileNode{root, 0, 115});
    profiler.consume(cycle(root, EvaluationProfileCycle::Boundary::end, second(0), 120));

    profiler.consume(cycle(root, EvaluationProfileCycle::Boundary::start, second(1), 200));
    profiler.consume(EvaluationProfileGraphEntry{child, 201});
    profiler.consume(EvaluationProfileNode{child, 0, 205});
    profiler.consume(EvaluationProfileGraphExit{child, 210});
    profiler.consume(EvaluationProfileNode{root, 0, 215});
    profiler.consume(cycle(root, EvaluationProfileCycle::Boundary::end, second(1), 220));

    profiler.consume(cycle(root, EvaluationProfileCycle::Boundary::start, second(2), 300));
    profiler.consume(cycle(root, EvaluationProfileCycle::Boundary::end, second(2), 310));
    profiler.consume(EvaluationProfileGraphStop{child});
    profiler.consume(EvaluationProfileGraphStop{root});

    REQUIRE(reports.size() == 2);
    for (const auto &report : reports) {
        CHECK(std::ranges::any_of(report.rows(), [](const auto &row) {
            return row.path.find(R"(branch["active"])") != std::string::npos;
        }));
    }
}
