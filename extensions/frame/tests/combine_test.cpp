#include <catch2/catch_test_macros.hpp>

#include <hg/frame/frame.hpp>
#include <hg/library/operators.hpp>
#include <hg/run_graph.hpp>

#include <chrono>
#include <array>
#include <string_view>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {

using namespace hg;
using namespace hg::frame;
using namespace hg::literals;

template <template <typename, auto...> typename Field> struct ScalarColumnRows {
    Field<i64> count;
    Field<double> ratio;
};
template <template <typename, auto...> typename Field> struct ReversedScalarColumnRows {
    Field<double> ratio;
    Field<i64> count;
};
template <template <typename, auto...> typename Field> struct AllScalarColumnRows {
    Field<bool> enabled;
    Field<i64> count;
    Field<double> ratio;
    Field<string> label;
    Field<symbol> venue;
    Field<date_t> day;
    Field<date_time_t> timestamp;
};

template <template <typename, auto...> typename Field> struct KeyedCombineSource {
    Field<i64> id;
    Field<i64> count;
    Field<double> price;

    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

template <template <typename, auto...> typename Field> struct KeyedCombineResult {
    Field<double> price;
    Field<i64> key_alias;

    static SchemaMetadata metadata() { return key_metadata<"key_alias">(); }
};

template <template <typename, auto...> typename Field> struct CompositeKeyedCombineSource {
    Field<symbol> venue;
    Field<double> price;
    Field<i64> id;

    static SchemaMetadata metadata() { return key_metadata<"id", "venue">(); }
};

template <template <typename, auto...> typename Field> struct CompositeKeyedCombineResult {
    Field<symbol> venue_alias;
    Field<double> price;
    Field<i64> id_alias;

    static SchemaMetadata metadata() { return key_metadata<"id_alias", "venue_alias">(); }
};

template <template <typename, auto...> typename Field> struct UnkeyedCombineSource {
    Field<double> price;
};
template <template <typename, auto...> typename Field> struct FilteredCombineResult {
    Field<double> full;
    Field<double> filtered;
};

template <template <typename, auto...> typename Field> struct CombinedUpdateSource {
    Field<i64> left;
    Field<i64> right;
};

template <template <typename, auto...> typename Field> struct CombinedUpdateResult {
    Field<i64> left;
    Field<i64> right;
};

template <template <typename, auto...> typename Field>
using RuntimeCombineSchema = SchemaVariableDeclaration<"FRAME_COMBINE_RUNTIME_SCHEMA">;
template <template <typename, auto...> typename Field>
using PartialCombineSchema = SchemaVariableDeclaration<"FRAME_COMBINE_PARTIAL_SCHEMA">;

template <template <typename, auto...> typename Field> struct CombinedTsbRow {
    Field<TS<i64>> count;
};

struct CombinedUpdateState {
    row_id_t id{no_row};
};

struct CombinedUpdateWriter {
    In<TS<i64>> command;
    State<CombinedUpdateState> state;
    Out<TSF<CombinedUpdateSource>> output;

    void evaluate() const {
        switch (*command) {
        case 1:
            state->id = output.add(Row<CombinedUpdateSource>{.left = 10, .right = 100});
            return;
        case 2:
            output.set(state->id, RowPatch<CombinedUpdateSource>{.left = 11});
            return;
        case 3:
            output.set(state->id, RowPatch<CombinedUpdateSource>{.right = 101});
            return;
        default:
            return;
        }
    }
};

struct CombinedUpdateObservation {
    bool valid{};
    bool modified{};
    std::vector<row_id_t> left_modified;
    std::vector<row_id_t> right_modified;
    std::vector<std::optional<i64>> left;
    std::vector<std::optional<i64>> right;
};

TEST_CASE("combine builds a frame snapshot from named scalar columns", "[feature:frame][feature:combine]") {
    const auto counts = input<TS<Column<i64>>>({{i64{1}, NULL_VALUE, i64{3}}, {i64{4}, i64{5}, i64{6}}});
    const auto ratios = input<TS<Column<double>>>({{0.5, 1.5, NULL_VALUE}, {2.5, 3.5, 4.5}});
    const auto graph = [](wp<TS<Column<i64>>> count, wp<TS<Column<double>>> ratio) {
        return operators::combine[type<TS<Frame<ScalarColumnRows>>>]("count"_n = count, "ratio"_n = ratio);
    };

    const auto first = ScalarValue<Frame<ScalarColumnRows>>::from_literal(
        {{"count", {i64{1}, NULL_VALUE, i64{3}}}, {"ratio", {0.5, 1.5, NULL_VALUE}}});
    const auto second = ScalarValue<Frame<ScalarColumnRows>>::from_literal(
        {{"count", {i64{4}, i64{5}, i64{6}}}, {"ratio", {2.5, 3.5, 4.5}}});

    CHECK(run_graph(graph, counts, ratios).equals<Frame<ScalarColumnRows>>(
        {first.view().value(), second.view().value()}));
}

TEST_CASE("combine infers a TSF output schema when the caller does not request one",
          "[feature:frame][feature:combine][declaration:generic][schema:unnamed]") {
    const auto source = input<TS<Frame<UnkeyedCombineSource>>>({
        {{"price", {1.5, 2.5}}}
    });
    const auto graph = [](wp<TS<Frame<UnkeyedCombineSource>>> frame) {
        const auto series = operators::convert[type<TSF<UnkeyedCombineSource>>](frame)
                                .as<TSF<UnkeyedCombineSource>>();
        const auto columns = bundle("price"_n = select_column<"price">(series));
        const auto combined = operators::combine(columns);
        return operators::len_(combined).as<TS<i64>>();
    };

    CHECK(run_graph(graph, source).equals<i64>({2}));
}

TEST_CASE("combine infers partial TSF schemas for named and positional TSC columns",
          "[feature:frame][feature:combine][declaration:partially-generic]") {
    const auto source = input<TS<Frame<ScalarColumnRows>>>({{{"count", {i64{1}, i64{2}}}, {"ratio", {0.5, 1.5}}}});
    const auto graph = [](wp<TS<Frame<ScalarColumnRows>>> frame) {
        const auto series = operators::convert[type<TSF<ScalarColumnRows>>](frame).as<TSF<ScalarColumnRows>>();
        const auto count = select_column<"count">(series);
        const auto ratio = select_column<"ratio">(series);
        const auto named = operators::combine[type<TSF<PartialCombineSchema>>]("count"_n = count);
        const auto positional =
            operators::combine[type<TSF<PartialCombineSchema>>](bundle("ratio"_n = ratio));
        const auto &named_schema = static_cast<const Schema &>(
            static_cast<const FrameSeriesType &>(named.type()).schema_type());
        const auto &positional_schema = static_cast<const Schema &>(
            static_cast<const FrameSeriesType &>(positional.type()).schema_type());
        CHECK(named_schema.field_count() == 1);
        CHECK(named_schema.field(0).name == util::symbol{"count"});
        CHECK(named_schema.field(0).type == &cpp_scalar_type<i64>());
        CHECK(named_schema.metadata().empty());
        CHECK(positional_schema.field_count() == 1);
        CHECK(positional_schema.field(0).name == util::symbol{"ratio"});
        CHECK(positional_schema.field(0).type == &cpp_scalar_type<double>());
        CHECK(positional_schema.metadata().empty());
        return operators::add(operators::len_(named), operators::len_(positional)).as<TS<i64>>();
    };

    CHECK(run_graph(graph, source).equals<i64>({4}));
}

TEST_CASE("combine infers a partial TS<Frame> schema from positional scalar Columns",
          "[feature:frame][feature:combine][declaration:partially-generic]") {
    const auto values = input<TS<Column<i64>>>({{i64{10}, i64{20}}});
    const auto observe = node([](In<TS<Frame<SCHEMA>>> frame, Out<TS<i64>> output) {
        const auto &schema = frame.value_view().value().schema();
        CHECK(schema.field_count() == 1);
        CHECK(schema.field(0).name == util::symbol{"count"});
        CHECK(schema.field(0).type == &cpp_scalar_type<i64>());
        output.set(static_cast<i64>(frame.value_view().value().size()));
    });
    const auto graph = [&](wp<TS<Column<i64>>> input) {
        const auto named = operators::combine[type<TS<Frame<SCHEMA>>>]("count"_n = input);
        const auto positional = operators::combine[type<TS<Frame<SCHEMA>>>](bundle("count"_n = input));
        return operators::add(observe(named), observe(positional)).as<TS<i64>>();
    };

    CHECK(run_graph(graph, values).equals<i64>({4}));
}

TEST_CASE("explicit TSB combine remains a core bundle result",
          "[feature:frame][feature:combine][series:tsb]") {
    const auto values = input<TS<i64>>({i64{10}, i64{20}});
    const auto graph = [](wp<TS<i64>> value) {
        const auto row = operators::combine[type<TSB<CombinedTsbRow>>]("count"_n = value);
        CHECK(type_cast<TimeSeriesBundleType>(&row.type()) != nullptr);
        const auto frame = operators::collect[type<TSF<SCHEMA>>](row);
        return operators::len_(frame).as<TS<i64>>();
    };

    CHECK(run_graph(graph, values).equals<i64>({1, 2}));
}

TEST_CASE("combine infers a frame snapshot schema from a positional bundle of scalar Columns",
          "[feature:frame][feature:combine][declaration:generic][schema:unnamed]") {
    const auto source = input<TS<Column<i64>>>({{i64{10}, i64{20}}});
    const auto observe = node([](In<TS<Frame<RuntimeCombineSchema>>> frame, Out<TS<i64>> output) {
        output.set(static_cast<i64>(frame.value_view().value().size()));
    });
    const auto graph = [&](wp<TS<Column<i64>>> values) {
        const auto columns = bundle("count"_n = values);
        return observe(operators::combine(columns));
    };

    CHECK(run_graph(graph, source).equals<i64>({2}));
}

TEST_CASE("combine honors a runtime-requested TSF output schema",
          "[feature:frame][feature:combine][declaration:runtime]") {
    const auto fields = std::array{SchemaField{symbol{"price"}, &cpp_scalar_type<double>()}};
    const auto &schema = anonymous_schema(fields);
    const auto &runtime_type = frame_series_type(schema, TimeSeriesGuarantee::ordinary);
    const auto source = input<TS<Frame<UnkeyedCombineSource>>>({
        {{"price", {1.5, 2.5}}}
    });
    const auto observe = node([](In<TSF<RuntimeCombineSchema>> frame, Out<TS<i64>> output) {
        output.set(static_cast<i64>(frame.size()));
    });
    const auto graph = [&](wp<TS<Frame<UnkeyedCombineSource>>> frame) {
        const auto series = operators::convert[type<TSF<UnkeyedCombineSource>>](frame)
                                .as<TSF<UnkeyedCombineSource>>();
        const auto combined = operators::combine[type<OUT> = runtime_type](
            "price"_n = select_column<"price">(series));
        return observe[type<schema_type<RuntimeCombineSchema>> = schema](combined);
    };

    CHECK(run_graph(graph, source).equals<i64>({2}));
}

TEST_CASE("combine maps named columns into the requested frame schema order", "[feature:frame][feature:combine]") {
    const auto counts = input<TS<Column<i64>>>({{i64{1}, i64{2}}});
    const auto ratios = input<TS<Column<double>>>({{0.25, 0.75}});
    const auto graph = [](wp<TS<Column<i64>>> count, wp<TS<Column<double>>> ratio) {
        return operators::combine[type<TS<Frame<ReversedScalarColumnRows>>>]("count"_n = count,
                                                                             "ratio"_n = ratio);
    };
    const auto expected = ScalarValue<Frame<ReversedScalarColumnRows>>::from_literal(
        {{"ratio", {0.25, 0.75}}, {"count", {i64{1}, i64{2}}}});

    CHECK(run_graph(graph, counts, ratios).equals<Frame<ReversedScalarColumnRows>>({expected.view().value()}));
}

TEST_CASE("frame snapshot construction shares columns from the same allocator", "[feature:frame][feature:combine]") {
    auto memory = allocator{};
    const auto counts = ScalarValue<Column<i64>>::from_literal({i64{1}, i64{2}}, memory);
    const auto ratios = ScalarValue<Column<double>>::from_literal({0.25, 0.75}, memory);
    const auto count_column = counts.view().value();
    const auto ratio_column = ratios.view().value();
    const auto columns = std::array{ColumnView<>{count_column}, ColumnView<>{ratio_column}};
    const auto &schema = dynamic_cast<const hg::Schema &>(frame_schema_type<ScalarColumnRows>());
    const auto frame = make_frame_value(memory, schema, 2, columns);
    const auto result = frame.view().value();

    REQUIRE(count_column.snapshot() != nullptr);
    REQUIRE(ratio_column.snapshot() != nullptr);
    CHECK(count_column.snapshot() == result.column("count").view<i64>().snapshot());
    CHECK(ratio_column.snapshot() == result.column("ratio").view<double>().snapshot());
}

TEST_CASE("combine lifts a scalar Column beside a changing TS Column", "[feature:frame][feature:combine]") {
    const auto counts = input<TS<Column<i64>>>({{i64{1}, i64{2}}, {i64{3}, i64{4}}});
    const auto graph = [&](wp<TS<Column<i64>>> count) {
        return operators::combine[type<TS<Frame<ScalarColumnRows>>>](
            "count"_n = count, "ratio"_n = ScalarValue<Column<double>>::from_literal({0.25, 0.75}));
    };
    const auto first = ScalarValue<Frame<ScalarColumnRows>>::from_literal(
        {{"count", {i64{1}, i64{2}}}, {"ratio", {0.25, 0.75}}});
    const auto second = ScalarValue<Frame<ScalarColumnRows>>::from_literal(
        {{"count", {i64{3}, i64{4}}}, {"ratio", {0.25, 0.75}}});

    CHECK(run_graph(graph, counts).equals<Frame<ScalarColumnRows>>({first.view().value(), second.view().value()}));
}

TEST_CASE("combine rejects columns with different lengths", "[feature:frame][feature:combine]") {
    const auto counts = input<TS<Column<i64>>>({{i64{1}, i64{2}}});
    const auto ratios = input<TS<Column<double>>>({{0.25}});
    const auto graph = [](wp<TS<Column<i64>>> count, wp<TS<Column<double>>> ratio) {
        return operators::combine[type<TS<Frame<ScalarColumnRows>>>]("count"_n = count, "ratio"_n = ratio);
    };

    CHECK_THROWS_AS(run_graph(graph, counts, ratios), std::invalid_argument);
}

TEST_CASE("combine supports every frame cell type", "[feature:frame][feature:combine]") {
    const auto enabled = input<TS<Column<bool>>>({{true, false}});
    const auto counts = input<TS<Column<i64>>>({{i64{1}, i64{2}}});
    const auto ratios = input<TS<Column<double>>>({{0.25, 0.75}});
    const auto labels = input<TS<Column<string>>>({{std::string_view{"bid"}, std::string_view{"ask"}}});
    const auto venues = input<TS<Column<symbol>>>({{symbol{"X"}, symbol{"Y"}}});
    const auto days = input<TS<Column<date_t>>>({{date_t{std::chrono::days{10}}, date_t{std::chrono::days{11}}}});
    const auto timestamps = input<TS<Column<date_time_t>>>(
        {{date_time_t{std::chrono::microseconds{10}}, date_time_t{std::chrono::microseconds{11}}}});
    const auto graph = [](wp<TS<Column<bool>>> enabled, wp<TS<Column<i64>>> count,
                          wp<TS<Column<double>>> ratio, wp<TS<Column<string>>> label,
                          wp<TS<Column<symbol>>> venue, wp<TS<Column<date_t>>> day,
                          wp<TS<Column<date_time_t>>> timestamp) {
        return operators::combine[type<TS<Frame<AllScalarColumnRows>>>](
            "enabled"_n = enabled, "count"_n = count, "ratio"_n = ratio, "label"_n = label,
            "venue"_n = venue, "day"_n = day, "timestamp"_n = timestamp);
    };
    const auto expected = ScalarValue<Frame<AllScalarColumnRows>>::from_literal(
        {{"enabled", {true, false}}, {"count", {i64{1}, i64{2}}}, {"ratio", {0.25, 0.75}},
         {"label", {std::string_view{"bid"}, std::string_view{"ask"}}},
         {"venue", {symbol{"X"}, symbol{"Y"}}},
         {"day", {date_t{std::chrono::days{10}}, date_t{std::chrono::days{11}}}},
         {"timestamp", {date_time_t{std::chrono::microseconds{10}},
                        date_time_t{std::chrono::microseconds{11}}}}});

    CHECK(run_graph(graph, enabled, counts, ratios, labels, venues, days, timestamps)
              .equals<Frame<AllScalarColumnRows>>({expected.view().value()}));
}

TEST_CASE("combine borrows TSC columns from one row domain and preserves every cell type",
          "[feature:frame][feature:combine][series:tsf]") {
    const auto source = input<TS<Frame<AllScalarColumnRows>>>({
        {{"enabled", {true, NULL_VALUE}}, {"count", {i64{1}, i64{2}}},
          {"ratio", {0.25, 0.75}}, {"label", {std::string_view{"bid"}, std::string_view{"ask"}}},
          {"venue", {symbol{"X"}, symbol{"Y"}}},
          {"day", {date_t{std::chrono::days{10}}, date_t{std::chrono::days{11}}}},
          {"timestamp", {date_time_t{std::chrono::microseconds{10}},
                          date_time_t{std::chrono::microseconds{11}}}}}
    });
    const auto graph = [](wp<TS<Frame<AllScalarColumnRows>>> frame) {
        const auto source = operators::convert[type<TSF<AllScalarColumnRows>>](frame).as<TSF<AllScalarColumnRows>>();
        const auto combined = operators::combine[type<TSF<AllScalarColumnRows>>](
            "enabled"_n = select_column<"enabled">(source), "count"_n = select_column<"count">(source),
            "ratio"_n = select_column<"ratio">(source), "label"_n = select_column<"label">(source),
            "venue"_n = select_column<"venue">(source), "day"_n = select_column<"day">(source),
            "timestamp"_n = select_column<"timestamp">(source));
        return operators::convert[type<TS<Frame<AllScalarColumnRows>>>](combined)
            .as<TS<Frame<AllScalarColumnRows>>>();
    };
    const auto expected = ScalarValue<Frame<AllScalarColumnRows>>::from_literal(
        {{"enabled", {true, NULL_VALUE}}, {"count", {i64{1}, i64{2}}}, {"ratio", {0.25, 0.75}},
         {"label", {std::string_view{"bid"}, std::string_view{"ask"}}}, {"venue", {symbol{"X"}, symbol{"Y"}}},
         {"day", {date_t{std::chrono::days{10}}, date_t{std::chrono::days{11}}}},
         {"timestamp", {date_time_t{std::chrono::microseconds{10}},
                        date_time_t{std::chrono::microseconds{11}}}}});

    CHECK(run_graph(graph, source).equals<Frame<AllScalarColumnRows>>({expected.view().value()}));
}

TEST_CASE("combine preserves a key selected through a reordered keyed projection",
          "[feature:frame][feature:combine][feature:projection][schema:named]") {
    const auto source = input<TS<Frame<KeyedCombineSource>>>({
        {{"id", {i64{10}, i64{20}}}, {"count", {i64{1}, i64{2}}}, {"price", {1.5, 2.5}}}
    });
    const auto graph = [](wp<TS<Frame<KeyedCombineSource>>> frame) {
        const auto source = operators::convert[type<TSF<KeyedCombineSource>>](frame).as<TSF<KeyedCombineSource>>();
        const auto selected = frame::select(source, "price"_n = source["price"], "id_alias"_n = source["id"]);
        const auto combined = operators::combine[type<TSF<KeyedCombineResult>>](
            "price"_n = select_column<"price">(selected), "key_alias"_n = select_column<"id_alias">(selected));
        return operators::convert[type<TS<Frame<KeyedCombineResult>>>](combined)
            .as<TS<Frame<KeyedCombineResult>>>();
    };
    const auto expected = ScalarValue<Frame<KeyedCombineResult>>::from_literal(
        {{"price", {1.5, 2.5}}, {"key_alias", {i64{10}, i64{20}}}});

    CHECK(run_graph(graph, source).equals<Frame<KeyedCombineResult>>({expected.view().value()}));
}

TEST_CASE("combine preserves reordered composite keys from a keyed source",
          "[feature:frame][feature:combine][schema:named][schema:key]") {
    const auto source = input<TS<Frame<CompositeKeyedCombineSource>>>(
        {{{"venue", {symbol{"X"}, symbol{"Y"}}}, {"price", {1.5, 2.5}}, {"id", {i64{10}, i64{20}}}}});
    const auto graph = [](wp<TS<Frame<CompositeKeyedCombineSource>>> frame) {
        const auto source = operators::convert[type<TSF<CompositeKeyedCombineSource>>](frame)
                                .as<TSF<CompositeKeyedCombineSource>>();
        const auto combined = operators::combine[type<TSF<CompositeKeyedCombineResult>>](
            "venue_alias"_n = select_column<"venue">(source), "price"_n = select_column<"price">(source),
            "id_alias"_n = select_column<"id">(source));
        return operators::convert[type<TS<Frame<CompositeKeyedCombineResult>>>](combined)
            .as<TS<Frame<CompositeKeyedCombineResult>>>();
    };
    const auto expected = ScalarValue<Frame<CompositeKeyedCombineResult>>::from_literal(
        {{"venue_alias", {symbol{"X"}, symbol{"Y"}}}, {"price", {1.5, 2.5}}, {"id_alias", {i64{10}, i64{20}}}});

    CHECK(run_graph(graph, source).equals<Frame<CompositeKeyedCombineResult>>({expected.view().value()}));
}

TEST_CASE("combine rejects a keyed output when its selected key column is not a source key",
          "[feature:frame][feature:combine][schema:named][error:binding]") {
    const auto source = input<TS<Frame<KeyedCombineSource>>>({
        {{"id", {i64{10}}}, {"count", {i64{1}}}, {"price", {1.5}}}
    });
    const auto graph = [](wp<TS<Frame<KeyedCombineSource>>> frame) {
        const auto source = operators::convert[type<TSF<KeyedCombineSource>>](frame).as<TSF<KeyedCombineSource>>();
        return operators::combine[type<TSF<KeyedCombineResult>>](
            "price"_n = select_column<"price">(source), "key_alias"_n = select_column<"count">(source));
    };

    CHECK_THROWS_AS(run_graph(graph, source), std::invalid_argument);
}

TEST_CASE("combine requires identical complete row selections without scanning to align columns",
          "[feature:frame][feature:combine][error:binding]") {
    const auto source = input<TS<Frame<UnkeyedCombineSource>>>({
        {{"price", {1.5, 2.5}}}
    });
    const auto graph = [](wp<TS<Frame<UnkeyedCombineSource>>> frame) {
        const auto source = operators::convert[type<TSF<UnkeyedCombineSource>>](frame)
                                .as<TSF<UnkeyedCombineSource>>();
        const auto selected = frame::filter(source, col("price") > 2.0);
        return operators::combine[type<TSF<FilteredCombineResult>>](
            "full"_n = select_column<"price">(source), "filtered"_n = select_column<"price">(selected));
    };

    CHECK_THROWS_AS(run_graph(graph, source), std::invalid_argument);
}

TEST_CASE("combine reports per-column TSC updates and no change on an idle tick",
          "[feature:frame][feature:combine][transition:update]") {
    auto observations = std::vector<CombinedUpdateObservation>{};
    const auto writer = node<CombinedUpdateWriter>();
    const auto observe = node([&](In<TSF<CombinedUpdateResult>, optional> frame, In<TS<i64>> tick,
                                  Out<TS<i64>> output) {
        auto observation = CombinedUpdateObservation{.valid = frame.valid(), .modified = frame.modified()};
        if (frame.valid()) {
            frame.for_each_modified<0>([&](row_id_t id) { observation.left_modified.push_back(id); });
            frame.for_each_modified<1>([&](row_id_t id) { observation.right_modified.push_back(id); });
            frame.for_each_row([&](row_id_t id, std::size_t) {
                observation.left.push_back(frame.cell<0>(id));
                observation.right.push_back(frame.cell<1>(id));
            });
        }
        observations.push_back(std::move(observation));
        output.set(*tick);
    });
    const auto graph = [&](wp<TS<i64>> command, wp<TS<i64>> tick) {
        const auto source = writer(command);
        const auto combined = operators::combine[type<TSF<CombinedUpdateResult>>](
            "left"_n = select_column<"left">(source), "right"_n = select_column<"right">(source));
        return observe(combined, tick);
    };

    CHECK(run_graph(graph, std::array<i64, 4>{1, 2, 3, 0}, std::array<i64, 4>{0, 1, 2, 3})
              .equals<i64>({0, 1, 2, 3}));
    REQUIRE(observations.size() == 4);
    CHECK(observations[1].left_modified == std::vector<row_id_t>{0});
    CHECK(observations[1].right_modified.empty());
    CHECK(observations[1].left == std::vector<std::optional<i64>>{11});
    CHECK(observations[1].right == std::vector<std::optional<i64>>{100});
    CHECK(observations[2].left_modified.empty());
    CHECK(observations[2].right_modified == std::vector<row_id_t>{0});
    CHECK(observations[2].left == std::vector<std::optional<i64>>{11});
    CHECK(observations[2].right == std::vector<std::optional<i64>>{101});
    CHECK_FALSE(observations[3].modified);
    CHECK(observations[3].left_modified.empty());
    CHECK(observations[3].right_modified.empty());
}

} // namespace
