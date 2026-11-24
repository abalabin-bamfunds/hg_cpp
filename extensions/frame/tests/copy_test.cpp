#include <catch2/catch_test_macros.hpp>

#include <hg/feedback.hpp>
#include <hg/frame/frame.hpp>
#include <hg/frame/tsc.hpp>
#include <hg/run_graph.hpp>

#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <vector>

namespace {

using namespace hg;
using namespace hg::frame;
using namespace hg::literals;

template <template <typename, auto...> typename Field>
using RUNTIME_COPY_SCHEMA = SchemaVariableDeclaration<"FRAME_COPY_RUNTIME_SCHEMA">;

template <template <typename, auto...> typename Field> struct CopyFrame {
    Field<i64> id;
    Field<i64> value;
    Field<i64> other;

    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

template <template <typename, auto...> typename Field> struct CopyBatchRows {
    Field<bool> flag;
    Field<string> text;
    Field<i64> value;
};

template <template <typename, auto...> typename Field> struct CopyTickRows {
    Field<i64> id;
    Field<string> text;
    Field<i64> value;

    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

template <template <typename, auto...> typename Field> struct CopyNumericSymbolRows {
    Field<double> value;
    Field<symbol> code;
};

template <template <typename, auto...> typename Field> struct CopyBaseFrame {
    Field<i64> id;
    Field<i64> value;

    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

template <template <typename, auto...> typename Field>
struct CopyDerivedFrame : schema_extends<CopyBaseFrame, Field> {
    Field<i64> extra;
};

template <template <typename, auto...> typename Field> struct CopyZeroFieldBase {};

template <template <typename, auto...> typename Field>
struct CopyDerivedFromZeroFieldBase : schema_extends<CopyZeroFieldBase, Field> {
    Field<i64> id;
    Field<i64> extra;

    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

TEST_CASE("TSC copy_tick forwards generic cell series", "[feature:frame][series:tsc][operation:copy]") {
    const auto copy = node([](In<TSC<SCALAR>> input, Out<TSC<SCALAR>> output) { output.copy_tick(input); });
    const auto graph = [&](wp<TSC<SCALAR>> input) { return copy(input); };

    const auto integer_result = run_graph(
        graph, input<TSC<i64>>({literal::TimeSeriesLiteral{}, {i64{10}, NULL_VALUE}, {i64{20}},
                                literal::INVALID, literal::TimeSeriesLiteral{}, {i64{30}}}));
    CHECK(integer_result.equals({{}, {{"first", i64{10}}, {"second", NULL_VALUE}},
                                 {{"third", i64{20}}}, literal::INVALID, {}, {{"fourth", i64{30}}}}));

    const auto double_result = run_graph(
        graph, input<TSC<double>>({literal::TimeSeriesLiteral{}, {1.5, NULL_VALUE}, {2.5}}));
    CHECK(double_result.equals({{}, {{"first", 1.5}, {"second", NULL_VALUE}}, {{"third", 2.5}}}));

    const auto boolean_result = run_graph(
        graph, input<TSC<bool>>({literal::TimeSeriesLiteral{}, {true, false, NULL_VALUE}, {false, true}}));
    CHECK(boolean_result.equals({{}, {{"first", true}, {"second", false}, {"third", NULL_VALUE}},
                                 {{"fourth", false}, {"fifth", true}}}));

    const auto symbol_result = run_graph(
        graph, input<TSC<symbol>>({literal::TimeSeriesLiteral{}, {symbol{"venue"}, symbol{}, NULL_VALUE},
                                   {symbol{"other"}}}));
    CHECK(symbol_result.equals({{}, {{"first", symbol{"venue"}}, {"second", symbol{}},
                                     {"third", NULL_VALUE}},
                                {{"fourth", symbol{"other"}}}}));

    const auto long_text = std::string(96, 'x');
    const auto long_string_result = run_graph(
        graph, input<TSC<string>>({literal::TimeSeriesLiteral{}, {std::string_view{long_text}, NULL_VALUE},
                                   {std::string_view{long_text}}}));
    CHECK(long_string_result.equals({{}, {{"first", std::string_view{long_text}}, {"second", NULL_VALUE}},
                                     {{"third", std::string_view{long_text}}}}));
}

struct SampledStringSourceState {
    row_id_t row{no_row};
};

struct SampledStringSource {
    In<TS<i64>> cycle;
    State<SampledStringSourceState> state;
    Out<TSC<string>> output;

    void evaluate() const {
        switch (*cycle) {
        case 0:
            state->row = output.add(std::string(96, 'a'));
            output.add(std::nullopt);
            return;
        case 1:
            output.set(state->row, std::string(96, 'b'));
            return;
        case 2:
            static_cast<void>(output.erase(state->row));
            return;
        default:
            return;
        }
    }
};

struct GatedFrameSourceState {
    row_id_t row{no_row};
};

struct GatedFrameSource {
    In<TS<i64>> cycle;
    State<GatedFrameSourceState> state;
    Out<TSF<CopyFrame>> output;

    void evaluate() const {
        switch (*cycle) {
        case 0:
            state->row = output.add(Row<CopyFrame>{.id = 1, .value = 10, .other = 100});
            return;
        case 1:
            output.set(state->row, RowPatch<CopyFrame>{.value = 11});
            return;
        case 3:
            output.set(state->row, RowPatch<CopyFrame>{.other = 101});
            return;
        case 4:
            output.set(state->row, RowPatch<CopyFrame>{.value = 12});
            return;
        default:
            return;
        }
    }
};

struct CopyTickSourceState {
    std::array<row_id_t, 300> rows{};
};

struct CopyTickSource {
    In<TS<i64>> cycle;
    State<CopyTickSourceState> state;
    Out<TSF<CopyTickRows>> output;

    void evaluate() const {
        if (*cycle == 0) {
            constexpr auto row_count = std::size_t{300};
            for (auto index = std::size_t{}; index != row_count; ++index) {
                const auto text = std::string(128, static_cast<char>('a' + index % 26));
                const auto text_value = index % 17 == 0 ? std::optional<std::string_view>{}
                                                        : std::optional<std::string_view>{text};
                state->rows[index] = output.add(Row<CopyTickRows>{.id = static_cast<i64>(index),
                                                                   .text = text_value,
                                                                   .value = static_cast<i64>(index)});
            }
            return;
        }
        if (*cycle != 1)
            return;

        const auto updated_text = std::string(128, 'z');
        for (auto index = std::size_t{}; index != 297; ++index) {
            if (index % 2 == 0) {
                output.set(state->rows[index], RowPatch<CopyTickRows>{.value = static_cast<i64>(index + 1000)});
            } else {
                output.set(state->rows[index], RowPatch<CopyTickRows>{.text = std::string_view{updated_text}});
            }
        }
        static_cast<void>(output.erase(state->rows[297]));
        static_cast<void>(output.erase(state->rows[298]));
        output.add(Row<CopyTickRows>{.id = 300, .text = std::nullopt, .value = 300});
    }
};

struct RetainedFrameTicks {
    RetainedFrameTicks(util::buffer bytes, allocator memory, const TimeSeriesType &type)
        : writer{bytes, memory}, reader{std::move(bytes), type} {}

    TimeSeriesTickWriter writer;
    TimeSeriesTickReader reader;
};

struct ReplayTwoFrameTicks {
    In<TSF<CopyFrame>, optional> input;
    In<TS<i64>> cycle;
    State<RetainedFrameTicks *> ticks;
    Out<TSF<CopyFrame>> output;

    void start(EvaluationContext *context) const {
        auto memory = context->runtime_graph().allocation();
        auto bytes = util::buffer::chain(256, memory);
        *ticks = memory.new_object<RetainedFrameTicks>(std::move(bytes), memory, output.runtime_type().type());
    }

    void evaluate(EvaluationContext *context) const {
        auto &retained = **ticks;
        static_cast<void>(retained.writer.write(input, context->evaluation_time()));
        if (*cycle != 2)
            return;
        if (!retained.reader.replay(output) || !retained.reader.replay(output))
            throw std::logic_error{"two retained TSF ticks were not available"};
    }

    void stop(EvaluationContext *context) const noexcept {
        auto memory = context->runtime_graph().allocation();
        memory.delete_object(*ticks);
        *ticks = nullptr;
    }
};

TEST_CASE("sampled string TSC copy retains replaced and removed long strings",
          "[feature:frame][series:tsc][operation:copy][feature:sampling]") {
    struct observation {
        bool valid{};
        bool modified{};
        std::vector<std::optional<std::string>> cells;
    };
    auto observations = std::vector<observation>{};
    const auto source = node<SampledStringSource>();
    const auto observe = node([&](In<TSC<string>, optional> input, In<TS<i64>> cycle, Out<TS<i64>> output) {
        auto result = observation{.valid = input.valid(), .modified = input.modified()};
        input.for_each_row([&](row_id_t id, std::size_t) {
            const auto cell = input.cell(id);
            if (cell)
                result.cells.emplace_back(*cell);
            else
                result.cells.emplace_back(std::nullopt);
        });
        observations.push_back(std::move(result));
        output.set(*cycle);
    });
    const auto graph = [&](wp<TS<i64>> cycle, wp<TS<i64>> signal) {
        return observe(operators::sample(signal, source(cycle)), cycle);
    };

    const auto result = run_graph(graph, input<TS<i64>>({0, 1, 2, 3}),
                                  input<TS<i64>>({0, literal::SKIP, literal::SKIP, 3}));

    CHECK(result.equals<i64>({0, 1, 2, 3}));
    REQUIRE(observations.size() == 4);
    CHECK(observations[0].valid);
    CHECK(observations[0].modified);
    CHECK(observations[0].cells == std::vector<std::optional<std::string>>{std::string(96, 'a'), std::nullopt});
    CHECK(observations[1].valid);
    CHECK_FALSE(observations[1].modified);
    CHECK(observations[1].cells == observations[0].cells);
    CHECK(observations[2].valid);
    CHECK_FALSE(observations[2].modified);
    CHECK(observations[2].cells == observations[0].cells);
    CHECK(observations[3].valid);
    CHECK(observations[3].modified);
    CHECK(observations[3].cells == std::vector<std::optional<std::string>>{std::nullopt});
}

TEST_CASE("feedback retains replaced and removed long TSC strings",
          "[feature:frame][series:tsc][feature:feedback][transition:update][transition:removal]") {
    struct observation {
        bool valid{};
        std::vector<std::optional<std::string>> cells;
    };
    auto observations = std::vector<observation>{};
    const auto source = node<SampledStringSource>();
    const auto observe = node([&](In<TSC<string>, optional> input, In<TS<i64>> cycle, Out<TS<i64>> output) {
        auto result = observation{.valid = input.valid()};
        input.for_each_row([&](row_id_t id, std::size_t) {
            const auto cell = input.cell(id);
            if (cell)
                result.cells.emplace_back(*cell);
            else
                result.cells.emplace_back(std::nullopt);
        });
        observations.push_back(std::move(result));
        output.set(*cycle);
    });
    const auto graph = [&](wp<TS<i64>> cycle) {
        auto retained = feedback<TSC<string>>("strings");
        retained = source(cycle);
        return observe(retained, cycle);
    };

    const auto result = run_graph(graph, std::array<i64, 4>{0, 1, 2, 3});

    CHECK(result.equals<i64>({0, 1, 2, 3}));
    REQUIRE(observations.size() == 4);
    CHECK_FALSE(observations[0].valid);
    CHECK(observations[1].valid);
    CHECK(observations[1].cells ==
          std::vector<std::optional<std::string>>{std::string(96, 'a'), std::nullopt});
    CHECK(observations[2].valid);
    CHECK(observations[2].cells ==
          std::vector<std::optional<std::string>>{std::string(96, 'b'), std::nullopt});
    CHECK(observations[3].valid);
    CHECK(observations[3].cells == std::vector<std::optional<std::string>>{std::nullopt});
}

TEST_CASE("gate preserves TSF row mapping across replay, live copy, and replay",
          "[feature:frame][series:tsf][feature:operator][operation:copy]") {
    struct observation {
        bool valid{};
        bool modified{};
        std::array<bool, 3> columns{};
        std::vector<row_id_t> rows;
        std::vector<row_id_t> changed;
        std::vector<row_id_t> removed;
        std::vector<std::array<std::optional<i64>, 3>> values;
    };
    auto observations = std::vector<observation>{};
    const auto source = node<GatedFrameSource>();
    const auto condition = node([](In<TS<i64>> cycle, Out<TS<bool>> output) {
        output.set(*cycle != 0 && *cycle != 4);
    });
    const auto observe = node([&](In<TSF<CopyFrame>, optional> input, In<TS<i64>> cycle,
                                  Out<TS<i64>> output) {
        auto result = observation{.valid = input.valid(), .modified = input.modified(),
                                  .columns = {input.column(0).modified(), input.column(1).modified(),
                                              input.column(2).modified()}};
        input.for_each_row([&](row_id_t id, std::size_t) {
            result.rows.push_back(id);
            result.values.push_back({input.cell<0>(id), input.cell<1>(id), input.cell<2>(id)});
        });
        input.for_each_changed([&](row_id_t id) { result.changed.push_back(id); });
        input.for_each_removed([&](row_id_t id) { result.removed.push_back(id); });
        observations.push_back(std::move(result));
        output.set(*cycle);
    });
    const auto graph = [&](wp<TS<i64>> cycle) {
        return observe(operators::gate(condition(cycle), source(cycle)), cycle);
    };

    const auto result = run_graph(graph, std::array<i64, 6>{0, 1, 2, 3, 4, 5});

    CHECK(result.equals<i64>({0, 1, 2, 3, 4, 5}));
    REQUIRE(observations.size() == 6);
    CHECK_FALSE(observations[0].valid);
    CHECK(observations[1].valid);
    CHECK(observations[1].modified);
    CHECK((observations[1].columns == std::array{true, true, true}));
    REQUIRE(observations[1].rows.size() == 1);
    CHECK((observations[1].values.front() == std::array<std::optional<i64>, 3>{1, 10, 100}));
    CHECK(observations[2].modified);
    CHECK((observations[2].columns == std::array{false, true, false}));
    REQUIRE(observations[2].rows.size() == 1);
    CHECK((observations[2].values.front() == std::array<std::optional<i64>, 3>{1, 11, 100}));
    CHECK(observations[3].modified);
    CHECK((observations[3].columns == std::array{false, false, true}));
    REQUIRE(observations[3].rows.size() == 1);
    CHECK((observations[3].values.front() == std::array<std::optional<i64>, 3>{1, 11, 101}));
    CHECK_FALSE(observations[4].modified);
    CHECK((observations[4].columns == std::array{false, false, false}));
    REQUIRE(observations[4].rows.size() == 1);
    CHECK((observations[4].values.front() == std::array<std::optional<i64>, 3>{1, 11, 101}));
    CHECK(observations[5].modified);
    CHECK((observations[5].columns == std::array{false, true, false}));
    REQUIRE(observations[5].rows.size() == 1);
    CHECK((observations[5].values.front() == std::array<std::optional<i64>, 3>{1, 12, 101}));
}

TEST_CASE("TSF child changes accumulate when one evaluation replays multiple records",
          "[feature:frame][series:tsf][feature:tick-replay]") {
    struct observation {
        bool valid{};
        bool modified{};
        std::array<bool, 3> columns{};
        std::vector<row_id_t> rows;
        std::vector<std::array<std::optional<i64>, 3>> values;
    };
    auto observations = std::vector<observation>{};
    const auto source = node<GatedFrameSource>();
    const auto replay = node<ReplayTwoFrameTicks>();
    const auto observe = node([&](In<TSF<CopyFrame>, optional> input, In<TS<i64>> cycle,
                                  Out<TS<i64>> output) {
        auto result = observation{.valid = input.valid(), .modified = input.modified(),
                                  .columns = {input.column(0).modified(), input.column(1).modified(),
                                              input.column(2).modified()}};
        input.for_each_row([&](row_id_t id, std::size_t) {
            result.rows.push_back(id);
            result.values.push_back({input.cell<0>(id), input.cell<1>(id), input.cell<2>(id)});
        });
        observations.push_back(std::move(result));
        output.set(*cycle);
    });
    const auto graph = [&](wp<TS<i64>> cycle) { return observe(replay(source(cycle), cycle), cycle); };

    const auto result = run_graph(graph, std::array<i64, 3>{0, 1, 2});

    CHECK(result.equals<i64>({0, 1, 2}));
    REQUIRE(observations.size() == 3);
    CHECK_FALSE(observations[0].valid);
    CHECK_FALSE(observations[1].valid);
    CHECK(observations[2].valid);
    CHECK(observations[2].modified);
    CHECK((observations[2].columns == std::array{true, true, true}));
    REQUIRE(observations[2].rows.size() == 1);
    CHECK((observations[2].values.front() == std::array<std::optional<i64>, 3>{1, 11, 100}));
}

TEST_CASE("TSF copy_tick forwards row and field deltas", "[feature:frame][series:tsf][operation:copy]") {
    struct observation {
        bool valid{};
        bool modified{};
        std::vector<row_id_t> rows;
        std::vector<row_id_t> changed;
        std::vector<row_id_t> removed;
        std::vector<row_id_t> value_modified;
        std::vector<row_id_t> other_modified;
        std::vector<std::array<std::optional<i64>, 3>> values;
    };
    auto observations = std::vector<observation>{};
    auto copy_cycles = std::vector<i64>{};
    const auto copy = node([&](In<TSF<CopyFrame>, optional> input, In<TS<i64>> cycle,
                              Out<TSF<CopyFrame>> output) {
        copy_cycles.push_back(*cycle);
        output.copy_tick(input);
    });
    const auto observe = node([&](In<TSF<CopyFrame>, optional> input, In<TS<i64>> cycle, Out<TS<i64>> output) {
        auto result = observation{.valid = input.valid(), .modified = input.modified()};
        input.for_each_row([&](row_id_t id, std::size_t) {
            result.rows.push_back(id);
            result.values.push_back({input.cell<0>(id), input.cell<1>(id), input.cell<2>(id)});
        });
        input.for_each_changed([&](row_id_t id) { result.changed.push_back(id); });
        input.for_each_removed([&](row_id_t id) { result.removed.push_back(id); });
        input.for_each_modified<1>([&](row_id_t id) { result.value_modified.push_back(id); });
        input.for_each_modified<2>([&](row_id_t id) { result.other_modified.push_back(id); });
        observations.push_back(std::move(result));
        output.set(*cycle);
    });
    const auto graph = [&](wp<TSF<CopyFrame>> input, wp<TS<i64>> cycle) {
        return observe(copy(input, cycle), cycle);
    };

    const auto updates = input<TSF<CopyFrame>>(
        {literal::TimeSeriesLiteral{}, {{{"id", i64{1}}, {"value", i64{10}}, {"other", i64{100}}}},
         {{{"id", i64{1}}, {"value", i64{11}}}}, literal::SKIP,
         {literal::REMOVE({{"id", i64{1}}})},
         {{{"id", i64{2}}, {"value", i64{20}}, {"other", i64{200}}}}, literal::INVALID,
         literal::TimeSeriesLiteral{}, {{{"id", i64{3}}, {"value", i64{30}}, {"other", i64{300}}}}});
    const auto cycles = std::array<i64, 9>{0, 1, 2, 3, 4, 5, 6, 7, 8};
    const auto result = run_graph(graph, updates, cycles);

    CHECK(result.equals<i64>({0, 1, 2, 3, 4, 5, 6, 7, 8}));
    CHECK(copy_cycles == std::vector<i64>{0, 1, 2, 3, 4, 5, 6, 7, 8});
    REQUIRE(observations.size() == cycles.size());
    CHECK(observations[0].valid);
    CHECK(observations[0].modified);
    CHECK(observations[0].rows.empty());
    REQUIRE(observations[1].rows.size() == 1);
    CHECK((observations[1].values.front() == std::array<std::optional<i64>, 3>{1, 10, 100}));
    CHECK(observations[2].changed == observations[1].rows);
    CHECK(observations[2].value_modified == observations[1].rows);
    CHECK(observations[2].other_modified.empty());
    CHECK((observations[2].values.front() == std::array<std::optional<i64>, 3>{1, 11, 100}));
    CHECK_FALSE(observations[3].modified);
    CHECK(observations[3].changed.empty());
    CHECK(observations[3].removed.empty());
    CHECK(observations[3].values == observations[2].values);
    CHECK(observations[4].rows.empty());
    CHECK(observations[4].removed == observations[1].rows);
    REQUIRE(observations[5].rows.size() == 1);
    CHECK((observations[5].values.front() == std::array<std::optional<i64>, 3>{2, 20, 200}));
    CHECK_FALSE(observations[6].valid);
    CHECK(observations[6].rows.empty());
    CHECK(observations[7].valid);
    CHECK(observations[7].modified);
    CHECK(observations[7].rows.empty());
    REQUIRE(observations[8].rows.size() == 1);
    CHECK((observations[8].values.front() == std::array<std::optional<i64>, 3>{3, 30, 300}));
}

TEST_CASE("TSF copy_tick batches disjoint field deltas across row blocks",
          "[feature:frame][series:tsf][operation:copy]") {
    struct observed_row {
        i64 id{};
        std::optional<std::string> text;
        std::optional<i64> value;
    };
    struct observation {
        std::vector<observed_row> rows;
        std::vector<i64> text_modified;
        std::vector<i64> value_modified;
        std::size_t removed{};
    };

    auto observations = std::vector<observation>{};
    const auto source = node<CopyTickSource>();
    const auto copy = node([](In<TSF<CopyTickRows>> input, Out<TSF<CopyTickRows>> output) {
        output.copy_tick(input);
    });
    const auto observe = node([&](In<TSF<CopyTickRows>, optional> input, In<TS<i64>> cycle,
                                  Out<TS<i64>> output) {
        auto result = observation{};
        input.for_each_row([&](row_id_t row, std::size_t) {
            const auto text = input.cell<1>(row);
            result.rows.push_back({*input.cell<0>(row),
                                   text ? std::optional<std::string>{std::string{*text}} : std::nullopt,
                                   input.cell<2>(row)});
        });
        input.for_each_modified<1>([&](row_id_t row) { result.text_modified.push_back(*input.cell<0>(row)); });
        input.for_each_modified<2>([&](row_id_t row) { result.value_modified.push_back(*input.cell<0>(row)); });
        input.for_each_removed([&](row_id_t) { ++result.removed; });
        observations.push_back(std::move(result));
        output.set(*cycle);
    });
    const auto graph = [&](wp<TS<i64>> cycle) { return observe(copy(source(cycle)), cycle); };
    const auto cycles = std::array<i64, 3>{0, 1, 2};
    const auto result = run_graph(graph, cycles);

    CHECK(result.equals<i64>({0, 1, 2}));
    REQUIRE(observations.size() == cycles.size());
    const auto &tick = observations[1];
    REQUIRE(tick.rows.size() == 299);
    CHECK(tick.text_modified.size() == 148);
    CHECK(tick.value_modified.size() == 149);
    CHECK(tick.removed == 2);
    for (const auto id : tick.text_modified) {
        CHECK(id % 2 == 1);
        CHECK(id < 297);
    }
    for (const auto id : tick.value_modified) {
        CHECK(id % 2 == 0);
        CHECK(id < 297);
    }

    const auto find_row = [&](i64 id) -> const observed_row * {
        const auto row = std::ranges::find(tick.rows, id, &observed_row::id);
        return row == tick.rows.end() ? nullptr : std::addressof(*row);
    };
    const auto *row_zero = find_row(0);
    const auto *row_255 = find_row(255);
    const auto *row_256 = find_row(256);
    const auto *row_299 = find_row(299);
    const auto *row_300 = find_row(300);
    REQUIRE(row_zero != nullptr);
    REQUIRE(row_255 != nullptr);
    REQUIRE(row_256 != nullptr);
    REQUIRE(row_299 != nullptr);
    REQUIRE(row_300 != nullptr);
    CHECK(row_zero->value == 1000);
    CHECK_FALSE(row_zero->text);
    CHECK(row_255->text == std::string(128, 'z'));
    CHECK(row_255->value == 255);
    CHECK(row_256->value == 1256);
    CHECK(row_256->text == std::string(128, static_cast<char>('a' + 256 % 26)));
    CHECK(row_299->value == 299);
    CHECK_FALSE(row_300->text);
    CHECK(row_300->value == 300);
}

TEST_CASE("TSF batch copy selects the first present source including null cells",
          "[feature:frame][series:tsf][operation:copy][feature:batch]") {
    const auto copy = node([](In<TSF<CopyFrame>> left, In<TSF<CopyFrame>> right,
                              Out<TSF<CopyFrame>> output) {
        if (output.valid() || !left.valid() || !right.valid())
            return;

        auto row_ids = std::array<std::vector<row_id_t>, 2>{};
        left.for_each_row([&](row_id_t id, std::size_t) { row_ids[0].push_back(id); });
        right.for_each_row([&](row_id_t id, std::size_t) { row_ids[1].push_back(id); });

        auto prepared = [&] {
            const auto input_storage = std::array{left.extension_descriptor(), right.extension_descriptor()};
            const auto key_sources = std::array{FrameColumnSource{0, 0}, FrameColumnSource{1, 0}};
            const auto value_sources = std::array{FrameColumnSource{0, 1}, FrameColumnSource{1, 1}};
            const auto other_sources = std::array{FrameColumnSource{0, 2}, FrameColumnSource{1, 2}};
            const auto columns = std::array{FrameColumnCopy{0, key_sources}, FrameColumnCopy{1, value_sources},
                                            FrameColumnCopy{2, other_sources}};
            return output.prepare_copy(input_storage, columns);
        }();

        const auto left_rows = std::array{row_ids[0][0], row_ids[0][1], no_row};
        const auto right_rows = std::array{row_ids[1][0], no_row, row_ids[1][1]};
        const auto block_rows = std::array{std::span<const row_id_t>{left_rows},
                                           std::span<const row_id_t>{right_rows}};
        auto output_ids = std::array<row_id_t, 3>{};
        output.add_batch(prepared, FrameCopyBlock{block_rows, {}}, output_ids);
    });
    const auto graph = [&](wp<TSF<CopyFrame>> left, wp<TSF<CopyFrame>> right) { return copy(left, right); };

    const auto left = input<TSF<CopyFrame>>({
        {{{"id", i64{1}}, {"value", NULL_VALUE}, {"other", i64{100}}},
         {{"id", i64{2}}, {"value", i64{20}}, {"other", i64{200}}}},
    });
    const auto right = input<TSF<CopyFrame>>({
        {{{"id", i64{1}}, {"value", i64{10}}, {"other", i64{1000}}},
         {{"id", i64{3}}, {"value", i64{30}}, {"other", i64{3000}}}},
    });

    const auto result = run_graph(graph, left, right);
    CHECK(result.equals({
        {{{"id", i64{1}}, {"value", NULL_VALUE}, {"other", i64{100}}},
         {{"id", i64{2}}, {"value", i64{20}}, {"other", i64{200}}},
         {{"id", i64{3}}, {"value", i64{30}}, {"other", i64{3000}}}},
    }));
}

TEST_CASE("TSF batch copy moves a prepared invocation handle",
          "[feature:frame][series:tsf][operation:copy][feature:batch]") {
    const auto copy = node([](In<TSF<CopyFrame>> input, Out<TSF<CopyFrame>> output) {
        if (!input.valid() || output.valid())
            return;

        auto row_ids = std::vector<row_id_t>{};
        input.for_each_row([&](row_id_t id, std::size_t) { row_ids.push_back(id); });
        const auto input_storage = std::array{input.extension_descriptor()};
        const auto id_sources = std::array{FrameColumnSource{0, 0}};
        const auto value_sources = std::array{FrameColumnSource{0, 1}};
        const auto other_sources = std::array{FrameColumnSource{0, 2}};
        const auto columns = std::array{FrameColumnCopy{0, id_sources}, FrameColumnCopy{1, value_sources},
                                        FrameColumnCopy{2, other_sources}};
        auto prepared = output.prepare_copy(input_storage, columns);
        auto moved = std::move(prepared);
        const auto block_rows = std::array{std::span<const row_id_t>{row_ids}};
        auto output_ids = std::vector<row_id_t>(row_ids.size());
        output.add_batch(moved, FrameCopyBlock{block_rows, {}}, output_ids);
    });
    const auto graph = [&](wp<TSF<CopyFrame>> input) { return copy(input); };
    const auto source = input<TSF<CopyFrame>>({
        {{{"id", i64{1}}, {"value", i64{10}}, {"other", i64{100}}},
         {{"id", i64{2}}, {"value", i64{20}}, {"other", i64{200}}}},
    });

    CHECK(run_graph(graph, source).equals({
        {{{"id", i64{1}}, {"value", i64{10}}, {"other", i64{100}}},
         {{"id", i64{2}}, {"value", i64{20}}, {"other", i64{200}}}},
    }));
}

TEST_CASE("TSF batch copy reads nullable double and symbol columns",
          "[feature:frame][series:tsf][operation:copy][feature:batch]") {
    const auto copy = node([](In<TSF<CopyNumericSymbolRows>> input, Out<TSF<CopyNumericSymbolRows>> output) {
        if (!input.valid() || output.valid())
            return;

        auto row_ids = std::vector<row_id_t>{};
        input.for_each_row([&](row_id_t id, std::size_t) { row_ids.push_back(id); });
        const auto input_storage = std::array{input.extension_descriptor()};
        const auto value_sources = std::array{FrameColumnSource{0, 0}};
        const auto code_sources = std::array{FrameColumnSource{0, 1}};
        const auto columns = std::array{FrameColumnCopy{0, value_sources}, FrameColumnCopy{1, code_sources}};
        auto prepared = output.prepare_copy(input_storage, columns);
        const auto block_rows = std::array{std::span<const row_id_t>{row_ids}};
        auto output_ids = std::vector<row_id_t>(row_ids.size());
        output.add_batch(prepared, FrameCopyBlock{block_rows, {}}, output_ids);
    });
    const auto graph = [&](wp<TSF<CopyNumericSymbolRows>> input) { return copy(input); };
    const auto source = input<TSF<CopyNumericSymbolRows>>({
        {{{"value", 1.25}, {"code", symbol{"one"}}},
         {{"value", NULL_VALUE}, {"code", NULL_VALUE}},
         {{"value", -2.5}, {"code", symbol{"three"}}}},
    });

    const auto result = run_graph(graph, source);
    INFO(result);
    CHECK(result.equals({{{"first", {{"value", 1.25}, {"code", symbol{"one"}}}},
                          {"second", {{"value", NULL_VALUE}, {"code", NULL_VALUE}}},
                          {"third", {{"value", -2.5}, {"code", symbol{"three"}}}}}}));
}

struct SelectiveFrameCopyState {
    std::array<row_id_t, 2> output_rows{};
};

struct SelectiveFrameCopy {
    In<TSF<CopyFrame>> input;
    State<SelectiveFrameCopyState> state;
    Out<TSF<CopyFrame>> output;

    void evaluate() const {
        auto input_storage = std::array{input.extension_descriptor()};
        auto source_rows = std::array<std::vector<row_id_t>, 1>{};
        input.for_each_row([&](row_id_t id, std::size_t) { source_rows[0].push_back(id); });
        const auto block_rows = std::array{std::span<const row_id_t>{source_rows[0]}};

        if (!output.valid()) {
            const auto id_sources = std::array{FrameColumnSource{0, 0}};
            const auto value_sources = std::array{FrameColumnSource{0, 1}};
            const auto other_sources = std::array{FrameColumnSource{0, 2}};
            const auto columns = std::array{FrameColumnCopy{0, id_sources}, FrameColumnCopy{1, value_sources},
                                            FrameColumnCopy{2, other_sources}};
            auto prepared = output.prepare_copy(input_storage, columns);
            output.add_batch(prepared, FrameCopyBlock{block_rows, {}}, state->output_rows);
            return;
        }

        const auto value_sources = std::array{FrameColumnSource{0, 1}};
        const auto columns = std::array{FrameColumnCopy{1, value_sources}};
        const auto selected_word = std::array<std::uint64_t, 1>{std::uint64_t{1} << 1};
        const auto selections = std::array{BatchSelection{selected_word.data(), 0}};
        auto prepared = output.prepare_copy(input_storage, columns);

        auto invalid_output_rows = state->output_rows;
        invalid_output_rows[0] = no_row;
        const auto empty_word = std::array<std::uint64_t, 1>{};
        const auto empty_selection = std::array{BatchSelection{empty_word.data(), 0}};
        auto rejected = false;
        try {
            output.set_batch(prepared, FrameCopyBlock{block_rows, empty_selection}, invalid_output_rows);
        } catch (const std::out_of_range &) {
            rejected = true;
        }
        if (!rejected)
            throw std::logic_error{"empty frame copy selection skipped row ID validation"};

        output.set_batch(prepared, FrameCopyBlock{block_rows, selections}, state->output_rows);
    }
};

TEST_CASE("TSF batch copy applies per-column row selections",
          "[feature:frame][series:tsf][operation:copy][feature:batch]") {
    const auto copy = node<SelectiveFrameCopy>();
    const auto graph = [&](wp<TSF<CopyFrame>> input) { return copy(input); };
    const auto source = input<TSF<CopyFrame>>({
        {{{"id", i64{1}}, {"value", i64{10}}, {"other", i64{100}}},
         {{"id", i64{2}}, {"value", i64{20}}, {"other", i64{200}}}},
        {{{"id", i64{1}}, {"value", i64{11}}}, {{"id", i64{2}}, {"value", i64{21}}}},
    });

    const auto result = run_graph(graph, source);
    INFO(result);
    CHECK(result.equals({
        {{{"id", i64{1}}, {"value", i64{10}}, {"other", i64{100}}},
         {{"id", i64{2}}, {"value", i64{20}}, {"other", i64{200}}}},
        {{{"id", i64{2}}, {"value", i64{21}}}},
    }));
}

TEST_CASE("TSF batch copy reads physical slots through a filtered frame view",
          "[feature:frame][series:tsf][operation:copy][feature:batch][feature:filter]") {
    const auto copy = node([](In<TSF<CopyFrame>> input, Out<TSF<CopyFrame>> output) {
        if (!input.valid() || output.valid())
            return;

        auto row_ids = std::vector<row_id_t>{};
        input.for_each_row([&](row_id_t id, std::size_t) { row_ids.push_back(id); });
        const auto input_storage = std::array{input.extension_descriptor()};
        const auto id_sources = std::array{FrameColumnSource{0, 0}};
        const auto value_sources = std::array{FrameColumnSource{0, 1}};
        const auto other_sources = std::array{FrameColumnSource{0, 2}};
        const auto columns = std::array{FrameColumnCopy{0, id_sources}, FrameColumnCopy{1, value_sources},
                                        FrameColumnCopy{2, other_sources}};
        auto prepared = output.prepare_copy(input_storage, columns);
        const auto block_rows = std::array{std::span<const row_id_t>{row_ids}};
        auto output_ids = std::vector<row_id_t>(row_ids.size());
        output.add_batch(prepared, FrameCopyBlock{block_rows, {}}, output_ids);
    });
    const auto graph = [&](wp<TSF<CopyFrame>> source) {
        return copy(frame::filter(source, col("id") > i64{1}));
    };
    const auto source = input<TSF<CopyFrame>>({
        {{{"id", i64{1}}, {"value", i64{10}}, {"other", i64{100}}},
         {{"id", i64{2}}, {"value", i64{20}}, {"other", i64{200}}}},
    });

    CHECK(run_graph(graph, source).equals({{{{"id", i64{2}}, {"value", i64{20}}, {"other", i64{200}}}}}));
}

TEST_CASE("TSF batch copy separates input row owners for duplicate routes",
          "[feature:frame][series:tsf][operation:copy][feature:batch]") {
    const auto copy = node([](In<TSF<CopyBatchRows>> input, Out<TSF<CopyBatchRows>> output) {
        if (!input.valid())
            return;

        auto row_ids = std::array<row_id_t, 2>{};
        auto row_index = std::size_t{};
        input.for_each_row([&](row_id_t id, std::size_t) { row_ids[row_index++] = id; });
        const auto descriptor = input.extension_descriptor();
        const auto inputs = std::array{descriptor, descriptor};
        const auto flag_sources = std::array{FrameColumnSource{0, 0}, FrameColumnSource{1, 0}};
        const auto text_sources = std::array{FrameColumnSource{0, 1}, FrameColumnSource{1, 1}};
        const auto value_sources = std::array{FrameColumnSource{0, 2}, FrameColumnSource{0, 2},
                                              FrameColumnSource{1, 2}};
        const auto columns = std::array{FrameColumnCopy{0, flag_sources}, FrameColumnCopy{1, text_sources},
                                        FrameColumnCopy{2, value_sources}};
        auto prepared = output.prepare_copy(inputs, columns);

        const auto first_input_rows = std::array{row_ids[0], no_row};
        const auto second_input_rows = std::array{no_row, row_ids[1]};
        const auto block_rows = std::array{std::span<const row_id_t>{first_input_rows},
                                           std::span<const row_id_t>{second_input_rows}};
        auto output_ids = std::array<row_id_t, 2>{};
        output.add_batch(prepared, FrameCopyBlock{block_rows, {}}, output_ids);
    });
    const auto graph = [&](wp<TSF<CopyBatchRows>> input) { return copy(input); };
    const auto source = input<TSF<CopyBatchRows>>({
        {{{"flag", true}, {"text", "first"}, {"value", i64{10}}},
         {{"flag", false}, {"text", "second"}, {"value", i64{20}}}},
    });

    const auto result = run_graph(graph, source);
    INFO(result);
    CHECK(result.equals({{{"first", {{"flag", true}, {"text", "first"}, {"value", i64{10}}}},
                          {"second", {{"flag", false}, {"text", "second"}, {"value", i64{20}}}}}}));
}

TEST_CASE("TSF batch copy maps repeated rows across blocks and bitmap words",
          "[feature:frame][series:tsf][operation:copy][feature:batch][feature:with_columns]") {
    constexpr auto source_count = std::size_t{640};
    constexpr auto output_count = std::size_t{1050};
    constexpr auto value_bitmap_offset = std::size_t{61};
    constexpr auto flag_bitmap_offset = std::size_t{7};
    constexpr auto selected_positions = std::array{std::size_t{0}, std::size_t{63}, std::size_t{64},
                                                  std::size_t{127}, std::size_t{128}, std::size_t{129},
                                                  std::size_t{191}, std::size_t{255}, std::size_t{259},
                                                  std::size_t{511}, std::size_t{512}, std::size_t{777},
                                                  std::size_t{1023}, std::size_t{1049}};
    constexpr auto selected_flag_positions = std::array{std::size_t{1}, std::size_t{64}, std::size_t{130},
                                                         std::size_t{512}, std::size_t{778}, std::size_t{1048}};

    struct observed_row {
        std::optional<bool> flag;
        std::optional<std::string> text;
        std::optional<i64> value;
        bool operator==(const observed_row &) const = default;
    };
    auto observations = std::vector<observed_row>{};

    const auto source = node([](In<TS<i64>> tick, Out<TSF<CopyBatchRows>> output) {
        if (*tick != 0)
            return;
        for (auto index = std::size_t{}; index != source_count; ++index) {
            const auto flag = index % 17 == 0 ? std::optional<bool>{} : std::optional<bool>{index % 2 == 0};
            const auto text = "row-" + std::to_string(index);
            const auto text_value = index % 19 == 0
                                        ? std::optional<std::string_view>{}
                                        : std::optional<std::string_view>{text};
            output.add(Row<CopyBatchRows>{.flag = flag, .text = text_value, .value = static_cast<i64>(index)});
        }
    });
    const auto copy = node([&](In<TSF<SCHEMA>> input, Out<TSF<CopyBatchRows>> output) {
        if (!input.valid())
            return;

        auto source_ids = std::vector<row_id_t>{};
        input.for_each_row([&](row_id_t id, std::size_t) { source_ids.push_back(id); });
        auto add_rows = std::vector<row_id_t>{};
        auto set_rows = std::vector<row_id_t>{};
        add_rows.reserve(output_count);
        set_rows.reserve(output_count);
        for (auto position = std::size_t{}; position != output_count; ++position) {
            add_rows.push_back(source_ids[(position * 53 + 7) % source_count]);
            set_rows.push_back(source_ids[(position * 37 + 11) % source_count]);
        }

        const auto input_storage = std::array{input.extension_descriptor()};
        const auto flag_source = std::array{FrameColumnSource{0, 0}};
        const auto text_source = std::array{FrameColumnSource{0, 1}};
        const auto value_source = std::array{FrameColumnSource{0, 2}};
        if (input_storage[0].column(flag_source[0].column).physical_rows ==
            input_storage[0].column(value_source[0].column).physical_rows)
            throw std::logic_error{"with_columns copy test requires borrowed and computed row owners"};
        const auto columns = std::array{FrameColumnCopy{0, flag_source}, FrameColumnCopy{1, text_source},
                                        FrameColumnCopy{2, value_source}};
        const auto add_block_rows = std::array{std::span<const row_id_t>{add_rows}};
        auto output_ids = std::vector<row_id_t>(output_count);
        auto add_plan = output.prepare_copy(input_storage, columns);
        output.add_batch(add_plan, FrameCopyBlock{add_block_rows, {}}, output_ids);

        const auto set_columns = std::array{FrameColumnCopy{0, flag_source}, FrameColumnCopy{2, value_source}};
        auto value_bitmap = std::array<std::uint64_t, (value_bitmap_offset + output_count + 63) / 64>{};
        for (const auto position : selected_positions) {
            const auto bit = value_bitmap_offset + position;
            value_bitmap[bit / 64] |= std::uint64_t{1} << (bit % 64);
        }
        auto flag_bitmap = std::array<std::uint64_t, (flag_bitmap_offset + output_count + 63) / 64>{};
        for (const auto position : selected_flag_positions) {
            const auto bit = flag_bitmap_offset + position;
            flag_bitmap[bit / 64] |= std::uint64_t{1} << (bit % 64);
        }
        const auto selections = std::array{BatchSelection{flag_bitmap.data(), flag_bitmap_offset},
                                            BatchSelection{value_bitmap.data(), value_bitmap_offset}};
        const auto set_block_rows = std::array{std::span<const row_id_t>{set_rows}};
        auto set_plan = output.prepare_copy(input_storage, set_columns);
        output.set_batch(set_plan, FrameCopyBlock{set_block_rows, selections}, output_ids);
    });
    const auto observe = node([&](In<TSF<CopyBatchRows>> input, In<TS<i64>> tick, Out<TS<i64>> output) {
        const auto flags = input.column("flag").view<bool>();
        const auto texts = input.column("text").view<string>();
        const auto values = input.column("value").view<i64>();
        input.for_each_row([&](row_id_t id, std::size_t) {
            const auto text = texts.cell(id);
            observations.push_back({flags.cell(id), text ? std::optional<std::string>{std::string{*text}}
                                                         : std::nullopt,
                                    values.cell(id)});
        });
        output.set(*tick);
    });
    const auto graph = [&](wp<TS<i64>> tick) {
        const auto input = source(tick);
        const auto computed = frame::with_columns(input, "value"_n = col("value") + i64{1000});
        return observe(copy(computed), tick);
    };

    CHECK(run_graph(graph, input<TS<i64>>({0})).equals<i64>({0}));
    REQUIRE(observations.size() == output_count);
    for (auto position = std::size_t{}; position != output_count; ++position) {
        const auto original = (position * 53 + 7) % source_count;
        auto flag_index = original;
        if (std::ranges::find(selected_flag_positions, position) != selected_flag_positions.end())
            flag_index = (position * 37 + 11) % source_count;
        auto value_index = original;
        if (std::ranges::find(selected_positions, position) != selected_positions.end())
            value_index = (position * 37 + 11) % source_count;
        const auto expected_flag = flag_index % 17 == 0 ? std::optional<bool>{}
                                                        : std::optional<bool>{flag_index % 2 == 0};
        const auto expected_text = original % 19 == 0
                                       ? std::optional<std::string>{}
                                       : std::optional<std::string>{"row-" + std::to_string(original)};
        CHECK((observations[position] == observed_row{expected_flag, expected_text,
                                                     static_cast<i64>(value_index + 1000)}));
    }
}

TEST_CASE("TSF batch copy rolls back rows rejected by output key validation",
          "[feature:frame][series:tsf][operation:copy][feature:batch][transition:rollback]") {
    const auto copy = node([](In<TSF<CopyFrame>> input, Out<TSF<CopyFrame>> output) {
        auto source_rows = std::vector<row_id_t>{};
        input.for_each_row([&](row_id_t id, std::size_t) { source_rows.push_back(id); });
        const auto input_storage = std::array{input.extension_descriptor()};
        const auto id_sources = std::array{FrameColumnSource{0, 0}};
        const auto value_sources = std::array{FrameColumnSource{0, 1}};
        const auto other_sources = std::array{FrameColumnSource{0, 2}};
        const auto columns = std::array{FrameColumnCopy{0, id_sources}, FrameColumnCopy{1, value_sources},
                                        FrameColumnCopy{2, other_sources}};
        auto prepared = output.prepare_copy(input_storage, columns);

        const auto duplicate_rows = std::array{source_rows[0], source_rows[0]};
        const auto duplicate_block_rows = std::array{std::span<const row_id_t>{duplicate_rows}};
        auto duplicate_output_ids = std::array<row_id_t, 2>{};
        auto rejected = false;
        try {
            output.add_batch(prepared, FrameCopyBlock{duplicate_block_rows, {}}, duplicate_output_ids);
        } catch (const std::invalid_argument &) {
            rejected = true;
        }
        if (!rejected || output.valid())
            throw std::logic_error{"invalid FrameCopy rows escaped key-validation rollback"};

        const auto valid_block_rows = std::array{std::span<const row_id_t>{source_rows}};
        auto output_ids = std::array<row_id_t, 2>{};
        output.add_batch(prepared, FrameCopyBlock{valid_block_rows, {}}, output_ids);
    });
    const auto graph = [&](wp<TSF<CopyFrame>> input) { return copy(input); };
    const auto source = input<TSF<CopyFrame>>({
        {{{"id", i64{1}}, {"value", i64{10}}, {"other", i64{100}}},
         {{"id", i64{2}}, {"value", i64{20}}, {"other", i64{200}}}},
    });

    const auto result = run_graph(graph, source);
    INFO(result);
    CHECK(result.equals({
        {{{"id", i64{1}}, {"value", i64{10}}, {"other", i64{100}}},
         {{"id", i64{2}}, {"value", i64{20}}, {"other", i64{200}}}},
    }));
}

TEST_CASE("computed TSF batch copy writes only computed columns",
          "[feature:frame][series:tsf][operation:copy][feature:batch][feature:computed]") {
    const auto copy = node([](In<TSF<CopyFrame>> input,
                              Out<TSF<CopyFrame>, frame::computed<"other">> output) {
        output.bind(input);
        if (!input.valid())
            return;

        auto row_ids = std::vector<row_id_t>{};
        input.for_each_row([&](row_id_t id, std::size_t) { row_ids.push_back(id); });
        const auto input_storage = std::array{input.extension_descriptor()};
        const auto other_sources = std::array{FrameColumnSource{0, 2}};
        const auto columns = std::array{FrameColumnCopy{2, other_sources}};
        const auto block_rows = std::array{std::span<const row_id_t>{row_ids}};
        auto prepared = output.prepare_copy(input_storage, columns);
        output.set_batch(prepared, FrameCopyBlock{block_rows, {}}, row_ids);
    });
    const auto graph = [&](wp<TSF<CopyFrame>> input) { return copy(input); };
    const auto source = input<TSF<CopyFrame>>({
        {{{"id", i64{1}}, {"value", i64{10}}, {"other", i64{100}}},
         {{"id", i64{2}}, {"value", i64{20}}, {"other", i64{200}}}},
    });

    const auto result = run_graph(graph, source);
    CHECK(result.equals({
        {{{"id", i64{1}}, {"value", i64{10}}, {"other", i64{100}}},
         {{"id", i64{2}}, {"value", i64{20}}, {"other", i64{200}}}},
    }));
}

TEST_CASE("TSF batch copy supports a wiring-time schema",
          "[feature:frame][series:tsf][operation:copy][feature:batch][feature:runtime-schema]") {
    auto memory = allocator{};
    const auto fields = std::array{SchemaField{symbol{"id"}, &cpp_scalar_type<i64>()},
                                   SchemaField{symbol{"value"}, &cpp_scalar_type<i64>()}};
    const auto &schema = anonymous_schema(fields);
    auto empty_ids = Column<i64>{std::vector<std::optional<i64>>{}};
    auto empty_values = Column<i64>{std::vector<std::optional<i64>>{}};
    const auto seed_columns = std::array{ColumnView<>{empty_ids.view()}, ColumnView<>{empty_values.view()}};
    auto seed = make_frame_value(memory, schema, 0, seed_columns);
    auto erased_seed = ScalarValue<>{seed, memory};
    auto seed_ticks = std::vector<std::optional<ScalarValue<>>>{};
    seed_ticks.emplace_back(erased_seed.view());
    auto command_ticks = std::vector<std::optional<ScalarValue<>>>{};
    command_ticks.emplace_back(ScalarValue<i64>{0});
    const auto inputs = std::array{GraphRunInput{erased_seed.runtime_type(), seed_ticks},
                                  GraphRunInput{cpp_scalar_runtime_type<i64>(), command_ticks}};

    const auto source = node([](In<TS<Frame<RUNTIME_COPY_SCHEMA>>> schema_seed, In<TS<i64>> command,
                                Out<TSF<RUNTIME_COPY_SCHEMA>> output) {
        static_cast<void>(schema_seed);
        if (*command != 0)
            return;
        const auto first_id_value = i64{1};
        const auto first_value_value = i64{10};
        const auto first_id = Scalar<i64>::from(first_id_value);
        const auto first_value = Scalar<i64>::from(first_value_value);
        const auto first = std::array<std::optional<Scalar<>>, 2>{Scalar<>::from(first_id),
                                                                  Scalar<>::from(first_value)};
        const auto second_id_value = i64{2};
        const auto second_value_value = i64{20};
        const auto second_id = Scalar<i64>::from(second_id_value);
        const auto second_value = Scalar<i64>::from(second_value_value);
        const auto second = std::array<std::optional<Scalar<>>, 2>{Scalar<>::from(second_id),
                                                                   Scalar<>::from(second_value)};
        static_cast<void>(output.add(first));
        static_cast<void>(output.add(second));
    });
    const auto copy = node([](In<TSF<RUNTIME_COPY_SCHEMA>> input, Out<TSF<RUNTIME_COPY_SCHEMA>> output) {
        if (!input.valid() || output.valid())
            return;

        const auto input_storage = std::array{input.extension_descriptor()};
        auto row_ids = std::vector<row_id_t>{};
        input.for_each_row([&](row_id_t id, std::size_t) { row_ids.push_back(id); });
        auto source_routes = std::vector<FrameColumnSource>(input.schema().field_count());
        auto columns = std::vector<FrameColumnCopy>{};
        columns.reserve(source_routes.size());
        for (auto index = std::size_t{}; index != source_routes.size(); ++index) {
            source_routes[index] = {0, static_cast<std::uint32_t>(index)};
            columns.push_back({static_cast<std::uint32_t>(index),
                               std::span<const FrameColumnSource>{std::addressof(source_routes[index]), 1}});
        }
        auto prepared = output.prepare_copy(input_storage, columns);
        const auto block_rows = std::array{std::span<const row_id_t>{row_ids}};
        auto output_ids = std::vector<row_id_t>(row_ids.size());
        output.add_batch(prepared, FrameCopyBlock{block_rows, {}}, output_ids);
    });
    auto observations = std::vector<std::vector<std::array<std::optional<i64>, 2>>>{};
    const auto observe = node([&](In<TSF<RUNTIME_COPY_SCHEMA>> input, In<TS<i64>> command,
                                  Out<TS<i64>> output) {
        auto rows = std::vector<std::array<std::optional<i64>, 2>>{};
        const auto ids = input.column(0).view<i64>();
        const auto values = input.column(1).view<i64>();
        input.for_each_row([&](row_id_t id, std::size_t) { rows.push_back({ids.cell(id), values.cell(id)}); });
        observations.push_back(std::move(rows));
        output.set(*command);
    });
    const auto graph = [&](wp<TS<Frame<RUNTIME_COPY_SCHEMA>>> schema_seed, wp<TS<i64>> command) {
        return observe(copy(source(schema_seed, command)), command);
    };

    CHECK(run_graph(graph, std::span<const GraphRunInput>{inputs}).equals<i64>({0}));
    REQUIRE(observations.size() == 1);
    CHECK(observations[0] ==
          std::vector<std::array<std::optional<i64>, 2>>{{i64{1}, i64{10}}, {i64{2}, i64{20}}});
}

TEST_CASE("TSF copy_tick copies a declared derived schema into its Base",
          "[feature:frame][series:tsf][operation:copy]") {
    struct observation {
        bool modified{};
        std::array<bool, 2> columns{};
        std::vector<row_id_t> rows;
        std::vector<row_id_t> changed;
        std::vector<std::array<std::optional<i64>, 2>> values;
    };
    auto observations = std::vector<observation>{};
    const auto copy = node([](In<TSF<CopyDerivedFrame>> input, Out<TSF<CopyBaseFrame>> output) {
        output.copy_tick(input);
    });
    const auto observe = node([&](In<TSF<CopyBaseFrame>, optional> input, In<TS<i64>> cycle,
                                  Out<TS<i64>> output) {
        auto result = observation{.modified = input.modified(),
                                  .columns = {input.column(0).modified(), input.column(1).modified()}};
        input.for_each_row([&](row_id_t id, std::size_t) {
            result.rows.push_back(id);
            result.values.push_back({input.cell<0>(id), input.cell<1>(id)});
        });
        input.for_each_changed([&](row_id_t id) { result.changed.push_back(id); });
        observations.push_back(std::move(result));
        output.set(*cycle);
    });
    const auto graph = [&](wp<TSF<CopyDerivedFrame>> input, wp<TS<i64>> cycle) {
        return observe(copy(input), cycle);
    };

    const auto source = input<TSF<CopyDerivedFrame>>(
        {literal::TimeSeriesLiteral{}, {{{"id", i64{1}}, {"value", i64{10}}, {"extra", i64{100}}}},
         {{{"id", i64{1}}, {"extra", i64{101}}}}, {{{"id", i64{1}}, {"value", i64{11}}}}});
    const auto cycles = std::array<i64, 4>{0, 1, 2, 3};
    const auto result = run_graph(graph, source, cycles);

    CHECK(result.equals<i64>({0, 1, 2, 3}));
    REQUIRE(observations.size() == cycles.size());
    CHECK(observations[1].modified);
    REQUIRE(observations[1].rows.size() == 1);
    CHECK((observations[1].values.front() == std::array<std::optional<i64>, 2>{1, 10}));
    CHECK(observations[2].modified);
    CHECK((observations[2].columns == std::array{false, false}));
    CHECK(observations[2].changed.empty());
    CHECK(observations[2].values == observations[1].values);
    CHECK(observations[3].modified);
    CHECK((observations[3].columns == std::array{false, true}));
    CHECK(observations[3].changed == observations[1].rows);
    CHECK((observations[3].values.front() == std::array<std::optional<i64>, 2>{1, 11}));
}

TEST_CASE("TSF copy_tick copies runtime-schema inheritance into a declared Base",
          "[feature:frame][series:tsf][operation:copy]") {
    const auto &base_schema = static_cast<const Schema &>(frame_schema_type<CopyBaseFrame>());
    const auto derived_fields = std::array{SchemaField{util::symbol{"extra"}, &cpp_scalar_type<i64>()}};
    const auto &derived_schema = schema(util::symbol{"RuntimeCopyDerived"}, new_runtime_schema_id(), &base_schema,
                                        derived_fields);
    const auto &runtime = frame_time_series_runtime_type<SCHEMA>(
        frame_series_type(derived_schema, TimeSeriesGuarantee::ordinary));

    struct observation {
        bool modified{};
        std::vector<row_id_t> rows;
        std::vector<std::array<std::optional<i64>, 2>> values;
    };
    auto observations = std::vector<observation>{};
    const auto copy = node([](In<TSF<CopyBaseFrame>> input, Out<TSF<CopyBaseFrame>> output) {
        output.copy_tick(input);
    });
    const auto observe = node([&](In<TSF<CopyBaseFrame>, optional> input, Out<TS<i64>> output) {
        auto result = observation{.modified = input.modified()};
        input.for_each_row([&](row_id_t id, std::size_t) {
            result.rows.push_back(id);
            result.values.push_back({input.cell<0>(id), input.cell<1>(id)});
        });
        observations.push_back(std::move(result));
        output.set(static_cast<i64>(observations.size() - 1));
    });
    const auto graph = [&](wp<TSF<CopyBaseFrame>> input) { return observe(copy(input)); };
    const auto result = run_graph(
        graph, hg::input(runtime.type(), {literal::TimeSeriesLiteral{},
                                   {{{"id", i64{7}}, {"value", i64{70}}, {"extra", i64{700}}}}}));

    CHECK(result.equals<i64>({0, 1}));
    REQUIRE(observations.size() == 2);
    CHECK(observations[0].modified);
    CHECK(observations[0].rows.empty());
    REQUIRE(observations[1].rows.size() == 1);
    CHECK((observations[1].values.front() == std::array<std::optional<i64>, 2>{7, 70}));
}

TEST_CASE("TSF copy_tick preserves row membership for a zero-field Base",
          "[feature:frame][series:tsf][operation:copy]") {
    struct observation {
        bool modified{};
        std::size_t size{};
        std::vector<row_id_t> changed;
        std::vector<row_id_t> removed;
    };
    auto observations = std::vector<observation>{};
    const auto copy = node([](In<TSF<CopyDerivedFromZeroFieldBase>> input,
                              Out<TSF<CopyZeroFieldBase>> output) { output.copy_tick(input); });
    const auto observe = node([&](In<TSF<CopyZeroFieldBase>, optional> input, In<TS<i64>> cycle,
                                  Out<TS<i64>> output) {
        auto result = observation{.modified = input.modified(), .size = input.size()};
        input.for_each_changed([&](row_id_t id) { result.changed.push_back(id); });
        input.for_each_removed([&](row_id_t id) { result.removed.push_back(id); });
        observations.push_back(std::move(result));
        output.set(*cycle);
    });
    const auto graph = [&](wp<TSF<CopyDerivedFromZeroFieldBase>> input, wp<TS<i64>> cycle) {
        return observe(copy(input), cycle);
    };
    const auto source = input<TSF<CopyDerivedFromZeroFieldBase>>(
        {literal::TimeSeriesLiteral{}, {{{"id", i64{3}}, {"extra", i64{30}}}},
         {{{"id", i64{3}}, {"extra", i64{31}}}}, {literal::REMOVE({{"id", i64{3}}})}});
    const auto cycles = std::array<i64, 4>{0, 1, 2, 3};
    const auto result = run_graph(graph, source, cycles);

    CHECK(result.equals<i64>({0, 1, 2, 3}));
    REQUIRE(observations.size() == cycles.size());
    CHECK(observations[1].modified);
    CHECK(observations[1].size == 1);
    CHECK(observations[1].changed.size() == 1);
    CHECK(observations[2].modified);
    CHECK(observations[2].size == 1);
    CHECK(observations[2].changed.empty());
    CHECK(observations[2].removed.empty());
    CHECK(observations[3].modified);
    CHECK(observations[3].size == 0);
    CHECK(observations[3].removed == observations[1].changed);
}

TEST_CASE("copy_tick publishes a TSC tick when row deltas cancel", "[feature:frame][series:tsc][operation:copy]") {
    struct observation {
        bool valid{};
        bool modified{};
        bool provider_matches{};
        std::size_t size{};
        std::vector<row_id_t> changed;
        std::vector<row_id_t> removed;
    };
    auto observations = std::vector<observation>{};
    auto output_provider_matches = false;
    const auto write = node([](In<TS<i64>> cycle, Out<TSC<i64>> output) {
        if (*cycle == 0) {
            output.clear();
        } else if (*cycle == 1) {
            const auto id = output.add(42);
            static_cast<void>(output.erase(id));
        }
    });
    const auto copy = node([&](In<TSC<i64>, optional> input, In<TS<i64>> cycle, Out<TSC<i64>> output) {
        output.visit([&](const Out<TS_T> *provider) {
            output_provider_matches = &provider->runtime_type() == &output.runtime_type();
        }, ddv::noop);
        output.copy_tick(input);
    });
    const auto observe = node([&](In<TSC<i64>, optional> input, In<TS<i64>> cycle, Out<TS<i64>> output) {
        auto result = observation{.valid = input.valid(), .modified = input.modified()};
        input.visit([&](const In<TS_T> *provider) {
            result.provider_matches = &provider->runtime_type() == &input.runtime_type();
        }, ddv::noop);
        result.size = input.size();
        input.for_each_changed([&](row_id_t id) { result.changed.push_back(id); });
        input.for_each_removed([&](row_id_t id) { result.removed.push_back(id); });
        observations.push_back(std::move(result));
        output.set(*cycle);
    });
    const auto graph = [&](wp<TS<i64>> cycle) { return observe(copy(write(cycle), cycle), cycle); };
    const auto result = run_graph(graph, std::array<i64, 3>{0, 1, 2});

    CHECK(result.equals<i64>({0, 1, 2}));
    REQUIRE(observations.size() == 3);
    CHECK(observations[0].valid);
    CHECK(observations[0].modified);
    CHECK(observations[0].provider_matches);
    CHECK(output_provider_matches);
    CHECK(observations[0].size == 0);
    CHECK(observations[1].modified);
    CHECK(observations[1].size == 0);
    CHECK(observations[1].changed.empty());
    CHECK(observations[1].removed.empty());
    CHECK_FALSE(observations[2].modified);
}

TEST_CASE("copy_tick publishes TSF child ticks when row deltas cancel",
          "[feature:frame][series:tsf][operation:copy]") {
    struct observation {
        bool valid{};
        bool modified{};
        bool provider_matches{};
        std::array<bool, 3> columns{};
        std::size_t size{};
        std::vector<row_id_t> changed;
        std::vector<row_id_t> removed;
    };
    auto observations = std::vector<observation>{};
    auto output_provider_matches = false;
    const auto write = node([](In<TS<i64>> cycle, Out<TSF<CopyFrame>> output) {
        if (*cycle == 0) {
            output.clear();
        } else if (*cycle == 1) {
            const auto id = output.add(Row<CopyFrame>{.id = i64{1}, .value = i64{10}, .other = i64{100}});
            static_cast<void>(output.erase(id));
        }
    });
    const auto copy = node([&](In<TSF<CopyFrame>, optional> input, In<TS<i64>> cycle,
                               Out<TSF<CopyFrame>> output) {
        output.visit([&](const Out<TS_T> *provider) {
            output_provider_matches = &provider->runtime_type() == &output.runtime_type();
        }, ddv::noop);
        output.copy_tick(input);
    });
    const auto observe = node([&](In<TSF<CopyFrame>, optional> input, In<TS<i64>> cycle, Out<TS<i64>> output) {
        auto result = observation{.valid = input.valid(),
                                  .modified = input.modified(),
                                  .provider_matches = false,
                                  .columns = {input.column(0).modified(), input.column(1).modified(),
                                              input.column(2).modified()},
                                  .size = input.size()};
        input.visit([&](const In<TS_T> *provider) {
            result.provider_matches = &provider->runtime_type() == &input.runtime_type();
        }, ddv::noop);
        input.for_each_changed([&](row_id_t id) { result.changed.push_back(id); });
        input.for_each_removed([&](row_id_t id) { result.removed.push_back(id); });
        observations.push_back(std::move(result));
        output.set(*cycle);
    });
    const auto graph = [&](wp<TS<i64>> cycle) { return observe(copy(write(cycle), cycle), cycle); };
    const auto result = run_graph(graph, std::array<i64, 3>{0, 1, 2});

    CHECK(result.equals<i64>({0, 1, 2}));
    REQUIRE(observations.size() == 3);
    CHECK(observations[0].valid);
    CHECK(observations[0].modified);
    CHECK(observations[0].provider_matches);
    CHECK(output_provider_matches);
    CHECK((observations[0].columns == std::array{true, true, true}));
    CHECK(observations[1].modified);
    CHECK((observations[1].columns == std::array{true, true, true}));
    CHECK(observations[1].size == 0);
    CHECK(observations[1].changed.empty());
    CHECK(observations[1].removed.empty());
    CHECK_FALSE(observations[2].modified);
    CHECK((observations[2].columns == std::array{false, false, false}));
}

TEST_CASE("full TSF copy republishes child ticks for an already valid empty frame",
          "[feature:frame][series:tsf][operation:copy]") {
    auto observations = std::vector<std::array<bool, 4>>{};
    const auto copy = node([](In<TSF<CopyFrame>> input, In<TS<i64>> cycle, Out<TSF<CopyFrame>> output) {
        output.copy(input);
    });
    const auto observe = node([&](In<TSF<CopyFrame>, optional> input, In<TS<i64>> cycle, Out<TS<i64>> output) {
        observations.push_back({input.valid(), input.modified(), input.column(0).modified(),
                                input.column(1).modified()});
        output.set(*cycle);
    });
    const auto graph = [&](wp<TSF<CopyFrame>> input, wp<TS<i64>> cycle) { return observe(copy(input, cycle), cycle); };
    const auto result = run_graph(graph, input<TSF<CopyFrame>>({literal::TimeSeriesLiteral{}}),
                                  std::array<i64, 2>{0, 1});

    CHECK(result.equals<i64>({0, 1}));
    REQUIRE(observations.size() == 2);
    CHECK((observations[0] == std::array{true, true, true, true}));
    CHECK((observations[1] == std::array{true, true, true, true}));
}

template <template <typename, auto...> typename Field> struct EmptyCopyFrame {};

TEST_CASE("TSF copy_tick forwards a nonempty zero-column frame", "[feature:frame][series:tsf][operation:copy]") {
    auto valid = false;
    auto modified = false;
    auto size = std::size_t{};
    const auto write = node([](In<TS<i64>> command, Out<TSF<EmptyCopyFrame>> output) {
        if (*command == 0)
            static_cast<void>(output.add(Row<EmptyCopyFrame>{}));
    });
    const auto copy = node([](In<TSF<EmptyCopyFrame>> input, Out<TSF<EmptyCopyFrame>> output) {
        output.copy_tick(input);
    });
    const auto observe = node([&](In<TSF<EmptyCopyFrame>, optional> input, Out<TS<i64>> output) {
        valid = input.valid();
        modified = input.modified();
        size = input.size();
        output.set(0);
    });
    const auto graph = [&](wp<TS<i64>> command) { return observe(copy(write(command))); };
    const auto result = run_graph(graph, std::array<i64, 1>{0});

    CHECK(result.equals<i64>({0}));
    CHECK(valid);
    CHECK(modified);
    CHECK(size == 1);
}

TEST_CASE("delay replays ordinary frame column and frame values",
          "[feature:frame][feature:timed-scheduling][series:value][operation:delay]") {
    const auto delay_column = [](wp<TS<Column<i64>>> input) {
        return operators::delay(input, timedelta_t{1});
    };
    const auto column_result = run_graph(
        delay_column, input<TS<Column<i64>>>({{i64{1}, i64{2}}, {i64{3}}}));
    CHECK(column_result.equals<Column<i64>>({std::nullopt, Column<i64>{{i64{1}, i64{2}}}, Column<i64>{{i64{3}}}}));

    const auto delay_frame = [](wp<TS<Frame<CopyFrame>>> input) {
        return operators::delay(input, timedelta_t{1});
    };
    const auto frame_result = run_graph(
        delay_frame,
        input<TS<Frame<CopyFrame>>>({{{"id", {i64{1}, i64{2}}}, {"value", {i64{10}, i64{20}}},
                                      {"other", {i64{100}, i64{200}}}},
                                     {{"id", {i64{3}}}, {"value", {i64{30}}}, {"other", {i64{300}}}}}));
    const auto first_frame = ScalarValue<Frame<CopyFrame>>::from_literal(
        {{"id", {i64{1}, i64{2}}}, {"value", {i64{10}, i64{20}}}, {"other", {i64{100}, i64{200}}}});
    const auto second_frame = ScalarValue<Frame<CopyFrame>>::from_literal(
        {{"id", {i64{3}}}, {"value", {i64{30}}}, {"other", {i64{300}}}});
    CHECK(frame_result.equals<Frame<CopyFrame>>(
        {std::nullopt, first_frame.view().value(), second_frame.view().value()}));
}


struct ReplayRemappedFrameTicks {
    In<TSF<CopyFrame>> input;
    In<TS<i64>> cycle;
    State<RetainedFrameTicks *> ticks;
    Out<TSF<CopyFrame>> output;

    void start(EvaluationContext *context) const {
        auto memory = context->runtime_graph().allocation();
        auto bytes = util::buffer::chain(256, memory);
        *ticks = memory.new_object<RetainedFrameTicks>(std::move(bytes), memory, output.runtime_type().type());
    }
    void evaluate(EvaluationContext *context) const {
        auto &retained = **ticks;
        static_cast<void>(retained.writer.write(input, context->evaluation_time()));
        if (*cycle != 2)
            return;
        REQUIRE(retained.reader.replay(output));
        REQUIRE(retained.reader.replay(output));
    }
    void stop(EvaluationContext *context) const noexcept {
        context->runtime_graph().allocation().delete_object(*ticks);
    }
};

TEST_CASE("retained keyed frame ticks replay simultaneous remapping after removals",
          "[feature:frame][series:tsf][feature:sampling][feature:tick-replay]") {
    const auto choose = node([](In<TS<bool>> select, In<REF<TSF<CopyFrame>>> first,
                                In<REF<TSF<CopyFrame>>> second, Out<REF<TSF<CopyFrame>>> output) {
        output.copy(*select ? second : first);
    });
    const auto replay = node<ReplayRemappedFrameTicks>();
    const auto observe = node([](In<TSF<CopyFrame>, optional> input, In<TS<i64>> cycle, Out<TS<i64>> output) {
        if (*cycle == 2) {
            auto values = std::vector<std::pair<i64, i64>>{};
            input.for_each_row([&](row_id_t id, std::size_t) {
                values.emplace_back(*input.cell<0>(id), *input.cell<1>(id));
            });
            std::ranges::sort(values);
            CHECK(values == std::vector<std::pair<i64, i64>>{{10, 110}, {20, 220}, {40, 400}});
        }
        output.set(*cycle);
    });
    const auto graph = [&](wp<TS<bool>> select, wp<TSF<CopyFrame>> first, wp<TSF<CopyFrame>> second,
                           wp<TS<i64>> cycle) {
        return observe(replay(choose(select, first, second), cycle), cycle);
    };
    const auto first = input<TSF<CopyFrame>>({
        {{{"id", i64{10}}, {"value", i64{100}}}, {{"id", i64{20}}, {"value", i64{200}}},
         {{"id", i64{30}}, {"value", i64{300}}}}, literal::SKIP, literal::SKIP});
    const auto second = input<TSF<CopyFrame>>({
        {{{"id", i64{20}}, {"value", i64{220}}}, {{"id", i64{40}}, {"value", i64{400}}},
         {{"id", i64{10}}, {"value", i64{110}}}}, literal::SKIP, literal::SKIP});
    CHECK(run_graph(graph, std::array{false, true, true}, first, second,
                    std::array<i64, 3>{0, 1, 2}).equals<i64>({0, 1, 2}));
}

} // namespace
