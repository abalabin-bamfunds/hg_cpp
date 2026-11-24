#include <hg/node/output.hpp>
#include <hg/scalar/details/allocation_context.hpp>
#include <hg/scalar/details/allocation_pool.hpp>
#include <hg/scalar/list/type.hpp>
#include <hg/scalar/value.hpp>
#include <hg/time_series/tsw/tsw_input.hpp>
#include <hg/time_series/tsw/tsw_output.hpp>
#include <hg/time_series/tsw/tsw_runtime_type.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <functional>
#include <cstdint>
#include <new>
#include <stdexcept>
#include <vector>

using namespace hg;

namespace {

template <typename Window> class WindowOutput {
  public:
    WindowOutput()
        : runtime_{static_cast<const TimeSeriesWindowRuntimeType &>(cpp_time_series_runtime_type<Window>())},
          memory_{}, allocation_pool_{details::ScalarAllocationPool::create(memory_)},
          storage_{::operator new(runtime_.value_size(), std::align_val_t{runtime_.value_alignment()})},
          state_{runtime_}, output_{TimeSeriesOutputBinding{state_}} {
        runtime_.construct_runtime_value(storage_, memory_);
        state_.bind(last_updated_, storage_, evaluation_time_);
    }

    ~WindowOutput() {
        invoke([&] { runtime_.destroy_value(storage_, memory_); });
        ::operator delete(storage_, std::align_val_t{runtime_.value_alignment()});
        allocation_pool_->release();
    }

    template <typename Function> decltype(auto) invoke(Function &&function) {
        const auto allocation_context = details::ScalarAllocationContext{memory_, *allocation_pool_, this, 0};
        return std::invoke(std::forward<Function>(function));
    }

    void set_time(std::int64_t microseconds) {
        evaluation_time_ = MIN_DT + std::chrono::microseconds{microseconds};
        state_.bind(last_updated_, storage_, evaluation_time_);
    }

    In<Window> input() const {
        return In<Window>{TimeSeriesInputData{runtime_, last_updated_, storage_, true}};
    }

    const TimeSeriesWindowRuntimeType &runtime() const noexcept { return runtime_; }
    OutputState &state() noexcept { return state_; }
    Out<Window> &output() noexcept { return output_; }

  private:
    const TimeSeriesWindowRuntimeType &runtime_;
    allocator memory_;
    details::ScalarAllocationPool *allocation_pool_;
    void *storage_;
    TimeSeriesState last_updated_;
    EvaluationTime evaluation_time_{MIN_DT + std::chrono::microseconds{1}};
    OutputState state_;
    Out<Window> output_;
};

template <typename Window> std::vector<i64> values(const In<Window> &input) {
    auto result = std::vector<i64>{};
    input.for_each_value([&](const auto &value) { result.push_back(*value); });
    return result;
}

} // namespace

TEST_CASE("a count window output appends and removes the oldest observation on wraparound",
          "[feature:node-api][series:tsw][transition:update][transition:removal]") {
    auto window = WindowOutput<TSW<i64, 2>>{};

    window.invoke([&] { window.output().push(10); });
    REQUIRE(window.input().size() == 1);
    CHECK(values(window.input()) == std::vector<i64>{10});
    CHECK(window.input().warmup_complete() == false);

    window.set_time(2);
    window.invoke([&] { window.output().push(20); });
    REQUIRE(window.input().size() == 2);
    CHECK(values(window.input()) == std::vector<i64>{10, 20});
    CHECK(window.input().warmup_complete());

    window.set_time(3);
    window.invoke([&] { window.output().push(30); });
    const auto input = window.input();
    CHECK(values(input) == std::vector<i64>{20, 30});
    auto added = std::vector<i64>{};
    auto removed = std::vector<i64>{};
    input.for_each_added_value([&](const auto &value) { added.push_back(*value); });
    input.for_each_removed_value([&](const auto &value) { removed.push_back(*value); });
    CHECK(added == std::vector<i64>{30});
    CHECK(removed == std::vector<i64>{10});
}

TEST_CASE("count window output views share the once-per-cycle mutation guard",
          "[feature:node-api][series:tsw][transition:update]") {
    auto window = WindowOutput<TSW<i64, 3, 1>>{};
    auto second_view = Out<TSW<i64, 3, 1>>{TimeSeriesOutputBinding{window.state()}};

    window.invoke([&] {
        window.output().push(10);
        CHECK_THROWS_AS(second_view.push(20), std::logic_error);
        CHECK_THROWS_AS(second_view.clear(), std::logic_error);
    });
    CHECK(values(window.input()) == std::vector<i64>{10});
}

TEST_CASE("count window invalidation cannot follow a value mutation in the same cycle",
          "[feature:node-api][series:tsw][transition:update][transition:invalidation]") {
    auto window = WindowOutput<TSW<i64, 3, 1>>{};
    window.invoke([&] {
        window.output().push(10);
        CHECK_THROWS_AS(window.output().invalidate(), std::logic_error);
    });

    const auto after_append = window.input();
    CHECK(after_append.valid());
    CHECK(after_append.size() == 1);
    CHECK(values(after_append) == std::vector<i64>{10});
    auto added = std::vector<i64>{};
    after_append.for_each_added_value([&](const auto &value) { added.push_back(*value); });
    CHECK(added == std::vector<i64>{10});
    window.invoke([&] { CHECK_THROWS_AS(window.output().push(20), std::logic_error); });
    CHECK(values(window.input()) == std::vector<i64>{10});

    window.set_time(2);
    window.invoke([&] {
        window.output().clear();
        CHECK_THROWS_AS(window.output().invalidate(), std::logic_error);
    });

    const auto after_clear = window.input();
    CHECK(after_clear.valid());
    CHECK(after_clear.cleared());
    CHECK(after_clear.size() == 0);
    auto removed = std::vector<i64>{};
    after_clear.for_each_removed_value([&](const auto &value) { removed.push_back(*value); });
    CHECK(removed == std::vector<i64>{10});
}

TEST_CASE("a count window output applies scalar, validity, and clear literals",
          "[feature:node-api][series:tsw][transition:update][transition:invalidation]") {
    auto window = WindowOutput<TSW<i64, 3, 1>>{};
    window.invoke([&] { window.output().apply(10); });
    REQUIRE(values(window.input()) == std::vector<i64>{10});

    const auto published_time = window.output().last_updated();
    window.set_time(2);
    window.invoke([&] { window.output().apply(literal::SKIP); });
    CHECK(window.output().last_updated() == published_time);
    CHECK(values(window.input()) == std::vector<i64>{10});

    window.invoke([&] { window.output().apply(literal::INVALID); });
    CHECK_FALSE(window.output().valid());
    CHECK(values(window.input()).empty());

    window.set_time(3);
    window.invoke([&] { window.output().apply(literal::CLEAR(40)); });
    const auto replaced = window.input();
    CHECK(replaced.valid());
    CHECK(replaced.cleared());
    CHECK(values(replaced) == std::vector<i64>{40});
    auto added = std::vector<i64>{};
    auto removed = std::vector<i64>{};
    replaced.for_each_added_value([&](const auto &value) { added.push_back(*value); });
    replaced.for_each_removed_value([&](const auto &value) { removed.push_back(*value); });
    CHECK(added == std::vector<i64>{40});
    CHECK(removed.empty());

    window.set_time(4);
    window.invoke([&] { window.output().apply(literal::CLEAR); });
    CHECK(window.input().cleared());
    CHECK(window.input().size() == 0);
}

TEST_CASE("a count window output applies a structured scalar literal as one observation",
          "[feature:node-api][series:tsw][scalar:list][transition:update]") {
    auto window = WindowOutput<TSW<List<i64>, 2, 1>>{};
    window.invoke([&] { window.output().apply(literal::TimeSeriesLiteral{1, 2, 3}); });

    const auto observations = window.input();
    REQUIRE(observations.size() == 1);
    const auto list = *observations[0];
    REQUIRE(list.size() == 3);
    CHECK(list[0] == 1);
    CHECK(list[1] == 2);
    CHECK(list[2] == 3);
}

TEST_CASE("clearing a count window records removed values and publishes an empty clear",
          "[feature:node-api][series:tsw][transition:removal]") {
    auto window = WindowOutput<TSW<i64, 3, 1>>{};
    window.invoke([&] { window.output().push(10); });
    window.set_time(2);
    window.invoke([&] { window.output().push(20); });

    window.set_time(3);
    window.invoke([&] { window.output().clear(); });
    const auto cleared = window.input();
    CHECK(cleared.cleared());
    CHECK(cleared.size() == 0);
    auto removed = std::vector<i64>{};
    cleared.for_each_removed_value([&](const auto &value) { removed.push_back(*value); });
    CHECK(removed == std::vector<i64>{10, 20});
    CHECK_FALSE(cleared.warmup_complete());

    window.set_time(4);
    window.invoke([&] { window.output().clear(); });
    const auto empty_clear = window.input();
    CHECK(empty_clear.cleared());
    CHECK(empty_clear.size() == 0);
    empty_clear.for_each_removed_value([&](const auto &) { FAIL("empty clear has no removed observations"); });
    CHECK(empty_clear.modified());
}

TEST_CASE("invalidating a count window removes observations and resets its warmup state",
          "[feature:node-api][series:tsw][transition:invalidation]") {
    auto window = WindowOutput<TSW<i64, 2>>{};
    window.invoke([&] { window.output().push(10); });
    window.set_time(2);
    window.invoke([&] { window.output().push(20); });
    REQUIRE(window.input().warmup_complete());

    window.set_time(3);
    window.invoke([&] { window.output().invalidate(); });
    const auto invalid = window.input();
    CHECK_FALSE(invalid.valid());
    CHECK_FALSE(invalid.all_valid());
    CHECK_FALSE(invalid.warmup_complete());
    CHECK(invalid.warmup_start() == MIN_DT);
    CHECK(values(invalid).empty());
    invalid.for_each_added_value([&](const auto &) { FAIL("invalidation has no added observations"); });
    auto removed = std::vector<i64>{};
    invalid.for_each_removed_value([&](const auto &value) { removed.push_back(*value); });
    CHECK(removed == std::vector<i64>{10, 20});
}

TEST_CASE("copy replaces window history and copy_tick applies its removal and addition delta",
          "[feature:node-api][series:tsw][transition:update][transition:removal]") {
    auto source = WindowOutput<TSW<i64, 3, 1>>{};
    auto target = WindowOutput<TSW<i64, 3, 1>>{};
    source.invoke([&] { source.output().push(10); });
    source.set_time(2);
    source.invoke([&] { source.output().push(20); });

    target.set_time(2);
    target.invoke([&] { target.output().copy(source.input()); });
    REQUIRE(values(target.input()) == std::vector<i64>{10, 20});
    CHECK(target.input().warmup_complete());

    source.set_time(3);
    source.invoke([&] {
        source.output().clear();
        source.output().push(30);
    });
    target.set_time(3);
    target.invoke([&] { target.output().copy_tick(source.input()); });

    const auto copied = target.input();
    CHECK(values(copied) == std::vector<i64>{30});
    CHECK(copied.cleared());
    auto added = std::vector<i64>{};
    auto removed = std::vector<i64>{};
    copied.for_each_added_value([&](const auto &value) { added.push_back(*value); });
    copied.for_each_removed_value([&](const auto &value) { removed.push_back(*value); });
    CHECK(added == std::vector<i64>{30});
    CHECK(removed == std::vector<i64>{10, 20});
    CHECK(copied.warmup_complete());
}

TEST_CASE("duration window expiry removes every observation before the retained suffix",
          "[feature:node-api][series:tsw][transition:removal]") {
    using Window = TSW<i64, std::chrono::microseconds{4}, std::chrono::microseconds{2}>;
    auto window = WindowOutput<Window>{};
    const auto append_at = [&](std::int64_t time, i64 value) {
        window.set_time(time);
        const auto scalar = ScalarValue<i64>{value};
        window.invoke([&] {
            window.runtime().append_at(window.state(), details::scalar_data(scalar), window.state().evaluation_time());
            window.runtime().update_readiness(window.state());
        });
    };

    append_at(1, 10);
    append_at(2, 20);
    append_at(3, 30);
    append_at(9, 40);
    window.set_time(10);
    window.invoke([&] { window.runtime().expire(window.state()); });

    const auto expired = window.input();
    CHECK(values(expired) == std::vector<i64>{40});
    auto removed = std::vector<i64>{};
    expired.for_each_removed_value([&](const auto &value) { removed.push_back(*value); });
    CHECK(removed == std::vector<i64>{10, 20, 30});
    CHECK(expired.warmup_complete());
}

TEST_CASE("duration window stays ready when empty and clear restarts warmup at the new observation",
          "[feature:node-api][series:tsw][transition:removal][transition:update][transition:revalidation]") {
    using Window = TSW<i64, std::chrono::microseconds{4}, std::chrono::microseconds{2}>;
    auto window = WindowOutput<Window>{};
    const auto append_at = [&](std::int64_t time, i64 value) {
        window.set_time(time);
        const auto scalar = ScalarValue<i64>{value};
        window.invoke([&] {
            window.runtime().append_at(window.state(), details::scalar_data(scalar), window.state().evaluation_time());
            window.runtime().update_readiness(window.state());
        });
    };

    append_at(1, 10);
    append_at(2, 20);
    append_at(3, 30);
    REQUIRE(window.input().warmup_complete());

    window.set_time(7);
    window.invoke([&] { window.runtime().expire(window.state()); });
    const auto empty = window.input();
    CHECK(empty.valid());
    CHECK(empty.size() == 0);
    CHECK(empty.warmup_complete());

    append_at(8, 40);
    CHECK(window.input().valid());
    CHECK(window.input().warmup_complete());

    window.set_time(9);
    const auto reset_time = window.state().evaluation_time();
    const auto reset_value = ScalarValue<i64>{50};
    window.invoke([&] {
        window.runtime().clear(window.state());
        window.runtime().append_at(window.state(), details::scalar_data(reset_value), reset_time);
        window.runtime().update_readiness(window.state());
    });
    const auto reset = window.input();
    CHECK(reset.valid());
    CHECK(reset.cleared());
    CHECK(values(reset) == std::vector<i64>{50});
    CHECK(reset.warmup_start() == reset_time);
    CHECK_FALSE(reset.warmup_complete());

    window.set_time(10);
    window.invoke([&] { window.runtime().update_readiness(window.state()); });
    CHECK_FALSE(window.input().warmup_complete());

    window.set_time(11);
    window.invoke([&] { window.runtime().update_readiness(window.state()); });
    CHECK(window.input().warmup_complete());
    CHECK(window.input().warmup_start() == reset_time);
}

TEST_CASE("a retained scalar list remains valid after its window observation is evicted",
          "[feature:scalar-storage][series:tsw][scalar:list][transition:removal]") {
    using Window = TSW<List<i64>, 1, 1>;
    auto window = WindowOutput<Window>{};
    window.invoke([&] { window.output().push(ScalarValue<List<i64>>{std::vector<i64>{1, 2, 3}}); });
    auto retained = ScalarValue<List<i64>>{window.input()[0]};

    window.set_time(2);
    window.invoke([&] { window.output().push(ScalarValue<List<i64>>{std::vector<i64>{4, 5}}); });

    const auto list = retained.view();
    REQUIRE(list.size() == 3);
    CHECK(list[0].value() == 1);
    CHECK(list[1].value() == 2);
    CHECK(list[2].value() == 3);
}
