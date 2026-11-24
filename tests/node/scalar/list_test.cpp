#include <hg/hg.hpp>
#include <hg/run_graph.hpp>

#include "../../utils/counting_memory_resource.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {

using namespace hg;

template <template <typename, auto...> typename Field> struct MixedCollectionRecord {
    Field<i64> quantity;
};

TEST_CASE("a scalar list propagates through a value time series",
          "[node][time_series][scalar][list][scalar:list][feature:state]") {
    const auto source = node([](Scalar<List<i64>> value, Out<TS<List<i64>>> output) { output.set_value(value); });

    const auto sum = node([](In<TS<List<i64>>> input) {
        const auto values = input.value_view();
        return values[0].value() + values[1].value();
    });

    const auto input = ScalarValue<List<i64>>{std::array<i64, 2>{1, 2}};

    const auto graph = [&] { return sum(source(input)); };

    CHECK(hg::run_graph(graph).equals<i64>({3}));
}

TEST_CASE("a scalar list output accepts a C++ range",
          "[node][time_series][scalar][list][scalar:list][feature:state]") {
    const auto source = node([](Out<TS<List<i64>>> output) { output.set(std::array<i64, 3>{1, 2, 3}); });
    const auto sum = node([](In<TS<List<i64>>> input) {
        const auto values = input.value_view();
        return values[0].value() + values[1].value() + values[2].value();
    });
    const auto graph = [&] { return sum(source()); };

    CHECK(hg::run_graph(graph).equals<i64>({6}));
}

TEST_CASE("a scalar list output copies scalar views from a range",
          "[node][time_series][scalar][list][scalar:list][scalar:string][feature:state][feature:scalar-storage]") {
    const auto source = node([](Out<TS<List<string>>> output) {
        auto first = ScalarValue<string>{std::string_view{"first"}};
        auto second = ScalarValue<string>{std::string_view{"second"}};
        const auto values = std::array{first.view(), second.view()};
        output.set(values);
    });
    const auto inspect = node([](In<TS<List<string>>> input) {
        const auto values = input.value_view();
        return values.size() == 2 && values[0].value() == "first" && values[1].value() == "second";
    });

    CHECK(hg::run_graph([&] { return inspect(source()); }).equals<bool>({true}));
}

TEST_CASE("a scalar list output accepts a mutable random-access transform view",
          "[node][time_series][scalar][list][scalar:list][feature:state][storage:variable]") {
    const auto source = node([](Out<TS<List<i64>>> output) {
        auto values = std::views::iota(i64{1}, i64{4}) |
                      std::views::transform([count = i64{}](i64 value) mutable { return value + ++count; });
        output.set(values);
    });
    const auto sum = node([](In<TS<List<i64>>> input) {
        const auto values = input.value_view();
        return values[0].value() + values[1].value() + values[2].value();
    });
    const auto graph = [&] { return sum(source()); };

    CHECK(hg::run_graph(graph).equals<i64>({12}));
}

TEST_CASE("a scalar list output rejects an incompatible scalar range",
          "[node][time_series][scalar][list][scalar:list][feature:state][transition:update]") {
    struct invalid_range_output {
        In<TS<i64>> action;
        Out<TS<List<i64>>> output;

        void evaluate() const {
            if (*action == 0) {
                output.set(std::array<i64, 2>{1, 2});
                return;
            }

            CHECK_THROWS_AS(output.set(std::array{1.0, 2.0}), std::invalid_argument);
        }
    };

    const auto source = node<invalid_range_output>();
    const auto size = node([](In<TS<List<i64>>> input) { return static_cast<i64>(input.value_view().size()); });
    const auto graph = [&](wp<TS<i64>> action) { return size(source(action)); };

    CHECK(hg::run_graph(graph, {0, 1}).equals<i64>({2, std::nullopt}));
}

TEST_CASE("a scalar list output owns nested borrowed values on replacement",
          "[node][time_series][scalar][list][scalar:list][scalar:string][feature:state]") {
    const auto source = node([](Out<TS<List<List<string>>>> output) {
        auto previous = ScalarValue<List<string>>{std::array<std::string_view, 1>{"previous"}};
        output.set(std::array{previous.view()});
        const auto previous_output = output.value();
        output.set(std::array{previous_output[0]});
        CHECK(output.value()[0][0] == "previous");

        {
            auto replacement = ScalarValue<List<string>>{std::array<std::string_view, 1>{"replacement"}};
            output.set(std::array{replacement.view()});
        }

        CHECK(output.value().size() == 1);
        CHECK(output.value()[0][0] == "replacement");
    });

    const auto inspect = node([](In<TS<List<List<string>>>> input) { return input.value_view()[0][0].value(); });
    CHECK(hg::run_graph([&] { return inspect(source()); }).equals<string>({"replacement"}));
}

TEST_CASE("copying a string list retains its string storage after the source is destroyed",
          "[value][scalar][list][scalar:string][feature:scalar-storage][storage:variable]") {
    auto source_text = std::uintptr_t{};
    const auto copy = [&] {
        const auto source = ScalarValue<List<string>>{std::array<std::string_view, 1>{"retained"}};
        source_text = reinterpret_cast<std::uintptr_t>(source.view()[0].value().data());
        return ScalarValue<List<string>>{source.view().value()};
    }();

    CHECK(reinterpret_cast<std::uintptr_t>(copy.view()[0].value().data()) == source_text);
    CHECK(copy.view()[0].value() == "retained");
}

TEST_CASE("copying a scalar list retains its backing storage after the source is destroyed",
          "[value][scalar][list][feature:scalar-storage][storage:variable]") {
    auto memory = counting_memory_resource{};
    const auto list = [&] {
        auto resource = allocator{memory};
        auto source = ScalarValue<List<i64>>{std::array<i64, 3>{1, 2, 3}, resource};
        const auto allocations_before_copy = memory.allocations();
        auto copy = ScalarValue<List<i64>>{source.view(), resource};
        CHECK(memory.allocations() == allocations_before_copy);
        return copy;
    }();

    CHECK(list.view().size() == 3);
    CHECK(list.view()[0].value() == 1);
    CHECK(list.view()[1].value() == 2);
    CHECK(list.view()[2].value() == 3);
}

struct deduplicated_empty_list_output {
    In<TS<i64>> action;
    Out<TS<List<i64>, TimeSeriesGuarantee::deduplicated>> output;

    void start() const { output.set(std::array<i64, 0>{}); }
    void evaluate() const {
        if (*action == 2) {
            output.invalidate();
            return;
        }

        output.set(std::array<i64, 0>{});
    }
};

TEST_CASE("a deduplicated empty list output suppresses equal ranges and revalidates",
          "[node][time_series][scalar][list][feature:scalar-collection][series:value][scalar:list]"
          "[guarantee:deduplicated]"
          "[transition:start][transition:update][transition:invalidation][transition:revalidation]") {
    const auto source = node<deduplicated_empty_list_output>();
    const auto inspect = node([](In<TS<List<i64>>, optional> input) { return input.valid(); });
    const auto graph = [&](wp<TS<i64>> action) { return inspect(source(action)); };

    CHECK(hg::run_graph(graph, {0, 1, 2, 0}).equals<bool>({true, std::nullopt, false, true}));
}

struct inspect_scalar_list_state {
    State<List<i64>> values;
    Out<TS<i64>> output;

    void start() const {
        values->append(1);
        values->append(2);
        output.set((*values)[0] + (*values)[1]);
    }

    void evaluate() const {}
};

struct list_state_snapshot_node {
    In<TS<i64>> action;
    State<List<i64>> values;
    Out<TS<List<i64>>> output;

    void start() const {
        values->append(1);
    }

    void evaluate() const {
        values->append(*action);
        output.set(static_cast<List<i64>>(*values));
    }
};

struct nested_list_state_snapshot_node {
    Scalar<List<i64>> initial;
    In<TS<i64>> action;
    State<List<List<i64>>> values;
    Out<TS<List<i64>>> output;

    void start() const { values->append(initial.value()); }

    void evaluate() const {
        const auto item = (*values)[0];
        item.append(*action);
        output.set(static_cast<List<i64>>(item));
    }
};

TEST_CASE("a mutable scalar list publishes independent time-series values",
          "[node][state][time_series][scalar][list][feature:scalar-storage][storage:variable]") {
    const auto source = node<list_state_snapshot_node>();
    const auto graph = [&](wp<TS<i64>> action) { return source(action); };

    const auto values = hg::run_graph(graph, {2, 3});
    REQUIRE(values.size() == 2);
    const auto first_value = values[0];
    const auto second_value = values[1];
    const auto first = scalar_cast<List<i64>>(first_value->view());
    const auto second = scalar_cast<List<i64>>(second_value->view());
    CHECK(first.size() == 2);
    CHECK(first[0].value() == 1);
    CHECK(first[1].value() == 2);
    CHECK(second.size() == 3);
    CHECK(second[0].value() == 1);
    CHECK(second[1].value() == 2);
    CHECK(second[2].value() == 3);
}

TEST_CASE("a mutable nested list publishes independent time-series values",
          "[node][state][time_series][scalar][list][feature:scalar-storage][storage:variable]") {
    const auto source = node<nested_list_state_snapshot_node>();
    const auto initial = ScalarValue<List<i64>>{std::array<i64, 2>{1, 2}};
    const auto graph = [&](wp<TS<i64>> action) { return source(initial.view(), action); };

    const auto values = hg::run_graph(graph, {3, 4});
    REQUIRE(values.size() == 2);
    const auto first_value = values[0];
    const auto second_value = values[1];
    const auto first = scalar_cast<List<i64>>(first_value->view());
    const auto second = scalar_cast<List<i64>>(second_value->view());
    REQUIRE(first.size() == 3);
    REQUIRE(second.size() == 4);
    CHECK(first[2].value() == 3);
    CHECK(second[2].value() == 3);
    CHECK(second[3].value() == 4);
}

TEST_CASE("scalar list state is available during node start",
          "[node][state][scalar][list][scalar:list][feature:state][transition:start]") {
    const auto inspect = node<inspect_scalar_list_state>();

    const auto graph = [&] { return inspect(); };

    CHECK(hg::run_graph(graph).equals<i64>({3}));
}

struct inspect_scalar_list {
    Scalar<List<i64>> values;
    Out<TS<i64>> output;

    void start() const { output.set(values[0].value() + values[1].value()); }

    void evaluate() const {}
};

TEST_CASE("a scalar list is available from packed graph scalar storage",
          "[node][scalar][list][scalar:list][feature:state]") {
    const auto inspect = node<inspect_scalar_list>();

    const auto input = ScalarValue<List<i64>>{std::array<i64, 2>{1, 2}};

    const auto graph = [&] { return inspect(input); };

    CHECK(hg::run_graph(graph).equals<i64>({3}));
}

TEST_CASE("plain callable list parameters read scalar and time-series values",
          "[node][time_series][scalar][list][feature:node-api][feature:scalar-api]") {
    const auto sum = node([](List<i64> values) { return values[0] + values[1]; });
    const auto add_offset = node([](List<i64> values, i64 offset) { return values[0] + values[1] + offset; });
    const auto input = ScalarValue<List<i64>>{std::array<i64, 2>{4, 6}};

    CHECK(hg::run_graph(sum, input).equals<i64>({10}));
    CHECK(hg::run_graph(add_offset, input, i64{2}).equals<i64>({12}));
    CHECK(hg::run_graph(sum, hg::input<TS<List<i64>>>({{1, 2}, {3, 4}})).equals<i64>({3, 7}));
}

TEST_CASE("plain callable list parameters accept mixed scalar and time-series bindings",
          "[node][time_series][scalar][list][feature:node-api]") {
    const auto add = node([](List<i64> values, i64 increment) { return values[0] + values[1] + increment; });
    const auto input = hg::input<TS<List<i64>>>({{1, 2}, {3, 4}});

    CHECK(hg::run_graph(add, input, i64{10}).equals<i64>({13, 17}));
}

TEST_CASE("plain callable list parameters can forward borrowed list values",
          "[node][time_series][scalar][list][feature:node-api][feature:scalar-api]") {
    const auto first_forward = node([](List<i64> values) { return values; });
    const auto second_forward = node([](List<i64> values) { return values; });
    const auto third_forward = node([](List<i64> values) { return values; });
    const auto fourth_forward = node([](List<i64> values) { return values; });
    const auto fifth_forward = node([](List<i64> values) { return values; });
    const auto sum = node([](In<TS<List<i64>>> values) {
        const auto list = values.value_view();
        return list[0].value() + list[1].value();
    });
    const auto graph = [&](wp<TS<List<i64>>> values) {
        return sum(fifth_forward(fourth_forward(third_forward(second_forward(first_forward(values))))));
    };
    const auto input = hg::input<TS<List<i64>>>({{2, 5}, {7, 11}});

    CHECK(hg::run_graph(graph, input).equals<i64>({7, 18}));
}

struct plain_list_aggregate {
    List<i64> values;
    Out<TS<i64>> output;

    static constexpr bool schedule_on_start = true;

    void evaluate() const { output.set(values[0] + values[1]); }
};

struct plain_list_and_input_aggregate {
    List<i64> values;
    In<TS<i64>> input;
    Out<TS<i64>> output;

    void evaluate() const { output.set(values[0] + values[1] + *input); }
};

TEST_CASE("aggregate nodes accept plain scalar and time-series list parameters",
          "[node][time_series][scalar][list][feature:node-api][definition:aggregate]") {
    const auto scalar_list = ScalarValue<List<i64>>{std::array<i64, 2>{4, 5}};
    const auto aggregate = node<plain_list_aggregate>();
    const auto mixed_aggregate = node<plain_list_and_input_aggregate>();
    const auto graph = [&](wp<TS<List<i64>>> values, wp<TS<i64>> input) { return mixed_aggregate(values, input); };

    CHECK(hg::run_graph(aggregate, scalar_list).equals<i64>({9}));
    CHECK(hg::run_graph(graph, hg::input<TS<List<i64>>>({{1, 2}, {3, 4}}), input<TS<i64>>({10, 20}))
              .equals<i64>({13, 27}));
}

struct mixed_collection_aggregate {
    Set<i64> values;
    Dict<i64, i64> dictionary;
    Bundle<MixedCollectionRecord> record;
    Tuple<i64, i64> pair;
    In<TS<i64>> input;
    Out<TS<i64>> output;

    void evaluate() const {
        auto result = i64{};
        for (const auto value : values) {
            result += value;
        }
        result += dictionary.at(1);
        result += scalar_cast<i64>(record[0]).value();
        result += pair.get<0>() + pair.get<1>();
        result += input.value();
        output.set(result);
    }
};

TEST_CASE("aggregate nodes read borrowed collections alongside a time-series input",
          "[node][time_series][scalar][set][dict][bundle][tuple][feature:node-api][definition:aggregate]") {
    const auto values = ScalarValue<Set<i64>>{std::array<i64, 2>{1, 2}};
    auto record_memory = allocator{};
    const auto record = bundle<MixedCollectionRecord>(record_memory, i64{4});
    const auto pair = ScalarValue<Tuple<i64, i64>>{std::tuple{i64{5}, i64{6}}};
    const auto aggregate = node<mixed_collection_aggregate>();
    const auto graph = [&](wp<TS<Dict<i64, i64>>> dictionary, wp<TS<i64>> input) {
        return aggregate(values, dictionary, record, pair, input);
    };

    CHECK(hg::run_graph(graph, input<TS<Dict<i64, i64>>>({{{1, 3}}, {{1, 4}}}), input<TS<i64>>({10, 20}))
              .equals<i64>({31, 42}));
}

TEST_CASE("plain Bundle and Tuple parameters forward values and validity changes",
          "[node][time_series][scalar][bundle][tuple][feature:node-api][transition:invalidation]"
          "[transition:revalidation]") {
    using Record = Bundle<MixedCollectionRecord>;
    using Pair = Tuple<i64, i64>;

    const auto forward_record = node([](Record value) { return value; });
    const auto read_record = node([](std::optional<Record> value) {
        return value ? scalar_cast<i64>((*value)[0]).value() : i64{-1};
    });
    const auto record_graph = [&](wp<TS<Record>> values) { return read_record(forward_record(values)); };
    CHECK(hg::run_graph(record_graph, input<TS<Record>>({{{"quantity", 1}}, literal::INVALID, {{"quantity", 3}}}))
              .equals<i64>({1, -1, 3}));

    const auto forward_pair = node([](Pair value) { return value; });
    const auto read_pair = node([](std::optional<Pair> value) {
        return value ? value->get<0>() + value->get<1>() : i64{-1};
    });
    const auto make_pair = node([](i64 value, Out<TS<Pair>> output) {
        output.set_value(ScalarValue<Pair>{std::tuple{value, value + 1}});
    });
    const auto pair_graph = [&](wp<TS<i64>> values) { return read_pair(forward_pair(make_pair(values))); };
    CHECK(hg::run_graph(pair_graph, input<TS<i64>>({1, literal::INVALID, 3})).equals<i64>({3, -1, 7}));
}

TEST_CASE("plain list parameters read nested strings and expose range iteration",
          "[node][time_series][scalar][list][scalar:string][feature:scalar-api]") {
    static_assert(std::ranges::input_range<List<i64>>);

    const auto inspect = node([](List<List<string>> values) {
        auto length = i64{};
        for (const auto item : values[0]) {
            length += static_cast<i64>(item.size());
        }
        return length;
    });
    const auto first = ScalarValue<List<string>>{std::array<std::string_view, 2>{"ab", "c"}};
    const auto input = ScalarValue<List<List<string>>>{std::array{first.view()}};

    CHECK(hg::run_graph(inspect, input).equals<i64>({3}));
}

TEST_CASE("optional plain list parameters observe invalid list time series",
          "[node][time_series][scalar][list][feature:node-api][transition:invalidation]") {
    const auto length = node([](std::optional<List<i64>> values) {
        return values ? static_cast<i64>(values->size()) : i64{-1};
    });
    const auto input = hg::input<TS<List<i64>>>({{1, 2}, literal::INVALID, {3}});

    CHECK(hg::run_graph(length, input).equals<i64>({2, -1, 1}));
}

struct string_list_state_erase_node {
    State<List<string>> values;
    Out<TS<string>> output;

    void start() const {
        values->append("a");
        values->append("bb");
        values->append("ccc");
        values->erase(0);

        const auto remaining = static_cast<List<string>>(*values);
        output.set(std::string{remaining[0]} + "," + std::string{remaining[1]});
    }
};

TEST_CASE("erasing an owned string list item preserves the remaining values",
          "[node][time_series][scalar][list][scalar:string][feature:state][transition:removal]") {
    const auto source = node<string_list_state_erase_node>();

    CHECK(hg::run_graph([&] { return source(); }).equals<string>({"bb,ccc"}));

    auto wiring = GraphWiring{};
    {
        const auto context = WiringContext{wiring};
        (void)source();
    }
    wiring.finalize();
    const auto graph = CompiledGraph{wiring};
    auto memory = counting_memory_resource{};
    {
        auto runtime_global_state = GlobalState{allocator{memory}};
        auto runtime = RuntimeGraph{graph, allocator{memory}, runtime_global_state};
        SimulationEvaluationEngine{}.run(runtime, MIN_DT + std::chrono::microseconds{1});
        CHECK(runtime.node(0).output_last_updated().valid());
    }

    CHECK(memory.allocations() == 0);
}

TEST_CASE("a runtime graph releases scalar list time-series storage",
          "[node][time_series][scalar][list][scalar:list][allocation][feature:state]") {
    const auto source = node([](Scalar<List<i64>> value, Out<TS<List<i64>>> output) { output.set_value(value); });

    const auto input = ScalarValue<List<i64>>{std::array<i64, 2>{1, 2}};
    auto wiring = GraphWiring{};
    {
        const auto context = WiringContext{wiring};
        (void)source(input);
    }

    wiring.finalize();
    const auto graph = CompiledGraph{wiring};
    auto memory = counting_memory_resource{};
    {
        auto runtime_global_state = GlobalState{allocator{memory}};
        auto runtime = RuntimeGraph{graph, allocator{memory}, runtime_global_state};
        SimulationEvaluationEngine{}.run(runtime, MIN_DT + std::chrono::microseconds{1});
        CHECK(runtime.node(0).output_last_updated().valid());
    }

    CHECK(memory.allocations() == 0);
}

} // namespace
