#include <catch2/catch_test_macros.hpp>

#include <hg/frame/frame.hpp>
#include <hg/library.hpp>
#include <hg/nested.hpp>
#include <hg/queue.hpp>
#include <hg/queue_node.hpp>
#include <hg/run_graph.hpp>
#include <hg/graph/compiled_graph.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/runtime_graph.hpp>
#include <hg/graph/wiring_context.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <limits>
#include <memory_resource>
#include <new>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

namespace {

using namespace hg;
using namespace hg::frame;
using namespace hg::literals;

template <template <typename, auto...> typename Field> struct LeftRows {
    Field<i64> id;
    Field<i64> group;
    Field<double> price;
    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

template <template <typename, auto...> typename Field> struct RightRows {
    Field<i64> group;
    Field<double> bid;
    static SchemaMetadata metadata() { return key_metadata<"group">(); }
};

template <template <typename, auto...> typename Field> struct TemporalJoinLeftRows {
    Field<i64> id;
    Field<date_t> day;
    Field<date_time_t> timestamp;

    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

template <template <typename, auto...> typename Field> struct TemporalJoinRightRows {
    Field<date_time_t> timestamp;
    Field<i64> value;

    static SchemaMetadata metadata() { return key_metadata<"timestamp">(); }
};

template <template <typename, auto...> typename Field> struct FanoutRightRows {
    Field<i64> id;
    Field<i64> group;
    Field<double> bid;

    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

template <template <typename, auto...> typename Field>
using JOIN_RESULT_SCHEMA = SchemaVariableDeclaration<"FRAME_JOIN_TEST_RESULT_SCHEMA">;
template <template <typename, auto...> typename Field>
using JOIN_LEFT_SCHEMA = SchemaVariableDeclaration<"FRAME_JOIN_TEST_LEFT_SCHEMA">;
template <template <typename, auto...> typename Field>
using JOIN_RIGHT_SCHEMA = SchemaVariableDeclaration<"FRAME_JOIN_TEST_RIGHT_SCHEMA">;

template <template <typename, auto...> typename Field> struct MutableRightRows {
    Field<i64> id;
    Field<i64> group;
    Field<double> bid;

    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

template <template <typename, auto...> typename Field> struct UniqueGroupLeftRows {
    Field<i64> group;
    Field<double> price;

    static SchemaMetadata metadata() { return key_metadata<"group">(); }
};

template <template <typename, auto...> typename Field> struct RightByIdRows {
    Field<i64> id;
    Field<i64> group;
    Field<double> bid;

    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

template <template <typename, auto...> typename Field> struct TextLeftRows {
    Field<i64> row_id;
    Field<string> venue;
    Field<symbol> instrument;
    Field<double> price;

    static SchemaMetadata metadata() { return key_metadata<"row_id">(); }
};

template <template <typename, auto...> typename Field> struct TextRightRows {
    Field<i64> row_id;
    Field<string> venue;
    Field<symbol> instrument;
    Field<string> description;

    static SchemaMetadata metadata() { return key_metadata<"row_id">(); }
};

template <template <typename, auto...> typename Field> struct TypedPayloadRows {
    Field<i64> group;
    Field<bool> flag;
    Field<string> text;
    Field<symbol> code;

    static SchemaMetadata metadata() { return key_metadata<"group">(); }
};

template <template <typename, auto...> typename Field> struct GatherRows {
    Field<i64> id;
    Field<bool> flag;
    Field<string> text;
    Field<symbol> code;

    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

template <template <typename, auto...> typename Field> struct GatherCopyRows {
    Field<i64> id;
    Field<bool> flag;
    Field<string> text;
    Field<symbol> code;
    Field<string> copy_text;

    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

template <template <typename, auto...> typename Field> struct OwnedLeftRows {
    Field<i64> id;
    Field<i64> group;
    Field<bool> flag;
    Field<string> text;
    Field<symbol> code;

    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

template <template <typename, auto...> typename Field> struct OwnedRightRows {
    Field<i64> id;
    Field<i64> group;
    Field<bool> flag;
    Field<string> text;
    Field<symbol> code;

    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

template <template <typename, auto...> typename Field> struct RegionRightRows {
    Field<i64> id;
    Field<i64> region;
    Field<double> bid;

    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

template <template <typename, auto...> typename Field> struct RemappingRows {
    Field<i64> id;
    Field<i64> group;
    Field<double> value;

    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

class FailAfterResource final : public std::pmr::memory_resource {
  public:
    void fail_after(std::size_t count) noexcept { remaining_ = count; }
    void allow_allocations() noexcept { remaining_.reset(); }
    std::size_t allocations{};
    std::size_t deallocations{};
    std::size_t outstanding_bytes{};

  private:
    void *do_allocate(std::size_t bytes, std::size_t alignment) override {
        if (remaining_) {
            if (*remaining_ == 0)
                throw std::bad_alloc{};
            --*remaining_;
        }
        auto *memory = std::pmr::new_delete_resource()->allocate(bytes, alignment);
        ++allocations;
        outstanding_bytes += bytes;
        return memory;
    }

    void do_deallocate(void *memory, std::size_t bytes, std::size_t alignment) override {
        ++deallocations;
        outstanding_bytes -= bytes;
        std::pmr::new_delete_resource()->deallocate(memory, bytes, alignment);
    }

    bool do_is_equal(const std::pmr::memory_resource &other) const noexcept override { return this == &other; }

    std::optional<std::size_t> remaining_;
};

TEST_CASE("left join preserves left row keys while switching right contributors",
          "[feature:operator]") {
    const auto graph = [](wp<TSF<LeftRows>> left, wp<TSF<RightRows>> right) {
        return frame::join(left, right, "on"_n = "group", "how"_n = "left");
    };
    const auto left = input<TSF<LeftRows>>({
        {{{"id", i64{1}}, {"group", i64{10}}, {"price", 4.0}}},
        {{{"id", i64{1}}, {"group", i64{20}}}},
    });
    const auto right = input<TSF<RightRows>>({
        {{{"group", i64{10}}, {"bid", 3.0}}},
        {{{"group", i64{20}}, {"bid", 5.0}}},
    });

    const auto result = run_graph(graph, left, right);
    std::ostringstream printed;
    printed << result;
    INFO(printed.str());
    CHECK(result.equals({
        {{{"id", i64{1}}, {"group", i64{10}}, {"price", 4.0}, {"bid", 3.0}}},
        {{{"id", i64{1}}, {"group", i64{20}}, {"bid", 5.0}}},
    }));
}

TEST_CASE("frame join matches datetime keys and preserves date columns",
          "[feature:operator][scalar:date][scalar:evaluation-time]") {
    const auto first_day = date_t{} - std::chrono::days{1};
    const auto second_day = date_t{} + std::chrono::days{20'000};
    const auto matched_time = date_time_t{std::chrono::microseconds{-1}};
    const auto unmatched_time = date_time_t{std::chrono::microseconds{123}};
    const auto graph = [](wp<TSF<TemporalJoinLeftRows>> left, wp<TSF<TemporalJoinRightRows>> right) {
        return frame::join(left, right, "on"_n = "timestamp", "how"_n = "left");
    };
    const auto left = input<TSF<TemporalJoinLeftRows>>({
        {{{"id", i64{1}}, {"day", first_day}, {"timestamp", matched_time}},
         {{"id", i64{2}}, {"day", second_day}, {"timestamp", unmatched_time}}},
    });
    const auto right = input<TSF<TemporalJoinRightRows>>({
        {{{"timestamp", matched_time}, {"value", i64{99}}}},
    });

    CHECK(run_graph(graph, left, right).equals({
        {{{"id", i64{1}}, {"day", first_day}, {"timestamp", matched_time}, {"value", i64{99}}},
         {{"id", i64{2}}, {"day", second_day}, {"timestamp", unmatched_time}, {"value", NULL_VALUE}}},
    }));
}

TEST_CASE("self join applies shared-owner key updates and removals once",
          "[feature:operator][feature:time-series-view][transition:update][transition:removal]") {
    using Key = std::pair<i64, i64>;
    using Row = std::tuple<i64, i64, i64, double, double>;
    struct Observation {
        std::vector<Row> rows;
        std::vector<std::pair<row_id_t, Key>> row_keys;
        std::vector<Key> added;
        std::vector<Key> removed;
    };

    auto observations = std::vector<Observation>{};
    auto previous_keys = std::vector<std::pair<row_id_t, Key>>{};
    const auto observe = node([&](In<TSF<JOIN_RESULT_SCHEMA>> joined, In<TS<i64>> tick, Out<TS<i64>> output) {
        const auto ids = joined.column("id").input<i64>();
        const auto right_ids = joined.column("id_right").input<i64>();
        const auto groups = joined.column("group").input<i64>();
        const auto prices = joined.column("price").input<double>();
        const auto right_prices = joined.column("price_right").input<double>();
        auto observation = Observation{};
        joined.for_each_row([&](row_id_t id, std::size_t) {
            const auto left_id = *ids.cell(id);
            const auto right_id = *right_ids.cell(id);
            observation.rows.emplace_back(left_id, right_id, *groups.cell(id), *prices.cell(id),
                                          *right_prices.cell(id));
            observation.row_keys.emplace_back(id, Key{left_id, right_id});
        });
        const auto current_key = [&](row_id_t id) {
            const auto row = std::ranges::find_if(observation.row_keys, [id](const auto &entry) {
                return entry.first == id;
            });
            REQUIRE(row != observation.row_keys.end());
            return row->second;
        };
        const auto changes = joined.changes();
        if (changes.added != nullptr)
            for (const auto id : *changes.added)
                observation.added.push_back(current_key(id));
        joined.for_each_removed([&](row_id_t id) {
            const auto previous = std::ranges::find_if(previous_keys, [id](const auto &entry) {
                return entry.first == id;
            });
            REQUIRE(previous != previous_keys.end());
            observation.removed.push_back(previous->second);
        });
        previous_keys = observation.row_keys;
        observations.push_back(std::move(observation));
        output.set(*tick);
    });
    const auto graph = [&](wp<TSF<LeftRows>> source, wp<TS<i64>> tick) {
        return observe(frame::join(source, source, "on"_n = "group", "how"_n = "inner"), tick);
    };
    const auto source = input<TSF<LeftRows>>({
        {{{"id", i64{1}}, {"group", i64{10}}, {"price", 1.0}},
         {{"id", i64{2}}, {"group", i64{10}}, {"price", 2.0}},
         {{"id", i64{3}}, {"group", i64{20}}, {"price", 3.0}}},
        {{{"id", i64{1}}, {"price", 1.5}}, {{"id", i64{2}}, {"group", i64{20}}}},
        {literal::REMOVE({{"id", i64{3}}})},
    });

    CHECK(run_graph(graph, source, std::array<i64, 3>{0, 1, 2}).equals<i64>({0, 1, 2}));
    REQUIRE(observations.size() == 3);
    auto rows = observations[0].rows;
    std::ranges::sort(rows);
    CHECK(rows == (std::vector<Row>{{1, 1, 10, 1.0, 1.0}, {1, 2, 10, 1.0, 2.0},
                                    {2, 1, 10, 2.0, 1.0}, {2, 2, 10, 2.0, 2.0},
                                    {3, 3, 20, 3.0, 3.0}}));

    rows = observations[1].rows;
    std::ranges::sort(rows);
    CHECK(rows == (std::vector<Row>{{1, 1, 10, 1.5, 1.5}, {2, 2, 20, 2.0, 2.0},
                                    {2, 3, 20, 2.0, 3.0}, {3, 2, 20, 3.0, 2.0},
                                    {3, 3, 20, 3.0, 3.0}}));
    std::ranges::sort(observations[1].added);
    std::ranges::sort(observations[1].removed);
    CHECK(observations[1].added == (std::vector<Key>{{2, 3}, {3, 2}}));
    CHECK(observations[1].removed == (std::vector<Key>{{1, 2}, {2, 1}}));

    rows = observations[2].rows;
    std::ranges::sort(rows);
    CHECK(rows == (std::vector<Row>{{1, 1, 10, 1.5, 1.5}, {2, 2, 20, 2.0, 2.0}}));
    std::ranges::sort(observations[2].removed);
    CHECK(observations[2].removed == (std::vector<Key>{{2, 3}, {3, 2}, {3, 3}}));
    CHECK(observations[2].added.empty());
}

TEST_CASE("frame updated-column iteration only reports the current input change",
          "[feature:time-series-view][transition:addition]") {
    auto modified = std::vector<bool>{};
    auto updated_columns = std::vector<std::vector<item_id_t>>{};
    auto added_rows = std::vector<std::vector<row_id_t>>{};
    auto removed_rows = std::vector<std::vector<row_id_t>>{};
    const auto observe = node([&](In<TSF<LeftRows>> frame, In<TS<i64>> tick, Out<TS<i64>> output) {
        modified.push_back(frame.modified());
        auto columns = std::vector<item_id_t>{};
        frame.for_each_updated([&](item_id_t index) { columns.push_back(index); });
        updated_columns.push_back(std::move(columns));
        auto added = std::vector<row_id_t>{};
        if (const auto *ids = frame.changes().added; ids != nullptr)
            for (const auto id : *ids)
                added.push_back(static_cast<row_id_t>(id));
        added_rows.push_back(std::move(added));
        auto removed = std::vector<row_id_t>{};
        frame.for_each_removed([&](row_id_t id) { removed.push_back(id); });
        removed_rows.push_back(std::move(removed));
        output.set(*tick);
    });
    const auto graph = [&](wp<TSF<LeftRows>> frame, wp<TS<i64>> tick) { return observe(frame, tick); };

    CHECK(run_graph(graph,
                    input<TSF<LeftRows>>({
                        {{{"id", i64{1}}, {"group", i64{10}}, {"price", 4.0}}},
                        literal::SKIP,
                    }),
                    std::array<i64, 2>{0, 1})
              .equals<i64>({0, 1}));
    REQUIRE(modified.size() == 2);
    CHECK(modified == std::vector<bool>{true, false});
    REQUIRE(updated_columns.size() == 2);
    CHECK_FALSE(updated_columns[0].empty());
    CHECK(updated_columns[1].empty());
    REQUIRE(added_rows.size() == 2);
    CHECK(added_rows[0] == std::vector<row_id_t>{0});
    CHECK(added_rows[1].empty());
    REQUIRE(removed_rows.size() == 2);
    CHECK(removed_rows[0].empty());
    CHECK(removed_rows[1].empty());
}

template <template <typename, auto...> typename Field> struct CellSetterRows {
    Field<i64> id;
    Field<double> value;

    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

template <template <typename, auto...> typename Field> struct BatchUpdateRows {
    Field<i64> id;
    Field<double> left;
    Field<double> right;

    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

TEST_CASE("native frame output updates one cell and protects key columns",
          "[transition:update][feature:node-api]") {
    auto observations = std::vector<std::vector<std::optional<double>>>{};
    auto key_changes = std::vector<std::vector<row_id_t>>{};
    auto value_changes = std::vector<std::vector<row_id_t>>{};
    auto key_update_rejected = false;
    auto row = row_id_t{};
    const auto source = node([&](In<TS<i64>> tick, Out<TSF<CellSetterRows>> output) {
        switch (*tick) {
        case 0:
            row = output.add(Row<CellSetterRows>{.id = 1, .value = 10.0});
            return;
        case 1: {
            const auto updated_value = 20.0;
            const auto scalar_value = Scalar<double>::from(updated_value);
            output.set(1, row, std::optional<Scalar<>>{Scalar<>::from(scalar_value)});
            try {
                const auto updated_key = i64{2};
                const auto scalar_key = Scalar<i64>::from(updated_key);
                output.set(0, row, std::optional<Scalar<>>{Scalar<>::from(scalar_key)});
            } catch (const std::invalid_argument &) {
                key_update_rejected = true;
            }
            return;
        }
        case 2:
            output.set(1, row, std::nullopt);
            return;
        default:
            return;
        }
    });
    const auto observe = node([&](In<TSF<CellSetterRows>> frame, In<TS<i64>> tick, Out<TS<i64>> output) {
        const auto ids = frame.column("id").input<i64>();
        const auto values = frame.column("value").input<double>();
        auto current = std::vector<std::optional<double>>{};
        frame.for_each_row([&](row_id_t id, std::size_t) { current.push_back(values.cell(id)); });
        observations.push_back(std::move(current));
        auto changed_keys = std::vector<row_id_t>{};
        ids.for_each_changed([&](row_id_t id) { changed_keys.push_back(id); });
        key_changes.push_back(std::move(changed_keys));
        auto changed_values = std::vector<row_id_t>{};
        values.for_each_changed([&](row_id_t id) { changed_values.push_back(id); });
        value_changes.push_back(std::move(changed_values));
        output.set(*tick);
    });
    const auto graph = [&](wp<TS<i64>> tick) { return observe(source(tick), tick); };

    CHECK(run_graph(graph, std::array<i64, 3>{0, 1, 2}).equals<i64>({0, 1, 2}));
    CHECK(key_update_rejected);
    CHECK(observations == std::vector<std::vector<std::optional<double>>>{{10.0}, {20.0}, {std::nullopt}});
    REQUIRE(key_changes.size() == 3);
    CHECK(key_changes[0] == std::vector<row_id_t>{0});
    CHECK(key_changes[1].empty());
    CHECK(key_changes[2].empty());
    REQUIRE(value_changes.size() == 3);
    CHECK(value_changes[0] == std::vector<row_id_t>{0});
    CHECK(value_changes[1] == std::vector<row_id_t>{0});
    CHECK(value_changes[2] == std::vector<row_id_t>{0});
}

TEST_CASE("owned frame batch updates publish selected columns and erase rows once",
          "[feature:node-api][transition:update][transition:removal]") {
    struct Observation {
        bool modified{};
        EvaluationTime last_updated{MIN_DT};
        std::vector<row_id_t> added;
        std::vector<row_id_t> removed;
        std::vector<item_id_t> updated_columns;
        std::vector<row_id_t> left_modified;
        std::vector<row_id_t> right_modified;
        std::vector<std::optional<i64>> keys;
        std::vector<std::optional<double>> left_values;
        std::vector<std::optional<double>> right_values;
    };

    auto observations = std::vector<Observation>{};
    auto rows = std::array<row_id_t, 3>{};
    auto key_update_rejected = false;
    const auto write = node([&](In<TS<i64>> tick, Out<TSF<BatchUpdateRows>> output) {
        if (*tick == 0) {
            rows = {
                output.add(Row<BatchUpdateRows>{.id = 1, .left = 10.0, .right = 100.0}),
                output.add(Row<BatchUpdateRows>{.id = 2, .left = 20.0, .right = 200.0}),
                output.add(Row<BatchUpdateRows>{.id = 3, .left = 30.0, .right = 300.0}),
            };
            return;
        }
        if (*tick == 1) {
            const auto ids = std::array{rows[0], rows[1], rows[2], rows[0]};
            const auto left_values = std::array{11.0, 0.0, 0.0, 14.0};
            const auto right_values = std::array{0.0, 120.0, 0.0, 0.0};
            const auto left_positions = std::array<std::size_t, 2>{0, 3};
            const auto right_positions = std::array<std::size_t, 1>{1};
            const auto batches = std::array{
                FrameColumnBatch{1, ColumnBatch<double>{0, ids.size(), left_values.data(),
                                                       ColumnBatchValidity::all_valid()},
                                 std::span<const std::size_t>{left_positions}},
                FrameColumnBatch{2, ColumnBatch<double>{0, ids.size(), right_values.data(),
                                                       ColumnBatchValidity::all_valid()},
                                 std::span<const std::size_t>{right_positions}},
            };
            output.set_batch(batches, ids);
            return;
        }
        if (*tick == 2) {
            const auto ids = std::array{rows[0], rows[1], rows[2]};
            const auto positions = std::array<std::size_t, 0>{};
            const auto empty = ColumnBatch<double>{0, ids.size(), nullptr, ColumnBatchValidity::all_valid()};
            const auto batches = std::array{
                FrameColumnBatch{1, empty, std::span<const std::size_t>{positions}}};
            output.set_batch(batches, ids);
            return;
        }
        if (*tick == 3) {
            const auto erased_rows = std::array{rows[0], rows[1], rows[1]};
            REQUIRE(output.erase_batch(erased_rows));
            return;
        }
        if (*tick == 4) {
            const auto ids = std::array{rows[2]};
            const auto left_values = std::array{999.0};
            const auto key_values = std::array<i64, 1>{33};
            const auto position = std::array<std::size_t, 1>{0};
            const auto batches = std::array{
                FrameColumnBatch{1, ColumnBatch<double>{0, ids.size(), left_values.data(),
                                                       ColumnBatchValidity::all_valid()},
                                 std::span<const std::size_t>{position}},
                FrameColumnBatch{0, ColumnBatch<i64>{0, ids.size(), key_values.data(),
                                                    ColumnBatchValidity::all_valid()},
                                 std::span<const std::size_t>{position}},
            };
            try {
                output.set_batch(batches, ids);
            } catch (const std::invalid_argument &) {
                key_update_rejected = true;
            }
            return;
        }
        FAIL("unexpected batch writer tick");
    });
    const auto observe = node([&](In<TSF<BatchUpdateRows>> frame, In<TS<i64>> tick, Out<TS<i64>> output) {
        auto result = Observation{.modified = frame.modified(), .last_updated = frame.last_updated()};
        if (const auto *added = frame.changes().added; added != nullptr)
            result.added.assign(added->begin(), added->end());
        frame.for_each_removed([&](row_id_t id) { result.removed.push_back(id); });
        frame.for_each_updated([&](item_id_t index) { result.updated_columns.push_back(index); });
        frame.for_each_modified<1>([&](row_id_t id) { result.left_modified.push_back(id); });
        frame.for_each_modified<2>([&](row_id_t id) { result.right_modified.push_back(id); });
        frame.for_each_row([&](row_id_t id, std::size_t) {
            result.keys.push_back(frame.template cell<0>(id));
            result.left_values.push_back(frame.template cell<1>(id));
            result.right_values.push_back(frame.template cell<2>(id));
        });
        observations.push_back(std::move(result));
        output.set(*tick);
    });
    const auto graph = [&](wp<TS<i64>> tick) { return observe(write(tick), tick); };

    CHECK(run_graph(graph, std::array<i64, 5>{0, 1, 2, 3, 4}).equals<i64>({0, 1, 2, 3, 4}));
    REQUIRE(observations.size() == 5);
    CHECK(observations[0].added == std::vector<row_id_t>{0, 1, 2});
    CHECK(observations[1].modified);
    CHECK(observations[1].updated_columns == std::vector<item_id_t>{1, 2});
    CHECK(observations[1].left_modified == std::vector<row_id_t>{0});
    CHECK(observations[1].right_modified == std::vector<row_id_t>{1});
    CHECK(observations[1].left_values == std::vector<std::optional<double>>{14.0, 20.0, 30.0});
    CHECK(observations[1].right_values == std::vector<std::optional<double>>{100.0, 120.0, 300.0});
    CHECK_FALSE(observations[2].modified);
    CHECK(observations[2].updated_columns.empty());
    CHECK(observations[2].left_modified.empty());
    CHECK(observations[2].right_modified.empty());
    CHECK(observations[2].left_values == observations[1].left_values);
    CHECK(observations[2].right_values == observations[1].right_values);
    CHECK(observations[3].removed == std::vector<row_id_t>{0, 1});
    CHECK(observations[3].left_values == std::vector<std::optional<double>>{30.0});
    CHECK(observations[3].right_values == std::vector<std::optional<double>>{300.0});
    CHECK(key_update_rejected);
    CHECK_FALSE(observations[4].modified);
    CHECK(observations[4].added.empty());
    CHECK(observations[4].removed.empty());
    CHECK(observations[4].updated_columns.empty());
    CHECK(observations[4].last_updated == observations[3].last_updated);
    CHECK(observations[4].keys == std::vector<std::optional<i64>>{3});
    CHECK(observations[4].left_values == std::vector<std::optional<double>>{30.0});
    CHECK(observations[4].right_values == std::vector<std::optional<double>>{300.0});
}

TEST_CASE("computed frame batch rejects an invalid field before publishing",
          "[feature:node-api][transition:update]") {
    auto invalid_field_rejected = false;
    auto observed_values = std::vector<std::vector<std::optional<double>>>{};
    const auto source = node([](In<TS<i64>> tick, Out<TSF<BatchUpdateRows>> output) {
        if (*tick == 0)
            output.add(Row<BatchUpdateRows>{.id = 1, .left = 10.0, .right = 20.0});
    });
    const auto computed_names = std::array{symbol{"left"}};
    const auto computed = node(
        eval = [&](In<TSF<BatchUpdateRows>> input, Out<TSF<BatchUpdateRows>, frame::computed<>> output) {
            output.bind(input);
            if (!input.valid())
                return;
            auto ids = std::vector<row_id_t>{};
            input.for_each_row([&](row_id_t id, std::size_t) { ids.push_back(id); });
            const auto value = std::array{99.0};
            const auto batch = std::array{FrameColumnBatch{
                std::numeric_limits<std::size_t>::max(),
                ColumnBatch<double>{0, ids.size(), value.data(), ColumnBatchValidity::all_valid()}}};
            try {
                output.set_batch(batch, ids);
            } catch (const std::invalid_argument &) {
                invalid_field_rejected = true;
            }
        },
        output_runtime_type = [computed_names](const WiringArguments &arguments) -> const TimeSeriesRuntimeType & {
            return frame_computed_time_series_runtime_type(*arguments.resolved_output_type(), computed_names);
        });
    const auto observe = node([&](In<TSF<BatchUpdateRows>> input, In<TS<i64>> tick, Out<TS<i64>> output) {
        auto values = std::vector<std::optional<double>>{};
        const auto left = input.column("left").template view<double>();
        input.for_each_row([&](row_id_t id, std::size_t) { values.push_back(left.cell(id)); });
        observed_values.push_back(std::move(values));
        output.set(*tick);
    });
    const auto graph = [&](wp<TS<i64>> tick) { return observe(computed(source(tick)), tick); };

    CHECK(run_graph(graph, std::array<i64, 1>{0}).equals<i64>({0}));
    CHECK(invalid_field_rejected);
    REQUIRE(observed_values.size() == 1);
    CHECK(observed_values[0] == std::vector<std::optional<double>>{std::nullopt});
}

TEST_CASE("frame joins match expected rows for every mode and duplicate fanout",
          "[feature:operator][transition:addition]") {
    const auto make_left = [] {
        return input<TSF<LeftRows>>({
            {{{"id", i64{1}}, {"group", i64{10}}, {"price", 4.0}},
             {{"id", i64{2}}, {"group", i64{20}}, {"price", 5.0}},
             {{"id", i64{3}}, {"group", i64{30}}, {"price", 6.0}}},
        });
    };
    const auto make_right = [] {
        return input<TSF<FanoutRightRows>>({
            {{{"id", i64{101}}, {"group", i64{10}}, {"bid", 100.0}},
             {{"id", i64{102}}, {"group", i64{10}}, {"bid", 101.0}},
             {{"id", i64{103}}, {"group", i64{20}}, {"bid", 200.0}},
             {{"id", i64{104}}, {"group", i64{40}}, {"bid", 400.0}}},
        });
    };
    const auto run = [&](std::string mode) {
        const auto graph = [mode = std::move(mode)](wp<TSF<LeftRows>> left, wp<TSF<FanoutRightRows>> right) {
            if (mode == "cross")
                return frame::join(left, right, "how"_n = mode);
            return frame::join(left, right, "on"_n = "group", "how"_n = mode, "coalesce"_n = true);
        };
        return run_graph(graph, make_left(), make_right());
    };

    CHECK(run("inner").equals({
        {{"pair_10a", {{"id", i64{1}}, {"group", i64{10}}, {"price", 4.0}, {"id_right", i64{101}}, {"bid", 100.0}}},
         {"pair_10b", {{"id", i64{1}}, {"group", i64{10}}, {"price", 4.0}, {"id_right", i64{102}}, {"bid", 101.0}}},
         {"pair_20", {{"id", i64{2}}, {"group", i64{20}}, {"price", 5.0}, {"id_right", i64{103}}, {"bid", 200.0}}}},
    }));
    CHECK(run("left").equals({
        {{"pair_10a", {{"id", i64{1}}, {"group", i64{10}}, {"price", 4.0}, {"id_right", i64{101}}, {"bid", 100.0}}},
         {"pair_10b", {{"id", i64{1}}, {"group", i64{10}}, {"price", 4.0}, {"id_right", i64{102}}, {"bid", 101.0}}},
         {"pair_20", {{"id", i64{2}}, {"group", i64{20}}, {"price", 5.0}, {"id_right", i64{103}}, {"bid", 200.0}}},
         {"left_30", {{"id", i64{3}}, {"group", i64{30}}, {"price", 6.0}, {"id_right", NULL_VALUE}, {"bid", NULL_VALUE}}}},
    }));
    CHECK(run("right").equals({
        {{"pair_10a", {{"id", i64{1}}, {"group", i64{10}}, {"price", 4.0}, {"id_right", i64{101}}, {"bid", 100.0}}},
         {"pair_10b", {{"id", i64{1}}, {"group", i64{10}}, {"price", 4.0}, {"id_right", i64{102}}, {"bid", 101.0}}},
         {"pair_20", {{"id", i64{2}}, {"group", i64{20}}, {"price", 5.0}, {"id_right", i64{103}}, {"bid", 200.0}}},
         {"right_40", {{"id", NULL_VALUE}, {"group", i64{40}}, {"price", NULL_VALUE}, {"id_right", i64{104}}, {"bid", 400.0}}}},
    }));
    CHECK(run("full").equals({
        {{"pair_10a", {{"id", i64{1}}, {"group", i64{10}}, {"price", 4.0}, {"id_right", i64{101}}, {"bid", 100.0}}},
         {"pair_10b", {{"id", i64{1}}, {"group", i64{10}}, {"price", 4.0}, {"id_right", i64{102}}, {"bid", 101.0}}},
         {"pair_20", {{"id", i64{2}}, {"group", i64{20}}, {"price", 5.0}, {"id_right", i64{103}}, {"bid", 200.0}}},
         {"left_30", {{"id", i64{3}}, {"group", i64{30}}, {"price", 6.0}, {"id_right", NULL_VALUE}, {"bid", NULL_VALUE}}},
         {"right_40", {{"id", NULL_VALUE}, {"group", i64{40}}, {"price", NULL_VALUE}, {"id_right", i64{104}}, {"bid", 400.0}}}},
    }));
    CHECK(run("semi").equals({
        {{{"id", i64{1}}, {"group", i64{10}}, {"price", 4.0}},
         {{"id", i64{2}}, {"group", i64{20}}, {"price", 5.0}}},
    }));
    CHECK(run("anti").equals({{{{"id", i64{3}}, {"group", i64{30}}, {"price", 6.0}}}}));
    CHECK(run("cross").equals({
        {{"1_10a", {{"id", i64{1}}, {"group", i64{10}}, {"price", 4.0}, {"id_right", i64{101}}, {"group_right", i64{10}}, {"bid", 100.0}}},
         {"1_10b", {{"id", i64{1}}, {"group", i64{10}}, {"price", 4.0}, {"id_right", i64{102}}, {"group_right", i64{10}}, {"bid", 101.0}}},
         {"1_20", {{"id", i64{1}}, {"group", i64{10}}, {"price", 4.0}, {"id_right", i64{103}}, {"group_right", i64{20}}, {"bid", 200.0}}},
         {"1_40", {{"id", i64{1}}, {"group", i64{10}}, {"price", 4.0}, {"id_right", i64{104}}, {"group_right", i64{40}}, {"bid", 400.0}}},
         {"2_10a", {{"id", i64{2}}, {"group", i64{20}}, {"price", 5.0}, {"id_right", i64{101}}, {"group_right", i64{10}}, {"bid", 100.0}}},
         {"2_10b", {{"id", i64{2}}, {"group", i64{20}}, {"price", 5.0}, {"id_right", i64{102}}, {"group_right", i64{10}}, {"bid", 101.0}}},
         {"2_20", {{"id", i64{2}}, {"group", i64{20}}, {"price", 5.0}, {"id_right", i64{103}}, {"group_right", i64{20}}, {"bid", 200.0}}},
         {"2_40", {{"id", i64{2}}, {"group", i64{20}}, {"price", 5.0}, {"id_right", i64{104}}, {"group_right", i64{40}}, {"bid", 400.0}}},
         {"3_10a", {{"id", i64{3}}, {"group", i64{30}}, {"price", 6.0}, {"id_right", i64{101}}, {"group_right", i64{10}}, {"bid", 100.0}}},
         {"3_10b", {{"id", i64{3}}, {"group", i64{30}}, {"price", 6.0}, {"id_right", i64{102}}, {"group_right", i64{10}}, {"bid", 101.0}}},
         {"3_20", {{"id", i64{3}}, {"group", i64{30}}, {"price", 6.0}, {"id_right", i64{103}}, {"group_right", i64{20}}, {"bid", 200.0}}},
         {"3_40", {{"id", i64{3}}, {"group", i64{30}}, {"price", 6.0}, {"id_right", i64{104}}, {"group_right", i64{40}}, {"bid", 400.0}}}},
    }));
}

TEST_CASE("full join accepts distinct matching columns and keeps both by default",
          "[feature:operator][schema:unnamed][declaration:runtime]") {
    using Row = std::tuple<std::optional<i64>, std::optional<i64>, std::optional<i64>,
                           std::optional<i64>, std::optional<double>>;
    auto rows = std::vector<Row>{};
    const auto left_fields = std::array{SchemaField{symbol{"id"}, &cpp_scalar_type<i64>()},
                                       SchemaField{symbol{"group"}, &cpp_scalar_type<i64>()},
                                       SchemaField{symbol{"price"}, &cpp_scalar_type<double>()}};
    const auto right_fields = std::array{SchemaField{symbol{"id"}, &cpp_scalar_type<i64>()},
                                        SchemaField{symbol{"region"}, &cpp_scalar_type<i64>()},
                                        SchemaField{symbol{"bid"}, &cpp_scalar_type<double>()}};
    const auto &left_schema = anonymous_schema(left_fields, key_metadata<"id">());
    const auto &right_schema = anonymous_schema(right_fields, key_metadata<"id">());
    const auto &left_type = frame_series_type(left_schema, TimeSeriesGuarantee::ordinary);
    const auto &right_type = frame_series_type(right_schema, TimeSeriesGuarantee::ordinary);
    const auto observe = node([&](In<TSF<JOIN_RESULT_SCHEMA>> joined, In<TS<i64>> tick, Out<TS<i64>> output) {
        const auto ids = joined.column("id").input<i64>();
        const auto groups = joined.column("group").input<i64>();
        const auto right_ids = joined.column("id_right").input<i64>();
        const auto regions = joined.column("region").input<i64>();
        const auto bids = joined.column("bid").input<double>();
        joined.for_each_row([&](row_id_t id, std::size_t) {
            rows.emplace_back(ids.cell(id), groups.cell(id), right_ids.cell(id), regions.cell(id), bids.cell(id));
        });
        std::ranges::sort(rows);
        output.set(*tick);
    });
    const auto graph = [&](wp<TSF<JOIN_LEFT_SCHEMA>> left, wp<TSF<JOIN_RIGHT_SCHEMA>> right,
                           wp<TS<i64>> tick) {
        return observe(frame::join(left, right, "left_on"_n = "group", "right_on"_n = "region",
                                   "how"_n = "full"), tick);
    };
    const auto result = run_graph(
        graph,
        input(left_type, {
            {{{"id", i64{1}}, {"group", i64{10}}, {"price", 1.0}},
             {{"id", i64{2}}, {"group", i64{20}}, {"price", 2.0}}},
        }),
        input(right_type, {
            {{{"id", i64{10}}, {"region", i64{10}}, {"bid", 100.0}},
             {{"id", i64{30}}, {"region", i64{30}}, {"bid", 300.0}}},
        }),
        std::array<i64, 1>{0});

    CHECK(result.equals<i64>({0}));
    auto expected = std::vector<Row>{{1, 10, 10, 10, 100.0},
                                     {2, 20, std::nullopt, std::nullopt, std::nullopt},
                                     {std::nullopt, std::nullopt, 30, 30, 300.0}};
    std::ranges::sort(expected);
    CHECK(rows == expected);
}

TEST_CASE("join reports option wiring errors with useful messages", "[feature:operator][feature:wiring]") {
    auto wiring = GraphWiring{};
    const auto context = WiringContext{wiring};
    const auto left_source = node([](Out<TSF<LeftRows>>) {});
    const auto right_source = node([](Out<TSF<RegionRightRows>>) {});
    const auto left = left_source();
    const auto right = right_source();
    const auto check_error = [](auto &&operation, std::string_view expected) {
        auto error = std::optional<WiringError>{};
        try {
            operation();
        } catch (const WiringError &caught) {
            error = caught;
        }
        REQUIRE(error);
        CHECK(std::string_view{error->what()}.contains(expected));
    };

    check_error(
        [&] { static_cast<void>(frame::join(left, right, "left_on"_n = "group")); },
        "requires both 'left_on' and 'right_on'");
    check_error([&] {
        static_cast<void>(frame::join(left, right, "on"_n = "group", "left_on"_n = "group",
                                      "right_on"_n = "region"));
    }, "cannot combine 'on' with 'left_on' or 'right_on'");
    check_error([&] {
        static_cast<void>(frame::join(left, right, "left_on"_n = "group", "right_on"_n = "region",
                                      "suffix"_n = ""));
    }, "suffix creates a duplicate output column name");
    check_error([&] {
        static_cast<void>(frame::join(left, right, "left_on"_n = "group", "right_on"_n = "region",
                                      "coalesce"_n = i64{1}));
    }, "option 'coalesce' must be a bool");
    static_cast<void>(context);
}

TEST_CASE("frame join deltas match an evolving full-scan oracle",
          "[feature:operator][transition:update]") {
    using Row = std::tuple<i64, i64, double, std::optional<i64>, std::optional<double>>;
    auto native_ids = std::vector<std::vector<std::tuple<i64, i64, row_id_t>>>{};
    const auto observe = node([&](In<TSF<LeftRows>> left, In<TSF<MutableRightRows>> right,
                                  In<TSF<JOIN_RESULT_SCHEMA>> joined, In<TS<i64>> tick, Out<TS<i64>> output) {
        const auto left_ids = left.column("id").input<i64>();
        const auto left_groups = left.column("group").input<i64>();
        const auto left_prices = left.column("price").input<double>();
        const auto right_ids = right.column("id").input<i64>();
        const auto right_groups = right.column("group").input<i64>();
        const auto right_bids = right.column("bid").input<double>();

        auto expected = std::vector<Row>{};
        left.for_each_row([&](row_id_t left_id, std::size_t) {
            const auto group = *left_groups.cell(left_id);
            auto matched = false;
            right.for_each_row([&](row_id_t right_id, std::size_t) {
                if (*right_groups.cell(right_id) != group)
                    return;
                expected.emplace_back(*left_ids.cell(left_id), group, *left_prices.cell(left_id),
                                      *right_ids.cell(right_id), *right_bids.cell(right_id));
                matched = true;
            });
            if (!matched)
                expected.emplace_back(*left_ids.cell(left_id), group, *left_prices.cell(left_id), std::nullopt,
                                      std::nullopt);
        });

        const auto result_ids = joined.column("id").input<i64>();
        const auto result_groups = joined.column("group").input<i64>();
        const auto result_prices = joined.column("price").input<double>();
        const auto result_right_ids = joined.column("id_right").input<i64>();
        const auto result_bids = joined.column("bid").input<double>();
        auto actual = std::vector<Row>{};
        auto current_native_ids = std::vector<std::tuple<i64, i64, row_id_t>>{};
        joined.for_each_row([&](row_id_t id, std::size_t) {
            actual.emplace_back(*result_ids.cell(id), *result_groups.cell(id), *result_prices.cell(id),
                                result_right_ids.cell(id), result_bids.cell(id));
            if (const auto right_id = result_right_ids.cell(id); right_id)
                current_native_ids.emplace_back(*result_ids.cell(id), *right_id, id);
        });
        std::ranges::sort(actual);
        std::ranges::sort(expected);
        std::ranges::sort(current_native_ids);
        native_ids.push_back(std::move(current_native_ids));
        CHECK(actual == expected);
        output.set(*tick);
    });
    const auto graph = [&](wp<TSF<LeftRows>> left, wp<TSF<MutableRightRows>> right, wp<TS<i64>> tick) {
        return observe(left, right, frame::join(left, right, "on"_n = "group", "how"_n = "left"), tick);
    };
    const auto left = input<TSF<LeftRows>>({
        {{{"id", i64{1}}, {"group", i64{10}}, {"price", 1.0}}},
        {{{"id", i64{1}}, {"group", i64{20}}, {"price", 2.0}}},
        {{{"id", i64{1}}, {"group", i64{30}}}},
        literal::SKIP,
    });
    const auto right = input<TSF<MutableRightRows>>({
        {{{"id", i64{7}}, {"group", i64{10}}, {"bid", 100.0}},
         {{"id", i64{8}}, {"group", i64{10}}, {"bid", 101.0}}},
        {{{"id", i64{7}}, {"group", i64{20}}, {"bid", 200.0}},
         {{"id", i64{8}}, {"group", i64{20}}, {"bid", 201.0}}},
        {{{"id", i64{7}}, {"group", i64{40}}, {"bid", 400.0}},
         {{"id", i64{8}}, {"group", i64{40}}, {"bid", 401.0}}},
        {{{"id", i64{7}}, {"group", i64{30}}, {"bid", 300.0}},
         {{"id", i64{8}}, {"group", i64{30}}, {"bid", 301.0}}},
    });

    CHECK(run_graph(graph, left, right, std::array<i64, 4>{0, 1, 2, 3}).equals<i64>({0, 1, 2, 3}));
    REQUIRE(native_ids.size() == 4);
    CHECK(native_ids[0] == native_ids[1]);
}

TEST_CASE("join modes follow evolving membership and last-match transitions",
          "[feature:operator][transition:addition][transition:update][transition:removal]") {
    using Row = std::tuple<std::optional<i64>, std::optional<i64>, std::optional<double>, std::optional<i64>,
                           std::optional<i64>, std::optional<double>>;
    const auto left = input<TSF<LeftRows>>({
        {{{"id", i64{1}}, {"group", i64{10}}, {"price", 1.0}}},
        literal::SKIP,
        literal::SKIP,
        literal::SKIP,
    });
    const auto right = input<TSF<MutableRightRows>>({
        {{{"id", i64{7}}, {"group", i64{10}}, {"bid", 70.0}},
         {{"id", i64{8}}, {"group", i64{20}}, {"bid", 80.0}}},
        {{{"id", i64{7}}, {"group", i64{20}}}, {{"id", i64{8}}, {"group", i64{10}}}},
        {literal::REMOVE({{"id", i64{7}}}), {{"id", i64{8}}, {"group", i64{20}}}},
        {{{"id", i64{9}}, {"group", i64{10}}, {"bid", 90.0}}},
    });
    const auto right_rows = std::array{
        std::vector<std::tuple<i64, i64, double>>{{7, 10, 70.0}, {8, 20, 80.0}},
        std::vector<std::tuple<i64, i64, double>>{{7, 20, 70.0}, {8, 10, 80.0}},
        std::vector<std::tuple<i64, i64, double>>{{8, 20, 80.0}},
        std::vector<std::tuple<i64, i64, double>>{{8, 20, 80.0}, {9, 10, 90.0}},
    };

    for (const auto mode : std::array<std::string_view, 7>{"inner", "left", "right", "full", "semi", "anti", "cross"}) {
        auto observed = std::array<std::vector<Row>, 4>{};
        const auto observe = node([&](In<TSF<JOIN_RESULT_SCHEMA>> joined, In<TS<i64>> tick,
                                      Out<TS<i64>> output) {
            if (!joined.valid()) {
                output.set(*tick);
                return;
            }
            const auto ids = joined.column("id").input<i64>();
            const auto groups = joined.column("group").input<i64>();
            const auto prices = joined.column("price").input<double>();
            auto right_ids = std::optional<In<TSC<i64>>>{};
            auto right_groups = std::optional<In<TSC<i64>>>{};
            auto bids = std::optional<In<TSC<double>>>{};
            if (joined.schema().field_count() != 3) {
                right_ids.emplace(joined.column("id_right").input<i64>());
                right_groups.emplace(joined.column("group_right").input<i64>());
                bids.emplace(joined.column("bid").input<double>());
            }
            auto &rows = observed[static_cast<std::size_t>(*tick)];
            joined.for_each_row([&](row_id_t id, std::size_t) {
                rows.emplace_back(ids.cell(id), groups.cell(id), prices.cell(id),
                                  right_ids ? right_ids->cell(id) : std::nullopt,
                                  right_groups ? right_groups->cell(id) : std::nullopt,
                                  bids ? bids->cell(id) : std::nullopt);
            });
            std::ranges::sort(rows);
            output.set(*tick);
        });
        const auto graph = [mode, &observe](wp<TSF<LeftRows>> left, wp<TSF<MutableRightRows>> right,
                                            wp<TS<i64>> tick) {
            if (mode == std::string_view{"cross"})
                return observe(frame::join(left, right, "how"_n = std::string{mode}), tick);
            return observe(frame::join(left, right, "on"_n = "group", "how"_n = std::string{mode},
                                       "coalesce"_n = false), tick);
        };
        INFO("join mode: " << mode);
        CHECK(run_graph(graph, left, right, std::array<i64, 4>{0, 1, 2, 3}).equals<i64>({0, 1, 2, 3}));

        for (auto tick = std::size_t{}; tick != right_rows.size(); ++tick) {
            auto expected = std::vector<Row>{};
            auto matched = std::vector<bool>(right_rows[tick].size());
            for (auto index = std::size_t{}; index != right_rows[tick].size(); ++index) {
                const auto [right_id, right_group, bid] = right_rows[tick][index];
                const auto matches = mode == std::string_view{"cross"} || right_group == 10;
                if (matches) {
                    matched[index] = true;
                    if (mode != std::string_view{"semi"} && mode != std::string_view{"anti"})
                        expected.emplace_back(1, 10, 1.0, right_id, right_group, bid);
                } else if (mode == std::string_view{"right"} || mode == std::string_view{"full"}) {
                    expected.emplace_back(std::nullopt, std::nullopt, std::nullopt, right_id, right_group, bid);
                }
            }
            const auto has_match = std::ranges::any_of(matched, [](bool value) { return value; });
            if (mode == std::string_view{"semi"} && has_match)
                expected.emplace_back(1, 10, 1.0, std::nullopt, std::nullopt, std::nullopt);
            if (mode == std::string_view{"anti"} && !has_match)
                expected.emplace_back(1, 10, 1.0, std::nullopt, std::nullopt, std::nullopt);
            if ((mode == std::string_view{"left"} || mode == std::string_view{"full"}) && !has_match)
                expected.emplace_back(1, 10, 1.0, std::nullopt, std::nullopt, std::nullopt);
            std::ranges::sort(expected);
            CHECK(observed[tick] == expected);
        }
    }
}

TEST_CASE("join key changes on both sides preserve a surviving duplicate result",
          "[feature:operator][transition:update]") {
    using Pair = std::pair<std::optional<i64>, std::optional<i64>>;
    struct Result {
        std::optional<i64> left_id;
        std::optional<i64> right_id;
        row_id_t result_id;
    };

    for (const auto mode : std::array<std::string_view, 4>{"inner", "left", "right", "full"}) {
        auto results = std::array<std::vector<Result>, 2>{};
        const auto observe = node([&](In<TSF<JOIN_RESULT_SCHEMA>> joined, In<TS<i64>> tick,
                                      Out<TS<i64>> output) {
            const auto left_ids = joined.column("id").input<i64>();
            const auto right_ids = joined.column("id_right").input<i64>();
            joined.for_each_row([&](row_id_t id, std::size_t) {
                results[static_cast<std::size_t>(*tick)].push_back(
                    {left_ids.cell(id), right_ids.cell(id), id});
            });
            output.set(*tick);
        });
        const auto graph = [mode, &observe](wp<TSF<LeftRows>> left, wp<TSF<MutableRightRows>> right,
                                            wp<TS<i64>> tick) {
            return observe(frame::join(left, right, "on"_n = "group", "how"_n = std::string{mode},
                                       "coalesce"_n = false),
                           tick);
        };
        const auto left = input<TSF<LeftRows>>({
            {{{"id", i64{1}}, {"group", i64{10}}, {"price", 1.0}},
             {{"id", i64{2}}, {"group", i64{10}}, {"price", 2.0}},
             {{"id", i64{3}}, {"group", i64{20}}, {"price", 3.0}},
             {{"id", i64{4}}, {"group", i64{30}}, {"price", 4.0}}},
            {{{"id", i64{1}}, {"group", i64{20}}}},
        });
        const auto right = input<TSF<MutableRightRows>>({
            {{{"id", i64{101}}, {"group", i64{10}}, {"bid", 101.0}},
             {{"id", i64{102}}, {"group", i64{10}}, {"bid", 102.0}},
             {{"id", i64{103}}, {"group", i64{20}}, {"bid", 103.0}},
             {{"id", i64{104}}, {"group", i64{40}}, {"bid", 104.0}}},
            {{{"id", i64{101}}, {"group", i64{20}}}},
        });

        INFO("join mode: " << mode);
        CHECK(run_graph(graph, left, right, std::array<i64, 2>{0, 1}).equals<i64>({0, 1}));

        const auto expected_pairs = [&](std::size_t tick) {
            auto pairs = std::vector<Pair>{{1, 101}, {1, 102}, {2, 101}, {2, 102}, {3, 103}};
            if (tick == 1)
                pairs = {{1, 101}, {1, 103}, {2, 102}, {3, 101}, {3, 103}};
            if (mode == std::string_view{"left"} || mode == std::string_view{"full"})
                pairs.emplace_back(i64{4}, std::nullopt);
            if (mode == std::string_view{"right"} || mode == std::string_view{"full"})
                pairs.emplace_back(std::nullopt, i64{104});
            std::ranges::sort(pairs);
            return pairs;
        };
        const auto result_id = [&](std::size_t tick, i64 left_id, i64 right_id) {
            const auto found = std::ranges::find_if(results[tick], [&](const auto &result) {
                return result.left_id == left_id && result.right_id == right_id;
            });
            return found == results[tick].end() ? std::optional<row_id_t>{}
                                                : std::optional<row_id_t>{found->result_id};
        };
        for (auto tick = std::size_t{}; tick != results.size(); ++tick) {
            auto actual_pairs = std::vector<Pair>{};
            for (const auto &result : results[tick])
                actual_pairs.emplace_back(result.left_id, result.right_id);
            std::ranges::sort(actual_pairs);
            CHECK(actual_pairs == expected_pairs(tick));
        }
        const auto unchanged_result_ids = std::array{result_id(0, 2, 102), result_id(1, 2, 102)};
        const auto changed_result_ids = std::array{result_id(0, 1, 101), result_id(1, 1, 101)};
        REQUIRE(unchanged_result_ids[0]);
        REQUIRE(unchanged_result_ids[1]);
        REQUIRE(changed_result_ids[0]);
        REQUIRE(changed_result_ids[1]);
        CHECK(*unchanged_result_ids[0] == *unchanged_result_ids[1]);
        CHECK(*changed_result_ids[0] == *changed_result_ids[1]);
    }
}

TEST_CASE("left join view borrows left columns and reports exact computed column changes",
          "[feature:operator][feature:time-series-view][transition:update][transition:removal]") {
    struct Observation {
        bool frame_modified{};
        bool left_columns_borrowed{};
        std::vector<row_id_t> rows;
        std::vector<std::optional<double>> bids;
        std::vector<row_id_t> id_changes;
        std::vector<row_id_t> group_changes;
        std::vector<row_id_t> price_changes;
        std::vector<row_id_t> bid_changes;
    };
    auto observations = std::vector<Observation>{};
    const auto observe = node([&](In<TSF<LeftRows>> left, In<TSF<JOIN_RESULT_SCHEMA>> joined,
                                  In<TS<i64>> tick, Out<TS<i64>> output) {
        const auto source_id = left.column("id").input<i64>().extension_descriptor().storage;
        const auto source_group = left.column("group").input<i64>().extension_descriptor().storage;
        const auto source_price = left.column("price").input<double>().extension_descriptor().storage;
        const auto ids = joined.column("id").input<i64>();
        const auto groups = joined.column("group").input<i64>();
        const auto prices = joined.column("price").input<double>();
        const auto bids = joined.column("bid").input<double>();
        const auto result_id = ids.extension_descriptor().storage;
        const auto result_group = groups.extension_descriptor().storage;
        const auto result_price = prices.extension_descriptor().storage;
        auto observation = Observation{
            .frame_modified = joined.modified(),
            .left_columns_borrowed = source_id.native == result_id.native &&
                                     source_id.physical_rows == result_id.physical_rows &&
                                     source_group.native == result_group.native &&
                                     source_group.physical_rows == result_group.physical_rows &&
                                     source_price.native == result_price.native &&
                                     source_price.physical_rows == result_price.physical_rows};
        ids.for_each_changed([&](row_id_t id) { observation.id_changes.push_back(id); });
        groups.for_each_changed([&](row_id_t id) { observation.group_changes.push_back(id); });
        prices.for_each_changed([&](row_id_t id) { observation.price_changes.push_back(id); });
        bids.for_each_changed([&](row_id_t id) { observation.bid_changes.push_back(id); });
        joined.for_each_row([&](row_id_t id, std::size_t) {
            observation.rows.push_back(id);
            observation.bids.push_back(bids.cell(id));
        });
        observations.push_back(std::move(observation));
        output.set(*tick);
    });
    const auto graph = [&](wp<TSF<LeftRows>> left, wp<TSF<RightRows>> right, wp<TS<i64>> tick) {
        return observe(left, frame::join(left, right, "on"_n = "group", "how"_n = "left"), tick);
    };
    const auto left = input<TSF<LeftRows>>({
        {{{"id", i64{1}}, {"group", i64{10}}, {"price", 1.0}}},
        literal::SKIP,
        literal::SKIP,
        literal::SKIP,
        literal::SKIP,
    });
    const auto right = input<TSF<RightRows>>({
        {{{"group", i64{10}}, {"bid", 100.0}}},
        {{{"group", i64{10}}, {"bid", 101.0}}},
        {literal::REMOVE({{"group", i64{10}}}), {{"group", i64{20}}, {"bid", 101.0}}},
        {{{"group", i64{10}}, {"bid", 101.0}}},
        {literal::REMOVE({{"group", i64{10}}})},
    });

    CHECK(run_graph(graph, left, right, std::array<i64, 5>{0, 1, 2, 3, 4}).equals<i64>({0, 1, 2, 3, 4}));
    REQUIRE(observations.size() == 5);
    for (const auto &observation : observations) {
        CHECK(observation.frame_modified);
        CHECK(observation.left_columns_borrowed);
        CHECK(observation.rows == std::vector<row_id_t>{0});
    }
    CHECK(observations[0].id_changes == std::vector<row_id_t>{0});
    CHECK(observations[0].group_changes == std::vector<row_id_t>{0});
    CHECK(observations[0].price_changes == std::vector<row_id_t>{0});
    for (auto tick = std::size_t{1}; tick != observations.size(); ++tick) {
        CHECK(observations[tick].id_changes.empty());
        CHECK(observations[tick].group_changes.empty());
        CHECK(observations[tick].price_changes.empty());
    }
    CHECK(observations[0].bid_changes == std::vector<row_id_t>{0});
    CHECK(observations[1].bid_changes == std::vector<row_id_t>{0});
    CHECK(observations[2].bid_changes == std::vector<row_id_t>{0});
    CHECK(observations[3].bid_changes == std::vector<row_id_t>{0});
    CHECK(observations[4].bid_changes == std::vector<row_id_t>{0});
    CHECK(observations[0].bids == std::vector<std::optional<double>>{100.0});
    CHECK(observations[1].bids == std::vector<std::optional<double>>{101.0});
    CHECK(observations[2].bids == std::vector<std::optional<double>>{std::nullopt});
    CHECK(observations[3].bids == std::vector<std::optional<double>>{101.0});
    CHECK(observations[4].bids == std::vector<std::optional<double>>{std::nullopt});
}

TEST_CASE("right join view borrows right columns and updates associated left columns",
          "[feature:operator][feature:time-series-view][transition:update][transition:removal]") {
    struct Observation {
        bool right_columns_borrowed{};
        bool price_column_copied{};
        std::vector<row_id_t> rows;
        std::vector<std::optional<double>> prices;
        std::vector<std::optional<double>> bids;
        std::vector<row_id_t> id_changes;
        std::vector<row_id_t> group_changes;
        std::vector<row_id_t> bid_changes;
        std::vector<row_id_t> price_changes;
        std::vector<row_id_t> removed;
    };
    auto observations = std::vector<Observation>{};
    const auto observe = node([&](In<TSF<RightByIdRows>> right, In<TSF<UniqueGroupLeftRows>> left,
                                  In<TSF<JOIN_RESULT_SCHEMA>> joined, In<TS<i64>> tick,
                                  Out<TS<i64>> output) {
        const auto source_id = right.column("id").input<i64>().extension_descriptor().storage;
        const auto source_group = right.column("group").input<i64>().extension_descriptor().storage;
        const auto source_bid = right.column("bid").input<double>().extension_descriptor().storage;
        const auto source_price = left.column("price").input<double>().extension_descriptor().storage;
        const auto ids = joined.column("id").input<i64>();
        const auto groups = joined.column("group").input<i64>();
        const auto bids = joined.column("bid").input<double>();
        const auto prices = joined.column("price").input<double>();
        const auto result_id = ids.extension_descriptor().storage;
        const auto result_group = groups.extension_descriptor().storage;
        const auto result_bid = bids.extension_descriptor().storage;
        const auto result_price = prices.extension_descriptor().storage;
        auto observation = Observation{
            .right_columns_borrowed = source_id.native == result_id.native &&
                                      source_id.physical_rows == result_id.physical_rows &&
                                      source_group.native == result_group.native &&
                                      source_group.physical_rows == result_group.physical_rows &&
                                      source_bid.native == result_bid.native &&
                                      source_bid.physical_rows == result_bid.physical_rows,
            .price_column_copied = source_price.native != result_price.native ||
                                   source_price.physical_rows != result_price.physical_rows};
        ids.for_each_changed([&](row_id_t id) { observation.id_changes.push_back(id); });
        groups.for_each_changed([&](row_id_t id) { observation.group_changes.push_back(id); });
        bids.for_each_changed([&](row_id_t id) { observation.bid_changes.push_back(id); });
        prices.for_each_changed([&](row_id_t id) { observation.price_changes.push_back(id); });
        joined.for_each_removed([&](row_id_t id) { observation.removed.push_back(id); });
        joined.for_each_row([&](row_id_t id, std::size_t) {
            observation.rows.push_back(id);
            observation.prices.push_back(prices.cell(id));
            observation.bids.push_back(bids.cell(id));
        });
        observations.push_back(std::move(observation));
        output.set(*tick);
    });
    const auto graph = [&](wp<TSF<UniqueGroupLeftRows>> left, wp<TSF<RightByIdRows>> right, wp<TS<i64>> tick) {
        return observe(right, left, frame::join(left, right, "on"_n = "group", "how"_n = "right",
                                               "coalesce"_n = true), tick);
    };
    const auto left = input<TSF<UniqueGroupLeftRows>>({
        {{{"group", i64{10}}, {"price", 1.0}}},
        {{{"group", i64{10}}, {"price", 1.5}}},
        {literal::REMOVE({{"group", i64{10}}}), {{"group", i64{20}}, {"price", 2.0}}},
        literal::SKIP,
        {{{"group", i64{20}}, {"price", 2.5}}},
    });
    const auto right = input<TSF<RightByIdRows>>({
        {{{"id", i64{100}}, {"group", i64{10}}, {"bid", 100.0}},
         {{"id", i64{101}}, {"group", i64{10}}, {"bid", 101.0}},
         {{"id", i64{102}}, {"group", i64{20}}, {"bid", 102.0}}},
        literal::SKIP,
        literal::SKIP,
        {{{"id", i64{100}}, {"bid", 110.0}}},
        {literal::REMOVE({{"id", i64{101}}})},
    });

    CHECK(run_graph(graph, left, right, std::array<i64, 5>{0, 1, 2, 3, 4}).equals<i64>({0, 1, 2, 3, 4}));
    REQUIRE(observations.size() == 5);
    for (auto index = std::size_t{}; index != 4; ++index) {
        const auto &observation = observations[index];
        CHECK(observation.right_columns_borrowed);
        CHECK(observation.price_column_copied);
        CHECK(observation.rows == std::vector<row_id_t>{0, 1, 2});
    }
    CHECK(observations[4].right_columns_borrowed);
    CHECK(observations[4].price_column_copied);
    CHECK(observations[4].rows == (std::vector<row_id_t>{0, 2}));
    CHECK(observations[0].id_changes == (std::vector<row_id_t>{0, 1, 2}));
    CHECK(observations[0].group_changes == (std::vector<row_id_t>{0, 1, 2}));
    CHECK(observations[0].bid_changes == (std::vector<row_id_t>{0, 1, 2}));
    CHECK(observations[0].price_changes == (std::vector<row_id_t>{0, 1, 2}));
    CHECK(observations[0].prices == (std::vector<std::optional<double>>{1.0, 1.0, std::nullopt}));
    CHECK(observations[0].bids == (std::vector<std::optional<double>>{100.0, 101.0, 102.0}));
    CHECK(observations[1].id_changes.empty());
    CHECK(observations[1].group_changes.empty());
    CHECK(observations[1].bid_changes.empty());
    CHECK(observations[1].price_changes == (std::vector<row_id_t>{0, 1}));
    CHECK(observations[1].prices == (std::vector<std::optional<double>>{1.5, 1.5, std::nullopt}));
    CHECK(observations[2].id_changes.empty());
    CHECK(observations[2].group_changes.empty());
    CHECK(observations[2].bid_changes.empty());
    CHECK(observations[2].price_changes == (std::vector<row_id_t>{0, 1, 2}));
    CHECK(observations[2].prices == (std::vector<std::optional<double>>{std::nullopt, std::nullopt, 2.0}));
    CHECK(observations[3].id_changes.empty());
    CHECK(observations[3].group_changes.empty());
    CHECK(observations[3].bid_changes == std::vector<row_id_t>{0});
    CHECK(observations[3].price_changes.empty());
    CHECK(observations[3].removed.empty());
    CHECK(observations[3].prices == (std::vector<std::optional<double>>{std::nullopt, std::nullopt, 2.0}));
    CHECK(observations[3].bids == (std::vector<std::optional<double>>{110.0, 101.0, 102.0}));
    CHECK(observations[4].removed == std::vector<row_id_t>{1});
    CHECK(observations[4].price_changes == std::vector<row_id_t>{2});
    CHECK(observations[4].bid_changes.empty());
    CHECK(observations[4].prices == (std::vector<std::optional<double>>{std::nullopt, 2.5}));
    CHECK(observations[4].bids == (std::vector<std::optional<double>>{110.0, 102.0}));
}

TEST_CASE("right join initializes copied columns for sparse preserved row IDs",
          "[feature:operator][feature:time-series-view]") {
    struct Observation {
        std::vector<row_id_t> rows;
        std::vector<std::optional<double>> prices;
        std::vector<row_id_t> price_changes;
    };
    auto observations = std::vector<Observation>{};
    const auto observe = node([&](In<TSF<JOIN_RESULT_SCHEMA>> joined, In<TS<i64>> tick, Out<TS<i64>> output) {
        const auto prices = joined.column("price").input<double>();
        auto observation = Observation{};
        prices.for_each_changed([&](row_id_t id) { observation.price_changes.push_back(id); });
        joined.for_each_row([&](row_id_t id, std::size_t) {
            observation.rows.push_back(id);
            observation.prices.push_back(prices.cell(id));
        });
        observations.push_back(std::move(observation));
        output.set(*tick);
    });
    const auto graph = [&](wp<TSF<UniqueGroupLeftRows>> left, wp<TSF<RightByIdRows>> source,
                           wp<TS<i64>> tick) {
        const auto right = frame::filter(source, col("id") != i64{101});
        return observe(frame::join(left, right, "on"_n = "group", "how"_n = "right", "coalesce"_n = true),
                       tick);
    };
    const auto left = input<TSF<UniqueGroupLeftRows>>({{{{"group", i64{10}}, {"price", 1.0}}}});
    const auto right = input<TSF<RightByIdRows>>({
        {{{"id", i64{100}}, {"group", i64{20}}, {"bid", 200.0}},
         {{"id", i64{101}}, {"group", i64{30}}, {"bid", 300.0}},
         {{"id", i64{102}}, {"group", i64{10}}, {"bid", 100.0}}},
    });

    CHECK(run_graph(graph, left, right, std::array<i64, 1>{0}).equals<i64>({0}));
    REQUIRE(observations.size() == 1);
    CHECK(observations[0].rows == (std::vector<row_id_t>{0, 2}));
    CHECK(observations[0].prices == (std::vector<std::optional<double>>{std::nullopt, 1.0}));
    CHECK(observations[0].price_changes == (std::vector<row_id_t>{0, 2}));
}

TEST_CASE("inner join view updates filtered membership and computed fields",
          "[feature:operator][feature:time-series-view][transition:addition][transition:removal]") {
    struct Observation {
        std::vector<row_id_t> rows;
        std::vector<row_id_t> added;
        std::vector<row_id_t> removed;
        std::vector<row_id_t> bid_changes;
        std::vector<row_id_t> bid_rows;
        std::vector<std::optional<double>> bids;
    };
    auto observations = std::vector<Observation>{};
    const auto observe = node([&](In<TSF<JOIN_RESULT_SCHEMA>> joined, In<TS<i64>> tick, Out<TS<i64>> output) {
        const auto bids = joined.column("bid").input<double>();
        auto observation = Observation{};
        const auto changes = joined.changes();
        if (changes.added != nullptr)
            observation.added.assign(changes.added->begin(), changes.added->end());
        joined.for_each_removed([&](row_id_t id) { observation.removed.push_back(id); });
        bids.for_each_row([&](row_id_t id, std::size_t) { observation.bid_rows.push_back(id); });
        bids.for_each_changed([&](row_id_t id) { observation.bid_changes.push_back(id); });
        joined.for_each_row([&](row_id_t id, std::size_t) {
            observation.rows.push_back(id);
            observation.bids.push_back(bids.cell(id));
        });
        observations.push_back(std::move(observation));
        output.set(*tick);
    });
    const auto graph = [&](wp<TSF<LeftRows>> left, wp<TSF<RightRows>> right, wp<TS<i64>> tick) {
        return observe(frame::join(left, right, "on"_n = "group", "how"_n = "inner"), tick);
    };
    const auto left = input<TSF<LeftRows>>({
        {{{"id", i64{1}}, {"group", i64{10}}, {"price", 1.0}},
         {{"id", i64{2}}, {"group", i64{20}}, {"price", 2.0}}},
        literal::SKIP,
        literal::SKIP,
    });
    const auto right = input<TSF<RightRows>>({
        {{{"group", i64{10}}, {"bid", 100.0}}},
        {{{"group", i64{20}}, {"bid", 200.0}}},
        {literal::REMOVE({{"group", i64{10}}})},
    });

    CHECK(run_graph(graph, left, right, std::array<i64, 3>{0, 1, 2}).equals<i64>({0, 1, 2}));
    REQUIRE(observations.size() == 3);
    CHECK(observations[0].rows == std::vector<row_id_t>{0});
    CHECK(observations[0].added == std::vector<row_id_t>{0});
    CHECK(observations[0].removed.empty());
    CHECK(observations[0].bid_changes == std::vector<row_id_t>{0});
    CHECK(observations[0].bid_rows == observations[0].rows);
    CHECK(observations[0].bids == std::vector<std::optional<double>>{100.0});
    CHECK(observations[1].rows == (std::vector<row_id_t>{0, 1}));
    CHECK(observations[1].added == std::vector<row_id_t>{1});
    CHECK(observations[1].removed.empty());
    CHECK(observations[1].bid_changes == std::vector<row_id_t>{1});
    CHECK(observations[1].bid_rows == observations[1].rows);
    CHECK(observations[1].bids == (std::vector<std::optional<double>>{100.0, 200.0}));
    CHECK(observations[2].rows == std::vector<row_id_t>{1});
    CHECK(observations[2].added.empty());
    CHECK(observations[2].removed == std::vector<row_id_t>{0});
    CHECK(observations[2].bid_rows == observations[2].rows);
    CHECK(observations[2].bids == std::vector<std::optional<double>>{200.0});
    CHECK(observations[2].bid_changes.empty());
}

TEST_CASE("inner join view invalidates, revalidates, and exposes valid empty frames",
          "[feature:operator][feature:time-series-view][transition:invalidation][transition:revalidation]") {
    struct Observation {
        bool valid{};
        std::vector<row_id_t> rows;
    };
    auto observations = std::vector<Observation>{};
    const auto observe = node([&](In<TSF<JOIN_RESULT_SCHEMA>, optional> joined, In<TS<i64>> tick,
                                  Out<TS<i64>> output) {
        auto observation = Observation{.valid = joined.valid()};
        if (joined.valid())
            joined.for_each_row([&](row_id_t id, std::size_t) { observation.rows.push_back(id); });
        observations.push_back(std::move(observation));
        output.set(*tick);
    });
    const auto graph = [&](wp<TSF<LeftRows>> left, wp<TSF<RightRows>> right, wp<TS<i64>> tick) {
        return observe(frame::join(left, right, "on"_n = "group", "how"_n = "inner"), tick);
    };
    const auto left = input<TSF<LeftRows>>({
        literal::TimeSeriesLiteral{},
        literal::INVALID,
        literal::TimeSeriesLiteral{},
        {{{"id", i64{1}}, {"group", i64{10}}, {"price", 1.0}}},
    });
    const auto right = input<TSF<RightRows>>({
        literal::TimeSeriesLiteral{},
        literal::SKIP,
        literal::SKIP,
        {{{"group", i64{10}}, {"bid", 100.0}}},
    });

    CHECK(run_graph(graph, left, right, std::array<i64, 4>{0, 1, 2, 3}).equals<i64>({0, 1, 2, 3}));
    REQUIRE(observations.size() == 4);
    CHECK(observations[0].valid);
    CHECK(observations[0].rows.empty());
    CHECK_FALSE(observations[1].valid);
    CHECK(observations[1].rows.empty());
    CHECK(observations[2].valid);
    CHECK(observations[2].rows.empty());
    CHECK(observations[3].valid);
    CHECK(observations[3].rows == std::vector<row_id_t>{0});
}

TEST_CASE("semi and anti joins ignore changes to non-matching right payload fields",
          "[feature:operator][transition:update][transition:removal]") {
    const auto semi = [](wp<TSF<LeftRows>> left, wp<TSF<MutableRightRows>> right) {
        return frame::join(left, right, "on"_n = "group", "how"_n = "semi");
    };
    const auto anti = [](wp<TSF<LeftRows>> left, wp<TSF<MutableRightRows>> right) {
        return frame::join(left, right, "on"_n = "group", "how"_n = "anti");
    };
    const auto left = input<TSF<LeftRows>>({
        {{{"id", i64{1}}, {"group", i64{10}}, {"price", 1.0}}},
        literal::SKIP,
        literal::SKIP,
    });
    const auto right = input<TSF<MutableRightRows>>({
        {{{"id", i64{7}}, {"group", i64{10}}, {"bid", 100.0}}},
        {{{"id", i64{7}}, {"bid", 200.0}}},
        {literal::REMOVE({{"id", i64{7}}})},
    });

    CHECK(run_graph(semi, left, right).equals({
        {{{"id", i64{1}}, {"group", i64{10}}, {"price", 1.0}}},
        literal::SKIP,
        {literal::REMOVE({{"id", i64{1}}})},
    }));
    CHECK(run_graph(anti, left, right).equals({
        {},
        literal::SKIP,
        {{{"id", i64{1}}, {"group", i64{10}}, {"price", 1.0}}},
    }));
}

TEST_CASE("semi and anti joins retain existence while one duplicate match remains",
          "[feature:operator][transition:removal]") {
    const auto semi = [](wp<TSF<LeftRows>> left, wp<TSF<FanoutRightRows>> right) {
        return frame::join(left, right, "on"_n = "group", "how"_n = "semi");
    };
    const auto anti = [](wp<TSF<LeftRows>> left, wp<TSF<FanoutRightRows>> right) {
        return frame::join(left, right, "on"_n = "group", "how"_n = "anti");
    };
    const auto left = input<TSF<LeftRows>>({{{{"id", i64{1}}, {"group", i64{10}}, {"price", 1.0}}}});
    const auto right = input<TSF<FanoutRightRows>>({
        {{{"id", i64{101}}, {"group", i64{10}}, {"bid", 100.0}},
         {{"id", i64{102}}, {"group", i64{10}}, {"bid", 101.0}}},
        {literal::REMOVE({{"id", i64{101}}})},
        {literal::REMOVE({{"id", i64{102}}})},
    });

    CHECK(run_graph(semi, left, right).equals({
        {{{"id", i64{1}}, {"group", i64{10}}, {"price", 1.0}}},
        literal::SKIP,
        {literal::REMOVE({{"id", i64{1}}})},
    }));
    CHECK(run_graph(anti, left, right).equals({
        {},
        literal::SKIP,
        {{{"id", i64{1}}, {"group", i64{10}}, {"price", 1.0}}},
    }));
}

TEST_CASE("semi and anti joins update existence when a duplicate key group changes",
          "[feature:operator][transition:update]") {
    const auto semi = [](wp<TSF<LeftRows>> left, wp<TSF<MutableRightRows>> right) {
        return frame::join(left, right, "on"_n = "group", "how"_n = "semi");
    };
    const auto anti = [](wp<TSF<LeftRows>> left, wp<TSF<MutableRightRows>> right) {
        return frame::join(left, right, "on"_n = "group", "how"_n = "anti");
    };
    const auto left_rows = input<TSF<LeftRows>>({
        {{{"id", i64{1}}, {"group", i64{10}}, {"price", 1.0}},
         {{"id", i64{2}}, {"group", i64{10}}, {"price", 2.0}}},
        literal::SKIP,
    });
    const auto right_rows = input<TSF<MutableRightRows>>({
        {{{"id", i64{101}}, {"group", i64{10}}, {"bid", 100.0}},
         {{"id", i64{102}}, {"group", i64{10}}, {"bid", 101.0}}},
        {{{"id", i64{101}}, {"group", i64{20}}}, {{"id", i64{102}}, {"group", i64{20}}}},
    });

    CHECK(run_graph(semi, left_rows, right_rows).equals({
        {{{"id", i64{1}}, {"group", i64{10}}, {"price", 1.0}},
         {{"id", i64{2}}, {"group", i64{10}}, {"price", 2.0}}},
        {literal::REMOVE({{"id", i64{1}}}), literal::REMOVE({{"id", i64{2}}})},
    }));

    CHECK(run_graph(anti, left_rows, right_rows).equals({
        {},
        {{{"id", i64{1}}, {"group", i64{10}}, {"price", 1.0}},
         {{"id", i64{2}}, {"group", i64{10}}, {"price", 2.0}}},
    }));
}

TEST_CASE("join supports nullable composite string and symbol matches",
          "[feature:operator][scalar:string][scalar:symbol]") {
    const auto left = input<TSF<TextLeftRows>>({
        {{{"row_id", i64{1}}, {"venue", std::string{"xnas"}}, {"instrument", symbol{"A"}}, {"price", 1.0}},
         {{"row_id", i64{2}}, {"venue", std::string{"xnas"}}, {"instrument", symbol{"B"}}, {"price", 2.0}},
         {{"row_id", i64{3}}, {"venue", NULL_VALUE}, {"instrument", symbol{"C"}}, {"price", 3.0}}},
    });
    const auto right = input<TSF<TextRightRows>>({
        {{{"row_id", i64{10}}, {"venue", std::string{"xnas"}}, {"instrument", symbol{"A"}},
          {"description", NULL_VALUE}},
         {{"row_id", i64{11}}, {"venue", std::string{"xnas"}}, {"instrument", symbol{"C"}},
          {"description", std::string{"nonmatch"}}},
         {{"row_id", i64{12}}, {"venue", NULL_VALUE}, {"instrument", symbol{"C"}},
          {"description", std::string{"null-match"}}}},
    });
    using Row = std::tuple<i64, std::optional<i64>, std::optional<std::string>>;
    const auto run = [&](bool nulls_equal) {
        auto rows = std::vector<Row>{};
        const auto observe = node([&](In<TSF<JOIN_RESULT_SCHEMA>> joined, In<TS<i64>> tick,
                                      Out<TS<i64>> output) {
            const auto ids = joined.column("row_id").input<i64>();
            const auto right_ids = joined.column("row_id_right").input<i64>();
            const auto descriptions = joined.column("description").input<string>();
            joined.for_each_row([&](row_id_t id, std::size_t) {
                const auto description = descriptions.cell(id);
                rows.emplace_back(*ids.cell(id), right_ids.cell(id),
                                  description ? std::optional<std::string>{*description} : std::nullopt);
            });
            std::ranges::sort(rows, {}, [](const auto &row) { return std::get<0>(row); });
            output.set(*tick);
        });
        const auto graph = [nulls_equal, &observe](wp<TSF<TextLeftRows>> left, wp<TSF<TextRightRows>> right,
                                                  wp<TS<i64>> tick) {
            return observe(frame::join(
                               left, right,
                               "on"_n = ScalarValue<List<symbol>>{
                                   std::array{symbol{"venue"}, symbol{"instrument"}}},
                               "how"_n = "left", "coalesce"_n = true, "nulls_equal"_n = nulls_equal),
                           tick);
        };
        static_cast<void>(run_graph(graph, left, right, std::array<i64, 1>{0}));
        return rows;
    };

    CHECK(run(false) == std::vector<Row>{{1, 10, std::nullopt}, {2, std::nullopt, std::nullopt},
                                        {3, std::nullopt, std::nullopt}});
    CHECK(run(true) == std::vector<Row>{{1, 10, std::nullopt}, {2, std::nullopt, std::nullopt},
                                       {3, 12, "null-match"}});
}

TEST_CASE("join replaces retained string and symbol keys across updates and row reuse",
          "[feature:operator][transition:update][transition:removal][transition:addition]"
          "[scalar:string][scalar:symbol]") {
    struct Match {
        std::optional<i64> left_id;
        std::optional<i64> right_id;
        std::optional<std::string> venue;
        std::optional<symbol> instrument;
    };

    auto left_row = row_id_t{};
    auto right_row = row_id_t{};
    const auto left_venue_a = std::string(96, 'a');
    const auto right_venue_a = std::string(96, 'a');
    const auto left_venue_b = std::string(112, 'b');
    const auto right_venue_b = std::string(112, 'b');
    const auto left_venue_d = std::string(128, 'd');
    const auto right_venue_d = std::string(128, 'd');

    const auto left_source = node([&](In<TS<i64>> tick, Out<TSF<TextLeftRows>> output) {
        if (*tick == 0) {
            left_row = output.add(RowPatch<TextLeftRows>{.row_id = 1, .venue = std::string_view{left_venue_a},
                                                         .instrument = symbol{"A"}, .price = 1.0});
            return;
        }
        if (*tick == 1) {
            output.set(left_row, RowPatch<TextLeftRows>{.venue = std::string_view{left_venue_b},
                                                        .instrument = symbol{"B"}});
            return;
        }
        if (*tick == 2) {
            output.set(left_row, RowPatch<TextLeftRows>{.venue = std::optional<std::string_view>{},
                                                        .instrument = symbol{"C"}});
            return;
        }
        if (*tick == 3) {
            const auto removed = std::array{left_row};
            output.erase_batch(removed);
            left_row = output.add(RowPatch<TextLeftRows>{.row_id = 2, .venue = std::string_view{left_venue_d},
                                                         .instrument = symbol{"D"}, .price = 2.0});
        }
    });
    const auto right_source = node([&](In<TS<i64>> tick, Out<TSF<TextRightRows>> output) {
        if (*tick == 0) {
            right_row = output.add(RowPatch<TextRightRows>{.row_id = 10, .venue = std::string_view{right_venue_a},
                                                           .instrument = symbol{"A"},
                                                           .description = std::string_view{"first"}});
            return;
        }
        if (*tick == 1) {
            output.set(right_row,
                       RowPatch<TextRightRows>{.venue = std::string_view{right_venue_b},
                                               .instrument = symbol{"B"}});
            return;
        }
        if (*tick == 2) {
            output.set(right_row, RowPatch<TextRightRows>{.venue = std::optional<std::string_view>{},
                                                          .instrument = symbol{"C"}});
            return;
        }
        if (*tick == 3) {
            const auto removed = std::array{right_row};
            output.erase_batch(removed);
            right_row = output.add(RowPatch<TextRightRows>{.row_id = 20, .venue = std::string_view{right_venue_d},
                                                           .instrument = symbol{"D"},
                                                           .description = std::string_view{"replacement"}});
        }
    });

    auto snapshots = std::vector<std::vector<Match>>{};
    const auto observe = node([&](In<TSF<JOIN_RESULT_SCHEMA>> joined, In<TS<i64>> tick,
                                  Out<TS<i64>> output) {
        auto rows = std::vector<Match>{};
        const auto left_ids = joined.column("row_id").input<i64>();
        const auto right_ids = joined.column("row_id_right").input<i64>();
        const auto venues = joined.column("venue").input<string>();
        const auto instruments = joined.column("instrument").input<symbol>();
        joined.for_each_row([&](row_id_t id, std::size_t) {
            const auto venue = venues.cell(id);
            rows.push_back({left_ids.cell(id), right_ids.cell(id),
                            venue ? std::optional<std::string>{*venue} : std::nullopt, instruments.cell(id)});
        });
        snapshots.push_back(std::move(rows));
        output.set(*tick);
    });
    const auto graph = [&](wp<TS<i64>> tick) {
        return observe(frame::join(left_source(tick), right_source(tick),
                                   "on"_n = ScalarValue<List<symbol>>{
                                       std::array{symbol{"venue"}, symbol{"instrument"}}},
                                   "how"_n = "inner", "coalesce"_n = true, "nulls_equal"_n = true),
                       tick);
    };

    CHECK(run_graph(graph, std::array<i64, 4>{0, 1, 2, 3}).equals<i64>({0, 1, 2, 3}));
    REQUIRE(snapshots.size() == 4);
    for (const auto &snapshot : snapshots)
        REQUIRE(snapshot.size() == 1);
    CHECK(snapshots[0][0].left_id == 1);
    CHECK(snapshots[0][0].right_id == 10);
    CHECK(snapshots[0][0].venue == left_venue_a);
    CHECK(snapshots[0][0].instrument == symbol{"A"});
    CHECK(snapshots[1][0].venue == left_venue_b);
    CHECK(snapshots[1][0].instrument == symbol{"B"});
    CHECK_FALSE(snapshots[2][0].venue);
    CHECK(snapshots[2][0].instrument == symbol{"C"});
    CHECK(snapshots[3][0].left_id == 2);
    CHECK(snapshots[3][0].right_id == 20);
    CHECK(snapshots[3][0].venue == left_venue_d);
    CHECK(snapshots[3][0].instrument == symbol{"D"});
}

TEST_CASE("join view batches nullable typed payloads and publishes sparse field changes",
          "[feature:operator][feature:time-series-view][transition:update][transition:addition]"
          "[scalar:boolean][scalar:string][scalar:symbol]") {
    struct Row {
        row_id_t id{};
        std::optional<bool> flag;
        std::optional<std::string> text;
        std::optional<symbol> code;
    };
    struct Observation {
        std::vector<row_id_t> rows;
        std::vector<row_id_t> added;
        std::vector<row_id_t> flag_changes;
        std::vector<row_id_t> text_changes;
        std::vector<row_id_t> code_changes;
        std::vector<Row> values;
    };

    constexpr auto initial_row_count = std::size_t{258};
    auto right_ids = std::vector<row_id_t>{};
    const auto left_source = node([=](In<TS<i64>> tick, Out<TSF<LeftRows>> output) {
        if (*tick != 0)
            return;
        for (auto index = std::size_t{}; index != initial_row_count + 1; ++index)
            output.add(frame::Row<LeftRows>{.id = static_cast<i64>(index + 1), .group = static_cast<i64>(index),
                                            .price = static_cast<double>(index)});
    });
    const auto right_source = node([&](In<TS<i64>> tick, Out<TSF<TypedPayloadRows>> output) {
        if (*tick == 0) {
            right_ids.reserve(initial_row_count + 1);
            for (auto index = std::size_t{}; index != initial_row_count; ++index) {
                const auto flag = index == 0 || index == 130 ? std::optional<bool>{}
                                                               : std::optional<bool>{index % 2 == 0};
                const auto text = index == 1 || index == 129 ? std::string{}
                                                               : "payload-" + std::to_string(index);
                const auto code = index == 2 || index == 130 ? std::optional<symbol>{}
                                                               : std::optional<symbol>{
                                                                     symbol{"code-" + std::to_string(index)}};
                right_ids.push_back(output.add(RowPatch<TypedPayloadRows>{.group = static_cast<i64>(index),
                                                                          .flag = flag,
                                                                          .text = index == 1 || index == 129
                                                                                      ? std::optional<std::string_view>{}
                                                                                      : std::optional<std::string_view>{text},
                                                                          .code = code}));
            }
            return;
        }
        if (*tick == 1) {
            output.set(right_ids[5], RowPatch<TypedPayloadRows>{.text = std::string_view{"updated"}});
            return;
        }
        if (*tick == 2) {
            right_ids.push_back(output.add(RowPatch<TypedPayloadRows>{.group = static_cast<i64>(initial_row_count),
                                                                      .flag = true,
                                                                      .text = std::string_view{"payload-258"},
                                                                      .code = symbol{"code-258"}}));
        }
    });

    auto observations = std::vector<Observation>{};
    const auto observe = node([&](In<TSF<JOIN_RESULT_SCHEMA>> joined, In<TS<i64>> tick, Out<TS<i64>> output) {
        const auto flags = joined.column("flag").input<bool>();
        const auto texts = joined.column("text").input<string>();
        const auto codes = joined.column("code").input<symbol>();
        auto observation = Observation{};
        if (const auto *added = joined.changes().added; added != nullptr)
            observation.added.assign(added->begin(), added->end());
        flags.for_each_changed([&](row_id_t id) { observation.flag_changes.push_back(id); });
        texts.for_each_changed([&](row_id_t id) { observation.text_changes.push_back(id); });
        codes.for_each_changed([&](row_id_t id) { observation.code_changes.push_back(id); });
        joined.for_each_row([&](row_id_t id, std::size_t) {
            observation.rows.push_back(id);
            const auto text = texts.cell(id);
            observation.values.push_back(
                {id, flags.cell(id), text ? std::optional<std::string>{*text} : std::nullopt, codes.cell(id)});
        });
        observations.push_back(std::move(observation));
        output.set(*tick);
    });
    const auto graph = [&](wp<TS<i64>> tick) {
        const auto left = left_source(tick);
        const auto right = right_source(tick);
        return observe(frame::join(left, right, "on"_n = "group", "how"_n = "inner"), tick);
    };

    CHECK(run_graph(graph, std::array<i64, 3>{0, 1, 2}).equals<i64>({0, 1, 2}));
    REQUIRE(observations.size() == 3);
    auto initial_ids = std::vector<row_id_t>{};
    initial_ids.reserve(initial_row_count);
    for (auto id = row_id_t{}; id != initial_row_count; ++id)
        initial_ids.push_back(id);
    auto added_ids = initial_ids;
    added_ids.push_back(static_cast<row_id_t>(initial_row_count));

    CHECK(observations[0].rows == initial_ids);
    CHECK(observations[0].added == initial_ids);
    CHECK(observations[0].flag_changes == initial_ids);
    CHECK(observations[0].text_changes == initial_ids);
    CHECK(observations[0].code_changes == initial_ids);
    REQUIRE(observations[0].values.size() == initial_row_count);
    CHECK_FALSE(observations[0].values[0].flag);
    CHECK_FALSE(observations[0].values[1].text);
    CHECK_FALSE(observations[0].values[2].code);
    CHECK(observations[0].values[3].text == "payload-3");
    CHECK(observations[0].values[3].flag == false);
    CHECK(observations[0].values[4].flag == true);
    CHECK(observations[0].values[5].code == symbol{"code-5"});
    CHECK_FALSE(observations[0].values[129].text);
    CHECK_FALSE(observations[0].values[130].flag);
    CHECK_FALSE(observations[0].values[130].code);
    CHECK(observations[0].values[257].flag == false);
    CHECK(observations[0].values[257].text == "payload-257");
    CHECK(observations[0].values[257].code == symbol{"code-257"});

    CHECK(observations[1].rows == initial_ids);
    CHECK(observations[1].added.empty());
    CHECK(observations[1].flag_changes.empty());
    CHECK(observations[1].text_changes == std::vector<row_id_t>{5});
    CHECK(observations[1].code_changes.empty());
    CHECK(observations[1].values[5].text == "updated");

    CHECK(observations[2].rows == added_ids);
    CHECK(observations[2].added == std::vector<row_id_t>{static_cast<row_id_t>(initial_row_count)});
    CHECK(observations[2].flag_changes == observations[2].added);
    CHECK(observations[2].text_changes == observations[2].added);
    CHECK(observations[2].code_changes == observations[2].added);
    CHECK(observations[2].values.back().flag == true);
    CHECK(observations[2].values.back().text == "payload-258");
    CHECK(observations[2].values.back().code == symbol{"code-258"});
}

TEST_CASE("full join batches owned nullable rows and reconciles unmatched rows incrementally",
          "[feature:operator][transition:addition][transition:removal]"
          "[scalar:boolean][scalar:string][scalar:symbol]") {
    struct Row {
        std::optional<i64> left_id;
        std::optional<i64> group;
        std::optional<bool> left_flag;
        std::optional<std::string> left_text;
        std::optional<symbol> left_code;
        std::optional<i64> right_id;
        std::optional<bool> right_flag;
        std::optional<std::string> right_text;
        std::optional<symbol> right_code;
    };
    struct Observation {
        std::vector<Row> rows;
        std::vector<row_id_t> added;
        std::vector<row_id_t> removed;
    };

    constexpr auto unmatched_count = std::size_t{130};
    const auto left_source = node([](In<TS<i64>> tick, Out<TSF<OwnedLeftRows>> output) {
        if (*tick != 0)
            return;
        for (auto index = std::size_t{}; index != unmatched_count; ++index) {
            const auto flag = index == 0 ? std::optional<bool>{} : std::optional<bool>{index % 2 == 0};
            const auto text = "left-" + std::to_string(index);
            const auto code = index == 2 ? std::optional<symbol>{}
                                         : std::optional<symbol>{symbol{"left-code-" + std::to_string(index)}};
            output.add(RowPatch<OwnedLeftRows>{.id = static_cast<i64>(index), .group = static_cast<i64>(index),
                                               .flag = flag,
                                               .text = index == 1 ? std::optional<std::string_view>{}
                                                                  : std::optional<std::string_view>{text},
                                               .code = code});
        }
        output.add(RowPatch<OwnedLeftRows>{.id = 130, .group = std::optional<i64>{}, .flag = true,
                                           .text = std::string_view{"left-null-key"}, .code = symbol{"left-null"}});
    });
    const auto right_source = node([](In<TS<i64>> tick, Out<TSF<OwnedRightRows>> output) {
        if (*tick == 0) {
            output.add(RowPatch<OwnedRightRows>{.id = 1300, .group = 1000, .flag = true,
                                                .text = std::string_view{"right-1000"}, .code = symbol{"r1000"}});
            output.add(RowPatch<OwnedRightRows>{.id = 1301, .group = 1001, .flag = false,
                                                .text = std::string_view{"right-1001"}, .code = symbol{"r1001"}});
            output.add(RowPatch<OwnedRightRows>{.id = 1302, .group = std::optional<i64>{}, .flag = true,
                                                .text = std::string_view{"right-null-key"},
                                                .code = symbol{"right-null"}});
            return;
        }
        if (*tick != 1)
            return;
        for (auto index = std::size_t{}; index != unmatched_count; ++index) {
            const auto flag = index == 3 ? std::optional<bool>{} : std::optional<bool>{index % 2 != 0};
            const auto text = "right-" + std::to_string(index);
            const auto code = index == 5 ? std::optional<symbol>{}
                                         : std::optional<symbol>{symbol{"right-code-" + std::to_string(index)}};
            output.add(RowPatch<OwnedRightRows>{.id = static_cast<i64>(2000 + index),
                                                .group = static_cast<i64>(index), .flag = flag,
                                                .text = index == 4 ? std::optional<std::string_view>{}
                                                                   : std::optional<std::string_view>{text},
                                                .code = code});
        }
    });

    auto observations = std::vector<Observation>{};
    const auto observe = node([&](In<TSF<JOIN_RESULT_SCHEMA>> joined, In<TS<i64>> tick,
                                  Out<TS<i64>> output) {
        const auto left_ids = joined.column("id").input<i64>();
        const auto groups = joined.column("group").input<i64>();
        const auto left_flags = joined.column("flag").input<bool>();
        const auto left_texts = joined.column("text").input<string>();
        const auto left_codes = joined.column("code").input<symbol>();
        const auto right_ids = joined.column("id_right").input<i64>();
        const auto right_flags = joined.column("flag_right").input<bool>();
        const auto right_texts = joined.column("text_right").input<string>();
        const auto right_codes = joined.column("code_right").input<symbol>();
        auto observation = Observation{};
        if (const auto *added = joined.changes().added; added != nullptr)
            observation.added.assign(added->begin(), added->end());
        joined.for_each_removed([&](row_id_t id) { observation.removed.push_back(id); });
        joined.for_each_row([&](row_id_t id, std::size_t) {
            const auto left_text = left_texts.cell(id);
            const auto right_text = right_texts.cell(id);
            observation.rows.push_back({left_ids.cell(id), groups.cell(id), left_flags.cell(id),
                                        left_text ? std::optional<std::string>{*left_text} : std::nullopt,
                                        left_codes.cell(id), right_ids.cell(id), right_flags.cell(id),
                                        right_text ? std::optional<std::string>{*right_text} : std::nullopt,
                                        right_codes.cell(id)});
        });
        observations.push_back(std::move(observation));
        output.set(*tick);
    });
    const auto graph = [&](wp<TS<i64>> tick) {
        const auto left = left_source(tick);
        const auto right = right_source(tick);
        return observe(frame::join(left, right, "on"_n = "group", "how"_n = "full",
                                   "coalesce"_n = true, "nulls_equal"_n = true), tick);
    };

    CHECK(run_graph(graph, std::array<i64, 2>{0, 1}).equals<i64>({0, 1}));
    REQUIRE(observations.size() == 2);
    REQUIRE(observations[0].rows.size() == unmatched_count + 3);
    CHECK(observations[0].added.size() == unmatched_count + 3);
    CHECK(observations[0].removed.empty());
    const auto find = [](const Observation &observation, std::optional<i64> left_id,
                         std::optional<i64> right_id) -> const Row * {
        const auto found = std::ranges::find_if(observation.rows, [&](const Row &row) {
            return row.left_id == left_id && row.right_id == right_id;
        });
        return found == observation.rows.end() ? nullptr : std::addressof(*found);
    };
    const auto *left_zero = find(observations[0], 0, std::nullopt);
    REQUIRE(left_zero != nullptr);
    CHECK(left_zero->group == 0);
    CHECK_FALSE(left_zero->left_flag);
    CHECK_FALSE(left_zero->right_id);
    const auto *left_one = find(observations[0], 1, std::nullopt);
    REQUIRE(left_one != nullptr);
    CHECK_FALSE(left_one->left_text);
    const auto *left_two = find(observations[0], 2, std::nullopt);
    REQUIRE(left_two != nullptr);
    CHECK_FALSE(left_two->left_code);
    const auto *null_key_pair = find(observations[0], 130, 1302);
    REQUIRE(null_key_pair != nullptr);
    CHECK_FALSE(null_key_pair->group);
    CHECK(null_key_pair->left_text == "left-null-key");
    CHECK(null_key_pair->right_text == "right-null-key");

    REQUIRE(observations[1].rows.size() == unmatched_count + 3);
    CHECK(observations[1].added.size() == unmatched_count);
    CHECK(observations[1].removed.size() == unmatched_count);
    for (auto index = std::size_t{}; index != unmatched_count; ++index)
        REQUIRE(find(observations[1], static_cast<i64>(index), static_cast<i64>(2000 + index)) != nullptr);
    const auto *matched_zero = find(observations[1], 0, 2000);
    REQUIRE(matched_zero != nullptr);
    CHECK(matched_zero->group == 0);
    CHECK_FALSE(matched_zero->left_flag);
    const auto *matched_three = find(observations[1], 3, 2003);
    REQUIRE(matched_three != nullptr);
    CHECK_FALSE(matched_three->right_flag);
    const auto *matched_four = find(observations[1], 4, 2004);
    REQUIRE(matched_four != nullptr);
    CHECK_FALSE(matched_four->right_text);
    const auto *matched_five = find(observations[1], 5, 2005);
    REQUIRE(matched_five != nullptr);
    CHECK_FALSE(matched_five->right_code);
    const auto *unmatched_right = find(observations[1], std::nullopt, 1300);
    REQUIRE(unmatched_right != nullptr);
    CHECK(unmatched_right->group == 1000);
    CHECK_FALSE(unmatched_right->left_flag);
    CHECK_FALSE(unmatched_right->left_text);
    CHECK_FALSE(unmatched_right->left_code);
    CHECK(unmatched_right->right_flag == true);
    CHECK(unmatched_right->right_text == "right-1000");
    CHECK(unmatched_right->right_code == symbol{"r1000"});
    CHECK(find(observations[1], std::nullopt, 1301) != nullptr);
    const auto *matched_null_key = find(observations[1], 130, 1302);
    REQUIRE(matched_null_key != nullptr);
    CHECK_FALSE(matched_null_key->group);
    const auto *last_batch_pair = find(observations[1], 129, 2129);
    REQUIRE(last_batch_pair != nullptr);
    CHECK(last_batch_pair->left_flag == false);
    CHECK(last_batch_pair->right_flag == true);
    CHECK(last_batch_pair->left_text == "left-129");
    CHECK(last_batch_pair->left_code == symbol{"left-code-129"});
    CHECK(last_batch_pair->right_text == "right-129");
    CHECK(last_batch_pair->right_code == symbol{"right-code-129"});
}

TEST_CASE("join reverse links unlink high-fanout result edges at every list position",
          "[feature:operator][transition:addition][transition:removal]") {
    constexpr auto contributor_count = std::size_t{17};
    auto right_rows = std::vector<row_id_t>{};
    const auto left_source = node([](In<TS<i64>> tick, Out<TSF<LeftRows>> output) {
        if (*tick == 0)
            output.add(frame::Row<LeftRows>{.id = 1, .group = 10, .price = 1.0});
    });
    const auto right_source = node([&](In<TS<i64>> tick, Out<TSF<MutableRightRows>> output) {
        if (*tick >= 0 && *tick < static_cast<i64>(contributor_count)) {
            const auto id = static_cast<i64>(100 + *tick);
            right_rows.push_back(output.add(frame::Row<MutableRightRows>{.id = id, .group = 10, .bid = id}));
        } else if (*tick == 17) {
            output.erase(right_rows[8]);
        } else if (*tick == 18) {
            output.erase(right_rows[16]);
        } else if (*tick == 19) {
            output.erase(right_rows[0]);
        }
    });
    auto observations = std::vector<std::vector<std::pair<i64, i64>>>{};
    const auto observe = node([&](In<TSF<JOIN_RESULT_SCHEMA>> joined, In<TS<i64>> tick,
                                  Out<TS<i64>> output) {
        const auto left_ids = joined.column("id").input<i64>();
        const auto right_ids = joined.column("id_right").input<i64>();
        auto rows = std::vector<std::pair<i64, i64>>{};
        joined.for_each_row([&](row_id_t id, std::size_t) {
            rows.emplace_back(*left_ids.cell(id), *right_ids.cell(id));
        });
        std::ranges::sort(rows);
        observations.push_back(std::move(rows));
        output.set(*tick);
    });
    const auto graph = [&](wp<TS<i64>> tick) {
        const auto left = left_source(tick);
        const auto right = right_source(tick);
        return observe(frame::join(left, right, "on"_n = "group", "how"_n = "left"), tick);
    };

    auto ticks = std::vector<i64>{};
    for (auto tick = i64{}; tick != 20; ++tick)
        ticks.push_back(tick);
    CHECK(run_graph(graph, ticks).equals<i64>(
        {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19}));
    REQUIRE(observations.size() == 20);
    for (auto tick = std::size_t{}; tick != observations.size(); ++tick) {
        auto expected = std::vector<std::pair<i64, i64>>{};
        const auto rows_added = std::min(tick + 1, contributor_count);
        for (auto index = std::size_t{}; index != rows_added; ++index) {
            const auto removed = (tick >= 17 && index == 8) || (tick >= 18 && index == 16) ||
                                (tick >= 19 && index == 0);
            if (!removed)
                expected.emplace_back(1, static_cast<i64>(100 + index));
        }
        CHECK(observations[tick] == expected);
    }
}

TEST_CASE("left join refills computed fields after a keyed reference domain switch",
          "[feature:operator][feature:time-series-view]") {
    auto rows = std::vector<std::vector<std::pair<i64, std::optional<double>>>>{};
    const auto choose = node([](In<TS<bool>> select, In<REF<TSF<LeftRows>>> first,
                                In<REF<TSF<LeftRows>>> second, Out<REF<TSF<LeftRows>>> output) {
        output.copy(*select ? second : first);
    });
    const auto observe = node([&](In<TSF<JOIN_RESULT_SCHEMA>> joined, In<TS<i64>> tick, Out<TS<i64>> output) {
        const auto ids = joined.column("id").input<i64>();
        const auto bids = joined.column("bid").input<double>();
        auto current = std::vector<std::pair<i64, std::optional<double>>>{};
        joined.for_each_row([&](row_id_t id, std::size_t) { current.emplace_back(*ids.cell(id), bids.cell(id)); });
        std::ranges::sort(current);
        rows.push_back(std::move(current));
        output.set(*tick);
    });
    const auto inner = graph(
        "name"_n = "join_view_domain_switch",
        [&](wp<TS<bool>> select, wp<REF<TSF<LeftRows>>> first, wp<REF<TSF<LeftRows>>> second,
            wp<REF<TSF<RightRows>>> right, wp<TS<i64>> tick) {
            return observe(frame::join(choose(select, first, second), right,
                                       "on"_n = "group", "how"_n = "left"), tick);
        });
    const auto graph = [&](wp<TS<bool>> run, wp<TS<bool>> select, wp<TSF<LeftRows>> first,
                           wp<TSF<LeftRows>> second, wp<TSF<RightRows>> right, wp<TS<i64>> tick) {
        return nested(inner, run, select, first, second, right, tick);
    };

    static_cast<void>(run_graph(
        graph, std::array{true, true}, std::array{false, true},
        input<TSF<LeftRows>>({
            {{{"id", i64{1}}, {"group", i64{10}}, {"price", 4.0}},
             {{"id", i64{2}}, {"group", i64{20}}, {"price", 5.0}},
             {{"id", i64{3}}, {"group", i64{30}}, {"price", 6.0}}},
            literal::SKIP,
        }),
        input<TSF<LeftRows>>({
            {{{"id", i64{2}}, {"group", i64{20}}, {"price", 5.0}},
             {{"id", i64{4}}, {"group", i64{40}}, {"price", 7.0}},
             {{"id", i64{1}}, {"group", i64{10}}, {"price", 4.0}}},
            literal::SKIP,
        }),
        input<TSF<RightRows>>({
            {{{"group", i64{10}}, {"bid", 3.0}}, {{"group", i64{20}}, {"bid", 5.0}},
             {{"group", i64{30}}, {"bid", 6.0}}},
            literal::SKIP,
        }),
        std::array<i64, 2>{0, 1}));

    REQUIRE(rows.size() == 2);
    CHECK(rows[0] == std::vector<std::pair<i64, std::optional<double>>>{{1, 3.0}, {2, 5.0}, {3, 6.0}});
    CHECK(rows[1] == std::vector<std::pair<i64, std::optional<double>>>{{1, 3.0}, {2, 5.0}, {4, std::nullopt}});
}

TEST_CASE("inner join follows right reference retargets",
          "[feature:operator][feature:time-series-view][binding:reference-to-value]") {
    using Row = std::pair<i64, std::optional<double>>;
    auto observations = std::vector<std::vector<Row>>{};
    auto row_ids = std::vector<std::vector<row_id_t>>{};
    const auto choose = node([](In<TS<bool>> select, In<REF<TSF<RightRows>>> first,
                                In<REF<TSF<RightRows>>> second, Out<REF<TSF<RightRows>>> output) {
        output.copy(*select ? second : first);
    });
    const auto observe = node([&](In<TSF<JOIN_RESULT_SCHEMA>> joined, In<TS<i64>> tick,
                                  Out<TS<i64>> output) {
        const auto ids = joined.column("id").input<i64>();
        const auto bids = joined.column("bid").input<double>();
        auto current_rows = std::vector<Row>{};
        auto current_row_ids = std::vector<row_id_t>{};
        joined.for_each_row([&](row_id_t id, std::size_t) {
            current_rows.emplace_back(*ids.cell(id), bids.cell(id));
            current_row_ids.push_back(id);
        });
        auto computed_row_ids = std::vector<row_id_t>{};
        bids.for_each_row([&](row_id_t id, std::size_t) { computed_row_ids.push_back(id); });
        std::ranges::sort(current_rows);
        std::ranges::sort(current_row_ids);
        std::ranges::sort(computed_row_ids);
        observations.push_back(std::move(current_rows));
        row_ids.push_back(std::move(current_row_ids));
        CHECK(computed_row_ids == row_ids.back());
        output.set(*tick);
    });
    const auto inner = graph(
        "name"_n = "join_right_reference_switch",
        [&](wp<TS<bool>> select, wp<TSF<LeftRows>> left, wp<REF<TSF<RightRows>>> first,
            wp<REF<TSF<RightRows>>> second, wp<TS<i64>> tick) {
            return observe(frame::join(left, choose(select, first, second),
                                       "on"_n = "group", "how"_n = "inner"), tick);
        });
    const auto graph = [&](wp<TS<bool>> run, wp<TS<bool>> select, wp<TSF<LeftRows>> left,
                           wp<TSF<RightRows>> first, wp<TSF<RightRows>> second, wp<TS<i64>> tick) {
        return nested(inner, run, select, left, first, second, tick);
    };

    CHECK(run_graph(
              graph, std::array{true, true}, std::array{false, true},
              input<TSF<LeftRows>>({
                  {{{"id", i64{1}}, {"group", i64{10}}, {"price", 1.0}},
                   {{"id", i64{2}}, {"group", i64{20}}, {"price", 2.0}}},
                  literal::SKIP,
              }),
              input<TSF<RightRows>>({
                  {{{"group", i64{10}}, {"bid", 100.0}}},
                  literal::SKIP,
              }),
              input<TSF<RightRows>>({
                  {{{"group", i64{20}}, {"bid", 200.0}}},
                  literal::SKIP,
              }),
              std::array<i64, 2>{0, 1})
              .equals<i64>({0, 1}));
    REQUIRE(observations.size() == 2);
    REQUIRE(row_ids.size() == 2);
    CHECK(observations[0] == std::vector<Row>{{1, 100.0}});
    CHECK(observations[1] == std::vector<Row>{{2, 200.0}});
    CHECK(row_ids[0] == std::vector<row_id_t>{0});
    CHECK(row_ids[1] == std::vector<row_id_t>{1});
}

TEST_CASE("native fanout join remaps keys before matching changed tuples",
          "[feature:operator][feature:item-id-remapping][transition:update][join:left]") {
    using Pair = std::tuple<i64, std::optional<i64>, row_id_t>;
    auto rows = std::vector<std::vector<Pair>>{};
    auto remappings = std::vector<std::pair<row_id_t, row_id_t>>{};
    auto source_ids = std::vector<std::pair<i64, row_id_t>>{};
    const auto choose = node([](In<TS<bool>> select, In<REF<TSF<LeftRows>>> first,
                                In<REF<TSF<LeftRows>>> second, Out<REF<TSF<LeftRows>>> output) {
        output.copy(*select ? second : first);
    });
    const auto observe = node([&](In<TSF<LeftRows>> left, In<TSF<JOIN_RESULT_SCHEMA>> joined,
                                  In<TS<i64>> tick, Out<TS<i64>> output) {
        if (*tick == 1) {
            REQUIRE(left.has_row_id_remapping());
            left.for_each_row_id_remapping([&](row_id_t old_id, row_id_t new_id) {
                remappings.emplace_back(old_id, new_id);
            });
            const auto left_ids = left.column("id").input<i64>();
            left.for_each_row([&](row_id_t id, std::size_t) { source_ids.emplace_back(*left_ids.cell(id), id); });
        }
        const auto ids = joined.column("id").input<i64>();
        const auto right_ids = joined.column("id_right").input<i64>();
        auto current = std::vector<Pair>{};
        joined.for_each_row([&](row_id_t id, std::size_t) {
            current.emplace_back(*ids.cell(id), right_ids.cell(id), id);
        });
        std::ranges::sort(current, {}, [](const auto &row) {
            return std::pair{std::get<0>(row), std::get<1>(row)};
        });
        rows.push_back(std::move(current));
        output.set(*tick);
    });
    const auto inner = graph(
        "name"_n = "join_view_domain_switch",
        [&](wp<TS<bool>> select, wp<REF<TSF<LeftRows>>> first, wp<REF<TSF<LeftRows>>> second,
            wp<TSF<FanoutRightRows>> right, wp<TS<i64>> tick) {
            const auto selected = choose(select, first, second);
            return observe(selected,
                           frame::join(selected, right, "on"_n = "group", "how"_n = "left"), tick);
        });
    const auto graph = [&](wp<TS<bool>> run, wp<TS<bool>> select, wp<TSF<LeftRows>> first,
                           wp<TSF<LeftRows>> second, wp<TSF<FanoutRightRows>> right, wp<TS<i64>> tick) {
        return nested(inner, run, select, first, second, right, tick);
    };

    static_cast<void>(run_graph(
        graph, std::array{true, true}, std::array{false, true},
        input<TSF<LeftRows>>({
            {{{"id", i64{1}}, {"group", i64{10}}, {"price", 4.0}},
             {{"id", i64{2}}, {"group", i64{20}}, {"price", 5.0}},
             {{"id", i64{3}}, {"group", i64{40}}, {"price", 6.0}}},
            literal::SKIP,
        }),
        input<TSF<LeftRows>>({
            {{{"id", i64{2}}, {"group", i64{99}}, {"price", 5.0}},
             {{"id", i64{1}}, {"group", i64{30}}, {"price", 4.0}},
             {{"id", i64{3}}, {"group", i64{40}}, {"price", 6.0}}},
            literal::SKIP,
        }),
        input<TSF<FanoutRightRows>>({
            {{{"id", i64{101}}, {"group", i64{10}}, {"bid", 100.0}},
             {{"id", i64{102}}, {"group", i64{10}}, {"bid", 101.0}},
             {{"id", i64{103}}, {"group", i64{20}}, {"bid", 200.0}},
             {{"id", i64{104}}, {"group", i64{30}}, {"bid", 400.0}},
             {{"id", i64{105}}, {"group", i64{40}}, {"bid", 500.0}}},
            literal::SKIP,
        }),
        std::array<i64, 2>{0, 1}));

    REQUIRE(rows.size() == 2);
    CHECK(rows[0].size() == 4);
    CHECK(rows[1].size() == 3);
    const auto values = [](const std::vector<Pair> &rows) {
        auto result = std::vector<std::pair<i64, std::optional<i64>>>{};
        for (const auto &[left_id, right_id, row_id] : rows) {
            static_cast<void>(row_id);
            result.emplace_back(left_id, right_id);
        }
        return result;
    };
    CHECK(values(rows[0]) == std::vector<std::pair<i64, std::optional<i64>>>{{1, 101}, {1, 102}, {2, 103}, {3, 105}});
    CHECK(values(rows[1]) == std::vector<std::pair<i64, std::optional<i64>>>{{1, 104}, {2, std::nullopt}, {3, 105}});
    const auto unchanged_pair = std::ranges::find_if(rows[0], [](const Pair &row) {
        return std::get<0>(row) == 3 && std::get<1>(row) == std::optional<i64>{105};
    });
    REQUIRE(unchanged_pair != rows[0].end());
    const auto current_unchanged_pair = std::ranges::find_if(rows[1], [](const Pair &row) {
        return std::get<0>(row) == 3 && std::get<1>(row) == std::optional<i64>{105};
    });
    REQUIRE(current_unchanged_pair != rows[1].end());
    CHECK(std::get<2>(*current_unchanged_pair) == std::get<2>(*unchanged_pair));
    std::ranges::sort(remappings);
    CHECK(remappings == std::vector<std::pair<row_id_t, row_id_t>>{{0, 1}, {1, 0}});
    std::ranges::sort(source_ids);
    CHECK(source_ids == std::vector<std::pair<i64, row_id_t>>{{1, 1}, {2, 0}, {3, 2}});
}

TEST_CASE("native fanout join handles row ID reuse after removals",
          "[feature:operator][feature:item-id-remapping][transition:removal][join:left]") {
    using Pair = std::tuple<i64, std::optional<i64>, row_id_t>;
    auto rows = std::vector<std::vector<Pair>>{};
    auto remappings = std::vector<std::pair<row_id_t, row_id_t>>{};
    auto source_ids = std::vector<std::pair<i64, row_id_t>>{};
    const auto choose = node([](In<TS<bool>> select, In<REF<TSF<LeftRows>>> first,
                                In<REF<TSF<LeftRows>>> second, Out<REF<TSF<LeftRows>>> output) {
        output.copy(*select ? second : first);
    });
    const auto observe = node([&](In<TSF<LeftRows>> left, In<TSF<JOIN_RESULT_SCHEMA>> joined,
                                  In<TS<i64>> tick, Out<TS<i64>> output) {
        if (*tick == 1) {
            REQUIRE(left.has_row_id_remapping());
            left.for_each_row_id_remapping([&](row_id_t old_id, row_id_t new_id) {
                remappings.emplace_back(old_id, new_id);
            });
            const auto ids = left.column("id").input<i64>();
            left.for_each_row([&](row_id_t id, std::size_t) { source_ids.emplace_back(*ids.cell(id), id); });
        }
        const auto ids = joined.column("id").input<i64>();
        const auto right_ids = joined.column("id_right").input<i64>();
        auto current = std::vector<Pair>{};
        joined.for_each_row([&](row_id_t id, std::size_t) {
            current.emplace_back(*ids.cell(id), right_ids.cell(id), id);
        });
        std::ranges::sort(current, {}, [](const auto &row) {
            return std::pair{std::get<0>(row), std::get<1>(row)};
        });
        rows.push_back(std::move(current));
        output.set(*tick);
    });
    const auto inner = graph(
        "name"_n = "join_view_domain_switch",
        [&](wp<TS<bool>> select, wp<REF<TSF<LeftRows>>> first, wp<REF<TSF<LeftRows>>> second,
            wp<TSF<FanoutRightRows>> right, wp<TS<i64>> tick) {
            const auto selected = choose(select, first, second);
            return observe(selected,
                           frame::join(selected, right, "on"_n = "group", "how"_n = "left"), tick);
        });
    const auto graph = [&](wp<TS<bool>> run, wp<TS<bool>> select, wp<TSF<LeftRows>> first,
                           wp<TSF<LeftRows>> second, wp<TSF<FanoutRightRows>> right, wp<TS<i64>> tick) {
        return nested(inner, run, select, first, second, right, tick);
    };

    static_cast<void>(run_graph(
        graph, std::array{true, true}, std::array{false, true},
        input<TSF<LeftRows>>({
            {{{"id", i64{1}}, {"group", i64{10}}, {"price", 4.0}},
             {{"id", i64{2}}, {"group", i64{20}}, {"price", 5.0}},
             {{"id", i64{3}}, {"group", i64{30}}, {"price", 6.0}}},
        }),
        input<TSF<LeftRows>>({
            {{{"id", i64{2}}, {"group", i64{20}}, {"price", 5.0}},
             {{"id", i64{4}}, {"group", i64{40}}, {"price", 7.0}},
             {{"id", i64{1}}, {"group", i64{10}}, {"price", 4.0}}},
        }),
        input<TSF<FanoutRightRows>>({
            {{{"id", i64{101}}, {"group", i64{10}}, {"bid", 100.0}},
             {{"id", i64{102}}, {"group", i64{10}}, {"bid", 101.0}},
             {{"id", i64{103}}, {"group", i64{20}}, {"bid", 200.0}},
             {{"id", i64{104}}, {"group", i64{40}}, {"bid", 400.0}}},
        }),
        std::array<i64, 2>{0, 1}));

    REQUIRE(rows.size() == 2);
    CHECK(rows[0].size() == 4);
    CHECK(rows[1].size() == 4);
    const auto values = [](const std::vector<Pair> &rows) {
        auto result = std::vector<std::pair<i64, std::optional<i64>>>{};
        for (const auto &[left_id, right_id, row_id] : rows) {
            static_cast<void>(row_id);
            result.emplace_back(left_id, right_id);
        }
        return result;
    };
    CHECK(values(rows[0]) ==
          std::vector<std::pair<i64, std::optional<i64>>>{{1, 101}, {1, 102}, {2, 103}, {3, std::nullopt}});
    CHECK(values(rows[1]) == std::vector<std::pair<i64, std::optional<i64>>>{{1, 101}, {1, 102}, {2, 103}, {4, 104}});
    for (const auto expected : {std::pair{i64{1}, i64{101}}, std::pair{i64{1}, i64{102}},
                                std::pair{i64{2}, i64{103}}}) {
        const auto find_row = [&](const std::vector<Pair> &snapshot) {
            return std::ranges::find_if(snapshot, [&](const Pair &row) {
                return std::get<0>(row) == expected.first && std::get<1>(row) == expected.second;
            });
        };
        const auto before = find_row(rows[0]);
        const auto after = find_row(rows[1]);
        REQUIRE(before != rows[0].end());
        REQUIRE(after != rows[1].end());
        CHECK(std::get<2>(*after) == std::get<2>(*before));
    }
    std::ranges::sort(remappings);
    CHECK(remappings == std::vector<std::pair<row_id_t, row_id_t>>{{0, 2}, {1, 0}});
    std::ranges::sort(source_ids);
    CHECK(source_ids == std::vector<std::pair<i64, row_id_t>>{{1, 2}, {2, 0}, {4, 1}});
}

TEST_CASE("native frame gather scatters repeated nullable cells across row maps",
          "[feature:frame][feature:operator][scalar:boolean][scalar:string][scalar:symbol]") {
    const auto copy = node([](In<TSF<GatherRows>> input,
                              Out<TSF<GatherCopyRows>, computed<"copy_text">> output) {
        static_cast<void>(output.bind(input));
        if (!input.valid())
            return;
        const auto text = input.column("text").input<string>();
        output.for_each_added(
            [&](row_id_t id) { output.template set<"copy_text", string>(id, text.cell(id)); });
    });
    const auto inspect = node([](In<TSF<JOIN_RESULT_SCHEMA>> source, In<TS<i64>> tick, Out<TS<i64>> output) {
        const auto storage = source.extension_descriptor();
        const auto flag_index = storage.field_index(util::symbol{"flag"});
        const auto text_index = storage.field_index(util::symbol{"text"});
        const auto code_index = storage.field_index(util::symbol{"code"});
        const auto copy_text_index = storage.field_index(util::symbol{"copy_text"});
        const auto borrowed_rows = storage.column(text_index).physical_rows;
        const auto computed_rows = storage.column(copy_text_index).physical_rows;
        CHECK(borrowed_rows != computed_rows);

        auto keys = std::vector<std::pair<i64, row_id_t>>{};
        const auto key_column = source.column("id").input<i64>();
        source.for_each_row([&](row_id_t id, std::size_t) { keys.emplace_back(*key_column.cell(id), id); });
        std::ranges::sort(keys);
        REQUIRE(keys.size() >= 2);

        auto different_slots = false;
        for (const auto &[key, id] : keys) {
            static_cast<void>(key);
            if (borrowed_rows->slot_of(id) != computed_rows->slot_of(id))
                different_slots = true;
        }
        if (*tick == 0)
            CHECK(different_slots);

        const auto source_rows = std::array<row_id_t, 4>{keys.front().second, keys.back().second,
                                                        keys.front().second, no_row};
        const auto all_positions = std::array<std::size_t, 4>{0, 1, 2, 3};
        const auto flag_positions = std::array<std::size_t, 2>{1, 3};
        const auto text_positions = std::array<std::size_t, 3>{0, 1, 3};
        auto flag_values = std::array<std::uint8_t, 1>{};
        auto flag_validity = std::array<std::uint8_t, 1>{};
        auto text_values = std::array<cell_stored_t<string>, 4>{};
        auto text_validity = std::array<std::uint8_t, 1>{};
        auto code_values = std::array<cell_stored_t<symbol>, 4>{};
        auto code_validity = std::array<std::uint8_t, 1>{};
        auto copy_text_values = std::array<cell_stored_t<string>, 4>{};
        auto copy_text_validity = std::array<std::uint8_t, 1>{};
        const auto selections = std::array{
            FrameColumnGather{flag_index, flag_positions, std::as_writable_bytes(std::span{flag_values}),
                              flag_validity},
            FrameColumnGather{text_index, text_positions, std::as_writable_bytes(std::span{text_values}),
                              text_validity},
            FrameColumnGather{code_index, all_positions, std::as_writable_bytes(std::span{code_values}),
                              code_validity},
            FrameColumnGather{copy_text_index, all_positions,
                              std::as_writable_bytes(std::span{copy_text_values}), copy_text_validity},
        };

        const auto input = source.input_data();
        static_cast<const FrameSeriesRuntimeType &>(input.runtime_type())
            .gather(input.data(), source_rows, selections, *std::pmr::get_default_resource());

        const auto flags = ColumnBatch<bool>{
            0, source_rows.size(), flag_values.data(), 0, ColumnBatchValidity::from_bitmap(flag_validity.data(), 0)};
        const auto texts = ColumnBatch<string>{
            0, source_rows.size(), text_values.data(), 0, ColumnBatchValidity::from_bitmap(text_validity.data(), 0)};
        const auto codes = ColumnBatch<symbol>{
            0, source_rows.size(), code_values.data(), 0, ColumnBatchValidity::from_bitmap(code_validity.data(), 0)};
        const auto copied_texts = ColumnBatch<string>{0, source_rows.size(), copy_text_values.data(), 0,
                                                      ColumnBatchValidity::from_bitmap(copy_text_validity.data(), 0)};

        CHECK_FALSE(flags.is_valid(0));
        REQUIRE(flags.is_valid(1));
        CHECK(flags.value_at(1) == (keys.back().first == 2));
        CHECK_FALSE(flags.is_valid(2));
        CHECK_FALSE(flags.is_valid(3));
        CHECK_FALSE(texts.is_valid(0));
        REQUIRE(texts.is_valid(1));
        CHECK(texts.value_at(1) == (keys.back().first == 2 ? "two" : "three"));
        CHECK_FALSE(texts.is_valid(3));
        REQUIRE(codes.is_valid(0));
        CHECK(codes.value_at(0) == symbol{"one"});
        REQUIRE(codes.is_valid(1));
        CHECK(codes.value_at(1) == (keys.back().first == 2 ? symbol{"two"} : symbol{"three"}));
        REQUIRE(codes.is_valid(2));
        CHECK(codes.value_at(2) == symbol{"one"});
        CHECK_FALSE(codes.is_valid(3));
        CHECK_FALSE(copied_texts.is_valid(0));
        REQUIRE(copied_texts.is_valid(1));
        CHECK(copied_texts.value_at(1) == (keys.back().first == 2 ? "two" : "three"));
        CHECK_FALSE(copied_texts.is_valid(2));
        CHECK_FALSE(copied_texts.is_valid(3));
        output.set(*tick);
    });
    const auto graph = [&](wp<TSF<GatherRows>> source, wp<TS<i64>> tick) {
        const auto filtered = frame::filter(source, col("id") > i64{0});
        return inspect(copy(filtered), tick);
    };

    const auto result = run_graph(
        graph, input<TSF<GatherRows>>({
                   {{{"id", i64{0}}, {"flag", false}, {"text", "zero"}},
                    {{"id", i64{1}}, {"code", symbol{"one"}}},
                    {{"id", i64{2}}, {"flag", true}, {"text", "two"}, {"code", symbol{"two"}}}},
                   {literal::REMOVE({{"id", i64{0}}})},
                   {{{"id", i64{3}}, {"flag", false}, {"text", "three"}, {"code", symbol{"three"}}}},
               }),
        std::array<i64, 3>{0, 1, 2});
    CHECK(result.equals<i64>({0, 1, 2}));
}

TEST_CASE("join releases remap storage after an injected allocation failure",
          "[feature:operator][transition:item-id-remapping][failure]") {
    auto remapping_observations = std::vector<std::pair<bool, bool>>{};
    const auto first_source = queue<TSF<RemappingRows>>(start = [](Queue) {}, mode = QueueMode::standard);
    const auto second_source = queue<TSF<RemappingRows>>(start = [](Queue) {}, mode = QueueMode::standard);
    const auto run_source = queue<TS<bool>>(start = [](Queue) {}, mode = QueueMode::standard);
    const auto select_source = queue<TS<i64>>(start = [](Queue) {}, mode = QueueMode::standard);
    const auto choose = node([](In<TS<i64>> select, In<REF<TSF<RemappingRows>>> first,
                                In<REF<TSF<RemappingRows>>> second, Out<REF<TSF<RemappingRows>>> output) {
        output.copy(*select != 0 ? second : first);
    });
    const auto observe = node([&](In<TSF<RemappingRows>> input, In<TS<i64>> select) {
        remapping_observations.emplace_back(*select != 0, input.has_row_id_remapping());
    });
    const auto consume = node([](In<TSF<JOIN_RESULT_SCHEMA>>) {});
    const auto inner = graph(
        "name"_n = "join_allocation_failure_on_reference_remap",
        [&](wp<TS<i64>> select, wp<REF<TSF<RemappingRows>>> first,
            wp<REF<TSF<RemappingRows>>> second) {
            const auto selected = choose(select, first, second);
            observe(selected, select);
            consume(frame::join(selected, selected, "on"_n = "group", "how"_n = "inner"));
            return select;
        });

    auto wiring = GraphWiring{};
    WiringPoint first_output;
    WiringPoint second_output;
    WiringPoint run_output;
    WiringPoint select_output;
    {
        const auto context = WiringContext{wiring};
        first_output = first_source();
        second_output = second_source();
        run_output = run_source();
        select_output = select_source();
        static_cast<void>(nested(inner, run_output, select_output, first_output, second_output));
    }
    wiring.finalize();
    const auto first_target = wiring.output_node_index(first_output);
    const auto second_target = wiring.output_node_index(second_output);
    const auto run_target = wiring.output_node_index(run_output);
    const auto select_target = wiring.output_node_index(select_output);
    const auto compiled = CompiledGraph{wiring};
    const auto time = [](i64 microseconds) { return MIN_DT + std::chrono::microseconds{microseconds}; };

    auto saw_failure = false;
    auto completed_update = false;
    for (auto fail_after = std::size_t{}; fail_after != 128 && !completed_update; ++fail_after) {
        remapping_observations.clear();
        auto resource = FailAfterResource{};
        {
            auto global_state = GlobalState{};
            auto runtime = RuntimeGraph{compiled, allocator{resource}, global_state};
            runtime.start(time(1));
            {
                auto first_queue = runtime.make_queue(first_target);
                auto second_queue = runtime.make_queue(second_target);
                auto run_queue = runtime.make_queue(run_target);
                auto select_queue = runtime.make_queue(select_target);
                REQUIRE(first_queue.write(literal::TimeSeriesLiteral{
                    {{"id", i64{1}}, {"group", i64{10}}, {"value", 1.0}},
                    {{"id", i64{2}}, {"group", i64{20}}, {"value", 2.0}},
                    {{"id", i64{3}}, {"group", i64{30}}, {"value", 3.0}}}));
                REQUIRE(second_queue.write(literal::TimeSeriesLiteral{
                    {{"id", i64{2}}, {"group", i64{20}}, {"value", 2.0}},
                    {{"id", i64{1}}, {"group", i64{10}}, {"value", 1.0}},
                    {{"id", i64{3}}, {"group", i64{30}}, {"value", 3.0}}}));
                REQUIRE(run_queue.write(literal::TimeSeriesLiteral(true)));
                REQUIRE(select_queue.write(literal::TimeSeriesLiteral(i64{0})));
                runtime.evaluate(time(2));
                REQUIRE(run_queue.write(literal::TimeSeriesLiteral(true)));
                REQUIRE(select_queue.write(literal::TimeSeriesLiteral(i64{1})));

                resource.fail_after(fail_after);
                try {
                    runtime.evaluate(time(3));
                    completed_update = true;
                } catch (const std::bad_alloc &) {
                    saw_failure = true;
                }
                resource.allow_allocations();
                runtime.stop();
            }
        }
        CHECK(resource.allocations == resource.deallocations);
        CHECK(resource.outstanding_bytes == 0);
    }

    CHECK(saw_failure);
    CHECK(completed_update);
    REQUIRE(remapping_observations.size() >= 2);
    CHECK(remapping_observations[0] == std::pair{false, false});
    CHECK(remapping_observations[1] == std::pair{true, true});
}

} // namespace
