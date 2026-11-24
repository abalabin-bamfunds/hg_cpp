#include <hg/library.hpp>
#include <hg/node.hpp>
#include <hg/operators.hpp>
#include <hg/run_graph.hpp>
#include <hg/time_series/tick_serializer.hpp>
#include <hg/time_series/tsw/tsw_input.hpp>
#include <hg/time_series/tsw/tsw_type.hpp>

#include <catch2/catch_test_macros.hpp>

#include <utility>
#include <vector>

using namespace hg;

namespace {

struct WindowObservation {
    bool valid;
    std::vector<i64> values;
    std::vector<i64> added;
    std::vector<i64> removed;

    bool operator==(const WindowObservation &) const = default;
};

struct select_window_reference {
    In<TS<bool>> select_second;
    In<REF<TSW<i64, 3, 1>>, passive> first;
    In<REF<TSW<i64, 3, 1>>, passive> second;
    Out<REF<TSW<i64, 3, 1>>> output;

    void evaluate() const { output.copy(*select_second ? second : first); }
};

struct copy_window_tick {
    In<TSW<i64, 3, 1>, optional> input;
    Out<TSW<i64, 3, 1>> output;

    void evaluate() const { output.copy_tick(input); }
};

struct tick_delay_storage {
    tick_delay_storage(util::buffer buffer, const TimeSeriesType &type, allocator memory = {})
        : reader{buffer, type}, writer{std::move(buffer), memory} {}

    TimeSeriesTickReader reader;
    TimeSeriesTickWriter writer;
};

template <typename Series> struct one_tick_delay {
    static constexpr bool uses_timed_scheduling = true;

    In<Series, optional> input;
    Out<Series> output;
    State<tick_delay_storage *> storage;

    void start(EvaluationContext *context) const {
        auto memory = context->runtime_graph().allocation();
        *storage = memory.new_object<tick_delay_storage>(util::buffer::chain(256, memory), Series::type());
    }

    void evaluate(EvaluationContext *context) const {
        if ((*storage)->reader.has_next()) {
            (*storage)->reader.replay(output);
        }

        if ((*storage)->writer.write(input, context->evaluation_time())) {
            context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
        }
    }

    void stop(EvaluationContext *context) const noexcept {
        auto memory = context->runtime_graph().allocation();
        memory.delete_object(*storage);
        *storage = nullptr;
    }
};

void observe_window(const In<TSW<i64, 3, 1>, optional> &input,
                    std::vector<WindowObservation> &observations) {
    auto values = std::vector<i64>{};
    input.for_each_value([&](const auto &value) { values.push_back(*value); });
    auto added = std::vector<i64>{};
    auto removed = std::vector<i64>{};
    input.for_each_added_value([&](const auto &value) { added.push_back(*value); });
    input.for_each_removed_value([&](const auto &value) { removed.push_back(*value); });
    observations.push_back({input.valid(), std::move(values), added, removed});
}

} // namespace

TEST_CASE("copy_tick replaces sampled window history after an invalid reference retarget",
          "[feature:reference][feature:sampling][series:tsw][scalar:i64]"
          "[transition:invalidation][transition:revalidation][transition:removal]") {
    auto observations = std::vector<WindowObservation>{};
    const auto select = node<select_window_reference>();
    const auto copy = node<copy_window_tick>();
    const auto observe = node([&](In<TSW<i64, 3, 1>, optional> input) { observe_window(input, observations); });
    const auto graph = [&](wp<TSW<i64, 3, 1>> first, wp<TSW<i64, 3, 1>> second,
                           wp<TS<bool>> select_second) {
        const auto selected = select(select_second, first, second);
        observe(copy(selected));
    };

    hg::run_graph(graph,
                  hg::input<TSW<i64, 3, 1>>({10, 11, 12, 13, 14}),
                  hg::input<TSW<i64, 3, 1>>({20, literal::SKIP, literal::SKIP, literal::INVALID, 22}),
                  hg::input<TS<bool>>({false, false, false, true, true}));

    REQUIRE(observations.size() == 5);
    CHECK(observations[0] == (WindowObservation{true, {10}, {10}, {}}));
    CHECK(observations[1] == (WindowObservation{true, {10, 11}, {11}, {}}));
    CHECK(observations[2] == (WindowObservation{true, {10, 11, 12}, {12}, {}}));
    CHECK(observations[3] == (WindowObservation{false, {}, {}, {10, 11, 12}}));
    CHECK(observations[4] == (WindowObservation{true, {22}, {22}, {}}));
}

TEST_CASE("retargeting to an equal window history replaces the sampled baseline",
          "[feature:reference][feature:sampling][series:tsw][scalar:i64][transition:removal]") {
    auto observations = std::vector<WindowObservation>{};
    const auto select = node<select_window_reference>();
    const auto copy = node<copy_window_tick>();
    const auto observe = node([&](In<TSW<i64, 3, 1>, optional> input) { observe_window(input, observations); });
    const auto graph = [&](wp<TSW<i64, 3, 1>> first, wp<TSW<i64, 3, 1>> second,
                           wp<TS<bool>> select_second) {
        const auto selected = select(select_second, first, second);
        observe(copy(selected));
    };

    hg::run_graph(graph,
                  hg::input<TSW<i64, 3, 1>>({10, 11, literal::SKIP}),
                  hg::input<TSW<i64, 3, 1>>({10, 11, 20}),
                  hg::input<TS<bool>>({false, false, true}));

    REQUIRE(observations.size() == 3);
    CHECK(observations[0] == (WindowObservation{true, {10}, {10}, {}}));
    CHECK(observations[1] == (WindowObservation{true, {10, 11}, {11}, {}}));
    CHECK(observations[2] == (WindowObservation{true, {10, 11, 20}, {10, 11, 20}, {10, 11}}));
}

TEST_CASE("copy_tick retains revalidated window data through tick replay",
          "[feature:reference][feature:sampling][feature:time-series-storage][feature:timed-scheduling]"
          "[series:tsw][scalar:i64][transition:invalidation][transition:revalidation]") {
    const auto select = node<select_window_reference>();
    const auto copy = node<copy_window_tick>();
    const auto delay = node<one_tick_delay<TSW<i64, 3, 1>>>();
    const auto graph = [&](wp<TSW<i64, 3, 1>> first, wp<TSW<i64, 3, 1>> second,
                           wp<TS<bool>> select_second) {
        const auto selected = select(select_second, first, second);
        return operators::sum_(delay(copy(selected)));
    };

    const auto actual = hg::run_graph(graph,
                                      hg::input<TSW<i64, 3, 1>>({10, 11, 12, 13, 14}),
                                      hg::input<TSW<i64, 3, 1>>(
                                          {20, literal::SKIP, literal::SKIP, literal::INVALID, 22}),
                                      hg::input<TS<bool>>({false, false, false, true, true}));

    CHECK(actual.equals({literal::SKIP, 10, 21, 33, literal::INVALID, 22}));
}

TEST_CASE("raw selected window reference retains only revalidated data through tick replay",
          "[feature:reference][feature:sampling][feature:time-series-storage][feature:timed-scheduling]"
          "[series:tsw][scalar:i64][transition:invalidation][transition:revalidation]") {
    const auto select = node<select_window_reference>();
    const auto delay = node<one_tick_delay<TSW<i64, 3, 1>>>();
    const auto graph = [&](wp<TSW<i64, 3, 1>> first, wp<TSW<i64, 3, 1>> second,
                           wp<TS<bool>> select_second) {
        const auto selected = select(select_second, first, second);
        return operators::sum_(delay(selected));
    };

    const auto actual = hg::run_graph(graph,
                                      hg::input<TSW<i64, 3, 1>>({10, 11, 12, 13, 14}),
                                      hg::input<TSW<i64, 3, 1>>(
                                          {20, literal::SKIP, literal::SKIP, literal::INVALID, 22}),
                                      hg::input<TS<bool>>({false, false, false, true, true}));

    CHECK(actual.equals({literal::SKIP, 10, 21, 33, literal::INVALID, 22}));
}
