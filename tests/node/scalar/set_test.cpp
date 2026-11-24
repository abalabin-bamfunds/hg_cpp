#include <hg/hg.hpp>
#include <hg/run_graph.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <string_view>
#include <stdexcept>
#include <vector>

namespace {

using namespace hg;

struct set_fanout_snapshot_node {
    In<TS<i64>> action;
    State<Set<i64>> values;
    Out<TS<Set<i64>>> output;

    void start() const {
        (void)values->insert(10);
    }

    void evaluate() const {
        (void)values->insert(*action);
        output.set(static_cast<Set<i64>>(*values));
    }
};

TEST_CASE("a set output fans out and retains snapshots across updates",
          "[node][time_series][scalar][set][scalar:set][feature:scalar-storage][storage:variable]") {
    auto first_branch = std::vector<ScalarValue<Set<i64>>>{};
    auto second_branch = std::vector<ScalarValue<Set<i64>>>{};
    const auto source = node<set_fanout_snapshot_node>();
    const auto observe_first = node([&](In<TS<Set<i64>>> input) {
        const auto value = input.value_view();
        auto memory = allocator{};
        first_branch.emplace_back(value, memory);
        return static_cast<i64>(value.size());
    });
    const auto observe_second = node([&](In<TS<Set<i64>>> input) {
        const auto value = input.value_view();
        auto memory = allocator{};
        second_branch.emplace_back(value, memory);
        return static_cast<i64>(value.size());
    });
    const auto combine = node([](In<TS<i64>> first, In<TS<i64>> second) { return *first + *second; });
    const auto graph = [&](wp<TS<i64>> action) {
        const auto values = source(action);
        return combine(observe_first(values), observe_second(values));
    };

    CHECK(hg::run_graph(graph, {20, 30}).equals<i64>({4, 6}));
    REQUIRE(first_branch.size() == 2);
    REQUIRE(second_branch.size() == 2);
    CHECK(first_branch[0].view().size() == 2);
    CHECK(first_branch[0].view().contains(20));
    CHECK_FALSE(first_branch[0].view().contains(30));
    CHECK(first_branch[1].view().contains(30));
    CHECK(second_branch[0].view().size() == 2);
    CHECK(second_branch[0].view().contains(20));
    CHECK_FALSE(second_branch[0].view().contains(30));
    CHECK(second_branch[1].view().contains(30));
}

TEST_CASE("a scalar set propagates through a value time series",
          "[node][time_series][scalar][set][scalar:set][feature:state]") {
    const auto source = node([](Scalar<Set<i64>> value, Out<TS<Set<i64>>> output) { output.set_value(value); });

    const auto sum = node([](In<TS<Set<i64>>> input) {
        auto result = i64{};
        input.value_view().for_each([&](const auto value) { result += value.value(); });
        return result;
    });

    const auto input = ScalarValue<Set<i64>>{std::array<i64, 2>{1, 2}};

    const auto graph = [&] { return sum(source(input)); };

    CHECK(hg::run_graph(graph).equals<i64>({3}));
}

TEST_CASE("plain callable set parameters read scalar and time-series values",
          "[node][time_series][scalar][set][feature:node-api][feature:scalar-api]") {
    const auto sum = node([](Set<i64> values) {
        auto result = i64{};
        for (const auto value : values) {
            result += value;
        }
        return result;
    });
    const auto scalar = ScalarValue<Set<i64>>{std::array<i64, 3>{2, 3, 5}};

    CHECK(hg::run_graph(sum, scalar).equals<i64>({10}));
    CHECK(hg::run_graph(sum, input<TS<Set<i64>>>({{1, 2}, {3, 4}})).equals<i64>({3, 7}));
}

TEST_CASE("a scalar set output accepts a C++ range",
          "[node][time_series][scalar][set][scalar:set][feature:state]") {
    const auto source = node([](Out<TS<Set<i64>>> output) { output.set(std::array<i64, 3>{1, 1, 2}); });
    const auto size = node([](In<TS<Set<i64>>> input) { return static_cast<i64>(input.value_view().size()); });
    const auto graph = [&] { return size(source()); };

    CHECK(hg::run_graph(graph).equals<i64>({2}));
}

TEST_CASE("a scalar set output copies scalar views from a range",
          "[node][time_series][scalar][set][scalar:set][scalar:string][feature:state][feature:scalar-storage]") {
    const auto source = node([](Out<TS<Set<string>>> output) {
        auto first = ScalarValue<string>{std::string_view{"first"}};
        auto second = ScalarValue<string>{std::string_view{"second"}};
        const auto values = std::array{first.view(), second.view()};
        output.set(values);
    });
    const auto inspect = node([](In<TS<Set<string>>> input) {
        auto found_first = false;
        auto found_second = false;
        input.value_view().for_each([&](const auto value) {
            found_first |= value.value() == "first";
            found_second |= value.value() == "second";
        });
        return found_first && found_second;
    });

    CHECK(hg::run_graph([&] { return inspect(source()); }).equals<bool>({true}));
}

TEST_CASE("a scalar set output rejects an incompatible scalar range",
          "[node][time_series][scalar][set][scalar:set][feature:state][transition:update]") {
    struct invalid_range_output {
        In<TS<i64>> action;
        Out<TS<Set<i64>>> output;

        void evaluate() const {
            if (*action == 0) {
                output.set(std::array<i64, 2>{1, 2});
                return;
            }

            CHECK_THROWS_AS(output.set(std::array{1.0, 2.0}), std::invalid_argument);
        }
    };

    const auto source = node<invalid_range_output>();
    const auto size = node([](In<TS<Set<i64>>> input) { return static_cast<i64>(input.value_view().size()); });
    const auto graph = [&](wp<TS<i64>> action) { return size(source(action)); };

    CHECK(hg::run_graph(graph, {0, 1}).equals<i64>({2, std::nullopt}));
}

struct inspect_scalar_set_state {
    State<Set<i64>> values;
    Out<TS<i64>> output;

    void start() const {
        (void)values->insert(1);
        (void)values->insert(2);
        output.set(static_cast<i64>(values->size()));
    }

    void evaluate() const {}
};

TEST_CASE("scalar set state is available during node start",
          "[node][state][scalar][set][scalar:set][feature:state][transition:start]") {
    const auto inspect = node<inspect_scalar_set_state>();

    const auto graph = [&] { return inspect(); };

    CHECK(hg::run_graph(graph).equals<i64>({2}));
}

struct inspect_scalar_set {
    Scalar<Set<i64>> values;
    Out<TS<i64>> output;

    void start() const {
        auto result = i64{};
        values.for_each([&](const auto value) { result += value.value(); });
        output.set(result);
    }

    void evaluate() const {}
};

TEST_CASE("a scalar set is available from packed graph scalar storage",
          "[node][scalar][set][scalar:set][feature:state]") {
    const auto inspect = node<inspect_scalar_set>();

    const auto input = ScalarValue<Set<i64>>{std::array<i64, 2>{1, 2}};

    const auto graph = [&] { return inspect(input); };

    CHECK(hg::run_graph(graph).equals<i64>({3}));
}

} // namespace
