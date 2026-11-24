#include <hg/node.hpp>
#include <hg/scalar/details/allocation_pool.hpp>
#include <hg/scalar/details/allocation_context.hpp>
#include <hg/scalar/details/string_storage.hpp>
#include <hg/scalar/list/scalar.hpp>
#include <hg/scalar/opaque.hpp>
#include <hg/scalar/tuple/scalar.hpp>
#include <hg/time_series/output_binding.hpp>
#include <hg/time_series/output_state.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/tsb/tsb_input.hpp>
#include <hg/time_series/tsb/tsb_output.hpp>
#include <hg/time_series/tsd/tsd_input.hpp>
#include <hg/time_series/tsd/tsd_output.hpp>
#include <hg/time_series/tsl/tsl.hpp>
#include <hg/time_series/tsl/tsl_input.hpp>
#include <hg/time_series/tss/tss_input.hpp>
#include <hg/time_series/tss/tss_output.hpp>
#include <hg/time_series/tsw/tsw_input.hpp>
#include <hg/time_series/tsw/tsw_output.hpp>
#include <hg/time_series/tsw/tsw_type.hpp>
#include <hg/run_graph.hpp>
#include <hg/time_series/tick_serializer.hpp>
#include <hg/util/scope_exit.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <barrier>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory_resource>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace hg;

namespace {

struct tick_delay_storage {
    tick_delay_storage(hg::util::buffer buffer, const TimeSeriesType &type, hg::allocator memory = {})
        : reader{buffer, type}, writer{std::move(buffer), memory} {}

    TimeSeriesTickReader reader;
    TimeSeriesTickWriter writer;
};

template <typename SERIES> struct one_tick_delay_definition {
    static constexpr bool uses_timed_scheduling = true;

    In<SERIES, hg::optional> input;
    Out<SERIES> output;
    State<tick_delay_storage *> storage;

    void start(EvaluationContext *context) const {
        auto memory = context->runtime_graph().allocation();
        *storage = memory.new_object<tick_delay_storage>(hg::util::buffer::chain(256, memory), SERIES::type());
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

} // namespace

TEST_CASE("a node can delay time series ticks by one evaluation cycle",
          "[evaluation][feature:test-graph][feature:time-series-storage][feature:timed-scheduling]"
          "[series:value][scalar:i64]"
          "[shape:single-node][transition:update]") {
    const auto delay = hg::node<one_tick_delay_definition<TS<i64>>>();

    const auto graph = [&](hg::wp<TS<i64>> input) { return delay(input); };
    const auto input = std::array<std::optional<i64>, 5>{1, 2, std::nullopt, 3, std::nullopt};

    const auto actual = hg::run_graph(graph, input);

    CHECK(actual.equals({std::nullopt, 1, 2, std::nullopt, 3}));
}

TEST_CASE("tick serialization preserves count TSW append and clear deltas",
          "[feature:time-series-storage][feature:test-graph][series:tsw][scalar:i64]"
          "[transition:addition][transition:removal]") {
    const auto delay = hg::node<one_tick_delay_definition<TSW<i64, 2>>>();
    const auto graph = [&](hg::wp<TSW<i64, 2>> input) { return delay(input); };

    const auto actual = hg::run_graph(graph, {10, 20, 30, literal::CLEAR, literal::CLEAR(40)});

    CHECK(actual.equals({literal::SKIP,
                         {{"added", {10}}},
                         {{"added", {20}}},
                         {{"added", {30}}, {"removed", {10}}},
                         {{"cleared", true}, {"removed", {20, 30}}},
                         {{"added", {40}}, {"cleared", true}}}));
}

TEST_CASE("count TSW replay derives readiness from its configured minimum",
          "[feature:time-series-storage][feature:test-graph][series:tsw][scalar:i64]"
          "[transition:addition][transition:revalidation]") {
    using Window = TSW<i64, 3, 2>;
    const auto delay = hg::node<one_tick_delay_definition<Window>>();
    const auto ready = hg::node([](In<Window> window) { return window.all_valid(); });
    const auto graph = [&](hg::wp<Window> input) { return ready(delay(input)); };

    const auto actual = hg::run_graph(graph, {10, 20, 30});

    CHECK(actual.equals({std::nullopt, false, true, true}));
}

namespace {

template <typename SERIES> struct clocked_one_tick_delay_definition {
    static constexpr bool uses_timed_scheduling = true;

    In<SERIES, hg::optional> input;
    In<TS<i64>, hg::optional> clock;
    Out<SERIES> output;
    State<tick_delay_storage *> storage;

    void start(EvaluationContext *context) const {
        auto memory = context->runtime_graph().allocation();
        *storage = memory.new_object<tick_delay_storage>(hg::util::buffer::chain(256, memory), SERIES::type());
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

struct set_sum_definition {
    In<TSS<i64>> input;
    Out<TS<i64>> output;

    void evaluate() const {
        auto sum = i64{};
        input.for_each([&](const auto &key) { sum += key.value(); });
        output.set(sum);
    }
};

struct fixed_list_sum_definition {
    In<TSL<TS<i64>, 2>> input;
    Out<TS<i64>> output;

    void evaluate() const {
        item_updates.push_back({input.item_updated(0), input.item_updated(1)});
        output.set(*input[0] + *input[1]);
    }

    inline static std::vector<std::array<bool, 2>> item_updates;
};

struct fixed_list_update_tracker_definition {
    In<TSL<TS<i64>, 2>> input;
    Out<TS<i64>> output;

    void evaluate() const {
        if (!input.modified()) {
            return;
        }

        item_updates.push_back({input.item_updated(0), input.item_updated(1)});
        output.set((input.item_updated(0) ? 100 : 0) + (input.item_updated(1) ? 10 : 0));
    }

    inline static std::vector<std::array<bool, 2>> item_updates;
};

template <template <typename, auto...> typename Field> struct TickPair {
    Field<TS<i64>> first;
    Field<TS<i64>> second;
};

struct queue_retry_storage {
    explicit queue_retry_storage(hg::util::concurrent_buffer_writer writer)
        : writer{std::move(writer)}, buffer{this->writer.current_block()} {}

    hg::util::concurrent_buffer_writer writer;
    hg::util::buffer buffer;
    hg::util::buffer_reader *reader{};
};

struct queue_string_key_retry_definition {
    In<TS<i64>> command;
    Out<TS_T> output;
    State<queue_retry_storage *> storage;

    void start(EvaluationContext *context) const {
        auto memory = context->runtime_graph().allocation();
        *storage = memory.new_object<queue_retry_storage>(hg::util::concurrent_buffer_writer{512, 512, memory});
    }

    void evaluate(EvaluationContext *context) const {
        auto memory = context->runtime_graph().allocation();
        auto dictionary = output.as<TSD<hg::string, TS<i64>>>();
        const auto key = std::string{"an owned scalar key that remains pending after inspection"};
        if (*command == 0) {
            dictionary[key].set(10);
            return;
        }

        if (*command == 1) {
            dictionary[key].set(11);
            auto writer = hg::details::QueueMessageWriter{(*storage)->writer, 4, output.runtime_type(), memory};
            if (!writer.write(literal::TimeSeriesLiteral{{key, 20}})) {
                throw std::logic_error{"queue writer skipped a scalar bundle message"};
            }

            auto message_reader = hg::util::concurrent_buffer_reader{(*storage)->buffer};
            const auto frame = message_reader.read<hg::details::QueueMessageHeader>();
            const auto body = message_reader.current_buffer().chunk(0, frame.size - sizeof(frame));
            (*storage)->reader = memory.new_object<hg::util::buffer_reader>(body);
            const auto pending_before = (*storage)->reader->readable().size();
            const auto applied =
                hg::details::QueueTickApply{*(*storage)->reader, QueueMode::standard}.apply(output.output_state());
            first_attempt_pending = !applied && (*storage)->reader->readable().size() == pending_before;
            return;
        }

        const auto applied =
            hg::details::QueueTickApply{*(*storage)->reader, QueueMode::standard}.apply(output.output_state());
        retry_applied = applied;
        if (applied) {
            (*storage)->reader->consume((*storage)->reader->readable().size());
        }
        retry_consumed = (*storage)->reader->readable().empty();
    }

    void stop(EvaluationContext *context) const noexcept {
        auto memory = context->runtime_graph().allocation();
        memory.delete_object((*storage)->reader);
        memory.delete_object(*storage);
        *storage = nullptr;
    }

    inline static bool first_attempt_pending{};
    inline static bool retry_applied{};
    inline static bool retry_consumed{};
};

struct bundle_sum_definition {
    In<TSB<TickPair>> input;
    Out<TS<i64>> output;

    void evaluate() const { output.set(*input->first + *input->second); }
};

struct dictionary_sum_definition {
    In<TSD<i64, TS<i64>>> input;
    Out<TS<i64>> output;

    void evaluate() const {
        auto sum = i64{};
        input.for_each_key_value([&](const auto &, const auto &value) { sum += *value; });
        output.set(sum);
    }
};

struct string_dictionary_sum_definition {
    In<TSD<hg::string, TS<i64>>> input;
    Out<TS<i64>> output;

    void evaluate() const {
        auto sum = i64{};
        input.for_each_key_value([&](const auto &, const auto &value) { sum += *value; });
        output.set(sum);
    }
};

struct nested_dictionary_sum_definition {
    In<TSD<i64, TSD<i64, TS<i64>>>> input;
    Out<TS<i64>> output;

    void evaluate() const {
        auto sum = i64{};
        input.for_each_value([&](const auto &inner) {
            inner.for_each_value([&](const auto &value) {
                if (value.valid()) {
                    sum += *value;
                }
            });
        });

        output.set(sum);
    }
};

struct set_record_size_definition {
    In<TSS<i64>> input;
    Out<TS<i64>> output;

    void evaluate() const {
        const auto buffer = hg::util::buffer::contiguous(128);
        auto writer = TimeSeriesTickWriter{buffer};
        if (writer.write(input, input.last_updated())) {
            output.set(static_cast<i64>(buffer.bytes().size()));
        }
    }
};

struct dictionary_record_size_definition {
    In<TSD<i64, TS<i64>>> input;
    Out<TS<i64>> output;

    void evaluate() const {
        const auto buffer = hg::util::buffer::contiguous(128);
        auto writer = TimeSeriesTickWriter{buffer};
        if (writer.write(input, input.last_updated())) {
            output.set(static_cast<i64>(buffer.bytes().size()));
        }
    }
};

template <typename SERIES> struct collection_size_definition {
    In<SERIES> input;
    Out<TS<i64>> output;

    void evaluate() const {
        if (input.valid()) {
            output.set(static_cast<i64>(input.size()));
        }
    }
};

class allocation_counter : public std::pmr::memory_resource {
  public:
    std::size_t allocations{};
    std::size_t deallocations{};

  private:
    void *do_allocate(std::size_t size, std::size_t alignment) override {
        ++allocations;
        return std::pmr::new_delete_resource()->allocate(size, alignment);
    }

    void do_deallocate(void *storage, std::size_t size, std::size_t alignment) override {
        ++deallocations;
        std::pmr::new_delete_resource()->deallocate(storage, size, alignment);
    }

    bool do_is_equal(const std::pmr::memory_resource &other) const noexcept override { return this == &other; }
};

allocation_counter retained_value_memory;

using ContextAction = std::function<void(EvaluationContext &)>;

struct ContextActionNode {
    Scalar<Opaque<ContextAction *>> action;
    In<TS<i64>> trigger;
    Out<TS<i64>> result;

    void evaluate(EvaluationContext *context) const {
        (**action)(*context);
        result.set(*trigger);
    }
};

struct queue_apply_result {
    bool applied;
    std::size_t pending_before;
    std::size_t pending_after;
};

template <typename Variable>
queue_apply_result apply_queue_literal(const Out<Variable> &output, const literal::TimeSeriesLiteral &value,
                                       QueueMode mode = QueueMode::standard) {
    auto buffer_writer_family = hg::util::concurrent_buffer_writer{512, 4};
    auto buffer = buffer_writer_family.current_block();
    auto writer = hg::details::QueueMessageWriter{buffer_writer_family, 1, output.runtime_type(), {}, mode};
    if (!writer.write(value)) {
        return {false, 0, 0};
    }

    auto message_reader = hg::util::concurrent_buffer_reader{buffer};
    const auto frame = message_reader.read<hg::details::QueueMessageHeader>();
    const auto body = message_reader.current_buffer().chunk(0, frame.size - sizeof(frame));
    auto tick_reader = hg::util::buffer_reader{body};
    const auto pending_before = tick_reader.readable().size();
    const auto applied = hg::details::QueueTickApply{tick_reader, mode}.apply(output.output_state());
    if (applied) {
        tick_reader.consume(tick_reader.readable().size());
        return {true, pending_before, 0};
    }

    const auto pending_after = tick_reader.readable().size();
    hg::details::TimeSeriesTickDiscard{tick_reader, TimeSeriesDispatch<TimeSeriesTickOperations>::instance(), mode,
                                      &TimeSeriesDispatch<TimeSeriesQueueOperations>::instance()}
        .apply(output.runtime_type().type());
    tick_reader.consume(tick_reader.readable().size());
    return {false, pending_before, pending_after};
}

template <typename T> void check_builtin_scalar_tick(const typename hg::scalar_storage_traits<T>::stored_type &value) {
    const auto time = MIN_DT + std::chrono::microseconds{1};
    const auto input_state = TimeSeriesState{time};
    const auto &runtime_type = hg::cpp_time_series_runtime_type<TS<T>>();
    const auto input = In<TS<T>>{TimeSeriesInputData{runtime_type, input_state, &value, true}};
    const auto buffer = hg::util::buffer::contiguous(256);
    auto writer = TimeSeriesTickWriter{buffer};

    REQUIRE(writer.write(input, time));

    const auto replay_time = time + std::chrono::microseconds{1};
    auto output_state = TimeSeriesState{};
    auto output_value = typename hg::scalar_storage_traits<T>::stored_type{};
    auto output_data = OutputState{runtime_type};
    output_data.bind(output_state, &output_value, replay_time);
    auto output = Out<TS<T>>{TimeSeriesOutputBinding{output_data}};
    auto reader = TimeSeriesTickReader{buffer, TS<T>::type()};

    REQUIRE(reader.replay(output));
    CHECK_FALSE(reader.has_next());
    CHECK(output.valid());
    CHECK(output.value() == hg::scalar_storage_traits<T>::read(value));
}

} // namespace

TEST_CASE("a scalar integer tick uses a nine-byte record", "[feature:time-series-storage][series:value][scalar:i64]") {
    const auto time = MIN_DT + std::chrono::microseconds{1};
    const auto last_updated = TimeSeriesState{time};
    const auto value = i64{42};
    const auto input =
        In<TS<i64>>{TimeSeriesInputData{hg::cpp_time_series_runtime_type<TS<i64>>(), last_updated, &value, true}};
    const auto buffer = hg::util::buffer::contiguous(32);
    auto writer = TimeSeriesTickWriter{buffer};

    REQUIRE(writer.write(input, time));
    CHECK(buffer.bytes().size() == 1 + sizeof(value));

    auto reader = TimeSeriesTickReader{buffer, TS<i64>::type()};
    CHECK(reader.discard());
    CHECK_FALSE(reader.has_next());
}

TEST_CASE("queue tick application accepts no-ops and leaves an effective tick pending",
          "[feature:time-series-storage][series:value][queue][transition:update]") {
    using Series = TS<i64, TimeSeriesGuarantee::deduplicated>;

    auto evaluation_time = MIN_DT + std::chrono::microseconds{1};
    const auto input_state = TimeSeriesState{evaluation_time};
    auto source_value = i64{5};
    const auto &runtime_type = hg::cpp_time_series_runtime_type<Series>();
    const auto buffer = hg::util::buffer::contiguous(64);
    auto writer = TimeSeriesTickWriter{buffer};
    const auto input = [&] { return In<Series>{TimeSeriesInputData{runtime_type, input_state, &source_value, true}}; };

    REQUIRE(writer.write(input(), evaluation_time));
    REQUIRE(writer.write(input(), evaluation_time));
    source_value = 7;
    REQUIRE(writer.write(input(), evaluation_time));
    REQUIRE(writer.write(input(), evaluation_time));
    source_value = 9;
    REQUIRE(writer.write(input(), evaluation_time));

    auto output_state = TimeSeriesState{};
    auto output_value = i64{};
    auto output = OutputState{runtime_type};
    output.bind(output_state, &output_value, evaluation_time);
    auto reader = hg::util::buffer_reader{buffer};
    auto apply = hg::details::QueueTickApply{reader, QueueMode::standard};

    REQUIRE(apply.apply(output));
    CHECK(output_value == 5);
    CHECK(output.last_updated() == evaluation_time);

    evaluation_time += std::chrono::microseconds{1};
    const auto last_updated_after_change = output.last_updated();
    REQUIRE(apply.apply(output));
    CHECK(output_value == 5);
    CHECK(output.last_updated() == last_updated_after_change);

    REQUIRE(apply.apply(output));
    CHECK(output_value == 7);
    CHECK(output.last_updated() == evaluation_time);

    const auto last_updated_after_effective_update = output.last_updated();
    REQUIRE(apply.apply(output));
    CHECK(output_value == 7);
    CHECK(output.last_updated() == last_updated_after_effective_update);

    const auto pending_size = reader.readable().size();
    CHECK_FALSE(apply.apply(output));
    CHECK(reader.readable().size() == pending_size);
    CHECK(output_value == 7);
    CHECK(output.last_updated() == last_updated_after_effective_update);

    evaluation_time += std::chrono::microseconds{1};
    REQUIRE(apply.apply(output));
    CHECK(output_value == 9);
    CHECK(output.last_updated() == evaluation_time);
    CHECK(reader.readable().empty());
}

TEST_CASE("queue tick application invalidates only untouched collection items",
          "[feature:time-series-storage][series:fixed-tsl][queue][transition:invalidation]") {
    const auto source = hg::node([](In<TS<bool>> initialize, Out<TSL<TS<i64>, 2>> output) {
        if (*initialize) {
            output[0].set(1);
            output[1].set(10);
        } else {
            output[0].invalidate();
        }
    });
    auto queue_applied = false;
    auto sibling_invalidated = false;

    const auto invalidate = hg::node<TS_T>([&](In<TS_T> input, Out<TS_T> output) {
        auto list = output.as<TSL<TS<i64>, 2>>();
        auto input_list = input.as<TSL<TS<i64>, 2>>();
        if (input_list.all_valid()) {
            list.copy(input_list);
            return;
        }

        list[0].invalidate();
        const auto buffer = hg::util::buffer::chain(32);
        auto writer = hg::util::buffer_writer{buffer};
        auto context = ScalarBufferWriteContext{writer};
        hg::details::TickHeader{hg::details::TickOperation::tick, false}.write(context);
        writer.commit();

        auto reader = hg::util::buffer_reader{buffer};
        queue_applied = hg::details::QueueTickApply{reader, QueueMode::standard}.apply(output.output_state());
        sibling_invalidated = !list[1].valid();
        if (!queue_applied) {
            list[1].set(-1);
        }
    });
    const auto observe =
        hg::node([](In<TSL<TS<i64>, 2>> input, Out<TS<bool>> output) { output.set(!input[1].valid()); });

    const auto graph = [&](hg::wp<TS<bool>> initialize) { return observe(invalidate(source(initialize))); };

    const auto actual = hg::run_graph(graph, std::array{true, false});
    CHECK(queue_applied);
    CHECK(sibling_invalidated);
    CHECK(actual.size() == 2);
}

TEST_CASE("queue tick application treats equal ordinary assignments as effective",
          "[feature:time-series-storage][series:value][queue][transition:update]") {
    const auto evaluation_time = MIN_DT + std::chrono::microseconds{1};
    const auto input_state = TimeSeriesState{evaluation_time};
    auto value = i64{5};
    const auto &runtime_type = hg::cpp_time_series_runtime_type<TS<i64>>();
    const auto buffer = hg::util::buffer::contiguous(64);
    auto writer = TimeSeriesTickWriter{buffer};
    const auto input = [&] { return In<TS<i64>>{TimeSeriesInputData{runtime_type, input_state, &value, true}}; };

    REQUIRE(writer.write(input(), evaluation_time));
    REQUIRE(writer.write(input(), evaluation_time));

    auto output_state = TimeSeriesState{};
    auto output_value = i64{};
    auto output = OutputState{runtime_type};
    output.bind(output_state, &output_value, evaluation_time);
    auto reader = hg::util::buffer_reader{buffer};
    auto apply = hg::details::QueueTickApply{reader, QueueMode::standard};

    REQUIRE(apply.apply(output));
    const auto pending_size = reader.readable().size();
    CHECK_FALSE(apply.apply(output));
    CHECK(reader.readable().size() == pending_size);
    CHECK(output_value == 5);
    CHECK(output.last_updated() == evaluation_time);
}

TEST_CASE("standard queue admission isolates TSD keys and rejects same-cycle tick-removal conflicts",
          "[evaluation][feature:test-graph][feature:time-series-storage][series:tsd][scalar:i64][queue]"
          "[shape:single-node][transition:update]") {
    auto different_key_admitted = false;

    const auto update_different_key = hg::node<TS_T>([&](In<TS<bool>>, Out<TS_T> output) {
        auto dictionary = output.as<TSD<i64, TS<i64>>>();
        dictionary[1].set(10);
        different_key_admitted = apply_queue_literal(output, literal::TimeSeriesLiteral{{2, 20}}).applied;
    });

    const auto sum = hg::node<dictionary_sum_definition>();

    const auto different_key_graph = [&](hg::wp<TS<bool>> input) {
        return sum(update_different_key[hg::type<TSD<i64, TS<i64>>>](input));
    };
    const auto different_key_result = hg::run_graph(different_key_graph, std::array{true});
    CHECK(different_key_admitted);
    CHECK(different_key_result.equals({30}));

    auto same_cycle_tick_conflicted = false;
    auto same_cycle_tick_pending = false;

    const auto separate_cycles = hg::node<TS_T>([&](In<TS<i64>> command, Out<TS_T> output) {
        auto dictionary = output.as<TSD<i64, TS<i64>>>();
        if (*command == 0) {
            dictionary[1].set(10);
            return;
        }
        if (*command == 1) {
            dictionary.erase(1);
            const auto result = apply_queue_literal(output, literal::TimeSeriesLiteral{{1, 20}});
            same_cycle_tick_conflicted = !result.applied;
            same_cycle_tick_pending = result.pending_before == result.pending_after;
            return;
        }

        dictionary[1].set(30);
        const auto result = apply_queue_literal(output, literal::TimeSeriesLiteral{{1, literal::REMOVE}});
        same_cycle_tick_conflicted = same_cycle_tick_conflicted && !result.applied;
        same_cycle_tick_pending = same_cycle_tick_pending && result.pending_before == result.pending_after;
    });

    const auto separate_cycles_graph = [&](hg::wp<TS<i64>> command) {
        return sum(separate_cycles[hg::type<TSD<i64, TS<i64>>>](command));
    };
    const auto separate_cycles_result = hg::run_graph(separate_cycles_graph, std::array{0, 1, 2});
    CHECK(same_cycle_tick_conflicted);
    CHECK(same_cycle_tick_pending);
    CHECK(separate_cycles_result.equals({10, 0, 30}));
}

TEST_CASE("standard queue admission accepts independent nested TSD leaves and checks whole messages",
          "[evaluation][feature:test-graph][feature:time-series-storage][series:tsd][scalar:i64][queue]"
          "[shape:single-node][transition:update]") {
    auto nested_key_admitted = false;

    const auto update_nested_key = hg::node<TS_T>([&](In<TS<bool>>, Out<TS_T> output) {
        auto dictionary = output.as<TSD<i64, TSD<i64, TS<i64>>>>();
        dictionary[1][1].set(10);
        nested_key_admitted = apply_queue_literal(output, literal::TimeSeriesLiteral{{1, {{2, 20}}}}).applied;
    });

    const auto nested_sum = hg::node<nested_dictionary_sum_definition>();

    const auto nested_graph = [&](hg::wp<TS<bool>> input) {
        return nested_sum(update_nested_key[hg::type<TSD<i64, TSD<i64, TS<i64>>>>](input));
    };
    const auto nested_result = hg::run_graph(nested_graph, std::array{true});
    CHECK(nested_key_admitted);
    CHECK(nested_result.equals({30}));

    auto whole_message_pending = false;

    const auto reject_whole_message = hg::node<TS_T>([&](In<TS<bool>>, Out<TS_T> output) {
        auto dictionary = output.as<TSD<i64, TS<i64>>>();
        dictionary[1].set(10);
        const auto result = apply_queue_literal(output, literal::TimeSeriesLiteral{{2, 20}, {1, 21}});
        whole_message_pending = !result.applied && result.pending_before == result.pending_after;
    });

    const auto sum = hg::node<dictionary_sum_definition>();

    const auto atomic_graph = [&](hg::wp<TS<bool>> input) {
        return sum(reject_whole_message[hg::type<TSD<i64, TS<i64>>>](input));
    };
    const auto atomic_result = hg::run_graph(atomic_graph, std::array{true});
    CHECK(whole_message_pending);
    CHECK(atomic_result.equals({10}));
}

TEST_CASE("queue messages replay count TSW values nested in TSD",
          "[evaluation][feature:time-series-storage][series:tsd][series:tsw][queue][transition:addition]") {
    using Dictionary = TSD<i64, TSW<i64, 2>>;

    auto nested_window_admitted = true;
    const auto update = hg::node<TS_T>([&](In<TS<i64>> command, Out<TS_T> output) {
        nested_window_admitted =
            apply_queue_literal(output, literal::TimeSeriesLiteral{{1, *command}}).applied && nested_window_admitted;
    });

    const auto sum = hg::node([](In<Dictionary> dictionary) {
        auto total = i64{};
        if (dictionary.contains(1)) {
            dictionary[1].for_each_value([&](Scalar<i64> value) { total += *value; });
        }
        return total;
    });

    const auto graph = [&](hg::wp<TS<i64>> command) { return sum(update[hg::type<Dictionary>](command)); };
    const auto actual = hg::run_graph(graph, std::array<i64, 3>{10, 20, 30});

    CHECK(nested_window_admitted);
    CHECK(actual.equals({10, 30, 50}));
}

TEST_CASE("standard queue replay keeps ordered repeated TSD keys and ignores missing-key removal",
          "[evaluation][feature:test-graph][feature:time-series-storage][series:tsd][scalar:i64][queue]"
          "[shape:single-node][transition:update]") {
    auto repeated_key_admitted = false;

    const auto apply_repeated_key = hg::node<TS_T>([&](In<TS<bool>>, Out<TS_T> output) {
        const auto result = apply_queue_literal(
            output, literal::TimeSeriesLiteral{{1, 10}, {1, literal::REMOVE}, {1, 11}});
        repeated_key_admitted = result.applied && result.pending_after == 0;
    });

    const auto sum = hg::node<dictionary_sum_definition>();

    const auto repeated_graph = [&](hg::wp<TS<bool>> input) {
        return sum(apply_repeated_key[hg::type<TSD<i64, TS<i64>>>](input));
    };
    const auto repeated_result = hg::run_graph(repeated_graph, std::array{true});
    CHECK(repeated_key_admitted);
    CHECK(repeated_result.equals({11}));

    auto missing_removal_admitted = false;

    const auto remove_missing_key = hg::node<TS_T>([&](In<TS<bool>>, Out<TS_T> output) {
        output.as<TSD<i64, TS<i64>>>().clear();
        missing_removal_admitted =
            apply_queue_literal(output, literal::TimeSeriesLiteral{{8, literal::REMOVE}}).applied;
    });

    const auto missing_key_graph = [&](hg::wp<TS<bool>> input) {
        return sum(remove_missing_key[hg::type<TSD<i64, TS<i64>>>](input));
    };
    const auto missing_key_result = hg::run_graph(missing_key_graph, std::array{true});
    CHECK(missing_removal_admitted);
    CHECK(missing_key_result.equals({0}));
}

TEST_CASE("standard queue admission applies TSS no-ops and leaves a same-cycle update pending",
          "[evaluation][feature:test-graph][feature:time-series-storage][series:tss][scalar:i64][queue]"
          "[shape:single-node][transition:addition][transition:removal]") {
    auto no_ops_admitted = false;
    auto no_ops_preserved_time = false;
    auto effective_update_admitted = false;
    auto same_cycle_no_ops_admitted = false;
    auto effective_update_pending = false;

    const auto update = hg::node<TS_T>([&](In<TS<i64>> command, Out<TS_T> output) {
        auto set = output.as<TSS<i64>>();
        if (*command == 0) {
            set.insert(1);
            return;
        }

        const auto previous_time = output.last_updated();
        const auto existing_key = apply_queue_literal(output, literal::TimeSeriesLiteral{1});
        const auto absent_key = apply_queue_literal(output, literal::TimeSeriesLiteral{literal::REMOVED(99)});
        no_ops_admitted = existing_key.applied && absent_key.applied;
        no_ops_preserved_time = output.last_updated() == previous_time;

        const auto added_key = apply_queue_literal(output, literal::TimeSeriesLiteral{2});
        effective_update_admitted = added_key.applied && added_key.pending_after == 0;

        const auto existing_key_after_update = apply_queue_literal(output, literal::TimeSeriesLiteral{2});
        const auto absent_key_after_update =
            apply_queue_literal(output, literal::TimeSeriesLiteral{literal::REMOVED(99)});
        same_cycle_no_ops_admitted = existing_key_after_update.applied && absent_key_after_update.applied;

        const auto new_key = apply_queue_literal(output, literal::TimeSeriesLiteral{3});
        effective_update_pending = !new_key.applied && new_key.pending_before == new_key.pending_after;
    });

    const auto sum = hg::node<set_sum_definition>();

    const auto graph = [&](hg::wp<TS<i64>> command) { return sum(update[hg::type<TSS<i64>>](command)); };
    const auto actual = hg::run_graph(graph, std::array<i64, 2>{0, 1});

    CHECK(no_ops_admitted);
    CHECK(no_ops_preserved_time);
    CHECK(effective_update_admitted);
    CHECK(same_cycle_no_ops_admitted);
    CHECK(effective_update_pending);
    CHECK(actual.equals({1, 3}));
}

TEST_CASE("standard queue invalidation conflicts with a same-cycle empty TSS publication",
          "[evaluation][feature:time-series-storage][series:tss][queue][validity]"
          "[transition:invalidation]") {
    auto same_cycle_invalidation_conflicted = false;
    auto later_invalidation_admitted = false;
    auto repeated_invalidation_admitted = false;

    const auto update = hg::node<TS_T>([&](In<TS<i64>> command, Out<TS_T> output) {
        if (*command == 0) {
            output.as<TSS<i64>>().clear();
            const auto result = apply_queue_literal(output, literal::INVALID);
            same_cycle_invalidation_conflicted = !result.applied && result.pending_before == result.pending_after;
            return;
        }

        const auto result = apply_queue_literal(output, literal::INVALID);
        if (*command == 1) {
            later_invalidation_admitted = result.applied;
        } else {
            repeated_invalidation_admitted = result.applied;
        }
    });

    const auto graph = [&](hg::wp<TS<i64>> command) { return update[hg::type<TSS<i64>>](command); };
    (void)hg::run_graph(graph, std::array<i64, 3>{0, 1, 2});

    CHECK(same_cycle_invalidation_conflicted);
    CHECK(later_invalidation_admitted);
    CHECK(repeated_invalidation_admitted);
}

TEST_CASE("standard queue TSD invalidation conflicts with a same-cycle empty publication and revalidation",
          "[evaluation][feature:time-series-storage][series:tsd][queue][validity]"
          "[transition:invalidation][transition:revalidation]") {
    auto same_cycle_invalidation_conflicted = false;
    auto later_invalidation_admitted = false;
    auto same_cycle_empty_revalidation_waited = false;
    auto repeated_invalidation_admitted = false;

    const auto update = hg::node<TS_T>([&](In<TS<i64>> command, Out<TS_T> output) {
        if (*command == 0) {
            output.as<TSD<i64, TS<i64>>>().clear();
            const auto result = apply_queue_literal(output, literal::INVALID);
            same_cycle_invalidation_conflicted = !result.applied && result.pending_before == result.pending_after;
            return;
        }

        const auto invalidation = apply_queue_literal(output, literal::INVALID);
        if (*command == 1) {
            later_invalidation_admitted = invalidation.applied;
            const auto revalidation = apply_queue_literal(output, literal::TimeSeriesLiteral{});
            same_cycle_empty_revalidation_waited =
                !revalidation.applied && revalidation.pending_before == revalidation.pending_after;
            return;
        }

        repeated_invalidation_admitted = invalidation.applied;
    });

    const auto graph = [&](hg::wp<TS<i64>> command) { return update[hg::type<TSD<i64, TS<i64>>>](command); };
    (void)hg::run_graph(graph, std::array<i64, 3>{0, 1, 2});

    CHECK(same_cycle_invalidation_conflicted);
    CHECK(later_invalidation_admitted);
    CHECK(same_cycle_empty_revalidation_waited);
    CHECK(repeated_invalidation_admitted);
}

TEST_CASE("queue messages apply sparse TSL membership deltas",
          "[evaluation][feature:time-series-storage][series:sparse-tsl][queue][validity]"
          "[transition:addition][transition:update][transition:removal][transition:invalidation]"
          "[transition:revalidation]") {
    auto all_messages_applied = true;
    const auto update = hg::node<TS_T>([&](In<TS<i64>> command, Out<TS_T> output) {
        const auto apply = [&](const literal::TimeSeriesLiteral &value) {
            all_messages_applied = apply_queue_literal(output, value).applied && all_messages_applied;
        };
        if (*command == 0) {
            apply({{100, 10}, {5, literal::INVALID}});
        } else if (*command == 1) {
            apply({{100, 20}, {5, literal::REMOVE}});
        } else if (*command == 2) {
            apply(literal::INVALID);
        } else {
            apply({});
        }
    });
    const auto observe = hg::node([](In<TSL<TS<i64>>, optional> input, Out<TS<i64>> output) {
        if (!input.valid()) {
            output.set(-1);
            return;
        }
        auto sum = i64{};
        input.for_each_value([&](const auto &item) {
            if (item.valid()) {
                sum += *item;
            }
        });
        output.set(static_cast<i64>(input.size()) * 100 + sum);
    });
    const auto graph = [&](hg::wp<TS<i64>> command) {
        return observe(update[hg::type<TSL<TS<i64>>>](command));
    };

    CHECK(hg::run_graph(graph, std::array<i64, 4>{0, 1, 2, 3}).equals({210, 120, -1, 0}));
    CHECK(all_messages_applied);
}

TEST_CASE("queue messages append and clear count TSW history",
          "[evaluation][feature:time-series-storage][series:tsw][queue][scalar:i64]"
          "[transition:addition][transition:removal]") {
    auto same_cycle_append_conflicted = false;
    auto append_admitted = false;
    auto eviction_admitted = false;
    auto clear_and_append_admitted = false;
    auto clear_admitted = false;

    const auto update = hg::node<TS_T>([&](In<TS<i64>> command, Out<TS_T> output) {
        auto window = output.as<TSW<i64, 2>>();
        if (*command == 0) {
            const auto value = i64{5};
            window.push(Scalar<i64>::from(value));
            same_cycle_append_conflicted =
                !apply_queue_literal(window, literal::TimeSeriesLiteral(i64{10})).applied;
            return;
        }

        if (*command == 1) {
            append_admitted = apply_queue_literal(window, literal::TimeSeriesLiteral(i64{20})).applied;
        } else if (*command == 2) {
            eviction_admitted = apply_queue_literal(window, literal::TimeSeriesLiteral(i64{30})).applied;
        } else if (*command == 3) {
            clear_and_append_admitted =
                apply_queue_literal(window, literal::TimeSeriesLiteral(literal::CLEAR(i64{40}))).applied;
        } else {
            clear_admitted = apply_queue_literal(window, literal::TimeSeriesLiteral(literal::CLEAR)).applied;
        }
    });
    const auto sum = hg::node([](In<TSW<i64, 2>> window) {
        auto total = i64{};
        window.for_each_value([&](Scalar<i64> value) { total += *value; });
        return total;
    });

    const auto graph = [&](hg::wp<TS<i64>> command) { return sum(update[hg::type<TSW<i64, 2>>](command)); };
    const auto actual = hg::run_graph(graph, std::array<i64, 5>{0, 1, 2, 3, 4});

    CHECK(same_cycle_append_conflicted);
    CHECK(append_admitted);
    CHECK(eviction_admitted);
    CHECK(clear_and_append_admitted);
    CHECK(clear_admitted);
    CHECK(actual.equals({5, 25, 50, 40, 0}));
}

TEST_CASE("queue replay transfers an owned scalar into count TSW history",
          "[feature:time-series-storage][series:tsw][scalar:string][queue][lifetime]") {
    using Window = TSW<hg::string, 2>;
    retained_value_memory.allocations = 0;
    retained_value_memory.deallocations = 0;

    auto memory = hg::allocator{retained_value_memory};
    const auto &runtime_type = hg::cpp_time_series_runtime_type<Window>();
    {
        auto buffer_writer_family = hg::util::concurrent_buffer_writer{256, 4};
        auto buffer = buffer_writer_family.current_block();
        auto *allocation_owner = hg::details::ScalarAllocationPool::create(memory);
        auto release_allocation_owner = hg::util::scope_exit{[&]() noexcept { allocation_owner->release(); }};
        const auto allocation_context =
            hg::details::ScalarAllocationContext{memory, *allocation_owner, &buffer, 0};

        auto *output_storage = memory.allocate_bytes(runtime_type.value_size(), runtime_type.value_alignment());
        runtime_type.construct_runtime_value(output_storage, memory);
        auto destroy_output = hg::util::scope_exit{[&]() noexcept {
            runtime_type.destroy_value(output_storage, memory);
            memory.deallocate_bytes(output_storage, runtime_type.value_size(), runtime_type.value_alignment());
        }};

        auto output_time = TimeSeriesState{};
        auto output_state = OutputState{runtime_type};
        const auto &window_runtime = static_cast<const TimeSeriesWindowRuntimeType &>(runtime_type);
        auto evaluation_time = MIN_DT + std::chrono::microseconds{1};
        output_state.bind(output_time, output_storage, evaluation_time);
        window_runtime.push(output_state, ScalarValue<>{ScalarValue<hg::string>{"existing value", memory}});

        evaluation_time += std::chrono::microseconds{1};
        output_state.bind(output_time, output_storage, evaluation_time);
        window_runtime.clear(output_state);

        evaluation_time += std::chrono::microseconds{1};
        output_state.bind(output_time, output_storage, evaluation_time);
        auto writer = hg::details::QueueMessageWriter{buffer_writer_family, 27, runtime_type, memory};
        REQUIRE(writer.write(literal::TimeSeriesLiteral(literal::CLEAR("a queued string with owned storage"))));

        auto message_reader = hg::util::concurrent_buffer_reader{buffer};
        const auto frame = message_reader.read<hg::details::QueueMessageHeader>();
        CHECK(frame.target == 27);
        const auto body = message_reader.current_buffer().chunk(0, frame.size - sizeof(frame));
        auto tick_reader = hg::util::buffer_reader{body};
        const auto allocations_before_replay = retained_value_memory.allocations;

        REQUIRE(hg::details::QueueTickApply{tick_reader, QueueMode::standard}.apply(output_state));
        const auto padding = tick_reader.readable();
        CHECK(padding.size() < alignof(hg::details::QueueMessageHeader));
        CHECK(std::all_of(padding.begin(), padding.end(), [](std::byte value) { return value == std::byte{}; }));
        CHECK(retained_value_memory.allocations == allocations_before_replay);

        const auto input = In<Window>{TimeSeriesInputData{runtime_type, output_time, output_storage, true}};
        REQUIRE(input.size() == 1);
        CHECK(input[0].value() == "a queued string with owned storage");

        destroy_output.release();
        runtime_type.destroy_value(output_storage, memory);
        memory.deallocate_bytes(output_storage, runtime_type.value_size(), runtime_type.value_alignment());
    }

    CHECK(retained_value_memory.allocations == retained_value_memory.deallocations);
}

TEST_CASE("queue messages cannot materialize duration TSW history",
          "[feature:time-series-storage][series:tsw][queue][scalar:i64]") {
    using DurationWindow = TSW<i64, std::chrono::seconds{10}>;
    auto buffer_writer_family = hg::util::concurrent_buffer_writer{128, 8};
    auto buffer = buffer_writer_family.current_block();
    const auto &runtime_type = hg::cpp_time_series_runtime_type<DurationWindow>();

    CHECK_THROWS_AS((hg::details::QueueMessageWriter{buffer_writer_family, 1, runtime_type}), std::invalid_argument);
}

TEST_CASE("sparse queue admission tracks invalid members and same-cycle membership changes",
          "[evaluation][feature:time-series-storage][series:sparse-tsl][queue][validity]"
          "[transition:addition][transition:update][transition:removal]") {
    auto first_invalid_member_applied = false;
    auto repeated_invalid_member_applied = false;
    auto same_cycle_readdition_pending = false;
    auto same_cycle_update_removal_pending = false;
    const auto update = hg::node<TS_T>([&](In<TS<i64>> command, Out<TS_T> output) {
        auto list = output.as<TSL<TS<i64>>>();
        if (*command == 0) {
            first_invalid_member_applied = apply_queue_literal(output, {{100, literal::INVALID}}).applied;
            repeated_invalid_member_applied = apply_queue_literal(output, {{100, literal::INVALID}}).applied;
            return;
        }
        if (*command == 1) {
            (void)list.erase(100);
            const auto result = apply_queue_literal(output, {{100, 10}});
            same_cycle_readdition_pending = !result.applied && result.pending_before == result.pending_after;
            return;
        }

        list[100].set(20);
        const auto result = apply_queue_literal(output, {{100, literal::REMOVE}});
        same_cycle_update_removal_pending = !result.applied && result.pending_before == result.pending_after;
    });
    const auto graph = [&](hg::wp<TS<i64>> command) { return update[hg::type<TSL<TS<i64>>>](command); };

    (void)hg::run_graph(graph, std::array<i64, 3>{0, 1, 2});

    CHECK(first_invalid_member_applied);
    CHECK(repeated_invalid_member_applied);
    CHECK(same_cycle_readdition_pending);
    CHECK(same_cycle_update_removal_pending);
}

TEST_CASE("sparse queue admission preserves invalidation and revalidation conflicts",
          "[evaluation][feature:time-series-storage][series:sparse-tsl][queue][validity]"
          "[transition:invalidation][transition:revalidation]") {
    auto same_cycle_invalidation_pending = false;
    auto later_invalidation_applied = false;
    auto same_cycle_revalidation_pending = false;
    auto repeated_invalidation_applied = false;
    const auto update = hg::node<TS_T>([&](In<TS<i64>> command, Out<TS_T> output) {
        if (*command == 0) {
            output.as<TSL<TS<i64>>>().clear();
            const auto result = apply_queue_literal(output, literal::INVALID);
            same_cycle_invalidation_pending = !result.applied && result.pending_before == result.pending_after;
            return;
        }
        const auto invalidation = apply_queue_literal(output, literal::INVALID);
        if (*command == 1) {
            later_invalidation_applied = invalidation.applied;
            const auto revalidation = apply_queue_literal(output, {});
            same_cycle_revalidation_pending = !revalidation.applied &&
                                              revalidation.pending_before == revalidation.pending_after;
            return;
        }
        repeated_invalidation_applied = invalidation.applied;
    });
    const auto graph = [&](hg::wp<TS<i64>> command) { return update[hg::type<TSL<TS<i64>>>](command); };

    (void)hg::run_graph(graph, std::array<i64, 3>{0, 1, 2});

    CHECK(same_cycle_invalidation_pending);
    CHECK(later_invalidation_applied);
    CHECK(same_cycle_revalidation_pending);
    CHECK(repeated_invalidation_applied);
}

TEST_CASE("eliding queue messages replay sparse TSL additions and removals",
          "[evaluation][feature:time-series-storage][series:sparse-tsl][queue][transition:addition]"
          "[transition:removal]") {
    const auto update = hg::node<TS_T>([](In<TS<i64>> command, Out<TS_T> output) {
        if (*command == 0) {
            (void)apply_queue_literal(output, {{100, 10}}, QueueMode::elide);
        } else {
            (void)apply_queue_literal(output, {{100, literal::REMOVE}}, QueueMode::elide);
        }
    });
    const auto observe = hg::node([](In<TSL<TS<i64>>, optional> input, Out<TS<i64>> output) {
        auto sum = i64{};
        input.for_each_value([&](const auto &item) {
            if (item.valid()) {
                sum += *item;
            }
        });
        output.set(sum);
    });
    const auto graph = [&](hg::wp<TS<i64>> command) {
        return observe(update[hg::type<TSL<TS<i64>>>](command));
    };

    CHECK(hg::run_graph(graph, std::array<i64, 2>{0, 1}).equals({10, 0}));
}

TEST_CASE("a pending TSD message retries with its encoded owning key",
          "[evaluation][feature:test-graph][feature:time-series-storage][series:tsd][scalar:string][queue]"
          "[shape:single-node][transition:update]") {
    queue_string_key_retry_definition::first_attempt_pending = false;
    queue_string_key_retry_definition::retry_applied = false;
    queue_string_key_retry_definition::retry_consumed = false;

    const auto retry = hg::node<TS_T, queue_string_key_retry_definition>();

    const auto sum = hg::node<string_dictionary_sum_definition>();

    const auto graph = [&](hg::wp<TS<i64>> command) { return sum(retry[hg::type<TSD<hg::string, TS<i64>>>](command)); };
    const auto actual = hg::run_graph(graph, std::array<i64, 3>{0, 1, 2});

    CHECK(queue_string_key_retry_definition::first_attempt_pending);
    CHECK(queue_string_key_retry_definition::retry_applied);
    CHECK(queue_string_key_retry_definition::retry_consumed);
    CHECK(actual.equals({10, 11, 20}));
}

TEST_CASE("eliding queue replay preserves a same-cycle validity transition",
          "[evaluation][feature:time-series-storage][feature:validity][series:value][scalar:i64][queue]"
          "[transition:invalidation][transition:revalidation]") {
    const auto evaluation_time = MIN_DT + std::chrono::microseconds{1};
    auto input_state = TimeSeriesState{evaluation_time};
    auto value = i64{5};
    const auto &runtime_type = hg::cpp_time_series_runtime_type<TS<i64, TimeSeriesGuarantee::deduplicated>>();
    const auto buffer = hg::util::buffer::contiguous(128);
    auto writer = TimeSeriesTickWriter{buffer};
    const auto input = [&] {
        return In<TS<i64, TimeSeriesGuarantee::deduplicated>>{
            TimeSeriesInputData{runtime_type, input_state, &value, true}};
    };

    REQUIRE(writer.write(input(), evaluation_time));
    REQUIRE(writer.write(input(), evaluation_time));
    value = 7;
    REQUIRE(writer.write(input(), evaluation_time));

    auto output_state = TimeSeriesState{};
    auto output_value = i64{};
    auto output = OutputState{runtime_type};
    output.bind(output_state, &output_value, evaluation_time);
    auto reader = hg::util::buffer_reader{buffer};
    auto apply = hg::details::QueueTickApply{reader, QueueMode::elide};

    REQUIRE(apply.apply(output));
    REQUIRE(apply.apply(output));
    REQUIRE(apply.apply(output));
    CHECK(output_value == 7);
    CHECK(output.last_updated() == evaluation_time);
    CHECK(output.mutable_last_updated().became_valid());
    CHECK(reader.readable().empty());
}

TEST_CASE("built-in scalar ticks replay through their typed storage",
          "[feature:time-series-storage][series:value][scalar:generic][transition:update]") {
    check_builtin_scalar_tick<hg::byte>(hg::byte{0x2a});
    check_builtin_scalar_tick<bool>(true);
    check_builtin_scalar_tick<i64>(42);
    check_builtin_scalar_tick<double>(42.5);
    check_builtin_scalar_tick<hg::date_time_t>(MIN_DT + std::chrono::microseconds{42});
    check_builtin_scalar_tick<hg::timedelta_t>(hg::timedelta_t{42});
    check_builtin_scalar_tick<hg::symbol>(hg::symbol{"value"});
}

TEST_CASE("a string tick keeps its text after the source value is released",
          "[feature:time-series-storage][series:value][scalar:string][transition:update]") {
    const auto time = MIN_DT + std::chrono::microseconds{1};
    const auto input_state = TimeSeriesState{time};
    const auto &runtime_type = hg::cpp_time_series_runtime_type<TS<hg::string>>();
    const auto &scalar_runtime_type = hg::cpp_scalar_runtime_type<hg::string>();
    const auto buffer = hg::util::buffer::contiguous(128);
    auto writer = TimeSeriesTickWriter{buffer};

    {
        auto source = ScalarValue<hg::string>{"value"};
        auto *stored = hg::details::StringStorage::from(hg::details::scalar_data(source.view()));
        const auto input = In<TS<hg::string>>{TimeSeriesInputData{runtime_type, input_state, &stored, true}};
        REQUIRE(writer.write(input, time));
    }

    auto output_state = TimeSeriesState{};
    auto *output_value = static_cast<hg::details::StringStorage *>(nullptr);
    auto output_data = OutputState{runtime_type};
    const auto evaluation_time = time + std::chrono::microseconds{1};
    output_data.bind(output_state, &output_value, evaluation_time);
    auto output = Out<TS<hg::string>>{TimeSeriesOutputBinding{output_data}};
    auto reader = TimeSeriesTickReader{buffer, TS<hg::string>::type()};

    REQUIRE(reader.replay(output));
    CHECK(output.valid());
    CHECK(output.value() == "value");
    CHECK_FALSE(reader.has_next());

    auto memory = hg::allocator{};
    scalar_runtime_type.destroy(&output_value, memory);
}

TEST_CASE("discarding a scalar tick consumes a chain record across blocks",
          "[feature:time-series-storage][series:value][scalar:i64][transition:update]") {
    const auto time = MIN_DT + std::chrono::microseconds{1};
    auto state = TimeSeriesState{};
    state.publish(time);
    const auto value = i64{42};
    const auto input =
        In<TS<i64>>{TimeSeriesInputData{hg::cpp_time_series_runtime_type<TS<i64>>(), state, &value, true}};
    const auto buffer = hg::util::buffer::chain(3);
    auto writer = TimeSeriesTickWriter{buffer};

    REQUIRE(writer.write(input, time));
    auto reader = TimeSeriesTickReader{buffer, TS<i64>::type()};

    CHECK(reader.discard());
    CHECK_FALSE(reader.has_next());
}

TEST_CASE("discarding a collection tick consumes keys across chain blocks",
          "[evaluation][feature:test-graph][feature:time-series-storage][series:tss][scalar:i64]"
          "[shape:chain][transition:addition]") {
    const auto discard_record = hg::node([](In<TSS<i64>> input, Out<TS<bool>> output) {
        const auto buffer = hg::util::buffer::chain(3);
        auto writer = TimeSeriesTickWriter{buffer};
        if (!writer.write(input, input.last_updated())) {
            return;
        }

        auto reader = TimeSeriesTickReader{buffer, TSS<i64>::type()};
        output.set(reader.discard());
    });

    const auto graph = [&](hg::wp<TSS<i64>> input) { return discard_record(input); };

    const auto actual = hg::run_graph(graph, {{42}});

    CHECK(actual.equals({true}));
}

TEST_CASE("a set tick stores only added and removed keys",
          "[feature:time-series-storage][series:tss][scalar:i64][transition:update]") {
    const auto measure_set = hg::node<set_record_size_definition>();

    const auto set_graph = [&](hg::wp<TSS<i64>> input) { return measure_set(input); };
    const auto set_sizes = hg::run_graph(set_graph, {{1}, {literal::REMOVED(1), 2}});

    CHECK(set_sizes.equals({11, 20}));
}

TEST_CASE("a dictionary tick stores only its added or modified item",
          "[feature:time-series-storage][series:tsd][scalar:i64][transition:update]") {
    const auto measure_dictionary = hg::node<dictionary_record_size_definition>();

    const auto dictionary_graph = [&](hg::wp<TSD<i64, TS<i64>>> input) { return measure_dictionary(input); };
    const auto dictionary_sizes = hg::run_graph(dictionary_graph, {{{1, 1}}, {{1, 2}}});

    CHECK(dictionary_sizes.equals({19, 19}));
}

TEST_CASE("an empty TSS tick contains a terminator", "[feature:time-series-storage][series:tss][scalar:i64]") {
    const auto measure_set = hg::node([](In<TSS<i64>> input, Out<TS<i64>> output) {
        const auto buffer = hg::util::buffer::contiguous(16);
        auto writer = TimeSeriesTickWriter{buffer};
        if (!writer.write(input, input.last_updated())) {
            return;
        }

        auto reader = TimeSeriesTickReader{buffer, TSS<i64>::type()};
        output.set(reader.discard() && !reader.has_next() ? static_cast<i64>(buffer.bytes().size()) : -1);
    });

    const auto set_graph = [&](hg::wp<TSS<i64>> input) { return measure_set(input); };

    CHECK(hg::run_graph(set_graph, {{}}).equals({2}));
}

TEST_CASE("an empty TSD tick contains a terminator", "[feature:time-series-storage][series:tsd][scalar:i64]") {
    const auto measure_dictionary = hg::node([](In<TSD<i64, TS<i64>>> input, Out<TS<i64>> output) {
        const auto buffer = hg::util::buffer::contiguous(16);
        auto writer = TimeSeriesTickWriter{buffer};
        if (!writer.write(input, input.last_updated())) {
            return;
        }

        auto reader = TimeSeriesTickReader{buffer, TSD<i64, TS<i64>>::type()};
        output.set(reader.discard() && !reader.has_next() ? static_cast<i64>(buffer.bytes().size()) : -1);
    });

    const auto dictionary_graph = [&](hg::wp<TSD<i64, TS<i64>>> input) { return measure_dictionary(input); };

    CHECK(hg::run_graph(dictionary_graph, {{}}).equals({2}));
}

TEST_CASE("a node delays the first valid empty TSS tick by one evaluation cycle",
          "[evaluation][feature:test-graph][feature:time-series-storage][feature:timed-scheduling]"
          "[series:tss][scalar:i64][shape:chain][transition:first-tick]") {
    const auto delay = hg::node<one_tick_delay_definition<TSS<i64>>>();

    const auto size = hg::node<collection_size_definition<TSS<i64>>>();

    const auto graph = [&](hg::wp<TSS<i64>> input) { return size(delay(input)); };

    const auto actual = hg::run_graph(graph, {{}});

    CHECK(actual.equals({std::nullopt, 0}));
}

TEST_CASE("a node delays the first valid empty TSD tick by one evaluation cycle",
          "[evaluation][feature:test-graph][feature:time-series-storage][feature:timed-scheduling]"
          "[series:tsd][scalar:i64][shape:chain][transition:first-tick]") {
    const auto delay = hg::node<one_tick_delay_definition<TSD<i64, TS<i64>>>>();

    const auto size = hg::node<collection_size_definition<TSD<i64, TS<i64>>>>();

    const auto graph = [&](hg::wp<TSD<i64, TS<i64>>> input) { return size(delay(input)); };

    const auto actual = hg::run_graph(graph, {{}});

    CHECK(actual.equals({std::nullopt, 0}));
}

TEST_CASE("a node delays a new TSD key with an invalid TSS child",
          "[evaluation][feature:test-graph][feature:time-series-storage][feature:timed-scheduling]"
          "[series:tsd][scalar:i64][shape:chain][transition:addition]") {
    const auto add_key = hg::node([](In<TS<i64>> trigger, Out<TSD<i64, TSS<i64>>> output) {
        if (trigger.modified()) {
            (void)output[1];
        }
    });

    const auto delay = hg::node<one_tick_delay_definition<TSD<i64, TSS<i64>>>>();

    const auto observe_child = hg::node([](In<TSD<i64, TSS<i64>>> input, Out<TS<i64>> output) {
        if (input.valid()) {
            output.set(input.contains(1) && !input[1].valid() ? 1 : 0);
        }
    });

    const auto graph = [&](hg::wp<TS<i64>> input) { return observe_child(delay(add_key(input))); };

    const auto actual = hg::run_graph(graph, std::array<i64, 1>{1});

    CHECK(actual.equals({std::nullopt, 1}));
}

TEST_CASE("a node delays a new TSD key with an invalid TSD child",
          "[evaluation][feature:test-graph][feature:time-series-storage][feature:timed-scheduling]"
          "[series:tsd][scalar:i64][shape:chain][transition:addition]") {
    const auto add_key = hg::node([](In<TS<i64>> trigger, Out<TSD<i64, TSD<i64, TS<i64>>>> output) {
        if (trigger.modified()) {
            (void)output[1];
        }
    });

    const auto delay = hg::node<one_tick_delay_definition<TSD<i64, TSD<i64, TS<i64>>>>>();

    const auto observe_child = hg::node([](In<TSD<i64, TSD<i64, TS<i64>>>> input, Out<TS<i64>> output) {
        if (input.valid()) {
            output.set(input.contains(1) && !input[1].valid() ? 1 : 0);
        }
    });

    const auto graph = [&](hg::wp<TS<i64>> input) { return observe_child(delay(add_key(input))); };

    const auto actual = hg::run_graph(graph, std::array<i64, 1>{1});

    CHECK(actual.equals({std::nullopt, 1}));
}

TEST_CASE("a node delays time series invalidation and revalidation by one evaluation cycle",
          "[evaluation][feature:test-graph][feature:time-series-storage][feature:timed-scheduling]"
          "[feature:validity][series:value][scalar:i64][shape:chain]"
          "[transition:invalidation][transition:revalidation]") {
    const auto invalidate_on_zero = hg::node([](In<TS<i64>> input, Out<TS<i64>> output) {
        if (*input == 0) {
            output.invalidate();
            return;
        }

        output.set(*input);
    });

    const auto delay = hg::node<one_tick_delay_definition<TS<i64>>>();

    const auto graph = [&](hg::wp<TS<i64>> input) { return delay(invalidate_on_zero(input)); };

    const auto actual = hg::run_graph(graph, std::array<i64, 4>{1, 2, 0, 3});

    CHECK(actual.equals({std::nullopt, 1, 2, std::nullopt, 3}));
}

TEST_CASE("an older invalidation is not retained again when another input ticks",
          "[evaluation][feature:test-graph][feature:time-series-storage][feature:timed-scheduling]"
          "[feature:validity][series:value][scalar:i64][shape:chain][transition:invalidation]") {
    const auto invalidate_on_zero = hg::node([](In<TS<i64>> input, Out<TS<i64>> output) {
        if (*input == 0) {
            output.invalidate();
            return;
        }

        output.set(*input);
    });

    const auto delay = hg::node<clocked_one_tick_delay_definition<TS<i64>>>();

    const auto graph = [&](hg::wp<TS<i64>> input, hg::wp<TS<i64>> clock) {
        return delay(invalidate_on_zero(input), clock);
    };

    const auto actual =
        hg::run_graph(graph, std::array<i64, 2>{1, 0}, std::array<std::optional<i64>, 3>{std::nullopt, 1, 2});

    CHECK(actual.equals({std::nullopt, 1, std::nullopt}));
}

TEST_CASE("a node delays time series set changes by one evaluation cycle",
          "[evaluation][feature:test-graph][feature:time-series-storage][feature:timed-scheduling]"
          "[series:tss][scalar:i64][shape:chain][transition:addition][transition:removal]") {
    const auto delay = hg::node<one_tick_delay_definition<TSS<i64>>>();

    const auto sum = hg::node<set_sum_definition>();

    const auto graph = [&](hg::wp<TSS<i64>> input) { return sum(delay(input)); };

    const auto actual = hg::run_graph(
        graph, {{1}, {literal::REMOVED(1), 2}, literal::SKIP, {literal::REMOVED(2), 3}, literal::SKIP});

    CHECK(actual.equals({std::nullopt, 1, 2, std::nullopt, 3}));
}

TEST_CASE("a node delays fixed list item changes by one evaluation cycle",
          "[evaluation][feature:test-graph][feature:time-series-storage][feature:timed-scheduling]"
          "[series:fixed-tsl][scalar:i64][shape:chain][transition:update]") {
    const auto delay = hg::node<one_tick_delay_definition<TSL<TS<i64>, 2>>>();

    const auto sum = hg::node<fixed_list_sum_definition>();
    fixed_list_sum_definition::item_updates.clear();

    const auto graph = [&](hg::wp<TS<i64>> first, hg::wp<TS<i64>> second) {
        return sum(delay(hg::tsl(first, second)));
    };

    const auto actual =
        hg::run_graph(graph, std::array<std::optional<i64>, 4>{1, 2, 3, std::nullopt},
                                std::array<std::optional<i64>, 4>{10, std::nullopt, std::nullopt, std::nullopt});

    CHECK(actual.equals({std::nullopt, 11, 12, 13}));
    CHECK(fixed_list_sum_definition::item_updates ==
          std::vector<std::array<bool, 2>>{{true, true}, {true, false}, {true, false}});
}

TEST_CASE("a first fixed list tick can contain a never-valid item",
          "[evaluation][feature:test-graph][feature:time-series-storage][feature:timed-scheduling]"
          "[series:fixed-tsl][scalar:i64][shape:chain][transition:first-tick]") {
    const auto delay = hg::node<one_tick_delay_definition<TSL<TS<i64>, 2>>>();

    const auto track_updates = hg::node<fixed_list_update_tracker_definition>();
    fixed_list_update_tracker_definition::item_updates.clear();

    const auto graph = [&](hg::wp<TS<i64>> first, hg::wp<TS<i64>> second) {
        return track_updates(delay(hg::tsl(first, second)));
    };

    const auto actual =
        hg::run_graph(graph, std::array<i64, 1>{7}, std::array<std::optional<i64>, 1>{std::nullopt});

    CHECK(actual.equals({std::nullopt, 100}));
    CHECK(fixed_list_update_tracker_definition::item_updates == std::vector<std::array<bool, 2>>{{true, false}});
}

TEST_CASE("a later fixed list item tick does not repeat an earlier invalidation",
          "[evaluation][feature:test-graph][feature:time-series-storage][feature:timed-scheduling]"
          "[series:fixed-tsl][scalar:i64][shape:chain][transition:invalidation][transition:update]") {
    const auto delay = hg::node<one_tick_delay_definition<TSL<TS<i64>, 2>>>();

    const auto track_updates = hg::node<fixed_list_update_tracker_definition>();

    const auto invalidate_on_zero = hg::node([](In<TS<i64>> input, Out<TS<i64>> output) {
        if (*input == 0) {
            output.invalidate();
            return;
        }

        output.set(*input);
    });
    fixed_list_update_tracker_definition::item_updates.clear();

    const auto graph = [&](hg::wp<TS<i64>> first, hg::wp<TS<i64>> second) {
        return track_updates(delay(hg::tsl(invalidate_on_zero(first), second)));
    };

    const auto actual =
        hg::run_graph(graph, std::array<i64, 2>{1, 0}, std::array<std::optional<i64>, 4>{10, 11, 12, 13});

    CHECK(actual.equals({std::nullopt, 110, 110, 10, 10}));
    CHECK(fixed_list_update_tracker_definition::item_updates ==
          std::vector<std::array<bool, 2>>{{true, true}, {true, true}, {false, true}, {false, true}});
}

TEST_CASE("a node delays bundle field changes by one evaluation cycle",
          "[evaluation][feature:test-graph][feature:time-series-storage][feature:timed-scheduling]"
          "[series:tsb][scalar:i64][shape:chain][transition:update]") {
    const auto delay = hg::node<one_tick_delay_definition<TSB<TickPair>>>();

    const auto sum = hg::node<bundle_sum_definition>();

    const auto graph = [&](hg::wp<TS<i64>> input) { return sum(delay(hg::bundle<TSB<TickPair>>(input, input))); };

    const auto actual = hg::run_graph(graph, std::array<std::optional<i64>, 4>{1, 2, 3, std::nullopt});

    CHECK(actual.equals({std::nullopt, 2, 4, 6}));
}

TEST_CASE("a node delays dictionary item changes by one evaluation cycle",
          "[evaluation][feature:test-graph][feature:time-series-storage][feature:timed-scheduling]"
          "[series:tsd][scalar:i64][shape:chain][transition:addition][transition:update]") {
    const auto delay = hg::node<one_tick_delay_definition<TSD<i64, TS<i64>>>>();

    const auto sum = hg::node<dictionary_sum_definition>();

    const auto graph = [&](hg::wp<TSD<i64, TS<i64>>> input) { return sum(delay(input)); };

    const auto actual = hg::run_graph(
        graph, {{{1, 1}}, {{1, 2}}, {{1, literal::REMOVE}}, literal::SKIP});

    CHECK(actual.equals({std::nullopt, 1, 2, 0}));
}

TEST_CASE("a node delays nested dictionary changes by one evaluation cycle",
          "[evaluation][feature:test-graph][feature:time-series-storage][feature:timed-scheduling]"
          "[series:tsd][scalar:i64][shape:chain][transition:addition][transition:update][transition:removal]") {
    const auto delay = hg::node<one_tick_delay_definition<TSD<i64, TSD<i64, TS<i64>>>>>();

    const auto sum = hg::node<nested_dictionary_sum_definition>();

    const auto graph = [&](hg::wp<TSD<i64, TSD<i64, TS<i64>>>> input) { return sum(delay(input)); };

    const auto actual = hg::run_graph(
        graph, {{{1, {{2, 1}}}}, {{1, {{2, 2}}}}, {{1, literal::REMOVE}}});

    CHECK(actual.equals({std::nullopt, 1, 2, 0}));
}

TEST_CASE("a node delays changes to nested dictionary keys by one evaluation cycle",
          "[evaluation][feature:test-graph][feature:time-series-storage][feature:timed-scheduling]"
          "[series:tsd][scalar:i64][shape:chain][transition:addition][transition:removal]") {
    const auto delay = hg::node<one_tick_delay_definition<TSD<i64, TSD<i64, TS<i64>>>>>();

    const auto sum = hg::node<nested_dictionary_sum_definition>();

    const auto graph = [&](hg::wp<TSD<i64, TSD<i64, TS<i64>>>> input) { return sum(delay(input)); };

    const auto actual = hg::run_graph(
        graph, {{{1, {{10, 5}}}}, {{1, {{10, literal::REMOVE}, {20, 7}}}}});

    CHECK(actual.equals({std::nullopt, 5, 7}));
}

TEST_CASE("discarding an unread tick record releases its scalar payload", "[coverage-exempt]") {
    retained_value_memory.allocations = 0;
    retained_value_memory.deallocations = 0;

    {
        auto value_memory = hg::allocator{retained_value_memory};
        const auto buffer = hg::util::buffer::chain(256);
        auto writer = TimeSeriesTickWriter{buffer, value_memory};

        {
            const auto value = ScalarValue<hg::string>{
                std::string{"a retained string payload long enough to require allocated storage"}, value_memory};
            const auto scalar = value.view();
            const auto time = MIN_DT + std::chrono::microseconds{1};
            const auto last_updated = TimeSeriesState{time};
            const auto input_data = TimeSeriesInputData{hg::cpp_time_series_runtime_type<TS<hg::string>>(),
                                                        last_updated, scalar.data(), true};
            const auto input = In<TS<hg::string>>{input_data};

            REQUIRE(writer.write(input, time));
            REQUIRE(writer.write(input, time));
        }

        CHECK(retained_value_memory.allocations > 0);
        CHECK(retained_value_memory.deallocations == 0);

        {
            auto reader = TimeSeriesTickReader{buffer, TS<hg::string>::type()};
            CHECK(reader.discard());
            CHECK(retained_value_memory.deallocations == 0);
        }

        CHECK(retained_value_memory.allocations == retained_value_memory.deallocations);
    }

    CHECK(retained_value_memory.allocations == retained_value_memory.deallocations);
}

TEST_CASE("destroying a tick reader releases unread scalar payloads", "[coverage-exempt]") {
    retained_value_memory.allocations = 0;
    retained_value_memory.deallocations = 0;

    {
        auto value_memory = hg::allocator{retained_value_memory};
        const auto buffer = hg::util::buffer::chain(256);
        auto writer = TimeSeriesTickWriter{buffer, value_memory};

        {
            const auto value = ScalarValue<hg::string>{
                std::string{"a retained string payload long enough to require allocated storage"}, value_memory};
            const auto scalar = value.view();
            const auto time = MIN_DT + std::chrono::microseconds{1};
            const auto last_updated = TimeSeriesState{time};
            const auto input_data = TimeSeriesInputData{hg::cpp_time_series_runtime_type<TS<hg::string>>(),
                                                        last_updated, scalar.data(), true};
            const auto input = In<TS<hg::string>>{input_data};

            REQUIRE(writer.write(input, time));
            REQUIRE(writer.write(input, time));
        }

        CHECK(retained_value_memory.allocations > 0);
        CHECK(retained_value_memory.deallocations == 0);

        {
            auto reader = TimeSeriesTickReader{buffer, TS<hg::string>::type()};
        }
        CHECK(retained_value_memory.allocations == retained_value_memory.deallocations);
    }

    CHECK(retained_value_memory.allocations == retained_value_memory.deallocations);
}

TEST_CASE("a tick writer rejects reference time series",
          "[feature:time-series-storage][series:reference][binding:direct]") {
    const auto input = In<REF<TS<i64>>>{
        TimeSeriesInputData{hg::cpp_time_series_runtime_type<REF<TS<i64>>>(), hg::initial_time_series_state, nullptr}};
    const auto buffer = hg::util::buffer::chain(128);
    auto writer = TimeSeriesTickWriter{buffer};

    CHECK_THROWS_AS(writer.write(input, MIN_DT), std::invalid_argument);
}

TEST_CASE("a queue message writer frames and replays scalar literals",
          "[feature:time-series-storage][series:value][scalar:i64]") {
    auto buffer_writer_family = hg::util::concurrent_buffer_writer{256, 4};
    auto buffer = buffer_writer_family.current_block();
    const auto &runtime_type = hg::cpp_time_series_runtime_type<TS<i64>>();
    auto writer = hg::details::QueueMessageWriter{
        buffer_writer_family, 17, runtime_type};

    REQUIRE(writer.write(literal::TimeSeriesLiteral(42)));

    auto reader = hg::util::concurrent_buffer_reader{buffer};
    const auto frame = reader.read<hg::details::QueueMessageHeader>();
    const auto unaligned_size = sizeof(hg::details::QueueMessageHeader) + 1 + sizeof(i64);
    const auto expected_size = (unaligned_size + alignof(hg::details::QueueMessageHeader) - 1) /
                              alignof(hg::details::QueueMessageHeader) * alignof(hg::details::QueueMessageHeader);
    CHECK(frame.target == 17);
    CHECK(frame.size == expected_size);
    const auto payload = reader.current_buffer().chunk(0, 1 + sizeof(i64));
    const auto header = hg::details::TickHeader::read(reader);
    CHECK(header.operation == hg::details::TickOperation::tick);
    CHECK(header.valid);
    CHECK(reader.read_raw<i64>() == 42);
    CHECK(reader.readable().size() == frame.size - sizeof(frame) - 1 - sizeof(i64));
    for (const auto value : reader.readable()) {
        CHECK(value == std::byte{});
    }

    const auto replay_time = MIN_DT + std::chrono::microseconds{1};
    auto output_state = TimeSeriesState{};
    auto output_value = i64{};
    auto output_data = OutputState{runtime_type};
    output_data.bind(output_state, &output_value, replay_time);
    auto output = Out<TS<i64>>{TimeSeriesOutputBinding{output_data}};
    auto tick_reader = TimeSeriesTickReader{payload, TS<i64>::type()};

    REQUIRE(tick_reader.replay(output));
    CHECK(output.value() == 42);
    CHECK_FALSE(tick_reader.has_next());
}

TEST_CASE("scalar buffer projection tracks aligned fields from a nonzero position",
          "[feature:scalar-storage]") {
    struct alignas(std::max_align_t) aligned_value {
        std::byte bytes[3];
    };
    struct alignas(2 * alignof(std::max_align_t)) over_aligned_value {};

    auto projection = ScalarBufferProjectionContext{3};
    projection.write_bytes(5);
    const auto aligned_position =
        (projection.position() + alignof(aligned_value) - 1) / alignof(aligned_value) * alignof(aligned_value);
    projection.emplace<aligned_value>();
    projection.write_bytes(2);

    CHECK(projection.position() == aligned_position + sizeof(aligned_value) + 2);
    CHECK(projection.size() == projection.position() - 3);

    auto overflow = ScalarBufferProjectionContext{std::numeric_limits<std::size_t>::max() - 1};
    CHECK_THROWS_AS(overflow.write_bytes(2), std::length_error);
    CHECK(overflow.position() == std::numeric_limits<std::size_t>::max() - 1);
    CHECK_THROWS_AS(overflow.emplace<over_aligned_value>(), std::invalid_argument);
}

TEST_CASE("a queue message writer stores a scalar sequence as one owning value",
          "[feature:time-series-storage][series:value][scalar:list]") {
    using List = hg::List<i64>;
    auto buffer_writer_family = hg::util::concurrent_buffer_writer{256, 4};
    auto buffer = buffer_writer_family.current_block();
    const auto &runtime_type = hg::cpp_time_series_runtime_type<TS<List>>();
    auto writer = hg::details::QueueMessageWriter{buffer_writer_family, 23, runtime_type};

    REQUIRE(writer.write(literal::TimeSeriesLiteral{3, 5, 8}));

    auto reader = hg::util::concurrent_buffer_reader{buffer};
    const auto frame = reader.read<hg::details::QueueMessageHeader>();
    CHECK(frame.target == 23);
    constexpr auto value_offset = (1 + alignof(ScalarValue<>) - 1) / alignof(ScalarValue<>) * alignof(ScalarValue<>);
    const auto payload_size = value_offset + sizeof(ScalarValue<>);
    const auto payload = reader.current_buffer().chunk(0, payload_size);

    const auto replay_time = MIN_DT + std::chrono::microseconds{1};
    auto output_state = TimeSeriesState{};
    auto output_value = hg::scalar_storage_traits<List>::stored_type{};
    auto output_data = OutputState{runtime_type};
    output_data.bind(output_state, &output_value, replay_time);
    auto output = Out<TS<List>>{TimeSeriesOutputBinding{output_data}};
    auto tick_reader = TimeSeriesTickReader{payload, TS<List>::type()};

    auto memory = hg::allocator{};
    auto *allocation_owner = hg::details::ScalarAllocationPool::create(memory);
    auto release_allocation_owner = hg::util::scope_exit{[&]() noexcept { allocation_owner->release(); }};
    {
        const auto allocation_context = hg::details::ScalarAllocationContext{memory, *allocation_owner, &buffer, 0};
        auto output_initialized = false;
        auto destroy_output = hg::util::scope_exit{[&]() noexcept {
            if (output_initialized) {
                hg::cpp_scalar_runtime_type<List>().destroy(&output_value, memory);
            }
        }};
        REQUIRE(tick_reader.replay(output));
        output_initialized = true;
        const auto value = Scalar<List>::from(output_value);
        REQUIRE(value.size() == 3);
        CHECK(value[0].value() == 3);
        CHECK(value[1].value() == 5);
        CHECK(value[2].value() == 8);
        CHECK_FALSE(tick_reader.has_next());
        CHECK(frame.size >= sizeof(frame) + payload_size);
    }
}

TEST_CASE("queue replay transfers an owning scalar list into output storage",
          "[feature:time-series-storage][series:value][scalar:list][queue]") {
    using List = hg::List<hg::string>;
    retained_value_memory.allocations = 0;
    retained_value_memory.deallocations = 0;

    auto memory = hg::allocator{retained_value_memory};
    auto buffer_writer_family = hg::util::concurrent_buffer_writer{256, 4};
    auto buffer = buffer_writer_family.current_block();
    const auto &runtime_type = hg::cpp_time_series_runtime_type<TS<List>>();
    auto writer = hg::details::QueueMessageWriter{buffer_writer_family, 24, runtime_type, memory};
    REQUIRE(writer.write(literal::TimeSeriesLiteral{
        "first retained list value with allocated string storage",
        "second retained list value with allocated string storage"}));

    auto message_reader = hg::util::concurrent_buffer_reader{buffer};
    const auto frame = message_reader.read<hg::details::QueueMessageHeader>();
    constexpr auto value_offset = (1 + alignof(ScalarValue<>) - 1) / alignof(ScalarValue<>) * alignof(ScalarValue<>);
    constexpr auto payload_size = value_offset + sizeof(ScalarValue<>);
    auto tick_reader = hg::util::buffer_reader{message_reader.current_buffer().chunk(0, payload_size)};

    auto output_time = TimeSeriesState{};
    auto output_value = hg::scalar_storage_traits<List>::stored_type{};
    auto output_state = OutputState{runtime_type};
    const auto evaluation_time = MIN_DT + std::chrono::microseconds{1};
    output_state.bind(output_time, &output_value, evaluation_time);

    {
        auto *allocation_owner = hg::details::ScalarAllocationPool::create(memory);
        auto release_allocation_owner = hg::util::scope_exit{[&]() noexcept { allocation_owner->release(); }};
        const auto allocation_context =
            hg::details::ScalarAllocationContext{memory, *allocation_owner, &buffer, 0};
        auto output_initialized = false;
        auto destroy_output = hg::util::scope_exit{[&]() noexcept {
            if (output_initialized) {
                hg::cpp_scalar_runtime_type<List>().destroy(&output_value, memory);
            }
        }};
        const auto allocations_before_replay = retained_value_memory.allocations;

        REQUIRE(hg::details::QueueTickApply{tick_reader, QueueMode::elide}.apply(output_state));
        output_initialized = true;
        CHECK(tick_reader.readable().empty());
        CHECK(retained_value_memory.allocations == allocations_before_replay);

        const auto value = Scalar<List>::from(output_value);
        REQUIRE(value.size() == 2);
        CHECK(value[0].value() == "first retained list value with allocated string storage");
        CHECK(value[1].value() == "second retained list value with allocated string storage");
        CHECK(frame.target == 24);
    }

    CHECK(retained_value_memory.allocations == retained_value_memory.deallocations);
}

TEST_CASE("queue messages replay and discard nested scalar tuples through the owning-value path",
          "[feature:time-series-storage][series:value][scalar:tuple][queue][storage:variable]") {
    using Value = Tuple<i64, Tuple<hg::string, hg::symbol>>;
    const auto &runtime_type = hg::cpp_time_series_runtime_type<TS<Value>>();
    auto memory = hg::allocator{retained_value_memory};

    retained_value_memory.allocations = 0;
    retained_value_memory.deallocations = 0;
    {
        auto buffer_writer_family = hg::util::concurrent_buffer_writer{512, 4};
        auto buffer = buffer_writer_family.current_block();
        auto writer = hg::details::QueueMessageWriter{buffer_writer_family, 25, runtime_type, memory};
        REQUIRE(writer.write(literal::TimeSeriesLiteral{7, {"NASDAQ", hg::symbol{"NQ"}}}));

        auto message_reader = hg::util::concurrent_buffer_reader{buffer};
        const auto frame = message_reader.read<hg::details::QueueMessageHeader>();
        CHECK(frame.target == 25);
        CHECK(retained_value_memory.allocations > 0);

        constexpr auto value_offset =
            (1 + alignof(ScalarValue<>) - 1) / alignof(ScalarValue<>) * alignof(ScalarValue<>);
        constexpr auto payload_size = value_offset + sizeof(ScalarValue<>);
        auto tick_reader =
            TimeSeriesTickReader{message_reader.current_buffer().chunk(0, payload_size), TS<Value>::type()};

        auto *allocation_owner = hg::details::ScalarAllocationPool::create(memory);
        auto release_allocation_owner = hg::util::scope_exit{[&]() noexcept { allocation_owner->release(); }};
        const auto allocation_context = hg::details::ScalarAllocationContext{memory, *allocation_owner, &buffer, 0};
        auto output_time = TimeSeriesState{};
        auto output_value = hg::scalar_storage_traits<Value>::stored_type{};
        auto output_state = OutputState{runtime_type};
        const auto evaluation_time = MIN_DT + std::chrono::microseconds{1};
        output_state.bind(output_time, &output_value, evaluation_time);
        auto output = Out<TS<Value>>{TimeSeriesOutputBinding{output_state}};
        auto output_initialized = false;
        auto destroy_output = hg::util::scope_exit{[&]() noexcept {
            if (output_initialized) {
                hg::cpp_scalar_runtime_type<Value>().destroy(&output_value, memory);
            }
        }};

        REQUIRE(tick_reader.replay(output));
        output_initialized = true;
        CHECK_FALSE(tick_reader.has_next());
        const auto value = Scalar<Value>::from(hg::cpp_scalar_runtime_type<Value>(), &output_value);
        CHECK(value.get<0>().value() == 7);
        CHECK(value.get<1>().get<0>().value() == "NASDAQ");
        CHECK(value.get<1>().get<1>().value() == hg::symbol{"NQ"});
    }
    CHECK(retained_value_memory.allocations == retained_value_memory.deallocations);

    retained_value_memory.allocations = 0;
    retained_value_memory.deallocations = 0;
    {
        auto buffer_writer_family = hg::util::concurrent_buffer_writer{512, 4};
        auto buffer = buffer_writer_family.current_block();
        auto writer = hg::details::QueueMessageWriter{buffer_writer_family, 26, runtime_type, memory};
        REQUIRE(writer.write(literal::TimeSeriesLiteral{7, {"NASDAQ", hg::symbol{"NQ"}}}));
        auto message_reader = hg::util::concurrent_buffer_reader{buffer};
        const auto frame = message_reader.read<hg::details::QueueMessageHeader>();
        constexpr auto value_offset =
            (1 + alignof(ScalarValue<>) - 1) / alignof(ScalarValue<>) * alignof(ScalarValue<>);
        constexpr auto payload_size = value_offset + sizeof(ScalarValue<>);
        {
            auto tick_reader =
                TimeSeriesTickReader{message_reader.current_buffer().chunk(0, payload_size), TS<Value>::type()};
        }
        CHECK(frame.target == 26);
    }
    CHECK(retained_value_memory.allocations == retained_value_memory.deallocations);
}

template <template <typename, auto...> typename Field> struct QueuePrefixFailureBundle {
    Field<TS<i64>> first;
    Field<TS<hg::string>> middle;
    Field<TS<hg::List<hg::string>>> last;
};

TEST_CASE("eliding queue replay drains an owning suffix after a scalar mutation failure",
          "[feature:time-series-storage][series:tsb][queue][scalar:list]") {
    using Bundle = TSB<QueuePrefixFailureBundle>;
    using List = hg::List<hg::string>;

    auto resource = allocation_counter{};
    auto memory = hg::allocator{resource};
    const auto make_payload = [&] {
        auto buffer = hg::util::buffer::contiguous(512);
        auto writer = hg::util::buffer_writer{buffer};
        auto context = ScalarBufferWriteContext{writer};
        hg::details::TickHeader{hg::details::TickOperation::tick, true}.write(context);

        const auto write_field_header = [&](hg::item_id_t id) {
            hg::details::TickHeader{hg::details::TickOperation::tick, true}.write(context);
            context.write_bytes(std::as_bytes(std::span{&id, std::size_t{1}}));
        };

        write_field_header(0);
        const auto first_value = i64{42};
        context.write_bytes(std::as_bytes(std::span{&first_value, std::size_t{1}}));

        write_field_header(1);
        auto incompatible_typed_value = ScalarValue<i64>{i64{79}, memory};
        auto incompatible_value = ScalarValue<>{incompatible_typed_value, memory};
        context.write(std::move(incompatible_value));

        write_field_header(2);
        auto owning_list = ScalarValue<List>::from_literal(
            literal::TimeSeriesLiteral{"an owning suffix string that needs allocated storage"}, memory);
        context.write(ScalarValue<>{owning_list, memory});
        hg::details::TickHeader{hg::details::TickOperation::end}.write(context);
        writer.commit();
        return buffer;
    };
    const auto queue_payload = make_payload();
    const auto borrowed_payload = make_payload();
    const auto capture_failure = [](auto &&operation) {
        try {
            std::forward<decltype(operation)>(operation)();
        } catch (const std::invalid_argument &error) {
            return std::string{error.what()};
        }
        return std::string{};
    };

    const auto &runtime_type = hg::cpp_time_series_runtime_type<Bundle>();
    struct ReplayResult {
        std::string failure;
        i64 first_value{};
        bool first_valid{};
        bool middle_valid{};
        bool last_valid{};
        bool reader_empty{};
    };
    auto queue_result = ReplayResult{};
    auto borrowed_result = ReplayResult{};
    auto replay_action = ContextAction{[&](EvaluationContext &context) {
        const auto replay_into_output = [&](ReplayResult &replay_result, const auto &replay) {
            auto *output_storage = memory.allocate_bytes(runtime_type.value_size(), runtime_type.value_alignment());
            runtime_type.construct_runtime_value(output_storage, memory);
            auto destroy_output = hg::util::scope_exit{[&]() noexcept {
                runtime_type.destroy_value(output_storage, memory);
                memory.deallocate_bytes(output_storage, runtime_type.value_size(), runtime_type.value_alignment());
            }};
            auto output_time = TimeSeriesState{};
            auto output_state = OutputState{runtime_type};
            output_state.bind(output_time, output_storage, context);

            replay(output_state, replay_result);
            replay_result.first_value = *static_cast<i64 *>(runtime_type.item(output_storage, 0).value);
            replay_result.first_valid = runtime_type.item(output_storage, 0).last_updated.valid();
            replay_result.middle_valid = runtime_type.item(output_storage, 1).last_updated.valid();
            replay_result.last_valid = runtime_type.item(output_storage, 2).last_updated.valid();
        };

        replay_into_output(queue_result, [&](OutputState &output, ReplayResult &replay_result) {
            auto reader = hg::util::buffer_reader{queue_payload};
            replay_result.failure =
                capture_failure([&] { hg::details::QueueTickApply{reader, QueueMode::elide}.apply(output); });
            replay_result.reader_empty = reader.readable().empty();
        });
        replay_into_output(borrowed_result, [&](OutputState &output, ReplayResult &replay_result) {
            auto reader = TimeSeriesTickReader{borrowed_payload, Bundle::type()};
            replay_result.failure =
                capture_failure([&] { reader.replay(Out<Bundle>{TimeSeriesOutputBinding{output}}); });
            replay_result.reader_empty = !reader.has_next();
        });
    }};
    auto replay_action_value = ScalarValue<Opaque<ContextAction *>>{&replay_action};

    const auto replay_node = hg::node<ContextActionNode>();

    const auto graph = [&](hg::wp<TS<i64>> trigger) { return replay_node(replay_action_value, trigger); };
    const auto graph_result = hg::run_graph(graph, std::array{42});

    CHECK(graph_result.equals<i64>({42}));
    for (const auto *replay_result : {&queue_result, &borrowed_result}) {
        CHECK(replay_result->failure == "incompatible scalar runtime representations");
        CHECK(replay_result->first_value == 42);
        CHECK(replay_result->first_valid);
        CHECK_FALSE(replay_result->middle_valid);
        CHECK_FALSE(replay_result->last_valid);
        CHECK(replay_result->reader_empty);
    }

    CHECK(resource.allocations > 0);
    CHECK(resource.allocations == resource.deallocations);
}

TEST_CASE("queue message writers skip bare SKIP and reject invalid payloads",
          "[feature:time-series-storage]") {
    auto buffer_writer_family = hg::util::concurrent_buffer_writer{128, 2};
    auto buffer = buffer_writer_family.current_block();
    auto writer = hg::details::QueueMessageWriter{buffer_writer_family, 1, hg::cpp_time_series_runtime_type<TS<i64>>()};
    auto reader = hg::util::concurrent_buffer_reader{buffer};

    CHECK_FALSE(writer.write(literal::TimeSeriesLiteral(literal::SKIP)));
    CHECK(reader.readable().empty());
    const auto consume_tombstone = [](hg::util::concurrent_buffer_reader &reader) {
        const auto frame = reader.read<hg::details::QueueMessageHeader>();
        CHECK(frame.target == std::numeric_limits<std::uint32_t>::max());
        reader.consume(frame.size - sizeof(frame));
        CHECK(reader.readable().empty());
    };
    CHECK_THROWS_AS(writer.write(literal::TimeSeriesLiteral((literal::SKIP)(literal::ScalarLiteral{i64{1}}))),
                    std::invalid_argument);
    consume_tombstone(reader);
    CHECK_THROWS_AS(writer.write(literal::TimeSeriesLiteral(literal::INVALID(literal::ScalarLiteral{i64{1}}))),
                    std::invalid_argument);
    consume_tombstone(reader);
    CHECK_THROWS_AS(writer.write(literal::TimeSeriesLiteral(literal::REMOVE)), std::invalid_argument);
    CHECK(reader.readable().empty());
    CHECK_THROWS_AS((hg::details::QueueMessageWriter{buffer_writer_family, std::numeric_limits<std::uint32_t>::max(),
                                                     hg::cpp_time_series_runtime_type<TS<i64>>()}),
                    std::invalid_argument);

    auto reference_writer_family = hg::util::concurrent_buffer_writer{128, 2};

    auto reference_buffer = reference_writer_family.current_block();
    auto reference_writer =
        hg::details::QueueMessageWriter{reference_writer_family, 1, hg::cpp_time_series_runtime_type<TSL<REF<TS<i64>>, 2>>()};
    CHECK_THROWS_AS(reference_writer.write(literal::TimeSeriesLiteral{{0, literal::INVALID}}), std::invalid_argument);
    CHECK(hg::util::concurrent_buffer_reader{reference_buffer}.readable().empty());

    auto list_writer_family = hg::util::concurrent_buffer_writer{128, 2};

    auto list_buffer = list_writer_family.current_block();
    auto list_writer =
        hg::details::QueueMessageWriter{list_writer_family, 1, hg::cpp_time_series_runtime_type<TSL<TS<i64>, 2>>()};
    auto list_reader = hg::util::concurrent_buffer_reader{list_buffer};
    CHECK_THROWS_AS(list_writer.write(literal::TimeSeriesLiteral{{0, (literal::SKIP)(literal::ScalarLiteral{1})}}),
                    std::invalid_argument);
    consume_tombstone(list_reader);

    auto dictionary_writer_family = hg::util::concurrent_buffer_writer{128, 2};

    auto dictionary_buffer = dictionary_writer_family.current_block();
    auto dictionary_writer =
        hg::details::QueueMessageWriter{dictionary_writer_family, 1, hg::cpp_time_series_runtime_type<TSD<i64, TS<i64>>>()};
    auto dictionary_reader = hg::util::concurrent_buffer_reader{dictionary_buffer};
    CHECK_THROWS_AS(dictionary_writer.write(
                        literal::TimeSeriesLiteral{{1, literal::REMOVE(literal::ScalarLiteral{2})}}),
                    std::invalid_argument);
    consume_tombstone(dictionary_reader);

    auto set_writer_family = hg::util::concurrent_buffer_writer{128, 2};

    auto set_buffer = set_writer_family.current_block();
    auto set_writer = hg::details::QueueMessageWriter{set_writer_family, 1, hg::cpp_time_series_runtime_type<TSS<i64>>()};
    auto set_reader = hg::util::concurrent_buffer_reader{set_buffer};
    CHECK_THROWS_AS(set_writer.write(literal::TimeSeriesLiteral{literal::REMOVED}), std::invalid_argument);
    consume_tombstone(set_reader);
    CHECK_THROWS_AS(
        (hg::details::QueueMessageWriter{buffer_writer_family, std::uint64_t{1} + std::numeric_limits<std::uint32_t>::max(),
                                         hg::cpp_time_series_runtime_type<TS<i64>>()}),
        std::invalid_argument);
}

TEST_CASE("queue message projection rejects malformed collection selectors",
          "[feature:time-series-storage][series:fixed-tsl][series:tsb]") {
    auto list_writer_family = hg::util::concurrent_buffer_writer{128, 2};
    auto list_buffer = list_writer_family.current_block();
    auto list_writer =
        hg::details::QueueMessageWriter{list_writer_family, 1, hg::cpp_time_series_runtime_type<TSL<TS<i64>, 2>>()};

    CHECK_THROWS_AS(list_writer.write(literal::TimeSeriesLiteral{{0, 1}, {0, 2}}), std::invalid_argument);
    CHECK_THROWS_AS(list_writer.write(literal::TimeSeriesLiteral{{2, 1}}), std::invalid_argument);
    CHECK(hg::util::concurrent_buffer_reader{list_buffer}.readable().empty());

    auto bundle_writer_family = hg::util::concurrent_buffer_writer{128, 2};

    auto bundle_buffer = bundle_writer_family.current_block();
    auto bundle_writer =
        hg::details::QueueMessageWriter{bundle_writer_family, 2, hg::cpp_time_series_runtime_type<TSB<TickPair>>()};
    CHECK_THROWS_AS(bundle_writer.write(literal::TimeSeriesLiteral{{"missing", 1}}), std::invalid_argument);
    CHECK(hg::util::concurrent_buffer_reader{bundle_buffer}.readable().empty());
}

TEST_CASE("queue message nested dictionaries replay into output storage",
          "[evaluation][feature:test-graph][feature:time-series-storage][series:tsd][scalar:i64]") {
    const auto replay = hg::node([](In<TS<i64>> input, Out<TSD<i64, TSD<i64, TS<i64>>>> output) {
        const auto &runtime_type = hg::cpp_time_series_runtime_type<TSD<i64, TSD<i64, TS<i64>>>>();
        auto buffer_writer_family = hg::util::concurrent_buffer_writer{256, 4};
        auto buffer = buffer_writer_family.current_block();
        auto writer = hg::details::QueueMessageWriter{buffer_writer_family, 31, runtime_type};
        if (!writer.write(literal::TimeSeriesLiteral{{1, {{2, *input}}}})) {
            return;
        }

        auto reader = hg::util::concurrent_buffer_reader{buffer};
        const auto frame = reader.read<hg::details::QueueMessageHeader>();
        if (frame.target != 31) {
            return;
        }
        const auto body = reader.current_buffer().chunk(0, frame.size - sizeof(frame));
        auto measure = hg::util::buffer_reader{body};
        hg::details::TimeSeriesTickDiscard{measure, TimeSeriesDispatch<TimeSeriesTickOperations>::instance()}.apply(
            runtime_type.type());
        const auto payload_size = body.size() - measure.current_buffer().size();
        auto tick_reader = TimeSeriesTickReader{body.chunk(0, payload_size), runtime_type.type()};
        tick_reader.replay(output);
    });

    const auto sum = hg::node<nested_dictionary_sum_definition>();

    const auto graph = [&](hg::wp<TS<i64>> input) { return sum(replay(input)); };

    CHECK(hg::run_graph(graph, std::array<i64, 1>{22}).equals({22}));
}

TEST_CASE("a queue message writer preserves collection order and TSD tick operations",
          "[feature:time-series-storage][series:fixed-tsl][series:tsd]") {
    const auto discard_following_frame = [](hg::util::concurrent_buffer_reader &reader, std::uint32_t target,
                                            std::size_t first_frame_size, const TimeSeriesType &type) {
        const auto first_body = reader.current_buffer();
        auto measurement = hg::util::buffer_reader{first_body};
        hg::details::TimeSeriesTickDiscard{measurement, TimeSeriesDispatch<TimeSeriesTickOperations>::instance()}.apply(
            type);
        const auto payload_size = first_body.size() - measurement.current_buffer().size();

        reader.consume(first_frame_size - sizeof(hg::details::QueueMessageHeader));
        const auto second_frame = reader.read<hg::details::QueueMessageHeader>();
        CHECK(second_frame.target == target);
        const auto second_payload = reader.current_buffer().chunk(0, payload_size);
        auto tick_reader = TimeSeriesTickReader{second_payload, type};
        CHECK(tick_reader.discard());
        CHECK_FALSE(tick_reader.has_next());
        reader.consume(second_frame.size - sizeof(second_frame));
    };

    auto list_writer_family = hg::util::concurrent_buffer_writer{256, 4};

    auto list_buffer = list_writer_family.current_block();
    auto list_writer =
        hg::details::QueueMessageWriter{list_writer_family, 2, hg::cpp_time_series_runtime_type<TSL<TS<i64>, 2>>()};

    REQUIRE(list_writer.write(literal::TimeSeriesLiteral{{1, 11}, {0, literal::INVALID}}));
    REQUIRE(list_writer.write(literal::TimeSeriesLiteral{{1, 11}, {0, literal::INVALID}}));

    auto list_reader = hg::util::concurrent_buffer_reader{list_buffer};
    const auto list_frame = list_reader.read<hg::details::QueueMessageHeader>();
    CHECK(list_frame.target == 2);
    const auto list_body = list_reader.current_buffer();
    auto list_payload_reader = hg::util::buffer_reader{list_body};
    CHECK(hg::details::TickHeader::read(list_payload_reader).valid);
    const auto first = hg::details::TickHeader::read(list_payload_reader);
    CHECK(first.operation == hg::details::TickOperation::tick);
    CHECK(first.valid);
    CHECK(list_payload_reader.read_raw<hg::item_id_t>() == 1);
    CHECK(list_payload_reader.read_raw<i64>() == 11);
    const auto second = hg::details::TickHeader::read(list_payload_reader);
    CHECK(second.operation == hg::details::TickOperation::tick);
    CHECK_FALSE(second.valid);
    CHECK(list_payload_reader.read_raw<hg::item_id_t>() == 0);
    CHECK(hg::details::TickHeader::read(list_payload_reader).operation == hg::details::TickOperation::end);
    CHECK(list_frame.size >= sizeof(list_frame) + 1 + 2 * (1 + sizeof(hg::item_id_t)) + sizeof(i64) + 1);
    discard_following_frame(list_reader, 2, list_frame.size, TSL<TS<i64>, 2>::type());

    auto dict_writer_family = hg::util::concurrent_buffer_writer{256, 4};

    auto dict_buffer = dict_writer_family.current_block();
    auto dict_writer =
        hg::details::QueueMessageWriter{dict_writer_family, 3, hg::cpp_time_series_runtime_type<TSD<i64, TS<i64>>>()};

    REQUIRE(dict_writer.write(literal::TimeSeriesLiteral{{4, 44}, {7, literal::INVALID}}));
    REQUIRE(dict_writer.write(literal::TimeSeriesLiteral{{4, 44}, {7, literal::INVALID}}));

    auto dict_reader = hg::util::concurrent_buffer_reader{dict_buffer};
    const auto dict_frame = dict_reader.read<hg::details::QueueMessageHeader>();
    CHECK(dict_frame.target == 3);
    const auto dict_body = dict_reader.current_buffer();
    auto dict_payload_reader = hg::util::buffer_reader{dict_body};
    CHECK(hg::details::TickHeader::read(dict_payload_reader).valid);
    const auto value_entry = hg::details::TickHeader::read(dict_payload_reader);
    CHECK(value_entry.operation == hg::details::TickOperation::tick);
    CHECK(value_entry.valid);
    CHECK(dict_payload_reader.read_raw<i64>() == 4);
    CHECK(dict_payload_reader.read_raw<i64>() == 44);
    const auto invalid_entry = hg::details::TickHeader::read(dict_payload_reader);
    CHECK(invalid_entry.operation == hg::details::TickOperation::tick);
    CHECK_FALSE(invalid_entry.valid);
    CHECK(dict_payload_reader.read_raw<i64>() == 7);
    CHECK(hg::details::TickHeader::read(dict_payload_reader).operation == hg::details::TickOperation::end);
    discard_following_frame(dict_reader, 3, dict_frame.size, TSD<i64, TS<i64>>::type());
}

TEST_CASE("queue message collection payloads use the tick reader discard grammar",
          "[feature:time-series-storage][series:fixed-tsl][series:tss][series:tsd][series:tsb]") {
    const auto verify = [](const TimeSeriesType &type, const literal::TimeSeriesLiteral &value) {
        auto buffer_writer_family = hg::util::concurrent_buffer_writer{512, 4};
        auto buffer = buffer_writer_family.current_block();
        auto writer = hg::details::QueueMessageWriter{buffer_writer_family, 6, hg::resolve_time_series_runtime_type(type)};
        REQUIRE(writer.write(value));
        REQUIRE(writer.write(value));

        auto reader = hg::util::concurrent_buffer_reader{buffer};
        const auto frame = reader.read<hg::details::QueueMessageHeader>();
        CHECK(frame.target == 6);
        const auto body = reader.current_buffer().chunk(0, frame.size - sizeof(frame));
        auto measure = hg::util::buffer_reader{body};
        hg::details::TimeSeriesTickDiscard{measure, TimeSeriesDispatch<TimeSeriesTickOperations>::instance()}.apply(
            type);
        const auto payload_size = body.size() - measure.current_buffer().size();

        reader.consume(frame.size - sizeof(frame));
        const auto next_frame = reader.read<hg::details::QueueMessageHeader>();
        CHECK(next_frame.target == 6);
        auto tick_reader = TimeSeriesTickReader{reader.current_buffer().chunk(0, payload_size), type};
        CHECK(tick_reader.discard());
        CHECK_FALSE(tick_reader.has_next());
    };

    verify(TSL<TS<i64>, 2>::type(), literal::TimeSeriesLiteral{{0, literal::SKIP}, {1, 11}});
    verify(TSS<i64>::type(), literal::TimeSeriesLiteral{1, literal::REMOVED(2)});
    verify(TSD<i64, TS<i64>>::type(), literal::TimeSeriesLiteral{{4, 44}, {7, literal::REMOVE}, {9, literal::INVALID}});
    verify(TSD<i64, TSD<i64, TS<i64>>>::type(), literal::TimeSeriesLiteral{{1, {{2, 22}}}});
    verify(TSB<TickPair>::type(), literal::TimeSeriesLiteral{{"first", 10}, {"second", 20}});
}

TEST_CASE("queue message writes clean up a partial typed payload and commit a sentinel frame",
          "[feature:time-series-storage][series:fixed-tsl][scalar:string]") {
    allocation_counter resource;
    auto value_memory = hg::allocator{resource};
    auto buffer_writer_family = hg::util::concurrent_buffer_writer{1, 1};
    auto buffer = buffer_writer_family.current_block();
    auto writer = hg::details::QueueMessageWriter{buffer_writer_family, 5, hg::cpp_time_series_runtime_type<TSL<TS<hg::string>, 2>>(),
                                                  value_memory};

    CHECK_THROWS_AS(writer.write(literal::TimeSeriesLiteral{
                        {0, "a long owned string value that requires allocated scalar storage"}, {1, 42}}),
                    std::invalid_argument);
    CHECK(resource.allocations > 0);
    CHECK(resource.allocations == resource.deallocations);

    REQUIRE(writer.write(literal::TimeSeriesLiteral{
        {0, "another long owned string value that requires allocated scalar storage"}}));

    auto reader = hg::util::concurrent_buffer_reader{buffer};
    const auto failed_frame = reader.read<hg::details::QueueMessageHeader>();
    CHECK(failed_frame.target == std::numeric_limits<std::uint32_t>::max());
    CHECK(failed_frame.size > sizeof(failed_frame));
    reader.consume(failed_frame.size - sizeof(failed_frame));
    const auto valid_frame = reader.read<hg::details::QueueMessageHeader>();
    CHECK(valid_frame.target == 5);
    hg::details::TimeSeriesTickDiscard{reader, TimeSeriesDispatch<TimeSeriesTickOperations>::instance()}.apply(
        TSL<TS<hg::string>, 2>::type());
    CHECK(resource.allocations > 0);
    reader.consume(reader.readable().size());
    CHECK(resource.allocations == resource.deallocations);
    CHECK(valid_frame.size > sizeof(valid_frame));
}

TEST_CASE("queue message writers roll over with a one-slot concurrent buffer",
          "[feature:time-series-storage]") {
    auto buffer_writer_family = hg::util::concurrent_buffer_writer{1, 1};
    auto buffer = buffer_writer_family.current_block();
    auto writer = hg::details::QueueMessageWriter{buffer_writer_family, 9, hg::cpp_time_series_runtime_type<TS<i64>>()};

    REQUIRE(writer.write(literal::TimeSeriesLiteral(1)));
    REQUIRE(writer.write(literal::TimeSeriesLiteral(2)));
    REQUIRE(writer.write(literal::TimeSeriesLiteral(3)));

    auto reader = hg::util::concurrent_buffer_reader{buffer};
    const auto unaligned_size = sizeof(hg::details::QueueMessageHeader) + 1 + sizeof(i64);
    const auto expected_size = (unaligned_size + alignof(hg::details::QueueMessageHeader) - 1) /
                              alignof(hg::details::QueueMessageHeader) * alignof(hg::details::QueueMessageHeader);
    for (const auto expected : std::array<i64, 3>{1, 2, 3}) {
        const auto frame = reader.read<hg::details::QueueMessageHeader>();
        CHECK(frame.target == 9);
        CHECK(frame.size == expected_size);
        const auto header = hg::details::TickHeader::read(reader);
        CHECK(header.operation == hg::details::TickOperation::tick);
        CHECK(header.valid);
        CHECK(reader.read_raw<i64>() == expected);
        reader.consume(frame.size - sizeof(frame) - 1 - sizeof(i64));
    }
    CHECK(reader.readable().empty());
}

TEST_CASE("concurrent queue message writers preserve each writer's order",
          "[feature:time-series-storage][series:value][scalar:i64]") {
    auto buffer_writer_family = hg::util::concurrent_buffer_writer{1, 1};
    auto buffer = buffer_writer_family.current_block();
    const auto &runtime_type = hg::cpp_time_series_runtime_type<TS<i64>>();
    auto first_writer = hg::details::QueueMessageWriter{buffer_writer_family, 41, runtime_type};
    auto second_writer = hg::details::QueueMessageWriter{buffer_writer_family, 42, runtime_type};
    constexpr auto value_count = 32;
    auto start = std::barrier{3};
    auto first_ok = true;
    auto second_ok = true;

    auto first_thread = std::thread{[&] {
        start.arrive_and_wait();
        for (auto index = 0; index < value_count; ++index) {
            first_ok = first_ok && first_writer.write(literal::TimeSeriesLiteral(10 + index));
        }
    }};
    auto second_thread = std::thread{[&] {
        start.arrive_and_wait();
        for (auto index = 0; index < value_count; ++index) {
            second_ok = second_ok && second_writer.write(literal::TimeSeriesLiteral(20 + index));
        }
    }};
    start.arrive_and_wait();
    first_thread.join();
    second_thread.join();
    CHECK(first_ok);
    CHECK(second_ok);

    auto reader = hg::util::concurrent_buffer_reader{buffer};
    auto first_values = std::vector<i64>{};
    auto second_values = std::vector<i64>{};
    const auto unaligned_size = sizeof(hg::details::QueueMessageHeader) + 1 + sizeof(i64);
    const auto expected_size = (unaligned_size + alignof(hg::details::QueueMessageHeader) - 1) /
                              alignof(hg::details::QueueMessageHeader) * alignof(hg::details::QueueMessageHeader);
    while (!reader.readable().empty()) {
        const auto frame = reader.read<hg::details::QueueMessageHeader>();
        CHECK(frame.size == expected_size);
        const auto header = hg::details::TickHeader::read(reader);
        REQUIRE(header.operation == hg::details::TickOperation::tick);
        REQUIRE(header.valid);
        const auto value = reader.read_raw<i64>();
        if (frame.target == 41) {
            first_values.push_back(value);
        } else {
            REQUIRE(frame.target == 42);
            second_values.push_back(value);
        }
        reader.consume(frame.size - sizeof(frame) - 1 - sizeof(i64));
    }

    auto expected_first = std::vector<i64>{};
    auto expected_second = std::vector<i64>{};
    for (auto index = 0; index < value_count; ++index) {
        expected_first.push_back(10 + index);
        expected_second.push_back(20 + index);
    }
    CHECK(first_values == expected_first);
    CHECK(second_values == expected_second);
}
