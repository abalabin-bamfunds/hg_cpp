#include <catch2/catch_test_macros.hpp>

#include <hg/frame/frame.hpp>
#include <hg/frame/tsc.hpp>
#include <hg/library/operators.hpp>
#include <hg/run_graph.hpp>

#include <array>
#include <chrono>
#include <memory_resource>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

using namespace hg;
using namespace hg::frame;
using namespace hg::literals;

template <template <typename, auto...> typename Field> struct SnapshotRows {
    Field<i64> id;
    Field<i64> value;

    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

template <template <typename, auto...> typename Field> struct SourceBackedRows {
    Field<i64> id;
    Field<date_t> day;
    Field<date_time_t> timestamp;
    Field<string> text;
    Field<symbol> code;

    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

template <template <typename, auto...> typename Field> struct SnapshotGroup {
    Field<i64> value;
};

template <template <typename, auto...> typename Field> struct GroupedSnapshotRows {
    Field<Dict<string, Bundle<SnapshotGroup>>> groups;
};

template <template <typename, auto...> typename Field> struct AllCellSnapshotRows {
    Field<i64> id;
    Field<bool> enabled;
    Field<double> price;
    Field<string> label;
    Field<symbol> venue;
    Field<date_t> day;
    Field<date_time_t> timestamp;

    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

template <template <typename, auto...> typename Field> struct EmptyStringKeyRows {
    Field<string> key;
    Field<i64> value;

    static SchemaMetadata metadata() { return key_metadata<"key">(); }
};

template <template <typename, auto...> typename Field> struct EmptySnapshotRows {};

template <template <typename, auto...> typename Field>
using InferredSnapshotSchema = SchemaVariableDeclaration<"FRAME_INFERRED_SNAPSHOT_SCHEMA">;

template <template <typename, auto...> typename Field> struct GroupedBatchValue {
    Field<i64> value;
};

template <template <typename, auto...> typename Field> struct GroupedBatchRows {
    Field<Dict<symbol, Bundle<GroupedBatchValue>>> groups;
};

struct SourceBackedRow {
    row_id_t id;
    std::optional<date_t> day;
    std::optional<date_time_t> timestamp;
    std::optional<std::string> text;
    std::optional<symbol> code;
};

Frame<AllCellSnapshotRows> make_all_cell_snapshot(i64 first_id, i64 end_id, i64 revision);

TEST_CASE("Frame scalar and TSF conversions preserve snapshots", "[feature:frame][feature:convert][series:tsf]") {
    const auto source = input<TS<Frame<SnapshotRows>>>(
        {{{"id", {i64{1}, i64{2}}}, {"value", {i64{10}, NULL_VALUE}}},
         {{"id", {i64{2}, i64{3}}}, {"value", {i64{20}, i64{30}}}}, literal::INVALID,
         {{"id", {i64{4}}}, {"value", {i64{40}}}}});
    const auto graph = [](wp<TS<Frame<SnapshotRows>>> frame) {
        const auto series = operators::convert[type<TSF<SnapshotRows>>](frame);
        return operators::convert[type<TS<Frame<SnapshotRows>>>](series);
    };

    const auto first = ScalarValue<Frame<SnapshotRows>>::from_literal(
        {{"id", {i64{1}, i64{2}}}, {"value", {i64{10}, NULL_VALUE}}});
    const auto second = ScalarValue<Frame<SnapshotRows>>::from_literal(
        {{"id", {i64{2}, i64{3}}}, {"value", {i64{20}, i64{30}}}});
    const auto fourth = ScalarValue<Frame<SnapshotRows>>::from_literal(
        {{"id", {i64{4}}}, {"value", {i64{40}}}});

    CHECK(run_graph(graph, source).equals<Frame<SnapshotRows>>(
        {first.view().value(), second.view().value(), std::nullopt, fourth.view().value()}));
}

TEST_CASE("snapshot conversion infers a partial TSF target schema from its input",
          "[feature:frame][feature:convert][series:tsf][schema:generic]") {
    const auto source = input<TS<Frame<SnapshotRows>>>(
        {{{"id", {i64{1}, i64{2}}}, {"value", {i64{10}, i64{20}}}},
         {{"id", {i64{1}, i64{2}}}, {"value", {i64{11}, i64{21}}}}});
    const auto convert_snapshot = graph<schema_type<InferredSnapshotSchema>>(
        [](wp<TS<Frame<InferredSnapshotSchema>>> frame) {
            const auto series = operators::convert[type<TSF<InferredSnapshotSchema>>](frame);
            return operators::convert[type<TS<Frame<InferredSnapshotSchema>>>](series);
        });
    const auto observe = node([](In<TS<Frame<SnapshotRows>>> frame, Out<TS<i64>> output) {
        output.set(static_cast<i64>(frame.value_view().value().size()));
    });
    const auto graph = [&](wp<TS<Frame<SnapshotRows>>> frame) { return observe(convert_snapshot(frame)); };

    CHECK(run_graph(graph, source).equals<i64>({2, 2}));
}

TEST_CASE("frame snapshot construction copies string columns between memory resources",
          "[feature:frame][feature:convert][feature:combine][feature:scalar-storage]") {
    auto source_resource = std::pmr::monotonic_buffer_resource{};
    auto destination_resource = std::pmr::monotonic_buffer_resource{};
    auto source_memory = allocator{source_resource};
    auto destination_memory = allocator{destination_resource};
    auto destination = std::optional<ScalarValue<Frame<SCHEMA>>>{};

    {
        const auto source = ScalarValue<Frame<AllCellSnapshotRows>>::from_literal(
            {{"id", {i64{1}, i64{2}}},
             {"enabled", {true, NULL_VALUE}},
             {"price", {1.25, NULL_VALUE}},
             {"label", {"first owned string", NULL_VALUE}},
             {"venue", {symbol{"X"}, NULL_VALUE}},
             {"day", {date_t{} + std::chrono::days{12}, NULL_VALUE}},
             {"timestamp", {date_time_t{std::chrono::microseconds{123}}, NULL_VALUE}}},
            source_memory);
        const auto source_view = source.view().value();
        const auto columns = std::array{source_view.column("id"), source_view.column("enabled"),
                                        source_view.column("price"), source_view.column("label"),
                                        source_view.column("venue"), source_view.column("day"),
                                        source_view.column("timestamp")};
        const auto &schema = static_cast<const hg::Schema &>(frame_schema_type<AllCellSnapshotRows>());
        auto candidate = make_frame_value(destination_memory, schema, source_view.size(), columns);
        const auto destination_view = candidate.view().value();

        const auto *source_label = source_view.column("label").view<string>().snapshot();
        const auto *destination_label = destination_view.column("label").view<string>().snapshot();
        const auto *source_venue = source_view.column("venue").view<symbol>().snapshot();
        const auto *destination_venue = destination_view.column("venue").view<symbol>().snapshot();
        REQUIRE(source_label != nullptr);
        REQUIRE(destination_label != nullptr);
        REQUIRE(source_venue != nullptr);
        REQUIRE(destination_venue != nullptr);
        REQUIRE(source_label != destination_label);
        REQUIRE(source_venue != destination_venue);

        destination.emplace(std::move(candidate));
    }

    REQUIRE(destination.has_value());
    const auto copied = destination->view().value();
    CHECK(copied.size() == 2);
    CHECK(copied.column("id").cell<i64>(0) == i64{1});
    CHECK(copied.column("enabled").cell<bool>(0) == true);
    CHECK(copied.column("price").cell<double>(0) == 1.25);
    CHECK(copied.column("label").cell<string>(0) == std::string_view{"first owned string"});
    CHECK(copied.column("venue").cell<symbol>(0) == symbol{"X"});
    CHECK(copied.column("day").cell<date_t>(0) == date_t{} + std::chrono::days{12});
    CHECK(copied.column("timestamp").cell<date_time_t>(0) == date_time_t{std::chrono::microseconds{123}});
    CHECK_FALSE(copied.column("enabled").cell<bool>(1));
    CHECK_FALSE(copied.column("price").cell<double>(1));
    CHECK_FALSE(copied.column("label").cell<string>(1));
    CHECK_FALSE(copied.column("venue").cell<symbol>(1));
    CHECK_FALSE(copied.column("day").cell<date_t>(1));
    CHECK_FALSE(copied.column("timestamp").cell<date_time_t>(1));
}

TEST_CASE("frame snapshot construction copies numeric columns beyond source resource lifetime",
          "[feature:frame][feature:convert][feature:combine][feature:scalar-storage]") {
    auto destination_resource = std::pmr::monotonic_buffer_resource{};
    auto destination_memory = allocator{destination_resource};
    auto destination = std::optional<ScalarValue<Frame<SCHEMA>>>{};

    {
        auto source_resource = std::pmr::monotonic_buffer_resource{};
        auto source_memory = allocator{source_resource};
        const auto source = ScalarValue<Frame<SnapshotRows>>::from_literal(
            {{"id", {i64{1}, i64{2}}}, {"value", {i64{10}, NULL_VALUE}}}, source_memory);
        const auto source_view = source.view().value();
        const auto columns = std::array{source_view.column("id"), source_view.column("value")};
        const auto &schema = static_cast<const hg::Schema &>(frame_schema_type<SnapshotRows>());
        auto candidate = make_frame_value(destination_memory, schema, source_view.size(), columns);
        const auto destination_view = candidate.view().value();

        const auto *source_id = source_view.column("id").view<i64>().snapshot();
        const auto *destination_id = destination_view.column("id").view<i64>().snapshot();
        const auto *source_value = source_view.column("value").view<i64>().snapshot();
        const auto *destination_value = destination_view.column("value").view<i64>().snapshot();
        REQUIRE(source_id != nullptr);
        REQUIRE(destination_id != nullptr);
        REQUIRE(source_value != nullptr);
        REQUIRE(destination_value != nullptr);
        REQUIRE(source_id != destination_id);
        REQUIRE(source_value != destination_value);

        destination.emplace(std::move(candidate));
    }

    REQUIRE(destination.has_value());
    const auto copied = destination->view().value();
    CHECK(copied.size() == 2);
    CHECK(copied.column("id").cell<i64>(0) == i64{1});
    CHECK(copied.column("id").cell<i64>(1) == i64{2});
    CHECK(copied.column("value").cell<i64>(0) == i64{10});
    CHECK_FALSE(copied.column("value").cell<i64>(1));
}

TEST_CASE("keyed snapshot conversion handles multiple column batches and preserves row IDs",
          "[feature:frame][feature:convert][series:tsf]") {
    auto snapshots = std::vector<Frame<AllCellSnapshotRows>>{};
    snapshots.push_back(make_all_cell_snapshot(0, 300, 0));
    snapshots.push_back(make_all_cell_snapshot(50, 350, 10));

    struct ObservedRow {
        row_id_t id;
        std::optional<i64> key;
        std::optional<bool> enabled;
        std::optional<double> price;
        std::optional<std::string> label;
        std::optional<symbol> venue;
        std::optional<date_t> day;
        std::optional<date_time_t> timestamp;
    };
    auto observed = std::array<std::vector<ObservedRow>, 2>{};
    auto next_cycle = std::size_t{};
    auto retained_snapshot = std::optional<ScalarValue<Frame<AllCellSnapshotRows>>>{};
    auto retained_snapshot_matches = false;
    const auto observe = node([&](In<TSF<AllCellSnapshotRows>> input, Out<TS<i64>> output) {
        const auto cycle = next_cycle++;
        if (!retained_snapshot)
            retained_snapshot.emplace(input.value_view());
        else {
            const auto retained = retained_snapshot->view().value();
            retained_snapshot_matches = retained.columns().price.cell(50) == 12.5 &&
                                        retained.columns().label.cell(50) == std::string_view{"row-50"};
            retained_snapshot.reset();
        }
        auto &rows = observed[cycle];
        input.for_each_row([&](row_id_t id, std::size_t) {
            const auto label = input.cell<3>(id);
            rows.push_back({id, input.cell<0>(id), input.cell<1>(id), input.cell<2>(id),
                            label ? std::optional<std::string>{std::string{*label}} : std::nullopt,
                            input.cell<4>(id), input.cell<5>(id), input.cell<6>(id)});
        });
        output.set(static_cast<i64>(cycle));
    });
    const auto graph = [&](wp<TS<Frame<AllCellSnapshotRows>>> frame) {
        return observe(operators::convert[type<TSF<AllCellSnapshotRows>>](frame));
    };
    const auto actual = run_graph(graph, snapshots);

    CHECK(actual.equals<i64>({0, 1}));
    REQUIRE(observed[0].size() == 300);
    REQUIRE(observed[1].size() == 300);

    auto first_ids = std::unordered_map<i64, row_id_t>{};
    auto second_rows = std::unordered_map<i64, const ObservedRow *>{};
    for (const auto &row : observed[0])
        first_ids.emplace(*row.key, row.id);
    for (const auto &row : observed[1])
        second_rows.emplace(*row.key, std::addressof(row));

    const auto &expected = snapshots[1].columns();
    for (std::size_t position = 0; position != snapshots[1].size(); ++position) {
        const auto key = *expected.id.cell(position);
        const auto found = second_rows.find(key);
        REQUIRE(found != second_rows.end());
        const auto &row = *found->second;
        const auto old_id = first_ids.find(key);
        if (old_id != first_ids.end())
            CHECK(row.id == old_id->second);
        CHECK(row.enabled == expected.enabled.cell(position));
        CHECK(row.price == expected.price.cell(position));
        const auto label = expected.label.cell(position);
        CHECK(row.label == (label ? std::optional<std::string>{std::string{*label}} : std::nullopt));
        CHECK(row.venue == expected.venue.cell(position));
        CHECK(row.day == expected.day.cell(position));
        CHECK(row.timestamp == expected.timestamp.cell(position));
    }

    CHECK(snapshots[0].columns().price.cell(50) == 12.5);
    CHECK(snapshots[0].columns().label.cell(50) == std::string_view{"row-50"});
    CHECK_FALSE(retained_snapshot);
    CHECK(retained_snapshot_matches);
}

TEST_CASE("snapshot conversion preserves empty and null keys",
          "[feature:frame][feature:convert][series:tsf]") {
    const auto source = input<TS<Frame<EmptyStringKeyRows>>>({
        {{"key", {std::string_view{}, NULL_VALUE}}, {"value", {i64{1}, i64{3}}}},
        {{"key", {std::string_view{}, NULL_VALUE}}, {"value", {i64{2}, i64{4}}}},
    });
    struct ObservedKeyRow {
        row_id_t id;
        std::optional<std::string> key;
        std::optional<i64> value;
    };
    auto rows = std::array<std::vector<ObservedKeyRow>, 2>{};
    auto next_cycle = std::size_t{};
    const auto observe = node([&](In<TSF<EmptyStringKeyRows>> input, Out<TS<i64>> output) {
        auto &cycle_rows = rows[next_cycle++];
        input.for_each_row([&](row_id_t id, std::size_t) {
            const auto key = input.cell<0>(id);
            cycle_rows.push_back({id, key ? std::optional<std::string>{std::string{*key}} : std::nullopt,
                                  input.cell<1>(id)});
        });
        output.set(static_cast<i64>(cycle_rows.size()));
    });
    const auto graph = [&](wp<TS<Frame<EmptyStringKeyRows>>> frame) {
        return observe(operators::convert[type<TSF<EmptyStringKeyRows>>](frame));
    };

    CHECK(run_graph(graph, source).equals<i64>({2, 2}));
    REQUIRE(rows[0].size() == 2);
    REQUIRE(rows[1].size() == 2);
    const auto find_key = [](const auto &cycle_rows, const std::optional<std::string> &key) {
        return std::ranges::find(cycle_rows, key, &ObservedKeyRow::key);
    };
    const auto empty_first = find_key(rows[0], std::optional<std::string>{std::string{}});
    const auto null_first = find_key(rows[0], std::nullopt);
    const auto empty_second = find_key(rows[1], std::optional<std::string>{std::string{}});
    const auto null_second = find_key(rows[1], std::nullopt);
    REQUIRE(empty_first != rows[0].end());
    REQUIRE(null_first != rows[0].end());
    REQUIRE(empty_second != rows[1].end());
    REQUIRE(null_second != rows[1].end());
    CHECK(empty_first->id == empty_second->id);
    CHECK(null_first->id == null_second->id);
    CHECK(empty_first->id != null_first->id);
    CHECK(empty_first->value == 1);
    CHECK(null_first->value == 3);
    CHECK(empty_second->value == 2);
    CHECK(null_second->value == 4);
    CHECK_THROWS_AS(ScalarValue<Frame<EmptyStringKeyRows>>::from_literal(
                        {{"key", {NULL_VALUE, NULL_VALUE}}, {"value", {i64{1}, i64{2}}}}),
                    std::invalid_argument);
}

TEST_CASE("zero-column snapshot conversion preserves row count", "[feature:frame][feature:convert][series:tsf]") {
    const auto source = std::array{
        Frame<EmptySnapshotRows>{EmptySnapshotRows<Column>{}, 2},
        Frame<EmptySnapshotRows>{EmptySnapshotRows<Column>{}, 3},
        Frame<EmptySnapshotRows>{EmptySnapshotRows<Column>{}, 0},
    };
    const auto observe = node([](In<TSF<EmptySnapshotRows>> input, Out<TS<i64>> output) {
        output.set(static_cast<i64>(input.size()));
    });
    const auto graph = [&](wp<TS<Frame<EmptySnapshotRows>>> frame) {
        return observe(operators::convert[type<TSF<EmptySnapshotRows>>](frame));
    };

    CHECK(run_graph(graph, source).equals<i64>({2, 3, 0}));
}

Frame<AllCellSnapshotRows> make_all_cell_snapshot(i64 first_id, i64 end_id, i64 revision) {
    auto ids = std::vector<std::optional<i64>>{};
    auto enabled = std::vector<std::optional<bool>>{};
    auto prices = std::vector<std::optional<double>>{};
    auto labels = std::vector<std::string>{};
    auto label_cells = std::vector<std::optional<std::string_view>>{};
    auto venues = std::vector<std::optional<symbol>>{};
    auto days = std::vector<std::optional<date_t>>{};
    auto timestamps = std::vector<std::optional<date_time_t>>{};

    const auto size = static_cast<std::size_t>(end_id - first_id);
    ids.reserve(size);
    enabled.reserve(size);
    prices.reserve(size);
    labels.reserve(size);
    label_cells.reserve(size);
    venues.reserve(size);
    days.reserve(size);
    timestamps.reserve(size);

    for (auto id = first_id; id != end_id; ++id) {
        ids.push_back(id);
        enabled.push_back(id % 5 == 0 ? std::nullopt : std::optional<bool>{id % 2 == 0});
        prices.push_back(id % 7 == 0 ? std::nullopt : std::optional<double>{static_cast<double>(id) * 0.25 + revision});
        labels.push_back("row-" + std::to_string(id + revision));
        venues.push_back(id % 13 == 0 ? std::nullopt : std::optional<symbol>{symbol{"V" + std::to_string(id % 9)}});
        days.push_back(id % 17 == 0 ? std::nullopt
                                    : std::optional<date_t>{date_t{std::chrono::days{id}}});
        timestamps.push_back(id % 19 == 0 ? std::nullopt
                                          : std::optional<date_time_t>{date_time_t{std::chrono::microseconds{id}}});
    }
    for (const auto &label : labels)
        label_cells.push_back(label);

    return Frame<AllCellSnapshotRows>{AllCellSnapshotRows<Column>{
        .id = Column<i64>{std::move(ids)},
        .enabled = Column<bool>{std::move(enabled)},
        .price = Column<double>{std::move(prices)},
        .label = Column<string>{std::move(label_cells)},
        .venue = Column<symbol>{std::move(venues)},
        .day = Column<date_t>{std::move(days)},
        .timestamp = Column<date_time_t>{std::move(timestamps)},
    }};
}

TEST_CASE("Column scalar and TSC conversions preserve positional values",
          "[feature:frame][feature:convert][series:tsc]") {
    const auto source = input<TS<Column<i64>>>({{i64{1}, NULL_VALUE, i64{3}}, literal::INVALID,
                                                {i64{4}, i64{5}}});
    const auto graph = [](wp<TS<Column<i64>>> column) {
        return operators::convert[type<TS<Column<i64>>>](operators::convert[type<TSC<i64>>](column));
    };
    const auto first = ScalarValue<Column<i64>>::from_literal({i64{1}, NULL_VALUE, i64{3}});
    const auto last = ScalarValue<Column<i64>>::from_literal({i64{4}, i64{5}});

    CHECK(run_graph(graph, source).equals<Column<i64>>(
        {first.view().value(), std::nullopt, last.view().value()}));
}

TEST_CASE("TSC snapshot conversion preserves null cells", "[feature:frame][feature:convert][series:tsc]") {
    const auto source = input<TSC<i64>>({{i64{10}, NULL_VALUE, i64{30}}, literal::INVALID,
                                         {i64{40}, i64{50}}});
    const auto graph = [](wp<TSC<i64>> column) {
        return operators::convert[type<TS<Column<i64>>>](column);
    };
    const auto first = ScalarValue<Column<i64>>::from_literal({i64{10}, NULL_VALUE, i64{30}});
    const auto last = ScalarValue<Column<i64>>::from_literal({i64{40}, i64{50}});

    CHECK(run_graph(graph, source).equals<Column<i64>>(
        {first.view().value(), std::nullopt, last.view().value()}));
}

TEST_CASE("snapshot conversion rejects grouped scalar input and preserves grouped TSF values",
          "[feature:frame][feature:convert][series:tsf]") {
    const auto frame_source = node([](Out<TS<Frame<GroupedSnapshotRows>>>) {});
    CHECK_THROWS_AS(operators::convert[type<TSF<GroupedSnapshotRows>>](frame_source()), WiringError);

    const auto source = node([](In<TS<i64>> tick, Out<TSF<GroupedSnapshotRows>> output) {
        if (*tick != 0)
            return;
        const auto first = output.add(Row<GroupedSnapshotRows>{.groups = std::nullopt});
        const auto second = output.add(Row<GroupedSnapshotRows>{.groups = std::nullopt});
        const auto values = output.field("groups").insert(std::string_view{"X"}).field("value");
        values.set<i64>(first, 7);
        values.set<i64>(second, 8);
    });
    auto values = std::vector<std::optional<i64>>{};
    const auto read = node([&](In<TS<Frame<GroupedSnapshotRows>>> input, In<TS<i64>> tick,
                               Out<TS<i64>> output) {
        const auto group = input.value_view().value().field("groups").at(std::string_view{"X"});
        const auto column = group.field("value").column<i64>();
        values.push_back(column.cell(0));
        values.push_back(column.cell(1));
        output.set(*tick);
    });
    const auto graph = [&](wp<TS<i64>> tick) {
        const auto frame = operators::convert[type<TS<Frame<GroupedSnapshotRows>>>](source(tick));
        return read(frame, tick);
    };
    CHECK(run_graph(graph, std::array<i64, 1>{0}).equals<i64>({0}));
    CHECK(values == std::vector<std::optional<i64>>{i64{7}, i64{8}});
}

TEST_CASE("owned frame batch insertion reads source-backed cells",
          "[feature:frame][feature:batch][series:tsf]") {
    auto observed = std::vector<SourceBackedRow>{};
    const auto source = node([&](In<TS<i64>> tick, Out<TSF<SourceBackedRows>> output) {
        if (*tick != 0)
            return;

        const auto keys = std::array{i64{1}, i64{2}};
        const auto key_batch = ColumnBatch<i64>{0, keys.size(), keys.data(), ColumnBatchValidity::all_valid()};

        const auto days = std::array{date_t{std::chrono::days{20'000}},
                                     date_t{std::chrono::days{20'001}}};
        const auto times = std::array{date_time_t{std::chrono::microseconds{1}},
                                      date_time_t{std::chrono::microseconds{2}}};
        const auto texts = std::array{std::string{"first"}, std::string{"second"}};
        const auto codes = std::array{symbol{"A"}, symbol{"B"}};
        const auto validity = std::array<std::uint8_t, 1>{0b00000001};
        const auto valid = ColumnBatchValidity::from_bitmap(validity.data(), 0);

        const auto day_batch = ColumnBatch<date_t>{
            0, days.size(), ColumnBatchSource<date_t>{days.data(),
                [](const void *context, std::size_t position) noexcept {
                    return static_cast<const date_t *>(context)[position];
                }, 0}, valid};
        const auto time_batch = ColumnBatch<date_time_t>{
            0, times.size(), ColumnBatchSource<date_time_t>{times.data(),
                [](const void *context, std::size_t position) noexcept {
                    return static_cast<const date_time_t *>(context)[position];
                }, 0}, valid};
        const auto text_batch = ColumnBatch<string>{
            0, texts.size(), ColumnBatchSource<string>{texts.data(),
                [](const void *context, std::size_t position) noexcept {
                    return std::string_view{static_cast<const std::string *>(context)[position]};
                }, 0}, valid};
        const auto code_batch = ColumnBatch<symbol>{
            0, codes.size(), ColumnBatchSource<symbol>{codes.data(),
                [](const void *context, std::size_t position) noexcept {
                    return static_cast<const symbol *>(context)[position];
                }, 0}, valid};

        const auto batches = std::array{FrameColumnBatch{0, key_batch}, FrameColumnBatch{1, day_batch},
                                        FrameColumnBatch{2, time_batch}, FrameColumnBatch{3, text_batch},
                                        FrameColumnBatch{4, code_batch}};
        auto row_ids = std::array<row_id_t, 2>{no_row, no_row};
        output.add_batch(batches, row_ids);
    });
    const auto observe = node([&](In<TSF<SourceBackedRows>> input, In<TS<i64>> tick, Out<TS<i64>> output) {
        input.for_each_row([&](row_id_t id, std::size_t) {
            const auto text = input.cell<3>(id);
            observed.push_back({id, input.cell<1>(id), input.cell<2>(id),
                                text ? std::optional<std::string>{std::string{*text}} : std::nullopt,
                                input.cell<4>(id)});
        });
        output.set(*tick);
    });
    const auto graph = [&](wp<TS<i64>> tick) { return observe(source(tick), tick); };

    CHECK(run_graph(graph, std::array<i64, 1>{0}).equals<i64>({0}));
    REQUIRE(observed.size() == 2);
    CHECK(observed[0].id != no_row);
    CHECK(observed[0].day == date_t{std::chrono::days{20'000}});
    CHECK(observed[0].timestamp == date_time_t{std::chrono::microseconds{1}});
    CHECK(observed[0].text == std::string_view{"first"});
    CHECK(observed[0].code == symbol{"A"});
    CHECK_FALSE(observed[1].day);
    CHECK_FALSE(observed[1].timestamp);
    CHECK_FALSE(observed[1].text);
    CHECK_FALSE(observed[1].code);
}

TEST_CASE("erased batch insertion initializes grouped frame fields",
          "[feature:frame][feature:batch][series:tsf]") {
    auto value = std::optional<i64>{};
    const auto write = node([](In<TS<i64>> tick, Out<TSF<GroupedBatchRows>> output) {
        const auto batch = ColumnBatch<>{0, 1, nullptr, 0, 0, ColumnBatchValidity::all_invalid()};
        const auto batches = std::array{batch};
        auto ids = std::array<row_id_t, 1>{no_row};
        output.add_batch(batches, ids);
        output.field("groups").insert(symbol{"X"}).field("value").set<i64>(ids[0], *tick);
    });
    const auto observe = node([&](In<TSF<GroupedBatchRows>> input, In<TS<i64>> tick, Out<TS<i64>> output) {
        input.for_each_row([&](row_id_t id, std::size_t) {
            value = input.extension_descriptor()
                    .field(symbol{"groups"})
                        .at(symbol{"X"})
                        .field("value")
                        .column<i64>()
                        .cell(id);
        });
        output.set(*tick);
    });
    const auto graph = [&](wp<TS<i64>> tick) { return observe(write(tick), tick); };

    CHECK(run_graph(graph, std::array<i64, 1>{17}).equals<i64>({17}));
    CHECK(value == 17);
}

} // namespace
