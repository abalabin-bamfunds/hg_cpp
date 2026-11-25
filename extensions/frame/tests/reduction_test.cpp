#include <catch2/catch_test_macros.hpp>

#include <hg/frame/frame.hpp>
#include <hg/frame/tsc.hpp>
#include <hg/library/operators.hpp>
#include <hg/run_graph.hpp>

#include <array>
#include <chrono>
#include <cmath>
#include <concepts>
#include <limits>
#include <optional>

namespace {

using namespace hg;
using namespace hg::frame;
using namespace hg::literals;

struct IntegerSourceState {
    row_id_t first{no_row};
    row_id_t second{no_row};
    row_id_t third{no_row};
    row_id_t fourth{no_row};
};

struct IntegerSource {
    In<TS<i64>> tick;
    State<IntegerSourceState> state;
    Out<TSC<i64>> output;

    void evaluate() const {
        switch (*tick) {
        case 0:
            state->first = output.add(10);
            state->second = output.add(std::nullopt);
            state->third = output.add(-4);
            return;
        case 1:
            output.set(state->first, 7);
            output.set(state->second, 5);
            output.set(state->third, std::nullopt);
            state->fourth = output.add(2);
            return;
        case 2:
            CHECK(output.erase(state->first));
            CHECK(output.erase(state->fourth));
            output.set(state->second, std::nullopt);
            output.add(std::nullopt);
            return;
        case 3:
            output.invalidate();
            return;
        case 4:
            output.clear();
            output.add(9);
            return;
        default:
            return;
        }
    }
};

TEST_CASE("TSC integer sum applies row deltas and invalidation",
          "[feature:operator][series:value][scalar:i64][shape:chain][transition:update][transition:invalidation]") {
    const auto source = node<IntegerSource>();
    const auto graph = [&](wp<TS<i64>> tick) -> wp<TS<i64>> {
        return operators::sum_(source(tick)).as<TS<i64>>();
    };

    const auto result = run_graph(graph, std::array<i64, 6>{0, 1, 2, 3, 4, 5});
    CHECK(result.equals<i64>({6, 14, 0, std::nullopt, 9, std::nullopt}));
}

struct IntegerWrapSourceState {
    row_id_t maximum{no_row};
};

struct IntegerWrapSource {
    In<TS<i64>> tick;
    State<IntegerWrapSourceState> state;
    Out<TSC<i64>> output;

    void evaluate() const {
        if (*tick == 0) {
            state->maximum = output.add(std::numeric_limits<i64>::max());
            output.add(i64{1});
        } else if (*tick == 1) {
            CHECK(output.erase(state->maximum));
        }
    }
};

TEST_CASE("TSC integer sum wraps at the scalar width",
          "[feature:operator][series:value][scalar:i64][shape:chain][transition:removal]") {
    const auto source = node<IntegerWrapSource>();
    const auto graph = [&](wp<TS<i64>> tick) -> wp<TS<i64>> {
        return operators::sum_(source(tick)).as<TS<i64>>();
    };

    CHECK(run_graph(graph, std::array<i64, 2>{0, 1})
              .equals<i64>({std::numeric_limits<i64>::min(), 1}));
}

struct LargeIntegerMeanState {
    row_id_t first{no_row};
    row_id_t second{no_row};
};

struct LargeIntegerMeanSource {
    In<TS<i64>> tick;
    State<LargeIntegerMeanState> state;
    Out<TSC<i64>> output;

    void evaluate() const {
        if (*tick == 0) {
            state->first = output.add(std::numeric_limits<i64>::max());
            state->second = output.add(std::numeric_limits<i64>::max());
        } else if (*tick == 1) {
            output.set(state->first, std::nullopt);
        } else if (*tick == 2) {
            output.set(state->second, std::nullopt);
        } else if (*tick == 3) {
            output.set(state->first, std::numeric_limits<i64>::max());
        }
    }
};

TEST_CASE("TSC integer mean widens values before accumulation",
          "[feature:operator][series:value][scalar:i64][transition:removal]") {
    const auto source = node<LargeIntegerMeanSource>();
    const auto graph = [&](wp<TS<i64>> tick) -> wp<TS<double>> {
        return operators::mean(source(tick)).as<TS<double>>();
    };
    const auto maximum = static_cast<double>(std::numeric_limits<i64>::max());

    CHECK(run_graph(graph, std::array<i64, 4>{0, 1, 2, 3}).equals<double>({maximum, maximum, std::nullopt, maximum}));
}

template <typename T> struct TemporalSourceState {
    row_id_t first{no_row};
    row_id_t second{no_row};
    row_id_t third{no_row};
};

template <typename T> struct TemporalSource {
    In<TS<i64>> tick;
    State<TemporalSourceState<T>> state;
    Out<TSC<T>> output;

    static T value(i64 offset) {
        if constexpr (std::same_as<T, date_t>)
            return date_t{} + std::chrono::days{static_cast<std::chrono::days::rep>(offset)};
        else
            return date_time_t{std::chrono::microseconds{offset}};
    }

    void evaluate() const {
        switch (*tick) {
        case 0:
            state->first = output.add(value(2));
            state->second = output.add(std::nullopt);
            state->third = output.add(value(1));
            return;
        case 1:
            output.set(state->first, value(4));
            output.set(state->second, value(3));
            return;
        case 2:
            output.set(state->first, std::nullopt);
            CHECK(output.erase(state->third));
            return;
        case 3:
            output.set(state->second, std::nullopt);
            return;
        case 4:
            output.invalidate();
            return;
        case 5:
            output.clear();
            output.add(value(5));
            return;
        default:
            return;
        }
    }
};

template <typename T> void check_temporal_reductions() {
    const auto source = node<TemporalSource<T>>();
    const auto ticks = std::array<i64, 6>{0, 1, 2, 3, 4, 5};
    const auto count_graph = [&](wp<TS<i64>> tick) -> wp<TS<i64>> {
        return frame::count_non_null(source(tick)).template as<TS<i64>>();
    };
    const auto min_graph = [&](wp<TS<i64>> tick) -> wp<TS<T>> {
        return operators::min_(source(tick)).template as<TS<T>>();
    };
    const auto max_graph = [&](wp<TS<i64>> tick) -> wp<TS<T>> {
        return operators::max_(source(tick)).template as<TS<T>>();
    };
    const auto low = TemporalSource<T>::value(1);
    const auto middle = TemporalSource<T>::value(3);
    const auto high = TemporalSource<T>::value(4);
    const auto final = TemporalSource<T>::value(5);

    CHECK((run_graph(count_graph, ticks).template equals<i64>({2, 3, 1, 0, std::nullopt, 1})));
    CHECK((run_graph(min_graph, ticks).template equals<T>({low, low, middle, std::nullopt, std::nullopt, final})));
    CHECK((run_graph(max_graph, ticks).template equals<T>({TemporalSource<T>::value(2), high, middle, std::nullopt,
                                                           std::nullopt, final})));
}

TEST_CASE("standalone temporal counts and extrema apply updates and recover after invalidation",
          "[feature:operator][series:value][scalar:date][scalar:evaluation-time][transition:update]"
          "[transition:removal][transition:invalidation][transition:revalidation]") {
    check_temporal_reductions<date_t>();
    check_temporal_reductions<date_time_t>();
}

TEST_CASE("registered standalone reducers reuse row deltas and recover after invalidation",
          "[feature:operator][series:value][transition:update][transition:removal][transition:invalidation]"
          "[transition:revalidation]") {
    const auto source = node<IntegerSource>();
    const auto ticks = std::array<i64, 6>{0, 1, 2, 3, 4, 5};
    const auto sum_graph = [&](wp<TS<i64>> tick) -> wp<TS<i64>> {
        return operators::sum_(source(tick)).as<TS<i64>>();
    };
    const auto count_graph = [&](wp<TS<i64>> tick) -> wp<TS<i64>> {
        return frame::count_non_null(source(tick)).as<TS<i64>>();
    };
    const auto mean_graph = [&](wp<TS<i64>> tick) -> wp<TS<double>> {
        return operators::mean(source(tick)).as<TS<double>>();
    };
    const auto min_graph = [&](wp<TS<i64>> tick) -> wp<TS<i64>> {
        return operators::min_(source(tick)).as<TS<i64>>();
    };
    const auto max_graph = [&](wp<TS<i64>> tick) -> wp<TS<i64>> {
        return operators::max_(source(tick)).as<TS<i64>>();
    };

    CHECK(run_graph(sum_graph, ticks).equals<i64>({6, 14, 0, std::nullopt, 9, std::nullopt}));
    CHECK(run_graph(count_graph, ticks).equals<i64>({2, 3, 0, std::nullopt, 1, std::nullopt}));
    CHECK(run_graph(mean_graph, ticks).equals<double>({3.0, 14.0 / 3.0, std::nullopt, std::nullopt, 9.0,
                                                       std::nullopt}));
    CHECK(run_graph(min_graph, ticks).equals<i64>({-4, 2, std::nullopt, std::nullopt, 9, std::nullopt}));
    CHECK(run_graph(max_graph, ticks).equals<i64>({10, 7, std::nullopt, std::nullopt, 9, std::nullopt}));
}

struct FloatingSourceState {
    row_id_t first{no_row};
    row_id_t second{no_row};
    row_id_t third{no_row};
};

struct FloatingSource {
    In<TS<i64>> tick;
    State<FloatingSourceState> state;
    Out<TSC<double>> output;

    void evaluate() const {
        switch (*tick) {
        case 0:
            state->first = output.add(std::numeric_limits<double>::max());
            state->second = output.add(std::numeric_limits<double>::max());
            state->third = output.add(-std::numeric_limits<double>::max());
            return;
        case 1:
            CHECK(output.erase(state->second));
            return;
        case 2:
            CHECK(output.erase(state->third));
            return;
        case 3:
            output.set(state->first, std::numeric_limits<double>::infinity());
            return;
        case 4:
            state->second = output.add(-std::numeric_limits<double>::infinity());
            return;
        case 5:
            CHECK(output.erase(state->second));
            return;
        case 6:
            output.set(state->first, std::numeric_limits<double>::quiet_NaN());
            return;
        case 7:
            CHECK(output.erase(state->first));
            return;
        case 8:
            state->first = output.add(2.0);
            return;
        default:
            return;
        }
    }
};

TEST_CASE("TSC double sum recovers after overflow and non-finite changes",
          "[feature:operator][series:value][scalar:floating-point][shape:chain][transition:update][transition:removal]") {
    const auto source = node<FloatingSource>();
    const auto graph = [&](wp<TS<i64>> tick) -> wp<TS<double>> {
        return operators::sum_(source(tick)).as<TS<double>>();
    };
    const auto mean_graph = [&](wp<TS<i64>> tick) -> wp<TS<double>> {
        return operators::mean(source(tick)).as<TS<double>>();
    };

    const auto result = run_graph(graph, std::array<i64, 9>{0, 1, 2, 3, 4, 5, 6, 7, 8});
    const auto positive_infinity = std::numeric_limits<double>::infinity();
    CHECK((result[0] && result[0]->view().value() == positive_infinity));
    CHECK((result[1] && result[1]->view().value() == 0.0));
    CHECK((result[2] && result[2]->view().value() == std::numeric_limits<double>::max()));
    CHECK((result[3] && result[3]->view().value() == positive_infinity));
    CHECK((result[4] && std::isnan(result[4]->view().value())));
    CHECK((result[5] && result[5]->view().value() == positive_infinity));
    CHECK((result[6] && std::isnan(result[6]->view().value())));
    CHECK((result[7] && result[7]->view().value() == 0.0));
    CHECK((result[8] && result[8]->view().value() == 2.0));

    const auto means = run_graph(mean_graph, std::array<i64, 9>{0, 1, 2, 3, 4, 5, 6, 7, 8});
    CHECK((means[0] && std::isinf(means[0]->view().value())));
    CHECK((means[1] && means[1]->view().value() == 0.0));
    CHECK((means[2] && means[2]->view().value() == std::numeric_limits<double>::max()));
    CHECK((means[3] && std::isinf(means[3]->view().value())));
    CHECK((means[4] && std::isnan(means[4]->view().value())));
    CHECK((means[5] && std::isinf(means[5]->view().value())));
    CHECK((means[6] && std::isnan(means[6]->view().value())));
    CHECK_FALSE(means[7]);
    CHECK((means[8] && means[8]->view().value() == 2.0));
}

struct CompensatedSourceState {
    row_id_t first{no_row};
    row_id_t middle{no_row};
    row_id_t last{no_row};
};

struct CompensatedSource {
    In<TS<i64>> tick;
    State<CompensatedSourceState> state;
    Out<TSC<double>> output;

    void evaluate() const {
        switch (*tick) {
        case 0:
            state->first = output.add(1e16);
            state->middle = output.add(1.0);
            state->last = output.add(-1e16);
            return;
        case 1:
            CHECK(output.erase(state->middle));
            return;
        case 2:
            output.set(state->first, std::nullopt);
            return;
        case 3:
            CHECK(output.erase(state->last));
            return;
        case 4:
            state->first = output.add(1e16);
            state->middle = output.add(1.0);
            state->last = output.add(-1e16);
            return;
        default:
            return;
        }
    }
};

TEST_CASE("TSC double sum compensates finite values and resets after an empty series",
          "[feature:operator][series:value][scalar:floating-point][transition:update][transition:removal]") {
    const auto source = node<CompensatedSource>();
    const auto graph = [&](wp<TS<i64>> tick) -> wp<TS<double>> {
        return operators::sum_(source(tick)).as<TS<double>>();
    };

    CHECK(run_graph(graph, std::array<i64, 5>{0, 1, 2, 3, 4}).equals<double>({1.0, 0.0, -1e16, 0.0, 1.0}));
}

struct TransientCombinedOverflowSource {
    In<TS<i64>> tick;
    Out<TSC<double>> output;

    void evaluate() const {
        if (*tick != 0)
            return;
        const auto maximum = std::numeric_limits<double>::max();
        const auto quarter_ulp = std::ldexp(1.0, 969);
        output.add(maximum);
        output.add(quarter_ulp);
        output.add(quarter_ulp);
        output.add(-quarter_ulp);
    }
};

TEST_CASE("TSC double sum retains compensation across a transient combined overflow",
          "[feature:operator][series:value][scalar:floating-point][transition:addition]") {
    const auto source = node<TransientCombinedOverflowSource>();
    const auto graph = [&](wp<TS<i64>> tick) -> wp<TS<double>> {
        return operators::sum_(source(tick)).as<TS<double>>();
    };

    CHECK(run_graph(graph, std::array<i64, 1>{0}).equals<double>({std::numeric_limits<double>::max()}));
}

struct RetractionSourceState {
    row_id_t large{no_row};
};

struct RetractionSource {
    In<TS<i64>> tick;
    State<RetractionSourceState> state;
    Out<TSC<double>> output;

    void evaluate() const {
        switch (*tick) {
        case 0:
            state->large = output.add(1e16);
            output.add(1.0);
            return;
        case 1:
            CHECK(output.erase(state->large));
            return;
        case 2:
            state->large = output.add(1e16);
            return;
        case 3:
            output.set(state->large, std::nullopt);
            return;
        default:
            return;
        }
    }
};

TEST_CASE("TSC double sum retains a small contribution after large removals and null updates",
          "[feature:operator][series:value][scalar:floating-point][transition:update][transition:removal]") {
    const auto source = node<RetractionSource>();
    const auto graph = [&](wp<TS<i64>> tick) -> wp<TS<double>> {
        return operators::sum_(source(tick)).as<TS<double>>();
    };
    const auto mean_graph = [&](wp<TS<i64>> tick) -> wp<TS<double>> {
        return operators::mean(source(tick)).as<TS<double>>();
    };

    CHECK(run_graph(graph, std::array<i64, 4>{0, 1, 2, 3}).equals<double>({1e16, 1.0, 1e16, 1.0}));
    CHECK(run_graph(mean_graph, std::array<i64, 4>{0, 1, 2, 3})
              .equals<double>({5e15, 1.0, 5e15, 1.0}));
}

struct RecyclingSourceState {
    row_id_t row{no_row};
};

struct RecyclingSource {
    In<TS<i64>> tick;
    State<RecyclingSourceState> state;
    Out<TSC<i64>> output;

    void evaluate() const {
        switch (*tick) {
        case 0:
            state->row = output.add(4);
            return;
        case 1:
            CHECK(output.erase(state->row));
            return;
        case 2: {
            const auto recycled = output.add(9);
            CHECK(recycled == state->row);
            state->row = recycled;
            return;
        }
        default:
            return;
        }
    }
};

TEST_CASE("TSC sum handles row ID reuse after removal",
          "[feature:operator][series:value][scalar:i64][shape:chain][transition:removal]") {
    const auto source = node<RecyclingSource>();
    const auto graph = [&](wp<TS<i64>> tick) -> wp<TS<i64>> {
        return operators::sum_(source(tick)).as<TS<i64>>();
    };

    CHECK(run_graph(graph, std::array<i64, 3>{0, 1, 2}).equals<i64>({4, 0, 9}));
}

struct SelectColumnSource {
    In<TS<i64>> selection;
    In<TSC<i64>> first;
    In<TSC<i64>> second;
    Out<TSC<i64>, view> output;

    void evaluate() const {
        if (*selection == 0)
            output.bind(first);
        else
            output.bind(second);
    }
};

TEST_CASE("TSC sum rebuilds when its source column binding changes",
          "[feature:operator][series:value][scalar:i64][shape:chain][transition:update]") {
    const auto select = node<SelectColumnSource>();
    const auto graph = [&](wp<TS<i64>> selection, wp<TSC<i64>> first, wp<TSC<i64>> second) -> wp<TS<i64>> {
        return operators::sum_(select(selection, first, second)).as<TS<i64>>();
    };

    const auto result = run_graph(graph, std::array<i64, 3>{0, 0, 1},
                                  input<TSC<i64>>({literal::TimeSeriesLiteral{}, {i64{4}}, literal::SKIP}),
                                  input<TSC<i64>>({literal::TimeSeriesLiteral{}, {i64{7}}, literal::SKIP}));
    CHECK(result.equals<i64>({0, 4, 7}));
}

TEST_CASE("standalone reducers reconcile row remaps when a column view rebinds",
          "[feature:operator][series:value][series:tsc][transition:update][transition:remapping]") {
    const auto select = node<SelectColumnSource>();
    const auto first = input<TSC<i64>>({literal::TimeSeriesLiteral{}, {i64{4}, i64{8}}, literal::SKIP,
                                         literal::SKIP});
    const auto second = input<TSC<i64>>({literal::TimeSeriesLiteral{}, {i64{7}}, literal::SKIP, literal::SKIP});
    const auto selections = std::array<i64, 4>{0, 0, 1, 0};
    const auto sum_graph = [&](wp<TS<i64>> selection, wp<TSC<i64>> lhs, wp<TSC<i64>> rhs) -> wp<TS<i64>> {
        return operators::sum_(select(selection, lhs, rhs)).as<TS<i64>>();
    };
    const auto count_graph = [&](wp<TS<i64>> selection, wp<TSC<i64>> lhs, wp<TSC<i64>> rhs) -> wp<TS<i64>> {
        return frame::count_non_null(select(selection, lhs, rhs)).as<TS<i64>>();
    };
    const auto mean_graph = [&](wp<TS<i64>> selection, wp<TSC<i64>> lhs, wp<TSC<i64>> rhs) -> wp<TS<double>> {
        return operators::mean(select(selection, lhs, rhs)).as<TS<double>>();
    };
    const auto min_graph = [&](wp<TS<i64>> selection, wp<TSC<i64>> lhs, wp<TSC<i64>> rhs) -> wp<TS<i64>> {
        return operators::min_(select(selection, lhs, rhs)).as<TS<i64>>();
    };
    const auto max_graph = [&](wp<TS<i64>> selection, wp<TSC<i64>> lhs, wp<TSC<i64>> rhs) -> wp<TS<i64>> {
        return operators::max_(select(selection, lhs, rhs)).as<TS<i64>>();
    };

    CHECK(run_graph(sum_graph, selections, first, second).equals<i64>({0, 12, 7, 12}));
    CHECK(run_graph(count_graph, selections, first, second).equals<i64>({0, 2, 1, 2}));
    CHECK(run_graph(mean_graph, selections, first, second).equals<double>({std::nullopt, 6.0, 7.0, 6.0}));
    CHECK(run_graph(min_graph, selections, first, second).equals<i64>({std::nullopt, 4, 7, 4}));
    CHECK(run_graph(max_graph, selections, first, second).equals<i64>({std::nullopt, 8, 7, 8}));
}

TEST_CASE("count_non_null supports every frame cell type and valid-empty frames",
          "[feature:operator][feature:frame][transition:update][transition:removal][transition:invalidation]"
          "[transition:revalidation][scalar:bool][scalar:i64][scalar:floating-point][scalar:string][scalar:symbol]") {
    const auto fields = std::array{
        SchemaField{symbol{"id"}, &cpp_scalar_type<i64>()},
        SchemaField{symbol{"flag"}, &cpp_scalar_type<bool>()},
        SchemaField{symbol{"number"}, &cpp_scalar_type<i64>()},
        SchemaField{symbol{"price"}, &cpp_scalar_type<double>()},
        SchemaField{symbol{"text"}, &cpp_scalar_type<string>()},
        SchemaField{symbol{"code"}, &cpp_scalar_type<symbol>()},
    };
    const auto &schema = anonymous_schema(fields, key_metadata<"id">());
    const auto &runtime_type = frame_series_type(schema, TimeSeriesGuarantee::ordinary);
    const auto updates = input(runtime_type, {
        literal::TimeSeriesLiteral{},
        {{{"id", i64{1}}, {"flag", true}, {"number", i64{10}}, {"price", 1.5}, {"text", "first"},
          {"code", symbol{"A"}}},
         {{"id", i64{2}}, {"flag", NULL_VALUE}, {"number", NULL_VALUE}, {"price", NULL_VALUE},
          {"text", NULL_VALUE}, {"code", NULL_VALUE}}},
        {{{"id", i64{2}}, {"flag", false}, {"number", i64{20}}, {"price", 2.5}, {"text", "second"},
          {"code", symbol{"B"}}}},
        {literal::REMOVE({{"id", i64{1}}})},
        literal::INVALID,
        {{{"id", i64{3}}, {"flag", true}, {"number", i64{30}}, {"price", 3.5}, {"text", "third"},
          {"code", symbol{"C"}}}},
    });
    const auto flag = [](wp<TSF<SCHEMA>> source) {
        return frame::count_non_null(source["flag"]).as<TS<i64>>();
    };
    const auto number = [](wp<TSF<SCHEMA>> source) {
        return frame::count_non_null(source["number"]).as<TS<i64>>();
    };
    const auto price = [](wp<TSF<SCHEMA>> source) {
        return frame::count_non_null(source["price"]).as<TS<i64>>();
    };
    const auto text = [](wp<TSF<SCHEMA>> source) {
        return frame::count_non_null(source["text"]).as<TS<i64>>();
    };
    const auto code = [](wp<TSF<SCHEMA>> source) {
        return frame::count_non_null(source["code"]).as<TS<i64>>();
    };
    CHECK(run_graph(flag, updates).equals<i64>({0, 1, 2, 1, std::nullopt, 1}));
    CHECK(run_graph(number, updates).equals<i64>({0, 1, 2, 1, std::nullopt, 1}));
    CHECK(run_graph(price, updates).equals<i64>({0, 1, 2, 1, std::nullopt, 1}));
    CHECK(run_graph(text, updates).equals<i64>({0, 1, 2, 1, std::nullopt, 1}));
    CHECK(run_graph(code, updates).equals<i64>({0, 1, 2, 1, std::nullopt, 1}));
}

struct IndependentSumsSourceState {
    row_id_t row{no_row};
};

template <i64 Initial, i64 Updated> struct IndependentSumsSource {
    In<TS<i64>> tick;
    State<IndependentSumsSourceState> state;
    Out<TSC<i64>> output;

    void evaluate() const {
        switch (*tick) {
        case 0:
            state->row = output.add(Initial);
            return;
        case 1:
            output.set(state->row, Updated);
            return;
        case 2:
            CHECK(output.erase(state->row));
            return;
        default:
            return;
        }
    }
};

TEST_CASE("two TSC sums keep independent state",
          "[feature:operator][series:value][scalar:i64][shape:chain][transition:update]") {
    const auto first = node<IndependentSumsSource<3, 5>>();
    const auto second = node<IndependentSumsSource<7, 11>>();
    const auto graph = [&](wp<TS<i64>> tick) -> wp<TS<i64>> {
        return operators::add(operators::sum_(first(tick)), operators::sum_(second(tick))).as<TS<i64>>();
    };

    CHECK(run_graph(graph, std::array<i64, 3>{0, 1, 2}).equals<i64>({10, 16, 0}));
}

template <template <typename, auto...> typename Field> struct FilteredRows {
    Field<i64> id;
    Field<i64> bucket;
    Field<double> value;

    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

TEST_CASE("sum over a filtered column tracks membership changes",
          "[feature:operator][series:value][schema:named][scalar:floating-point][shape:chain][transition:update][transition:removal]") {
    const auto graph = [](wp<TSF<FilteredRows>> source) {
        const auto selected = filter(source, col("bucket") == i64{1});
        return operators::sum_(select_column<double>(selected, util::symbol{"value"})).as<TS<double>>();
    };

    const auto result = run_graph(
        graph,
        input(TSF<FilteredRows>::type(),
              {literal::TimeSeriesLiteral{},
               {{{"id", i64{10}}, {"bucket", i64{1}}, {"value", 10.0}},
                {{"id", i64{70}}, {"bucket", i64{0}}, {"value", 100.0}},
                {{"id", i64{900}}, {"bucket", i64{1}}, {"value", NULL_VALUE}}},
               {{{"id", i64{10}}, {"value", 5.0}},
                {{"id", i64{70}}, {"bucket", i64{1}}},
                {{"id", i64{900}}, {"value", 2.0}}},
               {{{"id", i64{70}}, {"bucket", i64{0}}}, literal::REMOVE({{"id", i64{10}}})},
               {{{"id", i64{30}}, {"bucket", i64{1}}, {"value", 3.0}}},
               {{{"id", i64{70}}, {"bucket", i64{1}}}}}));

    CHECK(result.equals<double>({0.0, 10.0, 107.0, 2.0, 5.0, 105.0}));
}

} // namespace
