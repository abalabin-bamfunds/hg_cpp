#include <hg/graph.hpp>
#include <hg/library.hpp>
#include <hg/node.hpp>
#include <hg/run_graph.hpp>
#include <hg/testing/test_wiring.hpp>
#include <hg/time_series/tsd/tsd_type.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/tss/tss_type.hpp>
#include <hg/time_series/tsl/tsl.hpp>
#include <hg/time_series/tsl/tsl_type.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>

using namespace hg;
using namespace hg::literals;

TEST_CASE("last_modified_time reports root input update times",
          "[feature:operator][series:value][transition:update][transition:invalidation]") {
    const auto last_modified = [](wp<TS<i64>> value) { return operators::last_modified_time(value); };
    const auto start_time = EvaluationTime{EvaluationTime::duration{100}};
    const auto options = GraphRunOptions{.start_time = start_time};

    CHECK(hg::run_graph(last_modified, options, {1, 1, literal::SKIP, 2})
              .equals<date_time_t>({start_time, start_time + timedelta_t{1}, std::nullopt,
                                    start_time + timedelta_t{3}}));
    CHECK(hg::run_graph(last_modified, options, {1, literal::INVALID, literal::SKIP, 2})
              .equals<date_time_t>({start_time, std::nullopt, std::nullopt,
                                    start_time + timedelta_t{3}}));
}

TEST_CASE("last_modified_wall_clock_time uses the simulation wall clock",
          "[feature:operator][series:value][scalar:evaluation-time][transition:update]") {
    const auto last_modified = [](wp<TS<i64>> value) { return operators::last_modified_wall_clock_time(value); };
    const auto start_time = MIN_DT + timedelta_t{100};

    CHECK(hg::run_graph(last_modified, GraphRunOptions{.start_time = start_time},
                        {1, literal::SKIP, 2})
              .equals<date_time_t>({start_time, std::nullopt, start_time + timedelta_t{2}}));
}

TEST_CASE("modified publishes a one-microsecond pulse for updates and invalidations",
          "[feature:operator][feature:timed-scheduling][transition:update][transition:invalidation]") {
    const auto modified = [](wp<TS<i64>> value) { return operators::modified(value); };

    CHECK(hg::run_graph(modified, {literal::SKIP, 1}).equals<bool>({false, true, false}));
    CHECK(hg::run_graph(modified, {1, literal::SKIP, literal::INVALID, literal::SKIP, 2})
              .equals<bool>({true, false, true, false, true, false}));
    CHECK(hg::run_graph(modified, {1, 2}).equals<bool>({true, true, false}));
}

TEST_CASE("last_modified_time observes collection and reference changes",
          "[feature:operator][series:tsd][series:reference][transition:update][transition:removal]") {
    const auto last_modified_dictionary = [](wp<TSD<i64, TS<i64>>> value) {
        return operators::last_modified_time(value);
    };
    const auto last_modified_reference = [](wp<TS<i64>> value) {
        return operators::last_modified_time(value.as<REF<TS<i64>>>());
    };

    CHECK(hg::run_graph(last_modified_dictionary, {{{1, 10}}, {{1, 20}}, {{1, literal::REMOVE}}})
              .equals<date_time_t>({MIN_DT + timedelta_t{1}, MIN_DT + timedelta_t{2}, MIN_DT + timedelta_t{3}}));
    CHECK(hg::run_graph(last_modified_reference, {1, 2, 3})
              .equals<date_time_t>({MIN_DT + timedelta_t{1}, MIN_DT + timedelta_t{2}, MIN_DT + timedelta_t{3}}));
}

TEST_CASE("elapsed reports intervals between valid input changes and resets on invalidation",
          "[feature:operator][transition:update][transition:invalidation]"
          "[transition:revalidation][series:tsd]") {
    const auto elapsed = [](wp<TS<i64>> value) { return operators::elapsed(value); };
    const auto elapsed_dictionary = [](wp<TSD<i64, TS<i64>>> value) { return operators::elapsed(value); };
    const auto start_time = EvaluationTime{EvaluationTime::duration{100}};
    const auto options = GraphRunOptions{.start_time = start_time};

    CHECK(hg::run_graph(elapsed, options,
                        {1, 1, literal::SKIP, 2, literal::INVALID, literal::SKIP, 3, 4})
              .equals<timedelta_t>({std::nullopt, timedelta_t{1}, std::nullopt, timedelta_t{2}, std::nullopt,
                                    std::nullopt, std::nullopt, timedelta_t{1}}));
    CHECK(hg::run_graph(elapsed, {literal::INVALID}).equals<timedelta_t>({std::nullopt}));
    CHECK(hg::run_graph(elapsed_dictionary, {{{1, 10}}, {{1, 20}}, {{1, literal::REMOVE}}})
              .equals<timedelta_t>({std::nullopt, timedelta_t{1}, timedelta_t{1}}));
}

TEST_CASE("elapsed validity resets through invalidation and revalidation",
          "[feature:operator][transition:invalidation][transition:revalidation]") {
    const auto valid_elapsed = [](wp<TS<i64>> value) { return operators::valid(operators::elapsed(value)); };

    CHECK(hg::run_graph(valid_elapsed, {1, 2, literal::INVALID, 3, 4})
              .equals<bool>({false, true, false, std::nullopt, true}));
}

TEST_CASE("timeout publishes true after an input event and does not schedule on start",
          "[feature:operator][feature:timed-scheduling][transition:update]") {
    const auto timeout = [](wp<TS<i64>> value) { return operators::timeout(value, timedelta_t{2}); };

    CHECK(hg::run_graph(timeout, {1}).equals<bool>({std::nullopt, std::nullopt, true}));
    CHECK(hg::run_graph(timeout, {literal::SKIP, literal::SKIP}).equals<bool>({std::nullopt, std::nullopt}));
}

TEST_CASE("timeout restarts on equal events and preserves true through later expiries",
          "[feature:operator][feature:timed-scheduling][transition:update]") {
    const auto timeout = [](wp<TS<i64>> value) { return operators::timeout(value, timedelta_t{2}); };

    CHECK(hg::run_graph(timeout, {1, 1}).equals<bool>({std::nullopt, std::nullopt, std::nullopt, true}));
    CHECK(hg::run_graph(timeout, {1, literal::SKIP, literal::SKIP, 2})
              .equals<bool>({std::nullopt, std::nullopt, true, std::nullopt, std::nullopt, true}));
}

TEST_CASE("timeout restarts on input invalidation",
          "[feature:operator][feature:timed-scheduling][transition:invalidation]") {
    const auto timeout = [](wp<TS<i64>> value) { return operators::timeout(value, timedelta_t{2}); };

    CHECK(hg::run_graph(timeout, {1, literal::INVALID, literal::SKIP})
              .equals<bool>({std::nullopt, std::nullopt, std::nullopt, true}));
}

namespace {

struct timeout_coincident_source {
    static constexpr bool uses_timed_scheduling = true;

    Out<TS<i64>> output;

    void start(EvaluationContext *context) const {
        output.set(10);
        context->schedule_at(context->evaluation_time() + std::chrono::microseconds{2});
    }

    void evaluate(EvaluationContext *) const { output.set(20); }
};

} // namespace

TEST_CASE("timeout restarts rather than publishing when an event coincides with expiry",
          "[feature:operator][feature:timed-scheduling][transition:update]") {
    const auto source = node<timeout_coincident_source>();
    const auto graph = [&] { return operators::timeout(source(), timedelta_t{2}); };

    CHECK(hg::run_graph(graph).equals<bool>({std::nullopt, std::nullopt, std::nullopt, std::nullopt, true}));
}

TEST_CASE("timeout observes collection and reference events",
          "[feature:operator][feature:timed-scheduling][series:tsd][series:reference]"
          "[binding:reference-to-value][transition:update]") {
    const auto timeout_dictionary = [](wp<TSD<i64, TS<i64>>> value) {
        return operators::timeout(value, timedelta_t{2});
    };
    const auto timeout_reference = [](wp<TS<i64>> value) {
        return operators::timeout(value.as<REF<TS<i64>>>(), timedelta_t{2});
    };

    CHECK(hg::run_graph(timeout_dictionary, {{{1, 10}}, {{1, 20}}})
              .equals<bool>({std::nullopt, std::nullopt, std::nullopt, true}));
    CHECK(hg::run_graph(timeout_reference, {1, 2})
              .equals<bool>({std::nullopt, std::nullopt, std::nullopt, true}));
}

TEST_CASE("timeout timers stop and restart with a nested graph branch",
          "[feature:operator][feature:timed-scheduling][feature:nested-graph]"
          "[transition:stop][transition:update]") {
    const auto timeout = [](wp<TS<i64>> value) { return operators::timeout(value, timedelta_t{2}); };
    const auto passthrough = [](wp<TS<i64>>) { return operators::const_(false); };
    const auto selected = [&](wp<TS<i64>> selector, wp<TS<i64>> value) {
        return switch_(selector, cases{case_(i64{1}, timeout), case_(i64{0}, passthrough)}, value);
    };

    CHECK(hg::run_graph(selected, {1, 0}, {10, 20}).equals<bool>({std::nullopt, false}));
    CHECK(hg::run_graph(selected, {1, 0, 1}, {10, 20, 30})
              .equals<bool>({std::nullopt, false, std::nullopt, std::nullopt, true}));
}

TEST_CASE("timeout requires a positive period",
          "[feature:operator][feature:wiring][feature:timed-scheduling]") {
    testing::test_wiring([] {
        const auto value = WiringContext::current().wiring().borrowed_input(TS<i64>::type());
        CHECK_THROWS_AS(operators::timeout(value, timedelta_t{}), WiringError);
        CHECK_THROWS_AS(operators::timeout(value, timedelta_t{-1}), WiringError);
    });
}

TEST_CASE("time observation operators preserve and limit input guarantees",
          "[feature:operator][feature:wiring][guarantee:const][guarantee:final]") {
    const auto final_reference_source = node([](Out<REF<TS<i64>, TimeSeriesGuarantee::final>>) {});

    testing::test_wiring([&] {
        auto &wiring = WiringContext::current().wiring();
        const auto &ordinary = wiring.borrowed_input(TS<i64>::type());
        const auto final_reference = final_reference_source();
        const auto constant = operators::const_(i64{1});

        CHECK(&operators::last_modified_time(ordinary).type() == &TS<date_time_t>::type());
        CHECK(&operators::elapsed(ordinary).type() == &TS<timedelta_t>::type());
        CHECK(&operators::elapsed(final_reference).type() == &TS<timedelta_t>::type());
        CHECK(&operators::last_modified_time(constant).type() ==
              &TS<date_time_t, TimeSeriesGuarantee::const_>::type());
        CHECK(&operators::elapsed(constant).type() == &TS<timedelta_t, TimeSeriesGuarantee::final>::type());
        CHECK(&operators::timeout(constant, timedelta_t{1}).type() == &TS<bool>::type());
    });
}

TEST_CASE("time observation operators handle const inputs",
          "[feature:operator][guarantee:const]") {
    const auto last_modified = [] { return operators::last_modified_time(operators::const_(i64{1})); };
    const auto elapsed = [] { return operators::elapsed(operators::const_(i64{1})); };
    const auto start_time = EvaluationTime{EvaluationTime::duration{100}};
    const auto options = GraphRunOptions{.start_time = start_time};

    CHECK(hg::run_graph(last_modified, options).equals<date_time_t>({start_time}));
    CHECK(hg::run_graph(elapsed, options).equals<timedelta_t>({std::nullopt}));
}

TEST_CASE("delay publishes each retained input event after its duration",
          "[feature:operator][feature:timed-scheduling][transition:invalidation][transition:revalidation]") {
    const auto delayed = [](wp<TS<i64>> value) { return operators::delay(value, timedelta_t{2}); };

    const auto delayed_valid = [](wp<TS<i64>> value) {
        return operators::valid(operators::delay(value, timedelta_t{2}));
    };

    CHECK(hg::run_graph(delayed, {1, 2, literal::INVALID, 4})
              .equals<i64>({std::nullopt, std::nullopt, 1, 2, std::nullopt, 4}));
    CHECK(hg::run_graph(delayed_valid, {1, literal::INVALID, literal::SKIP, 4})
              .equals<bool>({false, std::nullopt, true, false, std::nullopt, true}));
}

TEST_CASE("dynamic delay preserves separate events when deadlines decrease",
          "[feature:operator][feature:timed-scheduling][series:value][transition:update]") {
    const auto delayed = [](wp<TS<i64>> value, wp<TS<timedelta_t>> duration) {
        return operators::delay(value, duration);
    };

    CHECK(hg::run_graph(delayed, {10, 20}, {timedelta_t{5}, timedelta_t{1}})
              .equals<i64>({std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, 10, 20}));
    CHECK(hg::run_graph(delayed, {10, 20, 30}, {timedelta_t{1}, timedelta_t{4}, timedelta_t{0}})
              .equals<i64>({std::nullopt, 10, std::nullopt, std::nullopt, std::nullopt, 20, 30}));
}

TEST_CASE("dynamic delay zero publishes immediately or after this cycle's older event",
          "[feature:operator][feature:timed-scheduling][series:value][transition:update]") {
    const auto delayed = [](wp<TS<i64>> value, wp<TS<timedelta_t>> duration) {
        return operators::delay(value, duration);
    };

    CHECK(hg::run_graph(delayed, {10, 20}, {timedelta_t{0}}).equals<i64>({10, 20}));
    CHECK(hg::run_graph(delayed, {10, 20}, {timedelta_t{1}, timedelta_t{0}})
              .equals<i64>({std::nullopt, 10, 20}));
}

TEST_CASE("dynamic delay samples valid durations only on input events",
          "[feature:operator][feature:timed-scheduling][series:value][transition:invalidation]"
          "[transition:revalidation]") {
    const auto delayed = [](wp<TS<i64>> value, wp<TS<timedelta_t>> duration) {
        return operators::delay(value, duration);
    };

    CHECK(hg::run_graph(delayed, {10, 20, 30, literal::SKIP, 40},
                        {timedelta_t{3}, literal::INVALID, timedelta_t{0}, timedelta_t{5}, timedelta_t{0}})
              .equals<i64>({std::nullopt, std::nullopt, std::nullopt, 10, 30, 40}));
    CHECK(hg::run_graph(delayed, {10, literal::SKIP}, {literal::SKIP, timedelta_t{0}})
              .equals<i64>({std::nullopt, std::nullopt}));
    CHECK_THROWS_AS(hg::run_graph(delayed, {10}, {timedelta_t{-1}}), std::invalid_argument);
}

TEST_CASE("dynamic delay releases retained events while the duration is invalid",
          "[feature:operator][feature:timed-scheduling][series:value][transition:invalidation]") {
    const auto delayed = [](wp<TS<i64>> value, wp<TS<timedelta_t>> duration) {
        return operators::delay(value, duration);
    };
    const auto valid = [](wp<TS<i64>> value, wp<TS<timedelta_t>> duration) {
        return operators::valid(operators::delay(value, duration));
    };

    CHECK(hg::run_graph(delayed, {10, literal::SKIP}, {timedelta_t{3}, literal::INVALID})
              .equals<i64>({std::nullopt, std::nullopt, std::nullopt, 10}));
    CHECK(hg::run_graph(valid, {10, literal::INVALID, 20}, {timedelta_t{3}, timedelta_t{0}, timedelta_t{0}})
              .equals<bool>({false, std::nullopt, std::nullopt, true, false, true}));
}

TEST_CASE("dynamic duration lag forwards collection events through delay",
          "[feature:operator][feature:timed-scheduling][series:tsd][transition:addition][transition:removal]") {
    const auto delayed_sum = [](wp<TSD<i64, TS<i64>>> value, wp<TS<timedelta_t>> duration) {
        return operators::sum_(operators::lag(value, duration));
    };

    CHECK(hg::run_graph(delayed_sum, {{{1, 10}}, {{1, literal::REMOVE}}}, {timedelta_t{3}, timedelta_t{0}})
              .equals<i64>({std::nullopt, std::nullopt, std::nullopt, 10, 0}));
}

TEST_CASE("delay starts with an unbound reference input",
          "[feature:operator][feature:timed-scheduling][series:reference][binding:reference-to-value]") {
    const auto source = node([](Out<REF<TS<i64>>>) {});

    const auto delayed = [&] { return operators::delay(source(), timedelta_t{1}); };

    CHECK(hg::run_graph(delayed).equals<i64>({std::nullopt}));
}

struct changing_timed_target {
    static constexpr bool uses_timed_scheduling = true;

    Out<TS<i64>> output;

    void start(EvaluationContext *context) const {
        output.set(10);
        context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
    }

    void evaluate(EvaluationContext *) const {
        output.set(20);
    }
};

TEST_CASE("delay preserves separate equal ticks",
          "[feature:operator][feature:timed-scheduling][series:value][transition:update]") {
    const auto delayed_equal = [](wp<TS<i64>> value) { return operators::delay(value, timedelta_t{2}); };

    CHECK(hg::run_graph(delayed_equal, {1, 1}).equals<i64>({std::nullopt, std::nullopt, 1, 1}));
}

TEST_CASE("delay replays dictionary deltas",
          "[feature:operator][feature:timed-scheduling][series:tsd][transition:update][transition:removal]") {
    const auto delayed_sum = [](wp<TSD<i64, TS<i64>>> value) {
        return operators::sum_(operators::delay(value, timedelta_t{2}));
    };

    CHECK(hg::run_graph(delayed_sum, {{{1, 10}}, {{1, 20}}, {{1, literal::REMOVE}}})
              .equals<i64>({std::nullopt, std::nullopt, 10, 20, 0}));
}

TEST_CASE("delay replays set membership changes",
          "[feature:operator][feature:timed-scheduling][series:tss][transition:addition][transition:removal]") {
    const auto delayed_set_sum = [](wp<TSS<i64>> value) {
        return operators::sum_(operators::delay(value, timedelta_t{2}));
    };
    CHECK(hg::run_graph(
              delayed_set_sum,
              {{1, 2}, {3}, {literal::REMOVED(1), 4},
               {literal::REMOVED(2), literal::REMOVED(3), literal::REMOVED(4)}})
              .equals<i64>({std::nullopt, std::nullopt, 3, 6, 9, 0}));
}

TEST_CASE("delay replays fixed-list ticks",
          "[feature:operator][feature:timed-scheduling][series:fixed-tsl][transition:update]") {
    const auto sum_list = node([](In<TSL<TS<i64>, 2>> input) { return *input[0] + *input[1]; });

    const auto delayed_list = [&](wp<TSL<TS<i64>, 2>> value) {
        return sum_list(operators::delay(value, timedelta_t{2}));
    };
    CHECK(hg::run_graph(delayed_list, {{{0, 1}, {1, 10}}, {{0, 2}, {1, 20}}})
              .equals<i64>({std::nullopt, std::nullopt, 11, 22}));
}

TEST_CASE("delay replays sparse-list additions, updates, and removals",
          "[feature:operator][feature:timed-scheduling][series:sparse-tsl]"
          "[transition:addition][transition:update][transition:removal]") {
    const auto delayed_sum = [](wp<TSL<TS<i64>>> values) {
        return operators::sum_("values"_n = opt(operators::delay(values, timedelta_t{2})));
    };

    CHECK(hg::run_graph(delayed_sum, {{{5, 1}, {100, 10}}, {{100, 20}, {5, literal::REMOVE}},
                                      {{100, literal::REMOVE}, {200, 30}}})
              .equals<i64>({std::nullopt, std::nullopt, 11, 20, 30}));
}

TEST_CASE("delay retains target ticks in a fixed list of references",
          "[feature:operator][feature:timed-scheduling][series:fixed-tsl][series:reference]"
          "[binding:reference-to-value][transition:update]") {
    const auto make_reference_list = node([](In<REF<TS<i64>>> value, Out<TSL<REF<TS<i64>>, 1>> output) {
        output[0].copy(value);
    });
    const auto observe = node([](In<TSL<TS<i64>, 1>> values) { return *values[0]; });
    const auto delayed = [&](wp<TS<i64>> value) {
        const auto values = make_reference_list(value.as<REF<TS<i64>>>());
        CHECK(values.type().contains_reference());

        const auto delayed_values = operators::delay(values, timedelta_t{2});
        CHECK_FALSE(delayed_values.type().contains_reference());
        return observe(delayed_values);
    };

    CHECK(hg::run_graph(delayed, {10, 20, 30}).equals<i64>({std::nullopt, std::nullopt, 10, 20, 30}));
}

struct invalidating_set_for_delay {
    static constexpr bool uses_timed_scheduling = true;

    State<int> step;
    Out<TSS<i64>> output;

    void start(EvaluationContext *context) const {
        output.insert(1);
        context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
    }

    void evaluate(EvaluationContext *context) const {
        if (*step == 0) {
            output.invalidate();
            ++*step;
            context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
            return;
        }

        output.insert(1);
    }
};

TEST_CASE("delay propagates invalidation and revalidation through a fixed list of TSS references",
          "[feature:operator][feature:timed-scheduling][series:fixed-tsl][series:tss][series:reference]"
          "[transition:invalidation][transition:revalidation][binding:reference-to-value]") {
    const auto target = node<invalidating_set_for_delay>();
    const auto make_list = node([](In<REF<TSS<i64>>> child, Out<TSL<REF<TSS<i64>>, 1>> output) {
        output[0].copy(child);
    });
    const auto observe = node([](In<TSL<TSS<i64>, 1>, optional> input, Out<TS<bool>> output) {
        output.set(input.valid() && input[0].valid());
    });
    const auto delayed = [&] {
        const auto list = make_list(target());
        return observe(operators::delay(list, timedelta_t{1}));
    };

    CHECK(hg::run_graph(delayed).equals<bool>({std::nullopt, true, false, true}));
}

template <template <typename, auto...> typename Field> struct TimedPair {
    Field<TS<i64>> left;
    Field<TS<i64>> right;
};

TEST_CASE("delay replays bundle ticks", "[feature:operator][feature:timed-scheduling][series:tsb][transition:update]") {
    const auto observe_bundle = node([](In<TSB<TimedPair>> input) { return *input->left + *input->right; });

    const auto delayed_bundle = [&](wp<TS<i64>> left, wp<TS<i64>> right) {
        const auto value = bundle<TimedPair>("left"_n = left, "right"_n = right);
        return observe_bundle(operators::delay(value, timedelta_t{2}));
    };
    CHECK(hg::run_graph(delayed_bundle, {1, 2}, {10, 20})
              .equals<i64>({std::nullopt, std::nullopt, 11, 22}));
}

template <template <typename, auto...> typename Field> struct TimedReference {
    Field<REF<TS<i64>>> value;
};

template <template <typename, auto...> typename Field> struct TimedValue {
    Field<TS<i64>> value;
};

TEST_CASE("delay retains target ticks in a bundle of references",
          "[feature:operator][feature:timed-scheduling][series:tsb][series:reference]"
          "[binding:reference-to-value][transition:update]") {
    const auto observe = node([](In<TSB<TimedValue>> values) { return *values->value; });
    const auto delayed = [&](wp<TS<i64>> value) {
        const auto bundle_value = bundle<TimedReference>("value"_n = value.as<REF<TS<i64>>>());
        CHECK(bundle_value.type().contains_reference());

        const auto delayed_values = operators::delay(bundle_value, timedelta_t{2});
        CHECK_FALSE(delayed_values.type().contains_reference());
        return observe(delayed_values);
    };

    CHECK(hg::run_graph(delayed, {10, 20, 30}).equals<i64>({std::nullopt, std::nullopt, 10, 20, 30}));
}

TEST_CASE("delay zero preserves the input type and negative delay fails during wiring",
          "[feature:operator][feature:wiring][feature:timed-scheduling][guarantee:const]") {
    testing::test_wiring([] {
        auto &wiring = WiringContext::current().wiring();
        const auto &input = wiring.borrowed_input(TS<i64, TimeSeriesGuarantee::const_>::type());
        const auto unchanged = operators::delay(input, timedelta_t{});
        CHECK(&unchanged.type() == &input.type());
        const auto reference_source = node([](Out<REF<TS<i64>>>) {});
        const auto reference = reference_source();
        CHECK(&operators::delay(reference, timedelta_t{}).type() == &reference.type());
        CHECK_THROWS_AS(operators::delay(input, timedelta_t{-1}), WiringError);
    });
}

TEST_CASE("delay follows reference retargets and target ticks",
          "[feature:operator][feature:timed-scheduling][series:reference][transition:update]"
          "[binding:reference-to-value]") {
    const auto changing_target = node<changing_timed_target>();
    const auto select = node([](In<TS<bool>> use_constant, In<REF<TS<i64>>> changing,
                                In<REF<TS<i64>>> constant, Out<REF<TS<i64>>> output) {
        output.copy(*use_constant ? constant : changing);
    });
    const auto delayed = [&](wp<TS<bool>> use_constant) {
        const auto constant_target = operators::const_(i64{100});
        return operators::delay(select(use_constant, changing_target(), constant_target), timedelta_t{1});
    };

    CHECK(hg::run_graph(delayed, std::array{false, false, true, true})
              .equals<i64>({std::nullopt, 10, 20, 100}));
}

TEST_CASE("delay replays an invalid TSS reference target as removals",
          "[feature:operator][feature:timed-scheduling][series:tss][series:reference]"
          "[transition:invalidation][transition:update][rebind]") {
    const auto select = node([](In<TS<i64>> cycle, In<REF<TSS<i64>>, passive> populated,
                                In<REF<TSS<i64>>, passive> invalid, Out<REF<TSS<i64>>> output) {
        output.copy(*cycle == 1 ? invalid : populated);
    });
    const auto delayed = [&](wp<TS<i64>> cycle, wp<TSS<i64>> populated, wp<TSS<i64>> invalid) {
        return operators::sum_(operators::delay(select(cycle, populated, invalid), timedelta_t{1}));
    };

    CHECK(hg::run_graph(delayed, {0, 1, 2}, {{1}, literal::SKIP, {2}}, {})
              .equals<i64>({std::nullopt, 1, 0, 3}));
}

TEST_CASE("delay replays an invalid TSD reference target as removals",
          "[feature:operator][feature:timed-scheduling][series:tsd][series:reference]"
          "[transition:invalidation][transition:update][rebind]") {
    const auto select = node([](In<TS<i64>> cycle, In<REF<TSD<i64, TS<i64>>>, passive> populated,
                                In<REF<TSD<i64, TS<i64>>>, passive> invalid,
                                Out<REF<TSD<i64, TS<i64>>>> output) {
        output.copy(*cycle == 1 ? invalid : populated);
    });
    const auto delayed = [&](wp<TS<i64>> cycle, wp<TSD<i64, TS<i64>>> populated,
                             wp<TSD<i64, TS<i64>>> invalid) {
        return operators::sum_(operators::delay(select(cycle, populated, invalid), timedelta_t{1}));
    };

    CHECK(hg::run_graph(delayed, {0, 1, 2}, {{{1, 10}}, literal::SKIP, {{1, 20}}}, {})
              .equals<i64>({std::nullopt, 10, 0, 20}));
}

TEST_CASE("delay replays TSS membership changes when a reference selects another valid set",
          "[feature:operator][feature:timed-scheduling][series:tss][series:reference]"
          "[transition:addition][transition:removal][transition:update][rebind]") {
    const auto select = node([](In<TS<bool>> use_second, In<REF<TSS<i64>>> first, In<REF<TSS<i64>>> second,
                                Out<REF<TSS<i64>>> output) { output.copy(*use_second ? second : first); });
    const auto delayed_sum = [&](wp<TS<bool>> use_second, wp<TSS<i64>> first, wp<TSS<i64>> second) {
        return operators::sum_(operators::delay(select(use_second, first, second), timedelta_t{1}));
    };

    CHECK(hg::run_graph(delayed_sum, {false, true}, {{1, 2}, literal::SKIP}, {{3, 4}, literal::SKIP})
              .equals<i64>({std::nullopt, 3, 7}));
}

TEST_CASE("delay replays TSD key changes when a reference selects another valid dictionary",
          "[feature:operator][feature:timed-scheduling][series:tsd][series:reference]"
          "[transition:addition][transition:removal][transition:update][rebind]") {
    const auto select = node([](In<TS<bool>> use_second, In<REF<TSD<i64, TS<i64>>>> first,
                                In<REF<TSD<i64, TS<i64>>>> second, Out<REF<TSD<i64, TS<i64>>>> output) {
        output.copy(*use_second ? second : first);
    });
    const auto delayed_sum = [&](wp<TS<bool>> use_second, wp<TSD<i64, TS<i64>>> first,
                                 wp<TSD<i64, TS<i64>>> second) {
        return operators::sum_(operators::delay(select(use_second, first, second), timedelta_t{1}));
    };

    CHECK(hg::run_graph(delayed_sum, {false, true}, {{{1, 10}}, literal::SKIP},
                              {{{2, 20}}, literal::SKIP})
              .equals<i64>({std::nullopt, 10, 20}));
}

TEST_CASE("delay retains target-only updates from a contained string reference",
          "[feature:operator][feature:timed-scheduling][series:tsd][series:reference][scalar:string]"
          "[binding:reference-to-value][shape:nested][transition:update]") {
    const auto bind_reference = node([](In<TS<bool>> bind, In<REF<TS<string>>> value,
                                        Out<TSD<i64, REF<TS<string>>>> output) {
        if (bind.modified() && *bind) {
            output[1].copy(value);
        }
    });

    const auto delayed = [&](wp<TS<bool>> bind, wp<TS<string>> value) {
        return operators::delay(bind_reference(bind, value), timedelta_t{2});
    };

    CHECK(hg::run_graph(delayed, {true, literal::SKIP, literal::SKIP}, {"first", "second", literal::SKIP})
              .equals({literal::SKIP, literal::SKIP, {{1, "first"}}, {{1, "second"}}}));
}

TEST_CASE("delay retains dereferenced TSD values inside a TSD",
          "[feature:operator][feature:timed-scheduling][series:tsd][series:reference]"
          "[binding:reference-to-value][shape:doubly-nested][transition:removal]") {
    const auto select_dictionary = node([](In<TS<bool>> choose_second,
                                           In<REF<TSD<i64, TS<i64>>>> first,
                                           In<REF<TSD<i64, TS<i64>>>> second,
                                           Out<TSD<i64, REF<TSD<i64, TS<i64>>>>> output) {
        output[1].copy(*choose_second ? second : first);
    });
    const auto sum = node([](In<TSD<i64, TSD<i64, TS<i64>>>> input) {
        if (!input.contains(1)) {
            return i64{-2};
        }

        const auto inner = input[1];
        if (!inner.valid()) {
            return i64{-1};
        }

        auto result = i64{};
        inner.for_each_key([&](const auto &key) { result += *inner[key]; });
        return result;
    });

    const auto delayed_sum = [&](wp<TS<bool>> choose_second, wp<TSD<i64, TS<i64>>> first,
                                 wp<TSD<i64, TS<i64>>> second) {
        return sum(operators::delay(select_dictionary(choose_second, first, second), timedelta_t{1}));
    };

    CHECK(hg::run_graph(delayed_sum, {false, true}, {{{2, 10}}, literal::SKIP}, {})
              .equals<i64>({std::nullopt, 10, 0}));
}

TEST_CASE("delay replays removals from an invalid TSS inside a TSD",
          "[feature:operator][feature:timed-scheduling][series:tsd][series:tss][series:reference]"
          "[binding:reference-to-value][shape:doubly-nested][transition:removal]") {
    const auto select_set = node([](In<TS<bool>> choose_second, In<REF<TSS<i64>>> first,
                                    In<REF<TSS<i64>>> second, Out<TSD<i64, REF<TSS<i64>>>> output) {
        output[1].copy(*choose_second ? second : first);
    });
    const auto sum = node([](In<TSD<i64, TSS<i64>>> input) {
        if (!input.contains(1)) {
            return i64{-2};
        }

        const auto values = input[1];
        if (!values.valid()) {
            return i64{-1};
        }

        auto result = i64{};
        values.for_each([&](Scalar<i64> value) { result += value.value(); });
        return result;
    });

    const auto delayed_sum = [&](wp<TS<bool>> choose_second, wp<TSS<i64>> first, wp<TSS<i64>> second) {
        return sum(operators::delay(select_set(choose_second, first, second), timedelta_t{1}));
    };

    const auto current_sum = [&](wp<TS<bool>> choose_second, wp<TSS<i64>> first, wp<TSS<i64>> second) {
        return sum(select_set(choose_second, first, second));
    };
    const auto removed_count = node([](In<TSD<i64, TSS<i64>>> input) {
        const auto removed_key = i64{1};
        auto result = i64{};
        if (input.contains(1) && input[1].was_removed(Scalar<i64>::from(removed_key))) {
            ++result;
        }
        return result;
    });
    const auto current_removed_count = [&](wp<TS<bool>> choose_second, wp<TSS<i64>> first,
                                           wp<TSS<i64>> second) {
        return removed_count(select_set(choose_second, first, second));
    };

    CHECK(hg::run_graph(current_sum, ticks({false, true, false}), ticks({{1}, literal::SKIP, {2}}), ticks({}))
              .equals<i64>({1, -1, 3}));
    CHECK(hg::run_graph(current_removed_count, ticks({false, true, false}), ticks({{1}, literal::SKIP, {2}}),
                        ticks({}))
              .equals<i64>({0, 1, 0}));
    const auto result = hg::run_graph(delayed_sum, ticks({false, true, false}), ticks({{1}, literal::SKIP, {2}}),
                                      ticks({}));
    CHECK(result.equals<i64>({std::nullopt, 1, -1, 3}));
}

TEST_CASE("throttle follows reference retargets and target ticks",
          "[feature:operator][feature:timed-scheduling][series:reference][transition:update]"
          "[binding:reference-to-value]") {
    const auto changing_target = node<changing_timed_target>();
    const auto select = node([](In<TS<bool>> use_constant, In<REF<TS<i64>>> changing,
                                In<REF<TS<i64>>> constant, Out<REF<TS<i64>>> output) {
        output.copy(*use_constant ? constant : changing);
    });
    const auto throttled = [&](wp<TS<bool>> use_constant) {
        const auto constant_target = operators::const_(i64{100});
        const auto selected = select(use_constant, changing_target(), constant_target);
        return operators::throttle(selected, timedelta_t{1});
    };

    CHECK(hg::run_graph(throttled, std::array{false, false, true, true})
              .equals<i64>({10, 20, 100, std::nullopt}));
}

TEST_CASE("delay limits const guarantees and preserves sparse TSL shape",
          "[feature:operator][feature:wiring][feature:timed-scheduling][guarantee:final][series:tsd]"
          "[series:sparse-tsl]") {
    testing::test_wiring([] {
        auto &wiring = WiringContext::current().wiring();
        const auto &constant = wiring.borrowed_input(TS<i64, TimeSeriesGuarantee::const_>::type());
        CHECK(&operators::delay(constant, timedelta_t{1}).type() ==
              &TS<i64, TimeSeriesGuarantee::final>::type());

        const auto &constant_dictionary = wiring.borrowed_input(
            TSD<i64, TS<i64, TimeSeriesGuarantee::const_>, TimeSeriesGuarantee::const_>::type());
        const auto &final_dictionary = type_cast<TimeSeriesDictionaryType>(
            operators::delay(constant_dictionary, timedelta_t{1}).type());
        CHECK(final_dictionary.guarantee().value() == TimeSeriesGuarantee::final);
        CHECK(final_dictionary.value_type().guarantee().value() == TimeSeriesGuarantee::final);

        const auto &reference_collection = wiring.borrowed_input(TSD<i64, REF<TS<i64>>>::type());
        const auto &dereferenced_type = type_cast<TimeSeriesDictionaryType>(
            operators::delay(reference_collection, timedelta_t{1}).type());
        CHECK_FALSE(dereferenced_type.contains_reference());

        const auto &sparse_type = time_series_list_type(TS<i64>::type(), std::dynamic_extent,
                                                        TimeSeriesGuarantee::ordinary);
        const auto &sparse_list = wiring.borrowed_input(sparse_type);
        const auto &delayed_sparse = type_cast<TimeSeriesListType>(
            operators::delay(sparse_list, timedelta_t{1}).type());
        CHECK(delayed_sparse.item_count() == std::dynamic_extent);

        const auto &nested_sparse_type = time_series_dictionary_type(int64_type(), sparse_type,
                                                                      TimeSeriesGuarantee::ordinary);
        const auto &nested_sparse_list = wiring.borrowed_input(nested_sparse_type);
        const auto &delayed_nested_sparse =
            type_cast<TimeSeriesDictionaryType>(operators::delay(nested_sparse_list, timedelta_t{1}).type());
        CHECK(type_cast<TimeSeriesListType>(delayed_nested_sparse.value_type()).item_count() ==
              std::dynamic_extent);
    });
}

TEST_CASE("schedule supports delayed and immediate starts and finite tick limits",
          "[feature:operator][feature:timed-scheduling][transition:start]") {
    const auto delayed = [] { return operators::schedule(timedelta_t{1}, true, i64{2}); };
    const auto immediate = [] { return operators::schedule(timedelta_t{1}, false, i64{3}); };
    const auto omitted_initial_delay = [] { return operators::schedule(timedelta_t{1}, "max_ticks"_n = i64{2}); };
    const auto empty = [] { return operators::schedule(timedelta_t{1}, true, i64{0}); };

    CHECK(hg::run_graph(delayed).equals<bool>({std::nullopt, true, true}));
    CHECK(hg::run_graph(immediate).equals<bool>({true, true, true}));
    CHECK(hg::run_graph(omitted_initial_delay).equals<bool>({std::nullopt, true, true}));
    CHECK(hg::run_graph(empty).equals<bool>({std::nullopt}));
}

TEST_CASE("schedule validates its period and limit",
          "[feature:operator][feature:wiring][feature:timed-scheduling][scalar:evaluation-time]") {
    CHECK_THROWS_AS(hg::run_graph([] { return operators::schedule(timedelta_t{}, true, 1); }), WiringError);
    CHECK_THROWS_AS(hg::run_graph([] { return operators::schedule(timedelta_t{1}, true, i64{-1}); }),
                    WiringError);
}

TEST_CASE("throttle publishes the first event and coalesces later events",
          "[feature:operator][feature:timed-scheduling][transition:update]") {
    const auto immediate = [](wp<TS<i64>> value) { return operators::throttle(value, timedelta_t{2}); };
    const auto delayed_first = [](wp<TS<i64>> value) {
        return operators::throttle(value, timedelta_t{2}, true);
    };

    CHECK(hg::run_graph(immediate, {1, 2, 3, 4}).equals<i64>({1, std::nullopt, 3, std::nullopt, 4}));
    CHECK(hg::run_graph(delayed_first, {1, 2, 3}).equals<i64>({std::nullopt, std::nullopt, 3}));
}

TEST_CASE("throttle applies timing to invalidation and publishes current-cycle changes",
          "[feature:operator][feature:timed-scheduling][transition:invalidation][transition:revalidation]") {
    const auto valid_throttled = [](wp<TS<i64>> value) {
        return operators::valid(operators::throttle(value, timedelta_t{2}, false));
    };
    const auto throttled = [](wp<TS<i64>> value) { return operators::throttle(value, timedelta_t{2}, false); };

    CHECK(hg::run_graph(valid_throttled, {1, literal::INVALID, literal::SKIP, literal::SKIP})
              .equals<bool>({true, std::nullopt, false, std::nullopt}));
    CHECK(hg::run_graph(throttled, {1, literal::INVALID, 3}).equals<i64>({1, std::nullopt, 3}));

    const auto delayed_first_valid = [](wp<TS<i64>> value) {
        return operators::valid(operators::throttle(value, timedelta_t{2}, true));
    };
    CHECK(hg::run_graph(delayed_first_valid,
                              {1, literal::SKIP, literal::SKIP, literal::INVALID, literal::SKIP})
              .equals<bool>({false, std::nullopt, true, std::nullopt, false}));
}

TEST_CASE("throttle reconciles collection state at publication time",
          "[feature:operator][feature:timed-scheduling][series:tsd][transition:addition][transition:removal]") {
    const auto throttled_sum = [](wp<TSD<i64, TS<i64>>> value) {
        return operators::sum_(operators::throttle(value, timedelta_t{2}, false));
    };

    CHECK(hg::run_graph(throttled_sum, {{{1, 10}}, {{1, literal::REMOVE}}})
              .equals<i64>({10, std::nullopt, 0}));
}

TEST_CASE("throttle validates its period and guarantee",
          "[feature:operator][feature:wiring][feature:timed-scheduling][guarantee:final]") {
    testing::test_wiring([] {
        auto &wiring = WiringContext::current().wiring();
        const auto &constant = wiring.borrowed_input(TS<i64, TimeSeriesGuarantee::const_>::type());
        CHECK(&operators::throttle(constant, timedelta_t{1}, false).type() ==
              &TS<i64, TimeSeriesGuarantee::final>::type());
        CHECK_THROWS_AS(operators::throttle(constant, timedelta_t{}, false), WiringError);
    });
}

TEST_CASE("a nested timed source stops with its selected graph",
          "[feature:operator][feature:timed-scheduling][feature:nested-graph][feature:switch]"
          "[transition:stop]") {
    const auto selected_schedule = [](wp<TS<i64>> key) {
        return switch_(key,
                       cases{case_(i64{1}, [] {
                                   return operators::schedule(timedelta_t{2}, true, i64{5}).as<TS<bool>>();
                               }),
                             case_(DEFAULT, [] { return operators::const_(false).as<TS<bool>>(); })});
    };

    CHECK(hg::run_graph(selected_schedule, {1, 0, 0})
              .equals<bool>({std::nullopt, false, std::nullopt}));
}

TEST_CASE("resample samples on its schedule and stops with its switch branch",
          "[feature:operator][feature:scheduling][feature:timed-scheduling][feature:switch]"
          "[feature:nested-graph][series:tss][series:tsd][transition:update][transition:stop]") {
    const auto resample = [](wp<TS<i64>> value) {
        return operators::resample(value, timedelta_t{2}).as<TS<i64>>();
    };
    const auto passthrough = [](wp<TS<i64>> value) { return value; };
    const auto select = [&](wp<TS<i64>> selector, wp<TS<i64>> value) {
        return switch_(selector, cases{case_(i64{1}, resample), case_(i64{0}, passthrough)}, value)
            .as<TS<i64>>();
    };

    CHECK(hg::run_graph(select,
                              {1, 1, 1, 1, 1, 1, 1, 1, 0},
                              {10, 20, 30, literal::INVALID, literal::SKIP, 50, literal::SKIP, 60, 70})
              .equals<i64>({std::nullopt, std::nullopt, 30, std::nullopt, std::nullopt, std::nullopt, 50,
                            std::nullopt, 70}));

    const auto resample_dictionary = [](wp<TSD<i64, TS<i64>>> value) {
        return operators::resample(value, timedelta_t{2}).as<TSD<i64, TS<i64>>>();
    };
    const auto passthrough_dictionary = [](wp<TSD<i64, TS<i64>>> value) { return value; };
    const auto select_dictionary = [&](wp<TS<i64>> selector, wp<TSD<i64, TS<i64>>> value) {
        const auto selected = switch_(selector,
                                      cases{case_(i64{1}, resample_dictionary),
                                            case_(i64{0}, passthrough_dictionary)},
                                      value);
        return operators::sum_(selected).as<TS<i64>>();
    };
    CHECK(hg::run_graph(select_dictionary,
                              {1, 1, 1, 1, 1, 0},
                              {{{1, 10}, {2, 20}}, {{1, 11}}, {{2, literal::REMOVE}, {3, 30}},
                               {{1, literal::REMOVE}, {4, 40}}, literal::SKIP, literal::SKIP})
              .equals<i64>({std::nullopt, std::nullopt, 41, std::nullopt, 70, 70}));

    const auto resample_set = [](wp<TSS<i64>> value) {
        return operators::resample(value, timedelta_t{2}).as<TSS<i64>>();
    };
    const auto passthrough_set = [](wp<TSS<i64>> value) { return value; };
    const auto select_set = [&](wp<TS<i64>> selector, wp<TSS<i64>> value) {
        const auto selected =
            switch_(selector, cases{case_(i64{1}, resample_set), case_(i64{0}, passthrough_set)}, value);
        return operators::sum_(selected).as<TS<i64>>();
    };
    CHECK(hg::run_graph(select_set,
                              {1, 1, 1, 1, 1, 0},
                              {{1, 2}, {3}, {literal::REMOVED(1), 4}, {literal::REMOVED(3), 5},
                               literal::SKIP, literal::SKIP})
              .equals<i64>({std::nullopt, std::nullopt, 9, std::nullopt, 11, 11}));
}

TEST_CASE("resample validates its period",
          "[feature:operator][feature:wiring][feature:timed-scheduling]") {
    CHECK_THROWS_AS(hg::run_graph(
                        [] { return operators::resample(operators::const_(i64{1}), timedelta_t{}); }),
                    WiringError);
}
