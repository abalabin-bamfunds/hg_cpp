#include <catch2/catch_test_macros.hpp>

#include <hg/frame/frame.hpp>
#include <hg/frame/tsc.hpp>
#include <hg/library/operators.hpp>
#include <hg/operators.hpp>
#include <hg/run_graph.hpp>
#include <hg/time_series/tick_serializer.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <concepts>
#include <optional>
#include <span>
#include <string>
#include <stdexcept>
#include <type_traits>
#include <vector>

namespace {

using namespace hg;
using namespace hg::frame;
using namespace hg::literals;

template <template <typename, auto...> typename Field> struct WireCells {
    Field<i64> id;
    Field<bool> enabled;
    Field<i64> count;
    Field<double> price;
    Field<string> text;
    Field<symbol> code;

    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

template <template <typename, auto...> typename Field> struct NativeSymbolRows {
    Field<i64> id;
    Field<symbol> code;

    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

template <template <typename, auto...> typename Field> struct BoundaryRows {
    Field<i64> id;
    Field<bool> flag;
    Field<string> text;

    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

template <template <typename, auto...> typename Field> struct TemporalWireRows {
    Field<date_t> day;
    Field<date_time_t> timestamp;

    static SchemaMetadata metadata() { return key_metadata<"day">(); }
};

struct WireCellRow {
    row_id_t id{};
    std::optional<i64> key;
    std::optional<bool> enabled;
    std::optional<i64> count;
    std::optional<double> price;
    std::optional<std::string> text;
    std::optional<symbol> code;

    bool operator==(const WireCellRow &) const = default;
};

struct WireCellTick {
    bool valid{};
    bool modified{};
    std::array<bool, 6> columns{};
    std::vector<WireCellRow> rows;
    std::vector<row_id_t> changed;
    std::vector<row_id_t> removed;
};

} // namespace

TEST_CASE("wire serialization preserves frame cell deltas and receiver symbols",
          "[feature:operator][feature:time-series-storage][series:tsf][schema:named]"
          "[scalar:boolean][scalar:i64][scalar:floating-point][scalar:string][scalar:symbol]"
          "[transition:addition][transition:update][transition:removal][transition:invalidation]"
          "[transition:revalidation]") {
    const auto sender_code = symbol{"frame.wire.sender.code"};
    const auto receiver_code = symbol{"frame.wire.receiver.code"};
    const auto symbol_mapping = node([=](Out<TSD<i64, TS<symbol, TimeSeriesGuarantee::final>>> output) {
        output[static_cast<i64>(sender_code.id())].set(receiver_code);
    });

    auto observations = std::vector<WireCellTick>{};
    const auto inspect = node([&](In<TSF<WireCells>, optional> input, In<TS<i64>> cycle, Out<TS<i64>> output) {
        auto tick = WireCellTick{.valid = input.valid(),
                                 .modified = input.modified(),
                                 .columns = {input.column(0).modified(), input.column(1).modified(),
                                             input.column(2).modified(), input.column(3).modified(),
                                             input.column(4).modified(), input.column(5).modified()}};
        if (input.valid()) {
            input.for_each_row([&](row_id_t id, std::size_t) {
                const auto text = input.cell<4>(id);
                tick.rows.push_back({id, input.cell<0>(id), input.cell<1>(id), input.cell<2>(id),
                                     input.cell<3>(id), text ? std::optional<std::string>{*text} : std::nullopt,
                                     input.cell<5>(id)});
            });
            input.for_each_changed([&](row_id_t id) { tick.changed.push_back(id); });
            input.for_each_removed([&](row_id_t id) { tick.removed.push_back(id); });
        }
        observations.push_back(std::move(tick));
        output.set(*cycle);
    });

    const auto round_trip = [&](wp<TSF<WireCells>> value) {
        const auto encoded = operators::serialise(value).as<TSB<operators::SerialisedMessage>>();
        const auto message = bundle<operators::ReceivedMessage>("buffers"_n = encoded->buffers,
                                                                "symbols"_n = symbol_mapping());
        return operators::deserialise[type<TSF<WireCells>>](message).as<TSF<WireCells>>();
    };
    const auto graph = [&](wp<TSF<WireCells>> value, wp<TS<i64>> cycle) { return inspect(round_trip(value), cycle); };

    const auto source = input<TSF<WireCells>>(
        {literal::TimeSeriesLiteral{},
         {{{"id", i64{10}}, {"enabled", true}, {"count", i64{100}}, {"price", 1.5},
           {"text", "initial"}, {"code", sender_code}},
          {{"id", i64{20}}, {"enabled", NULL_VALUE}, {"count", i64{200}}, {"price", NULL_VALUE},
           {"text", NULL_VALUE}, {"code", NULL_VALUE}}},
         {{{"id", i64{10}}, {"enabled", false}, {"count", NULL_VALUE}, {"text", "updated"},
           {"code", sender_code}}},
         {literal::REMOVE({{"id", i64{20}}})},
         literal::INVALID,
         literal::TimeSeriesLiteral{},
         {{{"id", i64{30}}, {"enabled", NULL_VALUE}, {"count", i64{300}}, {"price", 3.5},
           {"text", "revalidated"}, {"code", sender_code}}}});
    const auto cycles = std::array<i64, 7>{0, 1, 2, 3, 4, 5, 6};

    CHECK(run_graph(graph, source, cycles).equals<i64>({0, 1, 2, 3, 4, 5, 6}));
    REQUIRE(observations.size() == cycles.size());
    CHECK(observations[0].valid);
    CHECK(observations[0].modified);
    CHECK((observations[0].columns == std::array{true, true, true, true, true, true}));
    CHECK(observations[0].rows.empty());
    REQUIRE(observations[1].rows.size() == 2);
    CHECK((observations[1].rows[0] == WireCellRow{0, 10, true, 100, 1.5, "initial", receiver_code}));
    CHECK((observations[1].rows[1] == WireCellRow{1, 20, std::nullopt, 200, std::nullopt, std::nullopt,
                                                  std::nullopt}));
    CHECK(observations[2].columns[0] == false);
    CHECK(observations[2].columns[1] == true);
    CHECK(observations[2].columns[2] == true);
    CHECK(observations[2].columns[3] == false);
    CHECK(observations[2].columns[4] == true);
    CHECK(observations[2].columns[5] == true);
    CHECK(observations[2].changed == std::vector<row_id_t>{0});
    REQUIRE(observations[2].rows.size() == 2);
    CHECK((observations[2].rows[0] == WireCellRow{0, 10, false, std::nullopt, 1.5, "updated", receiver_code}));
    CHECK(observations[2].rows[1] == observations[1].rows[1]);
    CHECK(observations[3].removed == std::vector<row_id_t>{1});
    REQUIRE(observations[3].rows.size() == 1);
    CHECK(observations[3].rows[0] == observations[2].rows[0]);
    CHECK_FALSE(observations[4].valid);
    CHECK(observations[5].valid);
    CHECK(observations[5].modified);
    CHECK(observations[5].rows.empty());
    REQUIRE(observations[6].rows.size() == 1);
    CHECK((observations[6].rows[0] == WireCellRow{0, 30, std::nullopt, 300, 3.5, "revalidated", receiver_code}));
}

TEST_CASE("wire serialization round-trips a standalone TSC",
          "[feature:operator][feature:time-series-storage][series:tsc]"
          "[transition:addition][transition:invalidation][transition:revalidation]") {
    const auto round_trip = [](wp<TSC<i64>> value) {
        const auto encoded = operators::serialise(value).as<TSB<operators::SerialisedMessage>>();
        const auto message = bundle<operators::ReceivedMessage>(
            "buffers"_n = encoded->buffers,
            "symbols"_n = operators::nothing[type<TSD<i64, TS<symbol, TimeSeriesGuarantee::final>>>]());
        return operators::deserialise[type<TSC<i64>>](message).as<TSC<i64>>();
    };
    const auto source = input<TSC<i64>>({literal::TimeSeriesLiteral{}, {i64{10}, NULL_VALUE}, {i64{20}},
                                         literal::INVALID, literal::TimeSeriesLiteral{}, {i64{30}}});

    CHECK(run_graph(round_trip, source)
              .equals({{}, {{"first", i64{10}}, {"second", NULL_VALUE}}, {{"third", i64{20}}},
                       literal::INVALID, {}, {{"fourth", i64{30}}}}));
}

TEST_CASE("wire serialization round-trips date and datetime frame cells",
          "[feature:operator][feature:time-series-storage][series:tsf][schema:named]"
          "[scalar:date][scalar:evaluation-time][transition:update][transition:addition][transition:removal]") {
    const auto before_epoch_day = date_t{} - std::chrono::days{1};
    const auto after_epoch_day = date_t{} + std::chrono::days{20'000};
    const auto before_epoch_timestamp = date_time_t{std::chrono::microseconds{-1}};
    const auto after_epoch_timestamp = date_time_t{std::chrono::microseconds{1'704'153'600'123'456}};
    const auto round_trip = [](wp<TSF<TemporalWireRows>> value) {
        const auto encoded = operators::serialise(value).as<TSB<operators::SerialisedMessage>>();
        const auto message = bundle<operators::ReceivedMessage>(
            "buffers"_n = encoded->buffers,
            "symbols"_n = operators::nothing[type<TSD<i64, TS<symbol, TimeSeriesGuarantee::final>>>]());
        return operators::deserialise[type<TSF<TemporalWireRows>>](message).as<TSF<TemporalWireRows>>();
    };
    struct NativeRoundTrip {
        In<TSF<TemporalWireRows>> input;
        Out<TSF<TemporalWireRows>> output;

        void evaluate(EvaluationContext *context) const {
            auto buffer = util::buffer::contiguous(1024);
            auto writer = TimeSeriesTickWriter{buffer};
            if (!writer.write(input, context->evaluation_time()))
                throw std::runtime_error{"could not retain temporal frame tick"};
            auto reader = TimeSeriesTickReader{buffer, input.runtime_type().type()};
            if (!reader.replay(output))
                throw std::runtime_error{"could not replay temporal frame tick"};
        }
    };
    const auto native_round_trip = node<NativeRoundTrip>();
    const auto source = input<TSF<TemporalWireRows>>(
        {literal::TimeSeriesLiteral{},
         {{{"day", before_epoch_day}, {"timestamp", before_epoch_timestamp}}},
         {{{"day", before_epoch_day}, {"timestamp", NULL_VALUE}}},
         {{{"day", after_epoch_day}, {"timestamp", after_epoch_timestamp}}},
         {literal::REMOVE({{"day", before_epoch_day}})}});

    CHECK(run_graph(round_trip, source).equals({
        literal::TimeSeriesLiteral{},
        {{{"day", before_epoch_day}, {"timestamp", before_epoch_timestamp}}},
        {{{"day", before_epoch_day}, {"timestamp", NULL_VALUE}}},
        {{{"day", after_epoch_day}, {"timestamp", after_epoch_timestamp}}},
        {literal::REMOVE({{"day", before_epoch_day}})},
    }));
    CHECK(run_graph(native_round_trip, source).equals({
        literal::TimeSeriesLiteral{},
        {{{"day", before_epoch_day}, {"timestamp", before_epoch_timestamp}}},
        {{{"day", before_epoch_day}, {"timestamp", NULL_VALUE}}},
        {{{"day", after_epoch_day}, {"timestamp", after_epoch_timestamp}}},
        {literal::REMOVE({{"day", before_epoch_day}})},
    }));
}

TEST_CASE("wire serialization replays frame row remapping exchanges",
          "[feature:operator][feature:time-series-storage][series:tsf]"
          "[feature:item-id-remapping][transition:update]") {
    const auto choose = node([](In<TS<bool>> selection, In<REF<TSF<WireCells>>> first,
                                In<REF<TSF<WireCells>>> second, Out<REF<TSF<WireCells>>> output) {
        output.copy(*selection ? second : first);
    });
    struct RowObservation {
        i64 key{};
        row_id_t id{};
        std::optional<i64> count;

        bool operator==(const RowObservation &) const = default;
    };
    struct IdObservation {
        std::vector<RowObservation> rows;
        std::vector<std::pair<row_id_t, row_id_t>> remappings;
        std::vector<row_id_t> changed;
        std::vector<row_id_t> removed;
    };
    auto observations = std::vector<IdObservation>{};
    auto sender_observations = std::vector<IdObservation>{};
    const auto observe = node([&](In<TSF<WireCells>, optional> input, In<TS<i64>> cycle, Out<TS<i64>> output) {
        auto result = IdObservation{};
        if (input.valid()) {
            input.for_each_row([&](row_id_t id, std::size_t) {
                result.rows.push_back({*input.cell<0>(id), id, input.cell<2>(id)});
            });
            std::ranges::sort(result.rows, {}, &RowObservation::key);
            input.for_each_row_id_remapping([&](row_id_t old_id, row_id_t new_id) {
                result.remappings.emplace_back(old_id, new_id);
            });
            input.for_each_changed([&](row_id_t id) { result.changed.push_back(id); });
            input.for_each_removed([&](row_id_t id) { result.removed.push_back(id); });
        }
        observations.push_back(std::move(result));
        output.set(*cycle);
    });
    const auto inspect_writer_input = node([&](In<TSF<WireCells>> input, In<TS<i64>> cycle, Out<TS<i64>> output) {
        auto result = IdObservation{};
        input.for_each_row([&](row_id_t id, std::size_t) {
            result.rows.push_back({*input.cell<0>(id), id, input.cell<2>(id)});
        });
        std::ranges::sort(result.rows, {}, &RowObservation::key);
        input.for_each_row_id_remapping([&](row_id_t old_id, row_id_t new_id) {
            result.remappings.emplace_back(old_id, new_id);
        });
        sender_observations.push_back(std::move(result));
        output.set(*cycle);
    });
    const auto round_trip = [](wp<TSF<WireCells>> value) {
        const auto encoded = operators::serialise(value).as<TSB<operators::SerialisedMessage>>();
        const auto message = bundle<operators::ReceivedMessage>(
            "buffers"_n = encoded->buffers,
            "symbols"_n = operators::nothing[type<TSD<i64, TS<symbol, TimeSeriesGuarantee::final>>>]());
        return operators::deserialise[type<TSF<WireCells>>](message).as<TSF<WireCells>>();
    };
    const auto graph = [&](wp<TS<bool>> selection, wp<TSF<WireCells>> first, wp<TSF<WireCells>> second,
                           wp<TS<i64>> cycle) {
        const auto selected = choose(selection, first, second);
        const auto writer_input = selected.as<TSF<WireCells>>();
        const auto sender_cycle = inspect_writer_input(writer_input, cycle);
        return observe(round_trip(writer_input), sender_cycle);
    };
    const auto first = input<TSF<WireCells>>(
        {{{{"id", i64{10}}, {"enabled", true}, {"count", i64{100}}, {"price", 1.0},
          {"text", "ten"}, {"code", NULL_VALUE}},
         {{"id", i64{20}}, {"enabled", true}, {"count", i64{200}}, {"price", 2.0},
          {"text", "twenty"}, {"code", NULL_VALUE}},
         {{"id", i64{30}}, {"enabled", true}, {"count", i64{300}}, {"price", 3.0},
          {"text", "thirty"}, {"code", NULL_VALUE}}},
        literal::SKIP, literal::SKIP});
    const auto second = input<TSF<WireCells>>(
        {{{{"id", i64{20}}, {"enabled", true}, {"count", i64{220}}, {"price", 2.2},
          {"text", "twenty two"}, {"code", NULL_VALUE}},
         {{"id", i64{40}}, {"enabled", true}, {"count", i64{400}}, {"price", 4.0},
          {"text", "forty"}, {"code", NULL_VALUE}},
         {{"id", i64{10}}, {"enabled", true}, {"count", i64{110}}, {"price", 1.1},
          {"text", "eleven"}, {"code", NULL_VALUE}}},
        literal::SKIP,
        {{{"id", i64{10}}, {"count", i64{111}}}}});

    CHECK(run_graph(graph, std::array{false, true, true}, first, second, std::array<i64, 3>{0, 1, 2})
              .equals<i64>({0, 1, 2}));
    REQUIRE(observations.size() == 3);
    REQUIRE(sender_observations.size() == 3);
    CHECK((sender_observations[0].rows == std::vector<RowObservation>{{10, 0, 100}, {20, 1, 200}, {30, 2, 300}}));
    CHECK((sender_observations[1].rows == std::vector<RowObservation>{{10, 2, 110}, {20, 0, 220}, {40, 1, 400}}));
    std::ranges::sort(sender_observations[1].remappings);
    CHECK(sender_observations[1].remappings == std::vector<std::pair<row_id_t, row_id_t>>{{0, 2}, {1, 0}});
    CHECK((observations[0].rows == std::vector<RowObservation>{{10, 0, 100}, {20, 1, 200}, {30, 2, 300}}));
    REQUIRE(sender_observations[1].rows.size() == 3);
    REQUIRE(observations[1].rows.size() == 3);
    CHECK((observations[1].rows == std::vector<RowObservation>{{10, 0, 110}, {20, 1, 220}, {40, 3, 400}}));
    CHECK(observations[1].removed == std::vector<row_id_t>{2});
    CHECK((observations[2].rows == std::vector<RowObservation>{{10, 0, 111}, {20, 1, 220}, {40, 3, 400}}));
    CHECK(observations[2].changed == std::vector<row_id_t>{0});
}

TEST_CASE("wire serialization resolves anonymous runtime frame schemas",
          "[feature:operator][feature:time-series-storage][series:tsf]"
          "[schema:unnamed][declaration:runtime]") {
    const auto fields = std::array{SchemaField{symbol{"wire.runtime.id"}, &cpp_scalar_type<i64>()},
                                   SchemaField{symbol{"wire.runtime.value"}, &cpp_scalar_type<i64>()}};
    const auto &schema = anonymous_schema(fields, key_metadata<"wire.runtime.id">());
    const auto &runtime = frame_series_type(schema, TimeSeriesGuarantee::ordinary);
    const auto source = input(runtime, {literal::TimeSeriesLiteral{},
                                        {{{"wire.runtime.id", i64{1}}, {"wire.runtime.value", i64{10}}}},
                                        {{{"wire.runtime.id", i64{1}}, {"wire.runtime.value", i64{11}}}}});
    const auto round_trip = [](wp<TSF<SCHEMA>> value) {
        const auto encoded = operators::serialise(value).as<TSB<operators::SerialisedMessage>>();
        const auto message = bundle<operators::ReceivedMessage>(
            "buffers"_n = encoded->buffers,
            "symbols"_n = operators::nothing[type<TSD<i64, TS<symbol, TimeSeriesGuarantee::final>>>]());
        auto type_map = TypeMap{};
        type_map.set(hg::details::type_parameter<hg::OUT>(), &value.type());
        return operators::deserialise[type_map](message).as<TSF<SCHEMA>>();
    };
    const auto symbols_used = [](wp<TSF<SCHEMA>> value) {
        const auto encoded = operators::serialise(value).as<TSB<operators::SerialisedMessage>>();
        return operators::len_(encoded->symbols).as<TS<i64>>();
    };

    CHECK(run_graph(round_trip, source).equals({literal::TimeSeriesLiteral{},
                                                {{{"wire.runtime.id", i64{1}},
                                                  {"wire.runtime.value", i64{10}}}},
                                                {{{"wire.runtime.id", i64{1}},
                                                  {"wire.runtime.value", i64{11}}}}}));
    CHECK(run_graph(symbols_used, source).equals<i64>({0, 0, 0}));

    const auto other_fields = std::array{SchemaField{symbol{"wire.runtime.flag"}, &cpp_scalar_type<bool>()},
                                         SchemaField{symbol{"wire.runtime.text"}, &cpp_scalar_type<string>()}};
    const auto &other_schema = anonymous_schema(other_fields);
    const auto &other_type = frame_series_type(other_schema, TimeSeriesGuarantee::ordinary);
    const auto other_source = input(
        other_type, {literal::TimeSeriesLiteral{},
                     {{{"wire.runtime.flag", true}, {"wire.runtime.text", "first"}}},
                     {{{"wire.runtime.flag", NULL_VALUE}, {"wire.runtime.text", "second"}}}});
    CHECK(run_graph(round_trip, other_source).equals(
        {literal::TimeSeriesLiteral{},
         {{"first", {{"wire.runtime.flag", true}, {"wire.runtime.text", "first"}}}},
         {{"second", {{"wire.runtime.flag", NULL_VALUE}, {"wire.runtime.text", "second"}}}}}));
    CHECK(run_graph(round_trip, source).equals({literal::TimeSeriesLiteral{},
                                                {{{"wire.runtime.id", i64{1}},
                                                  {"wire.runtime.value", i64{10}}}},
                                                {{{"wire.runtime.id", i64{1}},
                                                  {"wire.runtime.value", i64{11}}}}}));
}

TEST_CASE("wire frame replay advances buffer-list entries between a validity marker and its scalar",
          "[feature:operator][feature:time-series-storage][series:tsf]"
          "[scalar:boolean][scalar:string]") {
    constexpr auto split_after_flag_marker = sizeof(std::uint8_t) + 2 * sizeof(std::uint32_t) +
                                             3 * sizeof(std::uint32_t) + sizeof(std::uint8_t) + sizeof(row_id_t) +
                                             sizeof(std::uint8_t) + sizeof(i64) + sizeof(std::uint8_t);
    const auto split = node([](In<TS<List<buffer>>> input, Out<TS<List<buffer>>> output) {
        const auto buffers = input.value_view();
        REQUIRE(buffers.size() == 1);
        auto source = buffers[0].value();
        CHECK(source.type() == util::buffer_type::single_writer_chain);

        auto bytes = std::vector<std::byte>{};
        auto reader = util::buffer_reader{std::move(source)};
        for (;;) {
            const auto available = reader.readable();
            if (available.empty())
                break;
            bytes.insert(bytes.end(), available.begin(), available.end());
            reader.consume(available.size());
        }
        REQUIRE(bytes.size() > split_after_flag_marker);

        const auto make_buffer = [](std::span<const std::byte> data) {
            auto storage = util::buffer::contiguous(data.size());
            auto result = storage;
            auto writer = util::buffer_writer{std::move(storage)};
            writer.write_bytes(data);
            writer.commit();
            return result;
        };
        const auto entries = std::array{make_buffer(std::span{bytes}.first(split_after_flag_marker)),
                                        make_buffer(std::span{bytes}.subspan(split_after_flag_marker))};
        output.set_value(ScalarValue<List<buffer>>{entries});
    });
    const auto round_trip_direct = [](wp<TSF<BoundaryRows>> value) {
        const auto encoded = operators::serialise(value).as<TSB<operators::SerialisedMessage>>();
        const auto message = bundle<operators::ReceivedMessage>(
            "buffers"_n = encoded->buffers,
            "symbols"_n = operators::nothing[type<TSD<i64, TS<symbol, TimeSeriesGuarantee::final>>>]());
        return operators::deserialise[type<TSF<BoundaryRows>>](message).as<TSF<BoundaryRows>>();
    };
    const auto round_trip = [&](wp<TSF<BoundaryRows>> value) {
        const auto encoded = operators::serialise(value).as<TSB<operators::SerialisedMessage>>();
        const auto buffers = split(encoded->buffers);
        const auto message = bundle<operators::ReceivedMessage>(
            "buffers"_n = buffers,
            "symbols"_n = operators::nothing[type<TSD<i64, TS<symbol, TimeSeriesGuarantee::final>>>]());
        return operators::deserialise[type<TSF<BoundaryRows>>](message).as<TSF<BoundaryRows>>();
    };
    const auto long_text = std::string(512, 'x');
    const auto source = input<TSF<BoundaryRows>>(
        {{{{"id", i64{1}}, {"flag", true}, {"text", long_text}}}});

    CHECK(run_graph(round_trip_direct, source)
              .equals({{{{"id", i64{1}}, {"flag", true}, {"text", long_text}}}}));
    CHECK(run_graph(round_trip, source)
              .equals({{{{"id", i64{1}}, {"flag", true}, {"text", long_text}}}}));
}

TEST_CASE("native frame tick capture preserves symbol cells",
          "[feature:time-series-storage][series:tsf][scalar:symbol]"
          "[transition:addition]") {
    const auto replay = node([](In<TSF<NativeSymbolRows>> input, Out<TSF<NativeSymbolRows>> output) {
        auto bytes = util::buffer::contiguous(4096);
        auto retained = bytes;
        auto writer = TimeSeriesTickWriter{std::move(bytes)};
        if (!writer.write(input, input.last_updated()))
            return;
        auto cleanup = TimeSeriesTickReader{retained, input.runtime_type().type()};
        if (!cleanup.replay(output))
            throw std::logic_error{"native frame tick was not available for replay"};
    });
    const auto graph = [&](wp<TSF<NativeSymbolRows>> value) { return replay(value); };
    const auto code = symbol{"frame.native.code"};

    CHECK(run_graph(graph, input<TSF<NativeSymbolRows>>({{{{"id", i64{1}}, {"code", code}}}}))
              .equals({{{{"id", i64{1}}, {"code", code}}}}));
}

TEST_CASE("borrowed frame outputs reject literal updates and native tick replay",
          "[feature:time-series-view][feature:time-series-storage][series:tsf][series:tsc]"
          "[transition:first-tick]") {
    const auto check_rejections = []<typename Series>(const GraphRunLiteralInput &source) {
        auto checked_outputs = std::size_t{};
        const auto reject = node([&](In<Series> input, Out<Series, view> output) {
            output.visit([&](auto *actual) {
                using Output = std::remove_cvref_t<decltype(*actual)>;
                if constexpr (std::same_as<Output, Out<TS_T>>) {
                    ++checked_outputs;
                    CHECK_THROWS_AS(actual->apply(literal::TimeSeriesLiteral{}), std::invalid_argument);
                    auto bytes = util::buffer::contiguous(4096);
                    auto retained = bytes;
                    auto writer = TimeSeriesTickWriter{std::move(bytes)};
                    REQUIRE(writer.write(input, input.last_updated()));
                    auto reader = TimeSeriesTickReader{retained, input.runtime_type().type()};
                    CHECK_THROWS_AS(reader.replay(*actual), std::invalid_argument);
                    CHECK_FALSE(reader.has_next());
                }
            }, ddv::noop);
        });
        const auto graph = [&](wp<Series> value) { return reject(value); };
        static_cast<void>(run_graph(graph, source));
        CHECK(checked_outputs == 1);
    };
    check_rejections.operator()<TSC<i64>>(input<TSC<i64>>({{i64{10}}}));
    check_rejections.operator()<TSF<NativeSymbolRows>>(
        input<TSF<NativeSymbolRows>>({{{{"id", i64{1}}, {"code", symbol{"borrowed.replay"}}}}}));
}
