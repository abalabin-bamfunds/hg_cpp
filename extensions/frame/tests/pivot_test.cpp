#include <hg/frame/pivot.hpp>
#include <hg/frame/literal.hpp>
#include <hg/library.hpp>
#include <hg/run_graph.hpp>
#include <hg/try_except.hpp>
#include <array>
#include <chrono>
#include <unordered_map>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

using namespace hg;
using namespace hg::frame;
using namespace hg::literals;

namespace {
template <template <typename, auto...> typename Field> struct Trades {
    Field<i64> id;
    Field<string> region;
    Field<i64> account;
    Field<symbol> venue;
    Field<string> side;
    Field<i64> size;
    Field<double> price;
    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

template <template <typename, auto...> typename Field> struct KeylessTrades {
    Field<symbol> venue;
    Field<i64> size;
};

std::size_t row_position(const FrameReadStorage &storage, i64 level, std::optional<std::string_view> region,
                          std::optional<i64> account) {
    const auto levels = storage.field(symbol{"depth"}).column<i64>();
    const auto regions = storage.field(symbol{"region"}).column<string>();
    const auto accounts = storage.field(symbol{"account"}).column<i64>();
    for (auto index = std::size_t{}; index != storage.size; ++index)
        if (levels.cell(index) == level && regions.cell(index) == region && accounts.cell(index) == account)
            return index;
    FAIL("pivot row is absent");
    return 0;
}

FrameFieldView venue_field(const FrameReadStorage &storage, std::optional<symbol> venue) {
    const auto key = category_key<symbol>(venue);
    return storage.field(symbol{"venues"}).field("children").at(key.view());
}
}

TEST_CASE("pivot resolves aggregate hierarchies and rejects invalid configurations", "[feature:operator][feature:pivot]") {
    auto wiring = GraphWiring{};
    const auto context = WiringContext{wiring};
    const auto source = node([](Out<TSF<Trades>>) {})();
    const auto quantity = col("size");
    const auto specification = PivotSpecification{
        .rows = pivot_rows({"region", "account"}, {0, 1, 2}, "depth"),
        .columns = {pivot_columns("venues", {"venue", "side"}, {0, 1, 2},
                                   "total"_n = operators::sum_(quantity), "mean"_n = operators::mean(quantity))},
        .measures = pivot_measures("count"_n = operators::len_(quantity))};
    const auto result = frame::pivot(source, specification);
    const auto &schema = static_cast<const Schema &>(static_cast<const FrameSeriesType &>(result.type()).schema_type());
    REQUIRE(schema.field_count() == 5);
    CHECK(schema.field(0).name == symbol{"depth"});
    CHECK(schema.field(4).name == symbol{"venues"});
    const auto &group = static_cast<const HierarchicalScalarType &>(*schema.field(4).type);
    CHECK(static_cast<const Schema &>(group.schema_type()).field_count() == 2);
    auto invalid = PivotSpecification{.rows = pivot_rows({"region"}, {1}, "depth"),
        .measures = pivot_measures("raw"_n = quantity)};
    CHECK_THROWS_WITH(frame::pivot(source, invalid), Catch::Matchers::ContainsSubstring("aggregate expressions"));
    invalid = PivotSpecification{.rows = pivot_rows({"region"}, {2}, "depth"),
        .measures = pivot_measures("sum"_n = operators::sum_(quantity))};
    CHECK_THROWS_WITH(frame::pivot(source, invalid), Catch::Matchers::ContainsSubstring("2 for 'depth' with 1 axes"));
    invalid.rows = pivot_rows({"missing"}, {1}, "depth");
    CHECK_THROWS_WITH(frame::pivot(source, invalid), Catch::Matchers::ContainsSubstring("axis column 'missing'"));
    invalid.rows = pivot_rows({"region"}, {1}, "depth");
    invalid.measures = pivot_measures("depth"_n = operators::sum_(quantity));
    CHECK_THROWS_WITH(frame::pivot(source, invalid), Catch::Matchers::ContainsSubstring("output name 'depth'"));
}

TEST_CASE("two dimensional pivot maintains source-weighted totals and nullable categories",
          "[feature:operator][feature:pivot][transition:update][transition:removal][transition:invalidation]") {
    auto observations = std::size_t{};
    const auto observe = node([&](In<TSF<RESULT>> input, Out<TS<i64>> output) {
        const auto storage = input.extension_descriptor();
        const auto tick = observations++;
        const auto grand = row_position(storage, 0, std::nullopt, std::nullopt);
        const auto totals = storage.field(symbol{"venues"}).field("totals");
        const auto total = totals.field("total").column<i64>().cell(grand);
        const auto count = totals.field("rows").column<i64>().cell(grand);
        if (tick == 0 || tick == 5) {
            CHECK(storage.size == 1);
            CHECK(total == 0);
            CHECK(count == 0);
            CHECK_FALSE(totals.field("mean").column<double>().cell(grand));
            CHECK(storage.field(symbol{"venues"}).field("children").size() == 0);
        } else if (tick == 1) {
            CHECK(storage.size == 6);
            CHECK(total == 12);
            CHECK(count == 3);
            CHECK(totals.field("mean").column<double>().cell(grand) == 4.0);
            const auto eu = row_position(storage, 1, "EU", std::nullopt);
            const auto us = row_position(storage, 1, "US", std::nullopt);
            const auto x = venue_field(storage, symbol{"X"}).field("totals");
            CHECK(x.field("total").column<i64>().cell(eu) == 6);
            CHECK_FALSE(x.field("rows").column<i64>().cell(us));
            const auto null = venue_field(storage, std::nullopt).field("totals");
            CHECK(null.field("total").column<i64>().cell(us) == 6);
            CHECK_FALSE(null.field("rows").column<i64>().cell(eu));
        } else if (tick == 2) {
            CHECK(total == 18);
            CHECK(totals.field("mean").column<double>().cell(grand) == 6.0);
        } else if (tick == 3) {
            CHECK(total == 20);
            const auto null_region = row_position(storage, 2, std::nullopt, 1);
            CHECK(venue_field(storage, symbol{"Y"}).field("totals").field("total").column<i64>().cell(null_region) == 10);
        } else if (tick == 4) {
            CHECK(total == 0);
            CHECK(count == 1);
            CHECK(totals.field("nonnull").column<i64>().cell(grand) == 0);
            CHECK(storage.field(symbol{"venues"}).field("children").size() == 1);
        } else if (tick == 6) {
            CHECK(total == 9);
            CHECK(count == 1);
        }
        output.set(static_cast<i64>(tick));
    });
    const auto graph = [&](wp<TSF<Trades>> source) {
        const auto value = col("size");
        return observe(frame::pivot(source, PivotSpecification{
            .rows = pivot_rows({"region", "account"}, {0, 1, 2}, "depth"),
            .columns = {
                pivot_columns("venues", {"venue", "side"}, {0, 1, 2},
                    "total"_n = operators::sum_(value), "mean"_n = operators::mean(value),
                    "rows"_n = operators::len_(value), "nonnull"_n = frame::count_non_null(value)),
                pivot_columns("sides", {"side"}, {1}, "maximum"_n = operators::max_(value))},
            .measures = pivot_measures("minimum"_n = operators::min_(value))}));
    };
    const auto updates = input<TSF<Trades>>({
        {},
        {{{"id", i64{1}}, {"region", "EU"}, {"account", i64{1}}, {"venue", symbol{"X"}}, {"side", "buy"}, {"size", i64{2}}},
         {{"id", i64{2}}, {"region", "EU"}, {"account", i64{2}}, {"venue", symbol{"X"}}, {"side", "sell"}, {"size", i64{4}}},
         {{"id", i64{3}}, {"region", "US"}, {"account", i64{3}}, {"venue", NULL_VALUE}, {"side", NULL_VALUE}, {"size", i64{6}}}},
        {{{"id", i64{1}}, {"size", i64{8}}}},
        {{{"id", i64{1}}, {"region", NULL_VALUE}, {"venue", symbol{"Y"}}, {"size", i64{10}}}},
        {literal::REMOVE({{"id", i64{1}}}), literal::REMOVE({{"id", i64{2}}}), {{"id", i64{3}}, {"size", NULL_VALUE}}},
        {literal::REMOVE({{"id", i64{3}}})},
        literal::INVALID,
        {{{"id", i64{4}}, {"region", "EU"}, {"account", i64{4}}, {"venue", symbol{"X"}}, {"side", "buy"}, {"size", i64{9}}}},
    });
    CHECK(run_graph(graph, updates).equals<i64>({0, 1, 2, 3, 4, 5, std::nullopt, 6}));
    CHECK(observations == 7);
}

TEST_CASE("horizontal pivot preserves identities, source keys and nullable raw values",
          "[feature:operator][feature:pivot][transition:update]") {
    const auto observe = node([](In<TSF<RESULT>> result, In<TSF<Trades>> source, Out<TS<i64>> output) {
        const auto frame = result.extension_descriptor();
        const auto input = source.extension_descriptor();
        CHECK(frame.rows.identity == input.rows.identity);
        CHECK(frame.size == input.size);
        const auto ids = frame.field(symbol{"id"}).column<i64>();
        const auto key = category_key<symbol>(symbol{"X"});
        const auto values = frame.field(symbol{"venues"}).field("children").at(key.view()).field("size").column<i64>();
        for (auto position = std::size_t{}; position != frame.size; ++position) {
            CHECK(frame.rows.at(position) == input.rows.at(position));
            if (ids.cell(position) == 1)
                CHECK(values.cell(position) == 5);
            else
                CHECK_FALSE(values.cell(position));
        }
        output.set(static_cast<i64>(frame.size));
    });
    const auto graph = [&](wp<TSF<Trades>> source) {
        const auto result = frame::pivot(source, PivotSpecification{
            .columns = {pivot_columns("venues", {"venue"}, {1}, "size"_n = col("size"))},
            .fixed_columns = {symbol{"region"}}});
        return observe(result, source);
    };
    const auto updates = input<TSF<Trades>>({
        {{{"id", i64{1}}, {"venue", symbol{"X"}}, {"size", i64{5}}},
         {{"id", i64{2}}, {"venue", symbol{"Y"}}, {"size", NULL_VALUE}}},
        {{{"id", i64{2}}, {"venue", symbol{"X"}}}},
    });
    CHECK(run_graph(graph, updates).equals<i64>({2, 2}));
}

TEST_CASE("horizontal pivot preserves rows without declared key columns",
          "[feature:operator][feature:pivot][transition:update]") {
    auto row = row_id_t{};
    const auto source = node([&](In<TS<i64>> cycle, Out<TSF<KeylessTrades>> output) {
        if (*cycle == 0)
            row = output.add(Row<KeylessTrades>{.venue = symbol{"X"}, .size = i64{5}});
        else
            output.set(row, RowPatch<KeylessTrades>{.size = i64{7}});
    });
    const auto observe = node([](In<TSF<RESULT>> result, In<TSF<KeylessTrades>> source, Out<TS<i64>> output) {
        CHECK(result.schema().metadata().find("hg.frame.key") == nullptr);
        const auto frame = result.extension_descriptor();
        const auto input = source.extension_descriptor();
        REQUIRE(frame.size == 1);
        CHECK(frame.rows.identity == input.rows.identity);
        CHECK(frame.rows.at(0) == input.rows.at(0));
        const auto key = category_key<symbol>(symbol{"X"});
        const auto values = frame.field(symbol{"venues"}).field("children").at(key.view()).field("size").column<i64>();
        output.set(*values.cell(0));
    });
    const auto graph = [&](wp<TS<i64>> cycle) {
        const auto rows = source(cycle);
        return observe(frame::pivot(rows, PivotSpecification{
            .columns = {pivot_columns("venues", {"venue"}, {1}, "size"_n = col("size"))}}), rows);
    };
    CHECK(run_graph(graph, std::array<i64, 2>{0, 1}).equals<i64>({5, 7}));
}

TEST_CASE("vertical pivot uses existing aggregates and captured scalar dependencies", "[feature:operator][feature:pivot]") {
    const auto observe = node([](In<TSF<RESULT>> result, Out<TS<i64>> output) {
        const auto frame = result.extension_descriptor();
        REQUIRE(frame.size == 1);
        output.set(*frame.field(symbol{"total"}).column<i64>().cell(0));
    });
    const auto graph = [&](wp<TSF<Trades>> source, wp<TS<i64>> factor) {
        return observe(frame::pivot(source, PivotSpecification{
            .rows = pivot_rows({}, {0}, "level"),
            .measures = pivot_measures("total"_n = operators::sum_(col("size") * factor))}));
    };
    const auto source = input<TSF<Trades>>({
        {{{"id", i64{1}}, {"size", i64{2}}}, {{"id", i64{2}}, {"size", i64{3}}}},
        literal::SKIP, literal::SKIP, literal::SKIP});
    CHECK(run_graph(graph, source, input<TS<i64>>({i64{2}, i64{3}, literal::INVALID, i64{4}}))
              .equals<i64>({10, 15, std::nullopt, 20}));
}

TEST_CASE("pivot handles batches and preserves group lifetimes through category swaps",
          "[feature:pivot][feature:operator][transition:update][transition:removal]") {
    auto source_ids = std::vector<row_id_t>{};
    auto group_ids = std::vector<row_id_t>{};
    auto category_ids = std::vector<item_id_t>{};
    const auto source = node([&](In<TS<i64>> cycle, Out<TSF<Trades>> output) {
        if (*cycle == 0) {
            for (auto index = i64{}; index != 600; ++index)
                source_ids.push_back(output.add(Row<Trades>{.id = index, .region = std::nullopt, .account = index,
                    .venue = symbol{index % 2 == 0 ? "X" : "Y"}, .side = std::nullopt, .size = index,
                    .price = std::nullopt}));
            return;
        }
        for (auto index = std::size_t{}; index != source_ids.size(); ++index)
            output.set(source_ids[index], RowPatch<Trades>{
                .venue = symbol{index % 2 == 0 ? "Y" : "X"}, .size = static_cast<i64>(index + 1)});
    });
    const auto observe = node([&](In<TSF<RESULT>> input, In<TS<i64>> cycle, Out<TS<i64>> output) {
        const auto frame = input.extension_descriptor();
        REQUIRE(frame.size == 600);
        const auto accounts = frame.field(symbol{"account"}).column<i64>();
        const auto dictionary = frame.field(symbol{"venues"}).field("children");
        const auto &runtime = static_cast<const hg::details::TimeSeriesDictionaryRuntimeType &>(dictionary.runtime_type());
        const auto x_key = category_key<symbol>(symbol{"X"});
        const auto x_id = runtime.find_item(dictionary.data(), hg::details::scalar_data(x_key));
        if (*cycle == 0)
            category_ids.push_back(x_id);
        else
            CHECK(x_id == category_ids.front());
        for (auto position = std::size_t{}; position != frame.size; ++position) {
            const auto account = *accounts.cell(position);
            const auto expected = account + *cycle;
            const auto venue = symbol{(account + *cycle) % 2 == 0 ? "X" : "Y"};
            const auto leaf = venue_field(frame, venue).field("sum").column<i64>();
            CHECK(leaf.cell(position) == expected);
            if (*cycle == 0)
                group_ids.push_back(frame.rows.at(position));
            else
                CHECK(frame.rows.at(position) == group_ids[position]);
        }
        output.set(*cycle);
    });
    const auto graph = [&](wp<TS<i64>> cycle) {
        return observe(frame::pivot(source(cycle), PivotSpecification{
            .rows = pivot_rows({"account"}, {1}, "level"),
            .columns = {pivot_columns("venues", {"venue"}, {1},
                "sum"_n = operators::sum_(col("size")))}}), cycle);
    };
    CHECK(run_graph(graph, std::array<i64, 2>{0, 1}).equals<i64>({0, 1}));
}

TEST_CASE("pivot ignores unused axis suffixes and owns copied raw expression specifications",
          "[feature:pivot][feature:operator][transition:update]") {
    auto observed = std::size_t{};
    const auto observe = node([&](In<TSF<RESULT>> result, Out<TS<i64>> output) {
        ++observed;
        const auto frame = result.extension_descriptor();
        CHECK(frame.field(symbol{"total"}).column<i64>().cell(0) == 5);
        output.set(5);
    });
    const auto graph = [&](wp<TSF<Trades>> source) {
        auto specification = PivotSpecification{
            .rows = pivot_rows({"region", "account"}, {0}, "level"),
            .columns = {pivot_columns("venues", {"venue", "side"}, {0},
                "sum"_n = operators::sum_(col("size")))},
            .measures = pivot_measures("total"_n = operators::sum_(col("size")))};
        const auto copied = specification;
        return observe(frame::pivot(source, copied));
    };
    CHECK(run_graph(graph, input<TSF<Trades>>({
        {{{"id", i64{1}}, {"size", i64{5}}}},
        {{{"id", i64{1}}, {"region", "EU"}, {"account", i64{9}}, {"venue", symbol{"Y"}}, {"side", "sell"}}}
    })).equals<i64>({5, std::nullopt}));
    CHECK(observed == 1);

    const auto horizontal = [&](wp<TSF<Trades>> source) {
        const auto make_specification = [] {
            return PivotSpecification{.columns = {pivot_columns("values", {"venue"}, {1},
                "text"_n = col("side"), "positive"_n = (col("size") > i64{0}))}};
        };
        const auto retained = make_specification();
        const auto copied = retained;
        const auto read = node([](In<TSF<RESULT>> result, Out<TS<string>> output) {
            const auto frame = result.extension_descriptor();
            const auto key = category_key<symbol>(symbol{"X"});
            const auto item = frame.field(symbol{"values"}).field("children").at(key.view());
            CHECK(item.field("positive").column<bool>().cell(0) == true);
            output.set(*item.field("text").column<string>().cell(0));
        });
        return read(frame::pivot(source, copied));
    };
    CHECK(run_graph(horizontal, input<TSF<Trades>>({
        {{{"id", i64{1}}, {"venue", symbol{"X"}}, {"side", "long owned string larger than inline storage"}, {"size", i64{2}}}},
        {{{"id", i64{1}}, {"side", "another owned string larger than inline storage"}}}
    })).equals<string>({"long owned string larger than inline storage", "another owned string larger than inline storage"}));
}

TEST_CASE("pivot preserves common groups through reference domain changes and overlapping row IDs",
          "[feature:pivot][feature:reference][feature:sampling][transition:update]") {
    auto common_ids = std::vector<row_id_t>{};
    const auto choose = node([](In<TS<bool>> selected, In<REF<TSF<Trades>>> first,
                                In<REF<TSF<Trades>>> second, Out<REF<TSF<Trades>>> output) {
        output.copy(*selected ? second : first);
    });
    const auto read_vertical = node([](In<TSF<RESULT>> input, Out<TS<i64>> output) {
        output.set(*input.extension_descriptor().field(symbol{"count"}).column<i64>().cell(0));
    });
    const auto read_horizontal = node([](In<TSF<RESULT>> input, Out<TS<i64>> output) {
        const auto raw = input.extension_descriptor().field(symbol{"value"}).column<i64>();
        REQUIRE(raw.size() == 2);
        CHECK(raw.cell(0) == 9);
        CHECK(raw.cell(1) == 9);
        output.set(*raw.cell(0) + *raw.cell(1));
    });
    const auto observe = node([&](In<TSF<RESULT>> result, In<TS<i64>> vertical,
                                  In<TS<i64>> horizontal, In<TS<bool>> selected, Out<TS<i64>> output) {
        const auto frame = result.extension_descriptor();
        REQUIRE(frame.size == 1);
        common_ids.push_back(frame.rows.at(0));
        const auto x = venue_field(frame, symbol{"X"}).field("total").column<i64>();
        CHECK(x.cell(0) == (*selected ? 24 : 12));
        CHECK(*vertical == 2);
        CHECK(*horizontal == 18);
        output.set(*x.cell(0));
    });
    const auto graph = [&](wp<TS<bool>> selected, wp<TSF<Trades>> first, wp<TSF<Trades>> second) {
        const auto source = choose(selected, first, second);
        const auto vertical = frame::pivot(source, PivotSpecification{.rows = pivot_rows({}, {0}, "level"),
            .measures = pivot_measures("count"_n = operators::sum_(capture(i64{1})))});
        const auto horizontal = frame::pivot(source, PivotSpecification{
            .measures = pivot_measures("value"_n = capture(i64{9}))});
        return observe(frame::pivot(source, PivotSpecification{
            .rows = pivot_rows({}, {0}, "level"),
            .columns = {pivot_columns("venues", {"venue"}, {1},
                "total"_n = operators::sum_(col("size")))}}), read_vertical(vertical), read_horizontal(horizontal), selected);
    };
    const auto first = input<TSF<Trades>>({
        {{{"id", i64{1}}, {"venue", symbol{"X"}}, {"size", i64{5}}},
         {{"id", i64{2}}, {"venue", symbol{"X"}}, {"size", i64{7}}}}});
    const auto second = input<TSF<Trades>>({
        {{{"id", i64{2}}, {"venue", symbol{"X"}}, {"size", i64{13}}},
         {{"id", i64{1}}, {"venue", symbol{"X"}}, {"size", i64{11}}}}});
    CHECK(run_graph(graph, std::array{false, true, false}, first, second).equals<i64>({12, 24, 12}));
    REQUIRE(common_ids.size() == 3);
    CHECK(common_ids[0] == common_ids[1]);
    CHECK(common_ids[0] == common_ids[2]);
}

TEST_CASE("pivot resolves runtime schemas and selected column prefixes below full depth",
          "[feature:pivot][feature:operator][declaration:runtime][schema:unnamed]") {
    const auto fields = std::array{
        SchemaField{symbol{"venue"}, &cpp_scalar_type<symbol>()},
        SchemaField{symbol{"side"}, &cpp_scalar_type<string>()},
        SchemaField{symbol{"size"}, &cpp_scalar_type<i64>()}};
    const auto &schema = anonymous_schema(fields);
    const auto observe = node([](In<TSF<RESULT>> source, Out<TS<i64>> output) {
        auto memory = allocator{};
        const auto venue = symbol{"X"};
        const auto key = category_key(cpp_scalar_type<symbol>(), Scalar<>::from<symbol>(venue), memory);
        const auto root = source.extension_descriptor().field(symbol{"market"});
        const auto child = root.field("children").at(key.view());
        CHECK(child.size() == 1);
        CHECK(child.field("totals").field("quantity").column<i64>().cell(0) == 7);
        CHECK_THROWS(child.field("children"));
        output.set(7);
    });
    const auto graph = [&](wp<TSF<SCHEMA>> source) {
        auto hierarchy = PivotHierarchy{symbol{"market"}, {symbol{"venue"}, symbol{"side"}}, {1},
            pivot_measures(WiringArgument{symbol{"quantity"}, operators::sum_(col("size"))})};
        return observe(frame::pivot(source, PivotSpecification{
            .rows = pivot_rows({}, {0}, "level"), .columns = {hierarchy}}));
    };
    CHECK(run_graph(graph, input(frame_series_type(schema, TimeSeriesGuarantee::ordinary), {
        {{{"venue", symbol{"X"}}, {"side", "buy"}, {"size", i64{3}}},
         {{"venue", symbol{"X"}}, {"side", "sell"}, {"size", i64{4}}}}
    })).equals<i64>({7}));
}

TEST_CASE("pivot uses date and datetime category keys in a runtime-defined schema",
          "[feature:pivot][feature:operator][declaration:runtime][scalar:date][scalar:evaluation-time]") {
    const auto fields = std::array{SchemaField{symbol{"day"}, &cpp_scalar_type<date_t>()},
                                  SchemaField{symbol{"timestamp"}, &cpp_scalar_type<date_time_t>()},
                                  SchemaField{symbol{"value"}, &cpp_scalar_type<i64>()}};
    const auto &schema = anonymous_schema(fields);
    const auto day = date_t{} - std::chrono::days{1};
    const auto timestamp = date_time_t{std::chrono::microseconds{-1}};
    const auto other_day = date_t{} + std::chrono::days{20'000};
    const auto other_timestamp = date_time_t{std::chrono::microseconds{123}};
    const auto read = node([&](In<TSF<RESULT>> input, Out<TS<i64>> output) {
        const auto categories = input.extension_descriptor().field(symbol{"categories"}).field("children");
        const auto day_key = category_key<date_t>(day);
        const auto day_category = categories.at(day_key.view());
        const auto timestamp_key = category_key<date_time_t>(timestamp);
        const auto timestamp_category =
            day_category.field("children").at(timestamp_key.view());
        const auto first_total = timestamp_category.field("total").template column<i64>().cell(0);

        const auto other_day_key = category_key<date_t>(other_day);
        const auto other_day_category = categories.at(other_day_key.view());
        const auto other_timestamp_key = category_key<date_time_t>(other_timestamp);
        const auto other_timestamp_category =
            other_day_category.field("children").at(other_timestamp_key.view());
        const auto second_total = other_timestamp_category.field("total").template column<i64>().cell(0);

        REQUIRE(first_total == 3);
        REQUIRE(second_total == 4);
        output.set(*first_total + *second_total);
    });
    const auto graph = [&](wp<TSF<SCHEMA>> source) {
        return read(frame::pivot(source, PivotSpecification{
            .rows = pivot_rows({}, {0}, "level"),
            .columns = {pivot_columns("categories", {"day", "timestamp"}, {2},
                                      "total"_n = operators::sum_(col("value")))}}));
    };

    CHECK(run_graph(graph, input(frame_series_type(schema, TimeSeriesGuarantee::ordinary), {
        {{{"day", day}, {"timestamp", timestamp}, {"value", i64{3}}},
         {{"day", date_t{} + std::chrono::days{20'000}},
          {"timestamp", date_time_t{std::chrono::microseconds{123}}}, {"value", i64{4}}}},
    })).equals<i64>({7}));
}

TEST_CASE("pivot grouped output supports native literal expectations",
          "[feature:pivot][feature:test-graph][transition:update]") {
    const auto graph = [](wp<TSF<Trades>> source) {
        return frame::pivot(source, PivotSpecification{
            .rows = pivot_rows({}, {0}, "level"),
            .columns = {pivot_columns("summary", {}, {0}, "total"_n = operators::sum_(col("size")))} });
    };
    const auto result = run_graph(graph, input<TSF<Trades>>({
        {{{"id", i64{1}}, {"size", i64{3}}}},
        {{{"id", i64{1}}, {"size", i64{7}}}},
        {literal::REMOVE({{"id", i64{1}}})},
    }));
    CHECK(result.equals({
        GROUPED({{"rows", {{{"level", i64{0}}, {"summary", {{"total", i64{3}}}}}}}}),
        GROUPED({{"rows", {{{"level", i64{0}}, {"summary", {{"total", i64{7}}}}}}}}),
        GROUPED({{"rows", {{{"level", i64{0}}, {"summary", {{"total", i64{0}}}}}}}}),
    }));
}

namespace {
std::size_t pivot_expression_rows{};
void counted_pivot_expression(std::span<const row_id_t> ids, const ColumnOperandBatch<double> &values,
                               const ColumnOperandBatch<double> &factor, MutableColumnBatch<double> result) {
    pivot_expression_rows += ids.size();
    for (auto index = std::size_t{}; index != ids.size(); ++index) {
        const auto valid = values.is_valid(index) && factor.is_valid(index);
        result.set_valid(index, valid);
        if (valid)
            result.set_value(index, values.value(index) * factor.value(index));
    }
}

struct PivotMembershipAggregation {
    static constexpr auto input_retention = AggregationInputRetention::none;

    PivotMembershipAggregation(allocator, AggregationInput<double>) {}
    void add_group(std::uint32_t) {}
    void erase_group(std::uint32_t) {}
    void remove(std::span<const row_id_t>, std::span<const std::uint32_t>) {}
    void move(std::span<const row_id_t>, std::span<const std::uint32_t>, std::span<const std::uint32_t>) {}
    void update(std::span<const row_id_t>, std::span<const std::uint32_t>, const ColumnBatch<double> &) {}
    i64 result(std::uint32_t group, const AggregationRows &rows) { return static_cast<i64>(rows.group_size(group)); }
};
}

TEST_CASE("pivot reuses shared operands across hierarchies and accepts registered aggregate kernels",
          "[feature:pivot][feature:operator][transition:update][transition:addition]") {
    register_column_block_function<double, double, double>();
    auto registry = ScalarDispatch<AggregationFunctionAdapter>{};
    REQUIRE(register_aggregation_function<i64, double, PivotMembershipAggregation>(registry));
    pivot_expression_rows = 0;
    auto observations = std::size_t{};
    const auto read = node([&](In<TSF<RESULT>> input, Out<TS<double>> output) {
        const auto frame = input.extension_descriptor();
        const auto fixed = frame.field(symbol{"total"}).column<double>().cell(0);
        CHECK(input.column("total").modified());
        CHECK(input.column("average").modified());
        CHECK(frame.field(symbol{"summary"}).field("total").last_updated().time() == input.last_updated());
        CHECK(frame.field(symbol{"summary"}).field("average").last_updated().time() == input.last_updated());
        const auto count = observations++ < 3 ? 2 : 3;
        const auto average = *fixed / count;
        CHECK(frame.field(symbol{"average"}).column<double>().cell(0) == average);
        CHECK(frame.field(symbol{"summary"}).field("total").column<double>().cell(0) == fixed);
        CHECK(frame.field(symbol{"summary"}).field("average").column<double>().cell(0) == average);
        CHECK(frame.field(symbol{"summary"}).field("registered").column<i64>().cell(0) == count);
        CHECK(frame.field(symbol{"rows"}).column<i64>().cell(0) == count);
        output.set(*fixed);
    });
    const auto graph = [&](wp<TSF<Trades>> trades, wp<TS<double>> factor) {
        const auto counted = make_column_expression(ColumnBlockFunction<double, double, double>{&counted_pivot_expression},
            select_column<"price">(trades), factor);
        const auto shared = col("price") + counted;
        const auto custom = bundle<AggregationExpression>(
            "operation"_n = ScalarValue<AggregationOperation>{&registry}, "operand"_n = shared);
        return read(frame::pivot(trades, PivotSpecification{
            .rows = pivot_rows({}, {0}, "level"),
            .columns = {pivot_columns("summary", {}, {0}, "total"_n = operators::sum_(shared),
                "average"_n = operators::mean(shared), "registered"_n = custom)},
            .measures = pivot_measures("total"_n = operators::sum_(shared),
                "average"_n = operators::mean(shared),
                "rows"_n = operators::sum_(capture(i64{1})))}));
    };
    CHECK(run_graph(graph, input<TSF<Trades>>({
        {{{"id", i64{1}}, {"price", 2.0}}, {{"id", i64{2}}, {"price", 4.0}}},
        literal::SKIP,
        {{{"id", i64{1}}, {"price", 5.0}}},
        {{{"id", i64{3}}, {"price", 8.0}}},
        literal::SKIP,
    }), input<TS<double>>({2.0, 3.0, literal::SKIP, literal::SKIP, 4.0}))
        .equals<double>({18.0, 24.0, 36.0, 68.0, 85.0}));
    CHECK(pivot_expression_rows == 9);
}

TEST_CASE("pivot tracks more than one word of modified measures across membership changes",
          "[feature:pivot][declaration:runtime][transition:update][transition:addition][transition:removal]") {
    auto names = std::vector<symbol>{};
    for (auto index = std::size_t{}; index != 70; ++index)
        names.emplace_back("measure_" + std::to_string(index));
    auto observations = std::size_t{};
    const auto read = node([&](In<TSF<RESULT>> input, Out<TS<i64>> output) {
        const auto tick = observations++;
        const auto levels = input.column("level").input<i64>();
        const auto regions = input.column("region").input<string>();
        const auto counts = std::array<i64, 6>{2, 2, 2, 2, 3, 2};
        const auto totals = std::array<i64, 6>{5, 10, 10, 18, 31, 24};
        const auto b_counts = std::array<i64, 6>{1, 1, 2, 2, 2, 1};
        const auto b_totals = std::array<i64, 6>{3, 3, 10, 18, 18, 11};
        const auto has_a = tick < 2 || tick >= 4;
        CHECK(input.size() == (has_a ? 3 : 2));
        for (auto index = std::size_t{}; index != names.size(); ++index) {
            const auto column = input.column(names[index]);
            CHECK(column.modified() == (index == 69 || tick != 3));
            const auto values = column.input<i64>();
            auto seen = std::array<bool, 3>{};
            input.for_each_row([&](row_id_t id, std::size_t) {
                auto group = std::size_t{};
                auto count = counts[tick];
                auto total = totals[tick];
                if (levels.cell(id) == 1) {
                    const auto a = regions.cell(id) == "A";
                    group = a ? 1 : 2;
                    count = a ? 1 : b_counts[tick];
                    total = a ? (tick == 0 ? 2 : tick == 1 ? 7 : 13) : b_totals[tick];
                    CHECK(regions.cell(id) == (a ? "A" : "B"));
                } else {
                    CHECK(levels.cell(id) == 0);
                    CHECK_FALSE(regions.cell(id));
                }
                CHECK_FALSE(seen[group]);
                seen[group] = true;
                CHECK(values.cell(id) == (index == 69 ? total : count));
            });
            CHECK(seen == std::array{true, has_a, true});
        }
        output.set(totals[tick]);
    });
    const auto graph = [&](wp<TSF<Trades>> source, wp<TS<i64>> factor) {
        auto measures = std::vector<WiringArgument>{};
        const auto one = capture(i64{0}) + factor;
        for (auto index = std::size_t{}; index != names.size(); ++index)
            measures.emplace_back(names[index], index == 69 ? operators::sum_(col("size")) : operators::sum_(one));
        return read(frame::pivot(source, PivotSpecification{
            .rows = pivot_rows({"region"}, {0, 1}, "level"), .measures = std::move(measures)}));
    };
    CHECK(run_graph(graph, input<TSF<Trades>>({
        {{{"id", i64{1}}, {"region", "A"}, {"size", i64{2}}},
         {{"id", i64{2}}, {"region", "B"}, {"size", i64{3}}}},
        {{{"id", i64{1}}, {"size", i64{7}}}},
        {{{"id", i64{1}}, {"region", "B"}}},
        {{{"id", i64{2}}, {"size", i64{11}}}},
        {{{"id", i64{3}}, {"region", "A"}, {"size", i64{13}}}},
        {literal::REMOVE({{"id", i64{1}}})},
    }), input<TS<i64>>({1, 1, literal::SKIP, literal::SKIP, literal::SKIP, literal::SKIP}))
        .equals<i64>({5, 10, 10, 18, 31, 24}));
}

TEST_CASE("pivot prunes categories after contributor replacement and starts new lifetimes after absence",
          "[feature:pivot][transition:removal][transition:resurrection]") {
    auto observations = std::size_t{};
    auto first_id = item_id_t{};
    const auto read = node([&](In<TSF<RESULT>> input, Out<TS<i64>> output) {
        const auto dictionary = input.extension_descriptor().field(symbol{"venues"}).field("children");
        if (observations == 2) {
            CHECK(dictionary.size() == 0);
        } else {
            const auto key = category_key<symbol>(symbol{"X"});
            const auto value = dictionary.at(key.view());
            CHECK(value.field("total").column<i64>().cell(0) == (observations == 0 ? 3 : observations == 1 ? 7 : 9));
            const auto &runtime = static_cast<const hg::details::TimeSeriesDictionaryRuntimeType &>(dictionary.runtime_type());
            const auto id = runtime.find_item(dictionary.data(), hg::details::scalar_data(key));
            const auto added = runtime.find_added(dictionary.last_updated(), dictionary.data(), hg::details::scalar_data(key));
            if (observations == 0)
                first_id = id;
            else if (observations == 1) {
                CHECK(id == first_id);
                CHECK(added == util::occupancy_index::npos);
            } else
                CHECK(added != util::occupancy_index::npos);
        }
        output.set(static_cast<i64>(observations++));
    });
    const auto graph = [&](wp<TSF<Trades>> input) {
        return read(frame::pivot(input, PivotSpecification{.rows = pivot_rows({}, {0}, "level"),
            .columns = {pivot_columns("venues", {"venue"}, {1}, "total"_n = operators::sum_(col("size")))}}));
    };
    CHECK(run_graph(graph, input<TSF<Trades>>({
        {{{"id", i64{1}}, {"venue", symbol{"X"}}, {"size", i64{3}}}},
        {literal::REMOVE({{"id", i64{1}}}), {{"id", i64{2}}, {"venue", symbol{"X"}}, {"size", i64{7}}}},
        {literal::REMOVE({{"id", i64{2}}})},
        {{{"id", i64{3}}, {"venue", symbol{"X"}}, {"size", i64{9}}}},
    })).equals<i64>({0, 1, 2, 3}));
}

TEST_CASE("pivot scalar-only string measures retain prior cells across scratch reuse",
          "[feature:pivot][scalar:string][transition:update]") {
    constexpr auto text = std::string_view{"owned scalar-only pivot text exceeding the inline string capacity"};
    struct Reader {
        In<TSF<RESULT>> input;
        Out<TS<i64>> output;
        void evaluate(EvaluationContext *context) const {
            auto scratch = context->scratch().memory_resource();
            auto bytes = std::pmr::vector<std::byte>{16384, std::byte{0x5a}, &scratch};
            const auto values = input.extension_descriptor().field(symbol{"text"}).column<string>();
            for (auto position = std::size_t{}; position != values.size(); ++position) {
                CHECK(values.cell(position) == "owned scalar-only pivot text exceeding the inline string capacity");
            }
            output.set(static_cast<i64>(values.size()));
        }
    };
    const auto read = node<Reader>();
    const auto graph = [&](wp<TSF<Trades>> source) {
        return read(frame::pivot(source, PivotSpecification{.measures = pivot_measures("text"_n = capture(text))}));
    };
    CHECK(run_graph(graph, input<TSF<Trades>>({
        {{{"id", i64{1}}}}, {{{"id", i64{2}}}}, {{{"id", i64{3}}}},
    })).equals<i64>({1, 2, 3}));
}

TEST_CASE("pivot maintains three category levels with selected subtotal levels",
          "[feature:pivot][transition:update][transition:removal]") {
    auto observations = std::size_t{};
    auto first_parent = item_id_t{};
    const auto read = node([&](In<TSF<RESULT>> input, Out<TS<i64>> output) {
        const auto tick = observations++;
        const auto root = input.extension_descriptor().field(symbol{"markets"});
        const auto venues = root.field("children");
        const auto venue_key = category_key<symbol>(symbol{"X"});
        const auto venue = venues.at(venue_key.view());
        const auto &runtime = static_cast<const hg::details::TimeSeriesDictionaryRuntimeType &>(venues.runtime_type());
        const auto parent = runtime.find_item(venues.data(), hg::details::scalar_data(venue_key));
        if (tick == 0)
            first_parent = parent;
        CHECK(parent == first_parent);
        CHECK_THROWS(venue.field("totals"));
        const auto side_key = category_key<string>(std::string_view{"buy"});
        const auto side = venue.field("children").at(side_key.view());
        const auto total = side.field("totals").field("quantity").column<i64>().cell(0);
        CHECK(total == (tick < 2 ? 7 : 4));
        CHECK(root.field("totals").field("quantity").column<i64>().cell(0) == total);
        const auto accounts = side.field("children");
        CHECK(accounts.size() == (tick < 2 ? 2 : 1));
        const auto second_key = category_key<i64>(i64{2});
        CHECK(accounts.at(second_key.view()).field("quantity").column<i64>().cell(0) == 4);
        const auto removed_key = category_key<i64>(tick == 0 ? i64{3} : tick == 1 ? i64{1} : i64{3});
        CHECK_THROWS(accounts.at(removed_key.view()));
        output.set(*total);
    });
    const auto graph = [&](wp<TSF<Trades>> source) {
        return read(frame::pivot(source, PivotSpecification{
            .rows = pivot_rows({}, {0}, "level"),
            .columns = {pivot_columns("markets", {"venue", "side", "account"}, {0, 2, 3},
                "quantity"_n = operators::sum_(col("size")))}}));
    };
    CHECK(run_graph(graph, input<TSF<Trades>>({
        {{{"id", i64{1}}, {"venue", symbol{"X"}}, {"side", "buy"}, {"account", i64{1}}, {"size", i64{3}}},
         {{"id", i64{2}}, {"venue", symbol{"X"}}, {"side", "buy"}, {"account", i64{2}}, {"size", i64{4}}}},
        {{{"id", i64{1}}, {"account", i64{3}}}},
        {literal::REMOVE({{"id", i64{1}}})},
    })).equals<i64>({7, 7, 4}));
}

TEST_CASE("pivot shares scalar ownership across category insertion removal and reinsertion",
          "[feature:pivot][feature:operator][transition:update][transition:removal]") {
    constexpr auto categories = std::size_t{1100};
    auto rows = std::vector<row_id_t>{};
    const auto source = node([&](In<TS<i64>> cycle, Out<TSF<Trades>> output) {
        if (*cycle == 1 || *cycle == 3) {
            for (const auto row : rows)
                output.erase(row);
            rows.clear();
        }
        if (*cycle == 1)
            return;
        for (auto index = std::size_t{}; index != categories; ++index) {
            const auto category = index + (*cycle == 2 ? categories : 0);
            rows.push_back(output.add(Row<Trades>{.id = static_cast<i64>(index),
                .region = std::nullopt, .account = std::nullopt,
                .venue = symbol{"venue_" + std::to_string(category)}, .side = std::string_view{"buy"},
                .size = *cycle + 1, .price = std::nullopt}));
        }
    });
    const auto observe = node([](In<TSF<RESULT>> result, In<TS<i64>> cycle, Out<TS<i64>> output) {
        const auto frame = result.extension_descriptor();
        REQUIRE(frame.size == 1);
        const auto dictionary = frame.field(symbol{"venues"}).field("children");
        CHECK(dictionary.size() == (*cycle == 1 ? 0 : categories));
        if (*cycle != 1) {
            const auto key = category_key<symbol>(symbol{*cycle == 2 ? "venue_1100" : "venue_0"});
            const auto venue = dictionary.at(key.view());
            CHECK(venue.field("totals").field("size").column<i64>().cell(0) == *cycle + 1);
            CHECK(venue.field("children").size() == 1);
        }
        output.set(*frame.field(symbol{"total"}).column<i64>().cell(0));
    });
    const auto graph = [&](wp<TS<i64>> cycle) {
        return observe(frame::pivot(source(cycle), PivotSpecification{
            .rows = pivot_rows({}, {0}, "level"),
            .columns = {pivot_columns("venues", {"venue", "side"}, {1, 2},
                "size"_n = operators::sum_(col("size")))},
            .measures = pivot_measures("total"_n = operators::sum_(col("size")))}), cycle);
    };
    CHECK(run_graph(graph, std::array<i64, 4>{0, 1, 2, 3}).equals<i64>({1100, 0, 3300, 4400}));
}

TEST_CASE("pivot retains owned string axes through sparse rows reuse replacement and clear",
          "[feature:pivot][scalar:string][transition:update][transition:removal][transition:resurrection]") {
    constexpr auto regions = std::array<std::string_view, 3>{
        "initial region with an owned string longer than inline storage",
        "replacement region with another owned string longer than inline storage",
        "region after clear with an owned string longer than inline storage"};
    auto ids = std::array<row_id_t, 132>{};
    const auto source = node([&](In<TS<i64>> tick, Out<TSF<Trades>> output) {
        switch (*tick) {
        case 0:
            for (auto index = std::size_t{}; index != ids.size(); ++index)
                ids[index] = output.add(Row<Trades>{.id = static_cast<i64>(index),
                    .region = regions[0], .account = std::nullopt, .venue = std::nullopt,
                    .side = std::nullopt, .size = i64{1}, .price = std::nullopt});
            return;
        case 1:
            for (auto index = std::size_t{1}; index != ids.size() - 1; ++index)
                CHECK(output.erase(ids[index]));
            output.set(ids[0], RowPatch<Trades>{.region = regions[1]});
            return;
        case 2: {
            const auto reused = output.add(Row<Trades>{.id = i64{132}, .region = regions[0],
                .account = std::nullopt, .venue = std::nullopt, .side = std::nullopt,
                .size = i64{3}, .price = std::nullopt});
            const auto retired = std::span{ids}.subspan(1, ids.size() - 2);
            CHECK(std::ranges::find(retired, reused) != retired.end());
            static_cast<void>(output.add(Row<Trades>{.id = i64{133}, .region = regions[1],
                .account = std::nullopt, .venue = std::nullopt, .side = std::nullopt,
                .size = i64{5}, .price = std::nullopt}));
            return;
        }
        case 3:
            output.clear();
            return;
        default:
            static_cast<void>(output.add(Row<Trades>{.id = i64{134}, .region = regions[2],
                .account = std::nullopt, .venue = std::nullopt, .side = std::nullopt,
                .size = i64{7}, .price = std::nullopt}));
        }
    });
    const auto observe = node([&](In<TSF<RESULT>> input, In<TS<i64>> tick, Out<TS<i64>> output) {
        constexpr auto expected = std::array<std::array<i64, 3>, 5>{{
            {132, 0, 0}, {1, 1, 0}, {4, 6, 0}, {0, 0, 0}, {0, 0, 7}}};
        const auto &values = expected[static_cast<std::size_t>(*tick)];
        const auto total = values[0] + values[1] + values[2];
        CHECK(input.size() == 1 + std::ranges::count_if(values, [](i64 value) { return value != 0; }));
        const auto levels = input.column("level").input<i64>();
        const auto keys = input.column("region").input<string>();
        const auto totals = input.column("total").input<i64>();
        input.for_each_row([&](row_id_t id, std::size_t) {
            if (levels.cell(id) == 0) {
                CHECK_FALSE(keys.cell(id));
                CHECK(totals.cell(id) == total);
                return;
            }
            const auto key = keys.cell(id);
            REQUIRE(key);
            const auto found = std::ranges::find(regions, *key);
            REQUIRE(found != regions.end());
            CHECK(totals.cell(id) == values[static_cast<std::size_t>(found - regions.begin())]);
        });
        output.set(total);
    });
    const auto graph = [&](wp<TS<i64>> tick) {
        return observe(frame::pivot(source(tick), PivotSpecification{
            .rows = pivot_rows({"region"}, {0, 1}, "level"),
            .measures = pivot_measures("total"_n = operators::sum_(col("size")))}), tick);
    };
    CHECK(run_graph(graph, std::array<i64, 5>{0, 1, 2, 3, 4}).equals<i64>({132, 2, 10, 0, 7}));
}

TEST_CASE("horizontal pivot shares retained runtime bool and string operands through row reuse",
          "[feature:pivot][declaration:runtime][scalar:boolean][scalar:string]"
          "[transition:update][transition:removal][transition:resurrection]") {
    constexpr auto original = std::string_view{"owned raw operand text longer than the inline string capacity"};
    constexpr auto replacement = std::string_view{"replacement raw operand text longer than the inline string capacity"};
    const auto fields = std::array{
        SchemaField{symbol{"id"}, &cpp_scalar_type<i64>()},
        SchemaField{symbol{"flag"}, &cpp_scalar_type<bool>()},
        SchemaField{symbol{"note"}, &cpp_scalar_type<string>()}};
    const auto &schema = anonymous_schema(fields, key_metadata<"id">());
    auto observations = std::size_t{};
    auto retired = std::array<row_id_t, 2>{};
    const auto read = node([&](In<TSF<RESULT>> result, In<TSF<SCHEMA>> source, Out<TS<i64>> output) {
        const auto tick = observations++;
        const auto frame = result.extension_descriptor();
        const auto input = source.extension_descriptor();
        const auto ids = frame.field(symbol{"id"}).column<i64>();
        const auto first = frame.field(symbol{"first"});
        const auto second = frame.field(symbol{"second"});
        const auto first_flags = first.field("flag").column<bool>();
        const auto second_flags = second.field("flag").column<bool>();
        const auto first_notes = first.field("note").column<string>();
        const auto second_notes = second.field("note").column<string>();
        CHECK(frame.rows.identity == input.rows.identity);
        for (auto position = std::size_t{}; position != frame.size; ++position) {
            const auto id = *ids.cell(position);
            auto flag = std::optional<bool>{id % 2 == 0};
            auto note = std::optional<std::string_view>{original};
            if (tick == 0 && (id == 0 || id == 8))
                retired[id == 0 ? 0 : 1] = frame.rows.at(position);
            if (tick != 0) {
                if (id == 0) {
                    flag = false;
                    note = replacement;
                } else if (id == 1 || id == 7) {
                    flag = true;
                    note = replacement;
                } else if (id == 8) {
                    flag = false;
                    note = replacement;
                    if (tick >= 2)
                        flag.reset();
                }
            }
            if (id == 9) {
                CHECK(std::ranges::find(retired, frame.rows.at(position)) != retired.end());
                flag = false;
                if (tick == 5) {
                    flag.reset();
                    note.reset();
                }
            }
            CHECK(first_flags.cell(position) == flag);
            CHECK(second_flags.cell(position) == flag);
            CHECK(first_notes.cell(position) == note);
            CHECK(second_notes.cell(position) == note);
        }
        output.set(static_cast<i64>(frame.size));
    });
    const auto graph = [&](wp<TSF<SCHEMA>> source) {
        const auto flag = col("flag");
        const auto note = col("note");
        return read(frame::pivot(source, PivotSpecification{.columns = {
            pivot_columns("first", {}, {0}, "flag"_n = flag, "note"_n = note),
            pivot_columns("second", {}, {0}, "flag"_n = flag, "note"_n = note)}}), source);
    };
    CHECK(run_graph(graph, input(frame_series_type(schema, TimeSeriesGuarantee::ordinary), {
        {{{"id", i64{0}}, {"flag", true}, {"note", original}},
         {{"id", i64{1}}, {"flag", false}, {"note", original}},
         {{"id", i64{2}}, {"flag", true}, {"note", original}},
         {{"id", i64{3}}, {"flag", false}, {"note", original}},
         {{"id", i64{4}}, {"flag", true}, {"note", original}},
         {{"id", i64{5}}, {"flag", false}, {"note", original}},
         {{"id", i64{6}}, {"flag", true}, {"note", original}},
         {{"id", i64{7}}, {"flag", false}, {"note", original}},
         {{"id", i64{8}}, {"flag", true}, {"note", original}}},
        {{{"id", i64{0}}, {"flag", false}, {"note", replacement}},
         {{"id", i64{1}}, {"flag", true}, {"note", replacement}},
         {{"id", i64{7}}, {"flag", true}, {"note", replacement}},
         {{"id", i64{8}}, {"flag", false}, {"note", replacement}}},
        {{{"id", i64{8}}, {"flag", NULL_VALUE}}},
        {literal::REMOVE({{"id", i64{0}}}), literal::REMOVE({{"id", i64{8}}})},
        {{{"id", i64{9}}, {"flag", false}, {"note", original}}},
        {{{"id", i64{9}}, {"flag", NULL_VALUE}, {"note", NULL_VALUE}}},
    })).equals<i64>({9, 9, 9, 7, 8, 8}));
    CHECK(observations == 6);
}

namespace {
class RecoveringPivotAggregation {
  public:
    static constexpr auto input_retention = AggregationInputRetention::values;
    static inline bool failed{};

    RecoveringPivotAggregation(allocator, AggregationInput<i64> input) : input_{input} {}
    void add_group(std::uint32_t group) { totals_.emplace(group, 0); }
    void erase_group(std::uint32_t group) { totals_.erase(group); }
    void remove(std::span<const row_id_t> rows, std::span<const std::uint32_t> groups) {
        for (auto index = std::size_t{}; index != rows.size(); ++index)
            if (input_.is_valid(rows[index]))
                totals_.at(groups[index]) -= input_.value(rows[index]);
    }
    void move(std::span<const row_id_t> rows, std::span<const std::uint32_t> previous,
              std::span<const std::uint32_t> groups) {
        remove(rows, previous);
        for (auto index = std::size_t{}; index != rows.size(); ++index)
            if (input_.is_valid(rows[index]))
                totals_.at(groups[index]) += input_.value(rows[index]);
    }
    void update(std::span<const row_id_t> rows, std::span<const std::uint32_t> groups,
                const ColumnBatch<i64> &values) {
        remove(rows, groups);
        for (auto index = std::size_t{}; index != rows.size(); ++index) {
            if (!values.is_valid(index))
                continue;
            if (!failed && values.value_at(index) == 13) {
                failed = true;
                throw std::runtime_error{"retained aggregate failed"};
            }
            totals_.at(groups[index]) += values.value_at(index);
        }
    }
    i64 result(std::uint32_t group, const AggregationRows &) { return totals_.at(group); }

  private:
    AggregationInput<i64> input_;
    std::unordered_map<std::uint32_t, i64> totals_;
};

}

TEST_CASE("grouped aggregation rebuilds retained input after a captured kernel failure",
          "[feature:pivot][feature:group-by][feature:try-except][transition:update][exception]") {
    auto pivot = false;
    SECTION("group_by") {}
    SECTION("grouped pivot") { pivot = true; }
    auto functions = ScalarDispatch<AggregationFunctionAdapter>{};
    REQUIRE(register_aggregation_function<i64, i64, RecoveringPivotAggregation>(functions));
    RecoveringPivotAggregation::failed = false;
    const auto child = hg::graph([&](wp<TSF<Trades>> source) {
        const auto shared = col("size");
        const auto custom = bundle<AggregationExpression>(
            "operation"_n = ScalarValue<AggregationOperation>{&functions}, "operand"_n = shared);
        if (pivot)
            return frame::pivot(source, PivotSpecification{
                .rows = pivot_rows({}, {0}, "level"),
                .measures = pivot_measures("total"_n = operators::sum_(shared), "custom"_n = custom)});
        return frame::group_by(source, "venue").agg(
            "total"_n = operators::sum_(shared), "custom"_n = custom);
    });
    const auto observe = node([](In<TS<i64>> tick, In<TSF<RESULT>, optional> result,
                                In<TS<NodeError>, optional> exception) {
        if (*tick == 1) {
            CHECK(exception.modified());
            CHECK(scalar_cast<string>(exception.value()[0]).value() == "retained aggregate failed");
            return i64{-1};
        }
        REQUIRE(result.valid());
        const auto storage = result.extension_descriptor();
        REQUIRE(storage.size == 1);
        const auto total = *storage.field(symbol{"total"}).column<i64>().cell(0);
        CHECK(storage.field(symbol{"custom"}).column<i64>().cell(0) == total);
        return total;
    });
    const auto wrapped = [&](wp<TSF<Trades>> source, wp<TS<i64>> tick) {
        const auto captured = try_except(child, source, "keep_running"_n = true);
        return observe(tick, operators::getattr(captured, symbol{"out"}),
                       operators::getattr(captured, symbol{"exception"}));
    };
    CHECK(run_graph(wrapped, input<TSF<Trades>>({
        {{{"id", i64{1}}, {"venue", symbol{"X"}}, {"size", i64{5}}},
         {{"id", i64{2}}, {"venue", symbol{"X"}}, {"size", i64{7}}}},
        {{{"id", i64{1}}, {"size", i64{13}}}},
        {{{"id", i64{2}}, {"size", i64{9}}}},
        {{{"id", i64{1}}, {"size", i64{2}}}},
    }), std::array<i64, 4>{0, 1, 2, 3}).equals<i64>({12, -1, 22, 11}));
    CHECK(RecoveringPivotAggregation::failed);
}

TEST_CASE("horizontal pivot rebinds preserved rows after a captured expression failure",
          "[feature:pivot][feature:try-except][transition:update][transition:removal][exception]") {
    const auto child = hg::graph([](wp<TSF<Trades>> source) {
        const auto value = col("size") / col("account");
        return frame::pivot(source, PivotSpecification{
            .columns = {pivot_columns("venues", {"venue"}, {1}, "size"_n = value)}});
    });
    const auto observe = node([](In<TS<i64>> tick, In<TSF<RESULT>, optional> result,
                                In<TSF<Trades>> source, In<TS<NodeError>, optional> exception) {
        if (*tick == 1) {
            CHECK(exception.modified());
            CHECK(scalar_cast<string>(exception.value()[0]).value() == "division by zero");
            return i64{-1};
        }
        REQUIRE(result.valid());
        const auto storage = result.extension_descriptor();
        const auto input = source.extension_descriptor();
        CHECK(storage.rows.identity == input.rows.identity);
        CHECK(storage.size == input.size);
        const auto ids = storage.field(symbol{"id"}).column<i64>();
        const auto children = storage.field(symbol{"venues"}).field("children");
        auto total = i64{};
        for (auto position = std::size_t{}; position != storage.size; ++position) {
            CHECK(storage.rows.at(position) == input.rows.at(position));
            const auto id = *ids.cell(position);
            const auto venue = id == 1 && *tick != 0 ? symbol{"Y"} : symbol{"X"};
            const auto key = category_key<symbol>(venue);
            const auto value = children.at(key.view()).field("size").column<double>().cell(position);
            REQUIRE(value);
            CHECK(value == (id == 1 ? (*tick == 0 ? 5 : 13) : (*tick == 0 ? 7 : 9)));
            total += static_cast<i64>(*value);
            if (*tick == 2) {
                const auto other = category_key<symbol>(venue == symbol{"X"} ? symbol{"Y"} : symbol{"X"});
                CHECK_FALSE(children.at(other.view()).field("size").column<double>().cell(position));
            }
        }
        CHECK(children.size() == (*tick == 2 ? 2 : 1));
        return total;
    });
    const auto wrapped = [&](wp<TSF<Trades>> source, wp<TS<i64>> tick) {
        const auto captured = try_except(child, source, "keep_running"_n = true);
        return observe(tick, operators::getattr(captured, symbol{"out"}), source,
                       operators::getattr(captured, symbol{"exception"}));
    };
    CHECK(run_graph(wrapped, input<TSF<Trades>>({
        {{{"id", i64{1}}, {"venue", symbol{"X"}}, {"size", i64{5}}, {"account", i64{1}}},
         {{"id", i64{2}}, {"venue", symbol{"X"}}, {"size", i64{7}}, {"account", i64{1}}}},
        {{{"id", i64{1}}, {"venue", symbol{"Y"}}, {"size", i64{13}}, {"account", i64{0}}}},
        {{{"id", i64{1}}, {"account", i64{1}}}, {{"id", i64{2}}, {"size", i64{9}}}},
        {literal::REMOVE({{"id", i64{1}}})},
    }), std::array<i64, 4>{0, 1, 2, 3}).equals<i64>({12, -1, 22, 9}));
}
