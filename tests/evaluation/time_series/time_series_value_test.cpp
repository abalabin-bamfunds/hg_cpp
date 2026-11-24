#include <hg/node.hpp>
#include <hg/operators.hpp>
#include <hg/run_graph.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <memory_resource>
#include <numeric>
#include <optional>
#include <string_view>
#include <vector>

using namespace hg;

TEST_CASE("symbol time series can store default and interned values",
          "[feature:test-graph][series:value][scalar:symbol][shape:single-node]") {
    const auto pass_through = node([](symbol input) { return input; });

    const auto graph = [&](wp<TS<symbol>> input) { return pass_through(input); };

    const auto input = std::array{symbol{}, symbol{"price"}, symbol{""}};

    const auto actual = hg::run_graph(graph, input);

    CHECK(actual.equals({symbol{}, symbol{"price"}, symbol{""}}));
}

TEST_CASE("a collection producer retains emitted values after its input changes",
          "[evaluation][feature:node-api][series:value][scalar:dict][scalar:string][transition:update]") {
    const auto to_dictionary = node([](In<TS<List<string>>> input, Out<TS<Dict<i64, string>>> output) {
        const auto values = input.value_view();
        const auto producer = [&](auto emit) {
            for (auto index = std::size_t{}; index < values.size(); ++index) {
                emit(static_cast<i64>(index), values[index]);
            }
        };
        output.set(producer);
    });

    const auto actual = hg::run_graph(
        to_dictionary,
        std::array{std::vector<std::string_view>{"first", "second"}, std::vector<std::string_view>{"third"}});

    CHECK(actual.equals({{{0, "first"}, {1, "second"}}, {{0, "third"}}}));
}

TEST_CASE("collection producers copy scalar views after the source values are released",
          "[evaluation][feature:node-api][series:value][scalar:set][scalar:dict][scalar:string]"
          "[feature:scalar-storage][transition:update]") {
    const auto produce_set = node([](Out<TS<Set<string>>> output) {
        auto first = ScalarValue<string>{std::string_view{"first"}};
        auto second = ScalarValue<string>{std::string_view{"second"}};
        output.set([&](auto emit) {
            emit(first.view());
            emit(second.view());
        });
    });
    const auto produce_dictionary = node([](Out<TS<Dict<i64, string>>> output) {
        auto key = ScalarValue<i64>{i64{1}};
        auto value = ScalarValue<string>{std::string_view{"mapped"}};
        output.set([&](auto emit) { emit(key.view(), value.view()); });
    });
    const auto inspect = node([](In<TS<Set<string>>> set, In<TS<Dict<i64, string>>> dict) {
        auto found_first = false;
        auto found_second = false;
        set.value_view().for_each([&](const auto value) {
            found_first |= value.value() == "first";
            found_second |= value.value() == "second";
        });
        return found_first && found_second && dict.value_view().at(1).value() == "mapped";
    });
    const auto graph = [&] { return inspect(produce_set(), produce_dictionary()); };

    CHECK(hg::run_graph(graph).equals<bool>({true}));
}

TEST_CASE("a collection producer supports empty values equality suppression and revalidation",
          "[evaluation][feature:node-api][series:value][scalar:set][guarantee:deduplicated]"
          "[transition:update][transition:invalidation][transition:revalidation]") {
    struct Observation {
        bool valid;
        bool became_valid;
        bool became_invalid;
        bool modified;

        bool operator==(const Observation &) const = default;
    };

    const auto produce = node([](In<TS<i64>> action,
                                 Out<TS<Set<i64>, TimeSeriesGuarantee::deduplicated>> output) {
        if (*action == 0) {
            output.set([](auto) {});
        } else if (*action == 3) {
            output.invalidate();
        } else {
            output.set([](auto emit) { emit(i64{1}); });
        }
    });
    const auto observe = node([](In<TS<i64>>, In<TS<Set<i64>, TimeSeriesGuarantee::deduplicated>, optional> input) {
        return Observation{input.valid(), input.became_valid(), input.became_invalid(), input.modified()};
    });
    const auto graph = [&](wp<TS<i64>> action) {
        const auto values = produce(action);
        return observe(action, values);
    };

    CHECK(hg::run_graph(graph, std::array<i64, 5>{0, 1, 2, 3, 4}).equals<Observation>({
        Observation{true, true, false, true},
        Observation{true, false, false, true},
        Observation{true, false, false, false},
        Observation{false, false, true, true},
        Observation{true, true, false, true},
    }));
}

TEST_CASE("a duplicate dictionary producer preserves the previous output",
          "[evaluation][feature:node-api][series:value][scalar:dict][scalar:string][transition:update]") {
    const auto produce = node([](In<TS<i64>> trigger, Out<TS<Dict<i64, string>>> output) {
        if (*trigger == 0) {
            output.set([](auto emit) { emit(i64{1}, std::string_view{"previous"}); });
            return;
        }

        const auto duplicate = [](auto emit) {
            emit(i64{2}, std::string_view{"first"});
            emit(i64{2}, std::string_view{"duplicate"});
        };
        try {
            output.set(duplicate);
        } catch (const std::invalid_argument &) {
        }
    });
    const auto observe = node([](In<TS<i64>>, In<TS<Dict<i64, string>>> input) {
        const auto value = input.value_view();
        return value.size() == 1 && value.contains(1) && value.at(1).value() == "previous";
    });
    const auto graph = [&](wp<TS<i64>> trigger) {
        const auto value = produce(trigger);
        return observe(trigger, value);
    };

    CHECK(hg::run_graph(graph, std::array<i64, 2>{0, 1}).equals<bool>({true, true}));
}

TEST_CASE("an evaluation context exposes invocation scratch as PMR storage",
          "[evaluation][feature:node-api][series:value][scalar:list]") {
    struct sum_using_scratch {
        In<TS<List<i64>>> input;
        Out<TS<i64>> output;

        void evaluate(EvaluationContext *context) const {
            auto memory = context->scratch().memory_resource();
            auto values = std::pmr::vector<i64>{&memory};
            const auto source = input.value_view();
            for (auto index = std::size_t{}; index < source.size(); ++index) {
                values.push_back(source[index].value());
            }
            output.set(std::accumulate(values.begin(), values.end(), i64{}));
        }
    };
    const auto sum = node<sum_using_scratch>();

    CHECK(hg::run_graph(sum, std::array{std::vector<i64>{1, 2}, std::vector<i64>{3}}).equals<i64>({3, 3}));
}

namespace {

inline constexpr auto G = guarantee_variable<"G">;

struct deduplicating_value_source {
    In<TS<i64>> input;
    Out<TS<i64, TimeSeriesGuarantee::deduplicated>> output;

    void evaluate() const { output.set(*input); }
};

struct preserve_value_guarantee {
    In<TS<i64, G>> input;
    In<TS<i64>> trigger;
    Out<TS<i64, G>> output;

    void evaluate() const {
        static_cast<void>(trigger);
        output.set(*input);
    }
};

struct make_dictionary_with_guarantee {
    In<TS<i64, G>> input;
    In<TS<i64>> trigger;
    Out<TSD<i64, TS<i64, G>>> output;

    void evaluate() const {
        static_cast<void>(trigger);
        output[1].set(*input);
    }
};

} // namespace

TEST_CASE("an optional input exposes its latest validity transition",
          "[evaluation][series:value][transition:first-tick][transition:update]"
          "[transition:invalidation][transition:revalidation][feature:validity][validity:optional]") {
    auto states = std::vector<std::array<bool, 4>>{};
    auto times = std::vector<EvaluationTime>{};

    const auto source = node([](In<TS<i64>> input, Out<TS<i64>> output) {
        if (*input == 0) {
            output.invalidate();
            return;
        }
        output.set(*input);
    });

    const auto observe = node([&](In<TS<i64>, optional> input) {
        states.push_back({input.valid(), input.became_valid(), input.became_invalid(), input.modified()});
        times.push_back(input.last_updated());
    });

    const auto graph = [&](wp<TS<i64>> input) {
        const auto output = source(input);
        observe(output);
        return output;
    };

    const auto actual = hg::run_graph(graph, std::array<i64, 4>{1, 2, 0, 3});

    CHECK(actual.equals({1, 2, std::nullopt, 3}));
    CHECK(states == std::vector<std::array<bool, 4>>{
                        {true, true, false, true},
                        {true, false, false, true},
                        {false, false, true, true},
                        {true, true, false, true},
                    });
    REQUIRE(times.size() == 4);
    CHECK(times[0] < times[1]);
    CHECK(times[1] < times[2]);
    CHECK(times[2] < times[3]);
}

TEST_CASE("input changes and validity transitions apply only to the current evaluation",
          "[evaluation][feature:validity][validity:optional][transition:invalidation]"
          "[series:value][scalar:integer][shape:chain]") {
    struct Observation {
        i64 trigger;
        bool valid;
        bool became_valid;
        bool became_invalid;
        bool modified;

        bool operator==(const Observation &) const = default;
    };

    const auto observe = node([](In<TS<i64>, passive, optional> input,
                                     In<TS<i64>> trigger) {
        return Observation{
            .trigger = *trigger,
            .valid = input.valid(),
            .became_valid = input.became_valid(),
            .became_invalid = input.became_invalid(),
            .modified = input.modified(),
        };
    });

    const auto graph = [&](wp<TS<i64>> input, wp<TS<i64>> trigger) {
        return observe(input, trigger);
    };

    const auto actual = hg::run_graph(
        graph, {1, 1, literal::INVALID, literal::SKIP, 2, literal::SKIP}, {1, 2, 3, 4, 5, 6});

    CHECK(actual.equals<Observation>({
        Observation{1, true, true, false, true},
        Observation{2, true, false, false, true},
        Observation{3, false, false, true, true},
        Observation{4, false, false, false, false},
        Observation{5, true, true, false, true},
        Observation{6, true, false, false, false},
    }));
}

TEST_CASE("a deduplicated value output schedules subscribers only for changed values",
          "[evaluation][feature:scheduling][transition:update][series:value][scalar:integer]"
          "[guarantee:deduplicated]") {
    const auto deduplicate =
        node([](In<TS<i64>> input, Out<TS<i64, TimeSeriesGuarantee::deduplicated>> output) {
            output.set(*input);
        });

    const auto graph = [&](wp<TS<i64>> input) { return deduplicate(input); };

    const auto actual = hg::run_graph(graph, std::array{1, 1, 2, 2, 1});

    CHECK(actual.equals({1, std::nullopt, 2, std::nullopt, 1}));
}

TEST_CASE("a direct output uses its resolved guarantee",
          "[evaluation][feature:type-system][series:value][guarantee:deduplicated]") {
    const auto deduplicate = node<deduplicating_value_source>();

    const auto preserve_guarantee = node<preserve_value_guarantee>();

    const auto graph = [&](wp<TS<i64>> input) {
        return preserve_guarantee(deduplicate(input), input);
    };

    const auto actual = hg::run_graph(graph, std::array{1, 1, 2});

    CHECK(actual.equals({1, std::nullopt, 2}));
}

TEST_CASE("a nested direct output uses its resolved item guarantee",
          "[evaluation][feature:type-system][series:tsd][guarantee:deduplicated]") {
    const auto deduplicate = node<deduplicating_value_source>();

    const auto make_dictionary = node<make_dictionary_with_guarantee>();

    const auto graph = [&](wp<TS<i64>> input) {
        return make_dictionary(deduplicate(input), input)[1];
    };

    const auto actual = hg::run_graph(graph, std::array{1, 1, 2});

    CHECK(actual.equals<i64>({1, std::nullopt, 2}));
}

TEST_CASE("a collection guarantee deduplicates contained value outputs",
          "[evaluation][feature:collection-change][transition:update][series:fixed-tsl]"
          "[scalar:integer][guarantee:ordinary][guarantee:deduplicated]") {

    const auto collect = node(
        [](In<TS<i64>> input,
           Out<TSL<TS<i64, TimeSeriesGuarantee::ordinary>, 1, TimeSeriesGuarantee::deduplicated>>
               output) { output[0].set(*input); });

    const auto first = node(
        [](In<TSL<TS<i64, TimeSeriesGuarantee::ordinary>, 1, TimeSeriesGuarantee::deduplicated>>
               input) { return *input[0]; });

    const auto graph = [&](wp<TS<i64>> input) { return first(collect(input)); };

    const auto actual = hg::run_graph(graph, std::array{1, 1, 2});

    CHECK(actual.equals({1, std::nullopt, 2}));
}
