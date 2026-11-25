#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_exception.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <hg/frame/frame.hpp>
#include <hg/library.hpp>
#include <hg/run_graph.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <iterator>
#include <limits>
#include <memory_resource>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#include <unordered_map>
#include <unordered_set>

namespace {

using namespace hg;
using namespace hg::frame;
using namespace hg::literals;

template <template <typename, auto...> typename Field> struct Quotes {
    Field<symbol> venue;
    Field<i64> size;
};

struct QuoteSource {
    In<TS<i64>> tick;
    Out<TSF<Quotes>> output;

    void evaluate() const {
        if (*tick == 0)
            output.clear();
        if (*tick == 1)
            output.add(Row<Quotes>{.venue = symbol{"X"}, .size = 5});
    }
};

TEST_CASE("group_by builds aggregation wiring through its method and operator APIs",
          "[feature:operator][schema:unnamed][declaration:runtime]") {
    auto wiring = GraphWiring{};
    const auto context = WiringContext{wiring};
    const auto empty_source = node([](Out<TSF<Quotes>>) {});
    const auto quotes = empty_source();
    const auto grouped = frame::group_by(quotes, "venue");
    const auto sum = operators::sum_(col("size"));
    const auto result = grouped.agg("total"_n = sum);
    const auto &type = static_cast<const FrameSeriesType &>(result.type());
    const auto &schema = static_cast<const Schema &>(type.schema_type());
    REQUIRE(schema.field_count() == 2);
    CHECK(schema.field(0).name == symbol{"venue"});
    CHECK(schema.field(0).type == &cpp_scalar_type<symbol>());
    CHECK(schema.field(1).name == symbol{"total"});
    CHECK(schema.field(1).type == &cpp_scalar_type<i64>());
    const auto *key = schema.metadata().find("hg.frame.key");
    REQUIRE(key != nullptr);
    const auto names = Scalar<List<string>>::from(key->runtime_type(), key->data());
    REQUIRE(names.size() == 1);
    CHECK(names[0].value() == "venue");
    const auto direct = operators::agg(grouped, "total"_n = sum);
    CHECK(&direct.type() == &result.type());
}

TEST_CASE("group_by runs aggregation wiring", "[feature:operator]") {
    const auto source = node<QuoteSource>();
    const auto observe = node([](In<TSF<RESULT>> method_result, In<TSF<RESULT>> operator_result,
                                 In<TS<i64>> tick, Out<TS<i64>> output) {
        static_cast<void>(method_result);
        static_cast<void>(operator_result);
        output.set(*tick);
    });

    const auto graph = [&](wp<TS<i64>> tick) {
        const auto quotes = source(tick);
        const auto grouped = frame::group_by(quotes, "venue");
        const auto sum = operators::sum_(col("size"));
        const auto method_result = grouped.agg("total"_n = sum);
        const auto operator_result = operators::agg(grouped, "total"_n = sum).as<TSF<RESULT>>();
        return observe(method_result, operator_result, tick);
    };

    CHECK(run_graph(graph, std::array<i64, 2>{0, 1}).equals<i64>({0, 1}));
}

template <template <typename, auto...> typename Field> struct Trades {
    Field<i64> id;
    Field<symbol> venue;
    Field<i64> size;
    Field<double> price;
    Field<string> note;

    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

template <template <typename, auto...> typename Field> struct TemporalTrades {
    Field<i64> id;
    Field<date_t> day;
    Field<date_t> expiry;
    Field<date_time_t> timestamp;

    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

TEST_CASE("grouped sums apply additions, updates, group changes, and removals",
          "[feature:operator][transition:addition][transition:update][transition:removal]"
          "[schema:unnamed][declaration:runtime]") {
    const auto graph = [](wp<TSF<SCHEMA>> trades) {
        return frame::group_by(trades, "venue").agg("total"_n = operators::sum_(col("size")));
    };
    const auto updates = input<TSF<Trades>>({
        literal::TimeSeriesLiteral{},
        {{{"id", i64{1}}, {"venue", symbol{"X"}}, {"size", i64{5}}},
         {{"id", i64{2}}, {"venue", symbol{"X"}}, {"size", i64{7}}},
         {{"id", i64{3}}, {"venue", symbol{"Y"}}, {"size", NULL_VALUE}}},
        {{{"id", i64{1}}, {"size", i64{8}}}},
        {{{"id", i64{2}}, {"venue", symbol{"Y"}}}},
        {literal::REMOVE({{"id", i64{1}}})},
        {{{"id", i64{2}}, {"size", NULL_VALUE}}},
        {literal::REMOVE({{"id", i64{2}}})},
        {literal::REMOVE({{"id", i64{3}}})},
        literal::INVALID,
        {{{"id", i64{4}}, {"venue", symbol{"X"}}, {"size", i64{9}}}},
        {{{"id", i64{4}}, {"note", "ignored"}}},
    });
    CHECK(run_graph(graph, updates).equals({
        {},
        {{{"venue", symbol{"X"}}, {"total", i64{12}}}, {{"venue", symbol{"Y"}}, {"total", i64{0}}}},
        {{{"venue", symbol{"X"}}, {"total", i64{15}}}},
        {{{"venue", symbol{"X"}}, {"total", i64{8}}}, {{"venue", symbol{"Y"}}, {"total", i64{7}}}},
        {literal::REMOVE({{"venue", symbol{"X"}}})},
        {{{"venue", symbol{"Y"}}, {"total", i64{0}}}},
        {{{"venue", symbol{"Y"}}, {"total", i64{0}}}},
        {literal::REMOVE({{"venue", symbol{"Y"}}})},
        literal::INVALID,
        {{{"venue", symbol{"X"}}, {"total", i64{9}}}},
        literal::SKIP,
    }));
}

TEST_CASE("grouped row and non-null counts use the aggregation interface",
          "[feature:operator][feature:group-by][transition:update][transition:removal]") {
    const auto graph = [](wp<TSF<Trades>> trades) {
        return frame::group_by(trades, "venue").agg(
            "rows"_n = operators::len_(col("size")),
            "valid_sizes"_n = frame::count_non_null(col("size")),
            "valid_notes"_n = frame::count_non_null(col("note")));
    };
    const auto updates = input<TSF<Trades>>({
        {{{"id", i64{1}}, {"venue", symbol{"X"}}, {"size", i64{4}}, {"note", "first"}},
         {{"id", i64{2}}, {"venue", symbol{"X"}}, {"size", NULL_VALUE}, {"note", NULL_VALUE}}},
        {{{"id", i64{2}}, {"size", i64{6}}, {"note", "second"}}},
        {literal::REMOVE({{"id", i64{1}}})},
    });
    CHECK(run_graph(graph, updates).equals({
        {{{"venue", symbol{"X"}}, {"rows", i64{2}}, {"valid_sizes", i64{1}}, {"valid_notes", i64{1}}}},
        {{{"venue", symbol{"X"}}, {"rows", i64{2}}, {"valid_sizes", i64{2}}, {"valid_notes", i64{2}}}},
        {{{"venue", symbol{"X"}}, {"rows", i64{1}}, {"valid_sizes", i64{1}}, {"valid_notes", i64{1}}}},
    }));
}

TEST_CASE("grouped numeric reductions update incrementally and ignore null cells",
          "[feature:operator][feature:group-by][transition:update][transition:removal]") {
    const auto graph = [](wp<TSF<Trades>> trades) {
        return frame::group_by(trades, "venue").agg(
            "rows"_n = operators::len_(col("size")),
            "mean"_n = operators::mean(col("size")),
            "minimum"_n = operators::min_(col("size")),
            "maximum"_n = operators::max_(col("size")),
            "low_price"_n = operators::min_(col("price")),
            "high_price"_n = operators::max_(col("price")));
    };
    const auto updates = input<TSF<Trades>>({
        {{{"id", i64{1}}, {"venue", symbol{"X"}}, {"size", i64{4}}, {"price", 1.0}},
         {{"id", i64{2}}, {"venue", symbol{"X"}}, {"size", NULL_VALUE}, {"price", 3.0}},
         {{"id", i64{3}}, {"venue", symbol{"Y"}}, {"size", NULL_VALUE}, {"price", NULL_VALUE}}},
        {{{"id", i64{2}}, {"size", i64{6}}}},
        {{{"id", i64{3}}, {"venue", symbol{"X"}}, {"size", i64{8}}, {"price", 2.0}}},
        {literal::REMOVE({{"id", i64{1}}})},
    });
    const auto result = run_graph(graph, updates);
    CHECK(result.equals({
        {{{"venue", symbol{"X"}}, {"rows", i64{2}}, {"mean", 4.0}, {"minimum", i64{4}},
          {"maximum", i64{4}}, {"low_price", 1.0}, {"high_price", 3.0}},
         {{"venue", symbol{"Y"}}, {"rows", i64{1}}, {"mean", NULL_VALUE}, {"minimum", NULL_VALUE},
          {"maximum", NULL_VALUE}, {"low_price", NULL_VALUE}, {"high_price", NULL_VALUE}}},
        {{{"venue", symbol{"X"}}, {"rows", i64{2}}, {"mean", 5.0}, {"minimum", i64{4}},
          {"maximum", i64{6}}}},
        {literal::REMOVE({{"venue", symbol{"Y"}}}),
         {{"venue", symbol{"X"}}, {"rows", i64{3}}, {"mean", 6.0}, {"minimum", i64{4}},
          {"maximum", i64{8}}, {"low_price", 1.0}, {"high_price", 3.0}}},
        {{{"venue", symbol{"X"}}, {"rows", i64{2}}, {"mean", 7.0}, {"minimum", i64{6}},
          {"maximum", i64{8}}, {"low_price", 2.0}, {"high_price", 3.0}}},
    }));
    CHECK(result.equals({
        {{{"venue", symbol{"X"}}, {"rows", i64{2}}, {"mean", 4.0}, {"minimum", i64{4}},
          {"maximum", i64{4}}, {"low_price", 1.0}, {"high_price", 3.0}},
         {{"venue", symbol{"Y"}}, {"rows", i64{1}}, {"mean", NULL_VALUE}, {"minimum", NULL_VALUE},
          {"maximum", NULL_VALUE}, {"low_price", NULL_VALUE}, {"high_price", NULL_VALUE}}},
        {{{"venue", symbol{"X"}}, {"rows", i64{2}}, {"mean", 5.0}, {"minimum", i64{4}},
          {"maximum", i64{6}}}},
        {{{"venue", symbol{"X"}}, {"rows", i64{3}}, {"mean", 6.0}, {"minimum", i64{4}},
          {"maximum", i64{8}}, {"low_price", 1.0}, {"high_price", 3.0}},
         literal::REMOVE({{"venue", symbol{"Y"}}})},
        {{{"venue", symbol{"X"}}, {"rows", i64{2}}, {"mean", 7.0}, {"minimum", i64{6}},
          {"maximum", i64{8}}, {"low_price", 2.0}, {"high_price", 3.0}}},
    }));
}

TEST_CASE("temporal grouping and extrema handle nulls, updates, and removals",
          "[feature:operator][feature:group-by][scalar:date][scalar:evaluation-time]"
          "[transition:update][transition:removal]") {
    const auto graph = [](wp<TSF<TemporalTrades>> trades) {
        return frame::group_by(trades, "day").agg(
            "rows"_n = operators::len_(col("timestamp")),
            "valid_times"_n = frame::count_non_null(col("timestamp")),
            "first_expiry"_n = operators::min_(col("expiry")),
            "last_expiry"_n = operators::max_(col("expiry")),
            "first_time"_n = operators::min_(col("timestamp")),
            "last_time"_n = operators::max_(col("timestamp")));
    };
    const auto first_day = date_t{} - std::chrono::days{1};
    const auto second_day = date_t{} + std::chrono::days{20'000};
    const auto first_timestamp = date_time_t{std::chrono::microseconds{-1}};
    const auto second_timestamp = date_time_t{std::chrono::microseconds{123}};
    const auto updates = input<TSF<TemporalTrades>>({
        literal::TimeSeriesLiteral{},
        {{{"id", i64{1}}, {"day", first_day}, {"expiry", date_t{} + std::chrono::days{10}},
          {"timestamp", first_timestamp}},
         {{"id", i64{2}}, {"day", first_day}, {"expiry", date_t{} + std::chrono::days{5}},
          {"timestamp", NULL_VALUE}},
         {{"id", i64{3}}, {"day", second_day}, {"expiry", date_t{} + std::chrono::days{30}},
          {"timestamp", NULL_VALUE}}},
        {{{"id", i64{2}}, {"expiry", date_t{} + std::chrono::days{20}}, {"timestamp", second_timestamp}}},
        {literal::REMOVE({{"id", i64{1}}})},
        {literal::REMOVE({{"id", i64{2}}})},
    });

    CHECK(run_graph(graph, updates).equals({
        literal::TimeSeriesLiteral{},
        {{{"day", first_day}, {"rows", i64{2}}, {"valid_times", i64{1}},
          {"first_expiry", date_t{} + std::chrono::days{5}}, {"last_expiry", date_t{} + std::chrono::days{10}},
          {"first_time", first_timestamp}, {"last_time", first_timestamp}},
         {{"day", second_day}, {"rows", i64{1}}, {"valid_times", i64{0}},
          {"first_expiry", date_t{} + std::chrono::days{30}}, {"last_expiry", date_t{} + std::chrono::days{30}},
          {"first_time", NULL_VALUE}, {"last_time", NULL_VALUE}}},
        {{{"day", first_day}, {"rows", i64{2}}, {"valid_times", i64{2}},
          {"first_expiry", date_t{} + std::chrono::days{10}}, {"last_expiry", date_t{} + std::chrono::days{20}},
          {"first_time", first_timestamp}, {"last_time", second_timestamp}}},
        {{{"day", first_day}, {"rows", i64{1}}, {"valid_times", i64{1}},
          {"first_expiry", date_t{} + std::chrono::days{20}}, {"last_expiry", date_t{} + std::chrono::days{20}},
          {"first_time", second_timestamp}, {"last_time", second_timestamp}}},
        {literal::REMOVE({{"day", first_day}})},
    }));
}

TEST_CASE("grouped integer means retain cancellation and reset after the last valid contribution",
          "[feature:operator][feature:group-by][transition:update][transition:removal][feature:state]") {
    const auto maximum = std::numeric_limits<i64>::max();
    const auto graph = [](wp<TSF<Trades>> trades) {
        return frame::group_by(trades, "venue").agg("average"_n = operators::mean(col("size")));
    };
    const auto updates = input<TSF<Trades>>({
        {{{"id", i64{1}}, {"venue", symbol{"X"}}, {"size", maximum}},
         {{"id", i64{2}}, {"venue", symbol{"X"}}, {"size", i64{1}}},
         {{"id", i64{3}}, {"venue", symbol{"X"}}, {"size", -maximum}}},
        {{{"id", i64{2}}, {"size", NULL_VALUE}}},
        {{{"id", i64{2}}, {"size", i64{1}}}},
        {{{"id", i64{1}}, {"size", NULL_VALUE}},
         {{"id", i64{2}}, {"size", NULL_VALUE}},
         {{"id", i64{3}}, {"size", NULL_VALUE}}},
        {{{"id", i64{1}}, {"size", maximum}}, {{"id", i64{2}}, {"size", maximum}}},
    });

    CHECK(run_graph(graph, updates).equals({
        {{{"venue", symbol{"X"}}, {"average", 1.0 / 3.0}}},
        {{{"venue", symbol{"X"}}, {"average", 0.0}}},
        {{{"venue", symbol{"X"}}, {"average", 1.0 / 3.0}}},
        {{{"venue", symbol{"X"}}, {"average", NULL_VALUE}}},
        {{{"venue", symbol{"X"}}, {"average", static_cast<double>(maximum)}}},
    }));
}

TEST_CASE("grouped floating extrema ignore NaN ordering and retain NaN-only results",
          "[feature:operator][feature:group-by][scalar:floating-point][transition:update][transition:removal]") {
    const auto updates = input<TSF<Trades>>({
        {{{"id", i64{1}}, {"venue", symbol{"X"}}, {"price", std::numeric_limits<double>::infinity()}},
         {{"id", i64{2}}, {"venue", symbol{"X"}}, {"price", std::numeric_limits<double>::quiet_NaN()}},
         {{"id", i64{3}}, {"venue", symbol{"X"}}, {"price", -std::numeric_limits<double>::infinity()}},
         {{"id", i64{4}}, {"venue", symbol{"Y"}}, {"price", std::numeric_limits<double>::quiet_NaN()}}},
        {{{"id", i64{3}}, {"price", 4.0}}},
        {{{"id", i64{1}}, {"price", std::numeric_limits<double>::quiet_NaN()}}},
        {literal::REMOVE({{"id", i64{3}}})},
        {{{"id", i64{4}}, {"price", std::numeric_limits<double>::infinity()}}},
    });
    auto snapshots = std::vector<std::array<std::optional<double>, 4>>{};
    const auto observe = node([&](In<TSF<RESULT>> result, In<TS<i64>> tick, Out<TS<i64>> output) {
        auto values = std::array<std::optional<double>, 4>{};
        const auto venues = result.column("venue").input<symbol>();
        const auto minimum = result.column("minimum").input<double>();
        const auto maximum = result.column("maximum").input<double>();
        result.for_each_row([&](row_id_t id, std::size_t) {
            const auto offset = *venues.cell(id) == symbol{"X"} ? std::size_t{} : std::size_t{2};
            values[offset] = *minimum.cell(id);
            values[offset + 1] = *maximum.cell(id);
        });
        snapshots.push_back(values);
        output.set(*tick);
    });
    const auto graph = [&](wp<TSF<Trades>> source, wp<TS<i64>> tick) {
        const auto grouped = frame::group_by(source, "venue").agg(
            "minimum"_n = operators::min_(col("price")),
            "maximum"_n = operators::max_(col("price")));
        return observe(grouped, tick);
    };

    CHECK(run_graph(graph, updates, std::array<i64, 5>{0, 1, 2, 3, 4}).equals<i64>({0, 1, 2, 3, 4}));
    REQUIRE(snapshots.size() == 5);
    CHECK(*snapshots[0][0] == -std::numeric_limits<double>::infinity());
    CHECK(*snapshots[0][1] == std::numeric_limits<double>::infinity());
    CHECK(std::isnan(*snapshots[0][2]));
    CHECK(std::isnan(*snapshots[0][3]));
    CHECK(*snapshots[1][0] == 4.0);
    CHECK(*snapshots[1][1] == std::numeric_limits<double>::infinity());
    CHECK(std::isnan(*snapshots[1][2]));
    CHECK(*snapshots[2][0] == 4.0);
    CHECK(*snapshots[2][1] == 4.0);
    CHECK(std::isnan(*snapshots[3][0]));
    CHECK(std::isnan(*snapshots[3][1]));
    CHECK(*snapshots[4][2] == std::numeric_limits<double>::infinity());
    CHECK(*snapshots[4][3] == std::numeric_limits<double>::infinity());
}

template <template <typename, auto...> typename Field> struct HeapRows {
    Field<symbol> venue;
    Field<i64> size;
};

class AggregationMemoryResource final : public std::pmr::memory_resource {
  public:
    std::size_t allocated_bytes() const noexcept { return allocated_bytes_; }
    std::size_t deallocated_bytes() const noexcept { return deallocated_bytes_; }
    std::size_t retained_bytes() const noexcept { return retained_bytes_; }

  private:
    void *do_allocate(std::size_t bytes, std::size_t alignment) override {
        auto *storage = std::pmr::new_delete_resource()->allocate(bytes, alignment);
        allocated_bytes_ += bytes;
        retained_bytes_ += bytes;
        return storage;
    }

    void do_deallocate(void *storage, std::size_t bytes, std::size_t alignment) override {
        std::pmr::new_delete_resource()->deallocate(storage, bytes, alignment);
        deallocated_bytes_ += bytes;
        retained_bytes_ -= bytes;
    }

    bool do_is_equal(const std::pmr::memory_resource &other) const noexcept override { return this == &other; }

    std::size_t allocated_bytes_{};
    std::size_t deallocated_bytes_{};
    std::size_t retained_bytes_{};
};

TEST_CASE("numeric and count aggregation batches preserve sparse contribution lifetimes",
          "[feature:operator][scalar:integer][scalar:floating-point][feature:state]"
          "[transition:addition][transition:update][transition:removal][transition:resurrection]") {
    const auto verify = []<typename ARG>() {
        auto memory = AggregationMemoryResource{};
        const auto *sum_kernel = sum_aggregation_kernels().find(cpp_scalar_type<ARG>());
        auto input = sum_kernel->create_input(AggregationInputRetention::values, allocator{memory});
        auto sum = sum_kernel->create(allocator{memory}, input.get());
        auto mean = mean_aggregation_kernels().find(cpp_scalar_type<ARG>())->create(allocator{memory}, input.get());
        auto count = count_non_null_aggregation_kernels().find(cpp_scalar_type<ARG>())->create(allocator{memory},
                                                                                             input.get());
        const auto *count_kernel = count_non_null_aggregation_kernels().find(cpp_scalar_type<ARG>());
        auto validity_input = count_kernel->create_input(AggregationInputRetention::validity, allocator{memory});
        auto validity_count = count_kernel->create(allocator{memory}, validity_input.get());
        for (auto group = std::uint32_t{}; group != 3; ++group) {
            sum->add_group(group);
            mean->add_group(group);
            count->add_group(group);
            validity_count->add_group(group);
        }

        auto expected = std::unordered_map<row_id_t, std::pair<std::uint32_t, ARG>>{};
        const auto check = [&] {
            auto totals = std::array<long double, 3>{};
            auto counts = std::array<i64, 3>{};
            for (const auto &[id, contribution] : expected) {
                static_cast<void>(id);
                totals[contribution.first] += contribution.second;
                ++counts[contribution.first];
            }
            for (auto group = std::uint32_t{}; group != 3; ++group) {
                const auto actual_sum = sum->result(group, AggregationRows{});
                const auto actual_mean = mean->result(group, AggregationRows{});
                const auto actual_count = count->result(group, AggregationRows{});
                REQUIRE(actual_sum);
                REQUIRE(actual_count);
                CHECK(Scalar<ARG>::from(*actual_sum).value() == static_cast<ARG>(totals[group]));
                CHECK(Scalar<i64>::from(*actual_count).value() == counts[group]);
                const auto actual_validity_count = validity_count->result(group, AggregationRows{});
                REQUIRE(actual_validity_count);
                CHECK(Scalar<i64>::from(*actual_validity_count).value() == counts[group]);
                REQUIRE(actual_mean.has_value() == (counts[group] != 0));
                if (actual_mean)
                    CHECK(Scalar<double>::from(*actual_mean).value() ==
                          static_cast<double>(totals[group]) / static_cast<double>(counts[group]));
            }
        };
        const auto update = [&](std::span<const row_id_t> rows, std::span<const std::uint32_t> groups,
                                std::span<const ARG> values, ColumnBatchValidity validity) {
            const auto batch = ColumnBatch<>{42, rows.size(), values.data(), 0, sizeof(ARG) * 8, validity};
            sum->update(rows, groups, batch);
            mean->update(rows, groups, batch);
            count->update(rows, groups, batch);
            validity_count->update(rows, groups, batch);
            input->update(rows, batch);
            validity_input->update(rows, batch);
            for (auto position = std::size_t{}; position != rows.size(); ++position) {
                expected.erase(rows[position]);
                if (batch.is_valid(position))
                    expected.emplace(rows[position], std::pair{groups[position], values[position]});
            }
            check();
        };

        const auto seeds = std::array<row_id_t, 2>{9, 32761};
        const auto seed_groups = std::array<std::uint32_t, 2>{0, 1};
        const auto seed_values = std::array<ARG, 2>{1000, -1000};
        update(seeds, seed_groups, seed_values, ColumnBatchValidity::all_valid());

        auto rows = std::vector<row_id_t>(65541);
        auto groups = std::vector<std::uint32_t>(rows.size());
        auto values = std::vector<ARG>(rows.size());
        for (auto position = std::size_t{}; position != rows.size(); ++position) {
            rows[position] = static_cast<row_id_t>(position);
            groups[position] = static_cast<std::uint32_t>(position % 3);
            values[position] = static_cast<ARG>(static_cast<i64>(position % 7) - 3);
        }
        update(rows, groups, values, ColumnBatchValidity::all_valid());

        const auto changed_rows = std::array<row_id_t, 10>{65541, 65542, 500000, 8, 65543, 1, 2, 3, 32760, 32761};
        const auto changed_groups = std::array<std::uint32_t, 10>{0, 1, 2, 2, 1, 1, 2, 0, 0, 1};
        const auto changed_values = std::array<ARG, 10>{10, 20, 30, 40, 50, 60, 70, 80, 90, 100};
        auto valid = util::index<>{};
        for (auto position = row_id_t{}; position != changed_rows.size(); ++position)
            if (position != 1 && position != 4 && position != 6)
                valid.set(42 + position, memory);
        update(changed_rows, changed_groups, changed_values, ColumnBatchValidity::from_index(valid));
        valid.release(memory);
        update(changed_rows, changed_groups, {}, ColumnBatchValidity::all_invalid());

        const auto adjacent_rows = std::array<row_id_t, 9>{0, 1, 2, 3, 4, 5, 6, 7, 8};
        const auto adjacent_groups = std::array<std::uint32_t, 9>{0, 1, 2, 0, 1, 2, 0, 1, 2};
        const auto adjacent_values = std::array<ARG, 9>{1, 2, 3, 4, 5, 6, 7, 8, 9};
        const auto alternating = std::array<std::uint8_t, 2>{0b01010111, 0b11110101};
        update(adjacent_rows, adjacent_groups, adjacent_values, ColumnBatchValidity::from_bitmap(alternating.data(), 3));
        update(adjacent_rows, adjacent_groups, {}, ColumnBatchValidity::all_invalid());
        update(std::array<row_id_t, 2>{0, 2}, std::array<std::uint32_t, 2>{0, 2},
               std::array<ARG, 2>{10, 20}, ColumnBatchValidity::all_valid());
        update(adjacent_rows, adjacent_groups, adjacent_values, ColumnBatchValidity::all_valid());
        update(std::array<row_id_t, 4>{0, 2, 1, 3}, std::array<std::uint32_t, 4>{0, 2, 1, 0},
               std::array<ARG, 4>{11, 12, 13, 14}, ColumnBatchValidity::all_valid());

        const auto moved_rows = std::array<row_id_t, 4>{5, 500000, 32759, 65540};
        const auto previous_groups = std::array<std::uint32_t, 4>{2, 2, 2, 2};
        const auto next_groups = std::array<std::uint32_t, 4>{1, 0, 0, 1};
        sum->move(moved_rows, previous_groups, next_groups);
        mean->move(moved_rows, previous_groups, next_groups);
        count->move(moved_rows, previous_groups, next_groups);
        validity_count->move(moved_rows, previous_groups, next_groups);
        for (auto position = std::size_t{}; position != moved_rows.size(); ++position)
            if (const auto found = expected.find(moved_rows[position]); found != expected.end())
                found->second.first = next_groups[position];
        check();

        const auto removed_rows = std::array<row_id_t, 6>{7, 6, 5, 32767, 32768, 65535};
        const auto removed_groups = std::array<std::uint32_t, 6>{1, 0, 1, 1, 2, 0};
        sum->remove(removed_rows, removed_groups);
        mean->remove(removed_rows, removed_groups);
        count->remove(removed_rows, removed_groups);
        validity_count->remove(removed_rows, removed_groups);
        input->remove(removed_rows);
        validity_input->remove(removed_rows);
        for (const auto id : removed_rows)
            expected.erase(id);
        check();
        const auto recycled_values = std::array<ARG, 6>{4, 5, 6, 7, 8, 9};
        update(removed_rows, removed_groups, recycled_values, ColumnBatchValidity::all_valid());

        rows.clear();
        groups.clear();
        for (const auto &[id, contribution] : expected) {
            rows.push_back(id);
            groups.push_back(contribution.first);
        }
        sum->remove(rows, groups);
        mean->remove(rows, groups);
        count->remove(rows, groups);
        validity_count->remove(rows, groups);
        input->remove(rows);
        validity_input->remove(rows);
        expected.clear();
        check();
        const auto restarted_rows = std::array<row_id_t, 4>{6, 7, 8, 9};
        const auto restarted_groups = std::array<std::uint32_t, 4>{0, 0, 0, 0};
        const auto restarted_values = std::array<ARG, 4>{1, 2, 3, 4};
        update(restarted_rows, restarted_groups, restarted_values, ColumnBatchValidity::all_valid());

        sum.reset();
        mean.reset();
        count.reset();
        validity_count.reset();
        input.reset();
        validity_input.reset();
        CHECK(memory.retained_bytes() == 0);
    };

    SECTION("integer contributions") { verify.operator()<i64>(); }
    SECTION("floating-point contributions") { verify.operator()<double>(); }
}

TEST_CASE("grouped extrema update heap entries in place and release empty heap storage",
          "[feature:operator][feature:group-by][transition:update][transition:removal][feature:state]") {
    const auto verify_kernel = [](const ScalarDispatch<AggregationFunctionAdapter> &kernels, bool minimum) {
        auto memory = AggregationMemoryResource{};
        const auto *kernel = kernels.find(cpp_scalar_type<i64>());
        REQUIRE(kernel != nullptr);
        auto state = kernel->create(allocator{memory}, nullptr);
        state->add_group(0);

        const auto rows = std::array<row_id_t, 8>{0, 1, 2, 3, 4, 5, 6, 7};
        const auto groups = std::array<std::uint32_t, 8>{};
        const auto values = std::array<i64, 8>{1, 2, 3, 4, 5, 6, 7, 8};
        const auto initial = ColumnBatch<>{0, values.size(), values.data(), 0, sizeof(i64) * 8,
                                           ColumnBatchValidity::all_valid()};
        state->update(rows, groups, initial);
        auto result = state->result(0, AggregationRows{});
        REQUIRE(result);
        CHECK(Scalar<i64>::from(*result).value() == (minimum ? 1 : 8));

        const auto allocations = memory.allocated_bytes();
        const auto deallocations = memory.deallocated_bytes();
        const auto update = [&](row_id_t row, i64 value, i64 expected) {
            const auto changed_row = std::array{row};
            const auto changed_group = std::array<std::uint32_t, 1>{0};
            const auto changed_value = std::array{value};
            const auto batch = ColumnBatch<>{0, 1, changed_value.data(), 0, sizeof(i64) * 8,
                                             ColumnBatchValidity::all_valid()};
            state->update(changed_row, changed_group, batch);
            const auto actual = state->result(0, AggregationRows{});
            REQUIRE(actual);
            CHECK(Scalar<i64>::from(*actual).value() == expected);
        };
        update(0, 9, minimum ? 2 : 9);
        update(7, -1, minimum ? -1 : 9);
        CHECK(memory.allocated_bytes() == allocations);
        CHECK(memory.deallocated_bytes() == deallocations);

        const auto invalid = ColumnBatch<>{0, rows.size(), nullptr, 0, sizeof(i64) * 8,
                                           ColumnBatchValidity::all_invalid()};
        state->update(rows, groups, invalid);
        const auto retained_before_empty_result = memory.retained_bytes();
        CHECK_FALSE(state->result(0, AggregationRows{}));
        CHECK(memory.retained_bytes() < retained_before_empty_result);

        const auto row = std::array<row_id_t, 1>{0};
        const auto group = std::array<std::uint32_t, 1>{0};
        const auto value = std::array<i64, 1>{42};
        const auto batch = ColumnBatch<>{0, 1, value.data(), 0, sizeof(i64) * 8,
                                        ColumnBatchValidity::all_valid()};
        state->update(row, group, batch);
        const auto reinserted = state->result(0, AggregationRows{});
        REQUIRE(reinserted);
        CHECK(Scalar<i64>::from(*reinserted).value() == 42);

        state.reset();
        CHECK(memory.retained_bytes() == 0);
    };

    SECTION("minimum") { verify_kernel(min_aggregation_kernels(), true); }
    SECTION("maximum") { verify_kernel(max_aggregation_kernels(), false); }
}

TEST_CASE("grouped double extrema preserve NaN and null transitions",
          "[feature:operator][feature:group-by][scalar:floating-point][transition:update][transition:removal]") {
    const auto verify_kernel = [](const ScalarDispatch<AggregationFunctionAdapter> &kernels, bool minimum) {
        const auto *kernel = kernels.find(cpp_scalar_type<double>());
        REQUIRE(kernel != nullptr);
        auto state = kernel->create(allocator{}, nullptr);
        state->add_group(0);

        const auto rows = std::array<row_id_t, 3>{0, 1, 2};
        const auto groups = std::array<std::uint32_t, 3>{};
        const auto values = std::array<double, 3>{1, 2, 3};
        const auto initial = ColumnBatch<>{0, values.size(), values.data(), 0, sizeof(double) * 8,
                                           ColumnBatchValidity::all_valid()};
        state->update(rows, groups, initial);
        const auto initial_result = state->result(0, AggregationRows{});
        REQUIRE(initial_result);
        CHECK(Scalar<double>::from(*initial_result).value() == (minimum ? 1.0 : 3.0));

        const auto update = [&](row_id_t row, double value) {
            const auto changed_row = std::array{row};
            const auto group = std::array<std::uint32_t, 1>{0};
            const auto changed_value = std::array{value};
            const auto batch = ColumnBatch<>{0, 1, changed_value.data(), 0, sizeof(double) * 8,
                                             ColumnBatchValidity::all_valid()};
            state->update(changed_row, group, batch);
        };
        const auto set_null = [&](row_id_t row) {
            const auto changed_row = std::array{row};
            const auto group = std::array<std::uint32_t, 1>{0};
            const auto batch = ColumnBatch<>{0, 1, nullptr, 0, sizeof(double) * 8,
                                             ColumnBatchValidity::all_invalid()};
            state->update(changed_row, group, batch);
        };
        const auto result_value = [&]() -> std::optional<double> {
            const auto result = state->result(0, AggregationRows{});
            if (!result)
                return std::nullopt;
            return Scalar<double>::from(*result).value();
        };

        update(1, std::numeric_limits<double>::quiet_NaN());
        const auto finite_after_nan = result_value();
        REQUIRE(finite_after_nan);
        CHECK(*finite_after_nan == (minimum ? 1.0 : 3.0));
        set_null(0);
        const auto finite_after_null = result_value();
        REQUIRE(finite_after_null);
        CHECK(*finite_after_null == 3.0);
        update(2, std::numeric_limits<double>::quiet_NaN());
        const auto nan_only = result_value();
        REQUIRE(nan_only);
        CHECK(std::isnan(*nan_only));
        update(0, 4.0);
        const auto finite_after_reinsert = result_value();
        REQUIRE(finite_after_reinsert);
        CHECK(*finite_after_reinsert == 4.0);
        set_null(0);
        const auto nan_after_null = result_value();
        REQUIRE(nan_after_null);
        CHECK(std::isnan(*nan_after_null));
        set_null(1);
        set_null(2);
        CHECK_FALSE(result_value());
    };

    SECTION("minimum") { verify_kernel(min_aggregation_kernels(), true); }
    SECTION("maximum") { verify_kernel(max_aggregation_kernels(), false); }
}

TEST_CASE("grouped extrema heaps match a row scan through updates, moves, removals, and row reuse",
          "[feature:operator][feature:group-by][transition:update][transition:removal][feature:state]") {
    struct ExpectedRow {
        symbol venue;
        i64 size;
    };
    struct Extrema {
        bool present{};
        i64 minimum{};
        i64 maximum{};
    };

    auto expected = std::unordered_map<row_id_t, ExpectedRow>{};
    auto ids = std::vector<row_id_t>{};
    auto retired = std::array<row_id_t, 4>{no_row, no_row, no_row, no_row};
    auto reused = no_row;
    const auto source = node([&](In<TS<i64>> tick, Out<TSF<HeapRows>> output) {
        const auto add = [&](symbol venue, i64 size) {
            const auto id = output.add(Row<HeapRows>{.venue = venue, .size = size});
            expected.emplace(id, ExpectedRow{venue, size});
            return id;
        };
        const auto set_size = [&](row_id_t id, i64 size) {
            output.set(id, RowPatch<HeapRows>{.size = size});
            expected.at(id).size = size;
        };
        const auto erase = [&](row_id_t id) {
            CHECK(output.erase(id));
            expected.erase(id);
        };
        switch (*tick) {
        case 0:
            ids.reserve(131);
            for (auto value = i64{-65}; value != 65; ++value)
                ids.push_back(add(symbol{"X"}, value));
            ids.push_back(add(symbol{"Y"}, (i64{1} << 53) + 3));
            return;
        case 1:
            set_size(ids[0], 9000);
            set_size(ids[60], 9001);
            set_size(ids[129], -9000);
            return;
        case 2:
            retired[0] = ids[60];
            erase(ids[60]);
            output.set(ids[2], RowPatch<HeapRows>{.venue = symbol{"Y"}});
            expected.at(ids[2]).venue = symbol{"Y"};
            output.set(ids[130], RowPatch<HeapRows>{.venue = symbol{"X"}});
            expected.at(ids[130]).venue = symbol{"X"};
            return;
        case 3:
            retired[1] = ids[0];
            retired[2] = ids[129];
            retired[3] = ids[2];
            erase(ids[0]);
            erase(ids[129]);
            erase(ids[2]);
            static_cast<void>(add(symbol{"X"}, 42));
            static_cast<void>(add(symbol{"X"}, 42));
            return;
        case 4:
            reused = add(symbol{"X"}, 100);
            return;
        default:
            return;
        }
    });
    const auto observe = node([&](In<TSF<RESULT>> result, In<TS<i64>> tick, Out<TS<i64>> output) {
        auto scanned = std::array<Extrema, 2>{};
        for (const auto &[id, row] : expected) {
            static_cast<void>(id);
            auto &extrema = scanned[row.venue == symbol{"X"} ? 0 : 1];
            if (!extrema.present) {
                extrema = {true, row.size, row.size};
            } else {
                extrema.minimum = std::min(extrema.minimum, row.size);
                extrema.maximum = std::max(extrema.maximum, row.size);
            }
        }

        auto actual = std::array<Extrema, 2>{};
        const auto venues = result.column("venue").input<symbol>();
        const auto minimum = result.column("minimum").input<i64>();
        const auto maximum = result.column("maximum").input<i64>();
        result.for_each_row([&](row_id_t id, std::size_t) {
            auto &extrema = actual[*venues.cell(id) == symbol{"X"} ? 0 : 1];
            extrema = {true, *minimum.cell(id), *maximum.cell(id)};
        });
        for (auto index = std::size_t{}; index != actual.size(); ++index) {
            CHECK(actual[index].present == scanned[index].present);
            CHECK(actual[index].minimum == scanned[index].minimum);
            CHECK(actual[index].maximum == scanned[index].maximum);
        }
        output.set(*tick);
    });
    const auto graph = [&](wp<TS<i64>> tick) {
        const auto grouped = frame::group_by(source(tick), "venue").agg(
            "minimum"_n = operators::min_(col("size")),
            "maximum"_n = operators::max_(col("size")));
        return observe(grouped, tick);
    };

    CHECK(run_graph(graph, std::array<i64, 5>{0, 1, 2, 3, 4}).equals<i64>({0, 1, 2, 3, 4}));
    CHECK(std::ranges::find(retired, reused) != retired.end());
}

TEST_CASE("grouped extrema preserve row positions when compacted and regrown",
          "[feature:operator][feature:group-by][transition:update][transition:removal][feature:state]") {
    auto expected = std::unordered_map<row_id_t, i64>{};
    auto ids = std::vector<row_id_t>{};
    auto retired = std::vector<row_id_t>{};
    auto reused = no_row;
    const auto source = node([&](In<TS<i64>> tick, Out<TSF<HeapRows>> output) {
        const auto add = [&](i64 size) {
            const auto id = output.add(Row<HeapRows>{.venue = symbol{"X"}, .size = size});
            expected.emplace(id, size);
            return id;
        };
        const auto set_size = [&](row_id_t id, i64 size) {
            output.set(id, RowPatch<HeapRows>{.size = size});
            expected.at(id) = size;
        };
        const auto erase = [&](row_id_t id) {
            CHECK(output.erase(id));
            expected.erase(id);
        };
        switch (*tick) {
        case 0:
            ids.reserve(128);
            for (auto size = i64{1}; size <= 64; ++size)
                ids.push_back(add(size));
            break;
        case 1:
            for (auto index = std::size_t{4}; index != ids.size(); ++index) {
                retired.push_back(ids[index]);
                erase(ids[index]);
            }
            break;
        case 2:
            set_size(ids[0], 100);
            set_size(ids[3], -100);
            break;
        case 3:
            for (auto size = i64{5}; size <= 64; ++size) {
                const auto id = add(size);
                if (std::ranges::find(retired, id) != retired.end())
                    reused = id;
            }
            break;
        default:
            break;
        }
    });
    const auto observe = node([&](In<TSF<RESULT>> result, In<TS<i64>> tick, Out<TS<i64>> output) {
        auto scanned = std::optional<std::pair<i64, i64>>{};
        for (const auto &[id, size] : expected) {
            static_cast<void>(id);
            if (!scanned)
                scanned = std::pair{size, size};
            else {
                scanned->first = std::min(scanned->first, size);
                scanned->second = std::max(scanned->second, size);
            }
        }

        auto actual = std::optional<std::pair<i64, i64>>{};
        const auto minimum = result.column("minimum").input<i64>();
        const auto maximum = result.column("maximum").input<i64>();
        result.for_each_row([&](row_id_t id, std::size_t) {
            actual = std::pair{*minimum.cell(id), *maximum.cell(id)};
        });
        CHECK(actual == scanned);
        output.set(*tick);
    });
    const auto graph = [&](wp<TS<i64>> tick) {
        const auto grouped = frame::group_by(source(tick), "venue").agg(
            "minimum"_n = operators::min_(col("size")),
            "maximum"_n = operators::max_(col("size")));
        return observe(grouped, tick);
    };

    CHECK(run_graph(graph, std::array<i64, 4>{0, 1, 2, 3}).equals<i64>({0, 1, 2, 3}));
    CHECK(reused != no_row);
    CHECK(std::ranges::find(retired, reused) != retired.end());
}

TEST_CASE("grouped sums bind expression operands and captured scalar time series",
          "[feature:operator][schema:unnamed][declaration:runtime][transition:update]") {
    const auto fields = std::array{
        SchemaField{symbol{"id"}, &cpp_scalar_type<i64>()},
        SchemaField{symbol{"venue"}, &cpp_scalar_type<symbol>()},
        SchemaField{symbol{"size"}, &cpp_scalar_type<i64>()},
        SchemaField{symbol{"price"}, &cpp_scalar_type<double>()}};
    const auto &schema = anonymous_schema(fields, key_metadata<"id">());
    const auto graph = [](wp<TSF<SCHEMA>> trades, wp<TS<double>> multiplier) {
        return frame::group_by(trades, std::vector<std::string>{"venue"}).agg(
            "total"_n = operators::sum_(col("size") * i64{2}),
            "notional"_n = operators::sum_(col("price") * frame::convert<double>(col("size")) * multiplier),
            "mean_size"_n = operators::mean(col("size")),
            "mean_notional"_n = operators::mean(col("price") * frame::convert<double>(col("size")) * multiplier),
            "low_price"_n = operators::min_(col("price")),
            "high_price"_n = operators::max_(col("price")));
    };
    const auto updates = input(frame_series_type(schema, TimeSeriesGuarantee::ordinary), {
        {{{"id", i64{1}}, {"venue", symbol{"X"}}, {"size", i64{5}}, {"price", 2.0}},
         {{"id", i64{2}}, {"venue", symbol{"X"}}, {"size", i64{7}}, {"price", 3.0}}},
        literal::SKIP,
        {{{"id", i64{2}}, {"size", i64{10}}}},
        {literal::REMOVE({{"id", i64{1}}})},
    });
    const auto result = run_graph(graph, updates, input<TS<double>>({1.0, 2.0, literal::SKIP, literal::SKIP}));
    INFO(result);
    CHECK(result.equals({
        {{{"venue", symbol{"X"}}, {"total", i64{24}}, {"notional", 31.0}, {"mean_size", 6.0},
          {"mean_notional", 15.5}, {"low_price", 2.0}, {"high_price", 3.0}}},
        {{{"venue", symbol{"X"}}, {"notional", 62.0}, {"mean_notional", 31.0}}},
        {{{"venue", symbol{"X"}}, {"total", i64{30}}, {"notional", 80.0}, {"mean_size", 7.5},
          {"mean_notional", 40.0}}},
        {{{"venue", symbol{"X"}}, {"total", i64{20}}, {"notional", 60.0}, {"mean_size", 10.0},
          {"mean_notional", 60.0}, {"low_price", 3.0}, {"high_price", 3.0}}},
    }));
}

TEST_CASE("grouped sums broadcast scalar-only operands over source rows",
          "[feature:operator][transition:update][transition:removal]") {
    const auto graph = [](wp<TSF<Trades>> trades, wp<TS<i64>> factor) {
        return frame::group_by(trades, "venue").agg(
            "ones"_n = operators::sum_(capture(i64{1})),
            "total"_n = operators::sum_(capture(i64{0}) + factor));
    };
    CHECK(run_graph(graph, input<TSF<Trades>>({
        {{{"id", i64{1}}, {"venue", symbol{"X"}}}, {{"id", i64{2}}, {"venue", symbol{"X"}}}},
        literal::SKIP,
        {literal::REMOVE({{"id", i64{1}}})},
        {{{"id", i64{3}}, {"venue", symbol{"X"}}}},
        {{{"id", i64{3}}, {"venue", symbol{"Y"}}}},
    }), input<TS<i64>>({i64{2}, i64{3}, literal::SKIP, i64{4}, literal::SKIP})).equals({
        {{{"venue", symbol{"X"}}, {"ones", i64{2}}, {"total", i64{4}}}},
        {{{"venue", symbol{"X"}}, {"total", i64{6}}}},
        {{{"venue", symbol{"X"}}, {"ones", i64{1}}, {"total", i64{3}}}},
        {{{"venue", symbol{"X"}}, {"ones", i64{2}}, {"total", i64{8}}}},
        {{{"venue", symbol{"X"}}, {"ones", i64{1}}, {"total", i64{4}}},
         {{"venue", symbol{"Y"}}, {"ones", i64{1}}, {"total", i64{4}}}},
    }));
}

TEST_CASE("grouped sums initialize from current rows when a captured parameter becomes valid",
          "[feature:operator][feature:invalidation][transition:first-tick][transition:invalidation]"
          "[transition:revalidation][schema:unnamed][declaration:runtime]") {
    const auto graph = [](wp<TSF<SCHEMA>> trades, wp<TS<i64>> multiplier) {
        return frame::group_by(trades, "venue").agg(
            "total"_n = operators::sum_(col("size")),
            "scaled"_n = operators::sum_(col("size") * multiplier));
    };
    const auto updates = input<TSF<Trades>>({
        {{{"id", i64{1}}, {"venue", symbol{"X"}}, {"size", i64{5}}},
         {{"id", i64{2}}, {"venue", symbol{"Y"}}, {"size", i64{7}}}},
        {{{"id", i64{1}}, {"size", i64{8}}},
         {{"id", i64{3}}, {"venue", symbol{"X"}}, {"size", i64{4}}}},
        literal::SKIP,
        {literal::REMOVE({{"id", i64{2}}}), {{"id", i64{1}}, {"size", i64{9}}}},
        {{{"id", i64{1}}, {"venue", symbol{"Y"}}}, {{"id", i64{3}}, {"size", i64{6}}}},
        literal::SKIP,
        {{{"id", i64{3}}, {"size", i64{10}}}},
    });
    const auto multipliers = input<TS<i64>>({
        literal::SKIP, literal::SKIP, i64{2}, literal::INVALID, literal::SKIP, i64{3}, literal::SKIP,
    });
    CHECK(run_graph(graph, updates, multipliers).equals({
        literal::SKIP,
        literal::SKIP,
        {{{"venue", symbol{"X"}}, {"total", i64{12}}, {"scaled", i64{24}}},
         {{"venue", symbol{"Y"}}, {"total", i64{7}}, {"scaled", i64{14}}}},
        literal::INVALID,
        literal::SKIP,
        {{{"venue", symbol{"X"}}, {"total", i64{6}}, {"scaled", i64{18}}},
         {{"venue", symbol{"Y"}}, {"total", i64{9}}, {"scaled", i64{27}}}},
        {{{"venue", symbol{"X"}}, {"total", i64{10}}, {"scaled", i64{30}}}},
    }));
}

TEST_CASE("grouped sums retain composite string keys after source changes",
          "[feature:operator][scalar:string][scalar:symbol][transition:update][transition:removal]") {
    const auto graph = [](wp<TSF<Trades>> trades) {
        return frame::group_by(trades, {"venue", "note"}).agg("total"_n = operators::sum_(col("size")));
    };
    const auto long_key = std::string(96, 'x');
    const auto updates = input<TSF<Trades>>({
        {{{"id", i64{1}}, {"venue", symbol{"X"}}, {"note", std::string_view{long_key}}, {"size", i64{4}}},
         {{"id", i64{2}}, {"venue", symbol{"X"}}, {"note", ""}, {"size", i64{5}}}},
        {{{"id", i64{1}}, {"note", ""}}},
        {literal::REMOVE({{"id", i64{1}}})},
        {literal::REMOVE({{"id", i64{2}}})},
    });
    CHECK(run_graph(graph, updates).equals({
        {{{"venue", symbol{"X"}}, {"note", std::string_view{long_key}}, {"total", i64{4}}},
         {{"venue", symbol{"X"}}, {"note", ""}, {"total", i64{5}}}},
        {literal::REMOVE({{"venue", symbol{"X"}}, {"note", std::string_view{long_key}}}),
         {{"venue", symbol{"X"}}, {"note", ""}, {"total", i64{9}}}},
        {{{"venue", symbol{"X"}}, {"note", ""}, {"total", i64{5}}}},
        {literal::REMOVE({{"venue", symbol{"X"}}, {"note", ""}})},
    }));
}

TEST_CASE("grouped sums reject invalid grouping and aggregation declarations during wiring",
          "[feature:operator][feature:wiring]") {
    auto wiring = GraphWiring{};
    const auto context = WiringContext{wiring};
    const auto source = node([](Out<TSF<Trades>>) {});
    const auto trades = source();
    CHECK_THROWS_AS(frame::group_by(trades, "absent"), WiringError);
    CHECK_THROWS_AS(frame::group_by(trades, "venue", "venue"), WiringError);
    CHECK_THROWS_AS(frame::group_by(trades, "price"), WiringError);
    CHECK_THROWS_AS(frame::group_by(trades, std::span<const symbol>{}), WiringError);
    const auto grouped = frame::group_by(trades, "venue");
    CHECK_THROWS_AS(grouped.agg("venue"_n = operators::sum_(col("size"))), WiringError);
    CHECK_THROWS_AS(grouped.agg("total"_n = operators::sum_(col("note"))), WiringError);
    CHECK_THROWS_AS(grouped.agg("mean"_n = operators::mean(col("note"))), WiringError);
    CHECK_THROWS_AS(grouped.agg("minimum"_n = operators::min_(col("note"))), WiringError);
    CHECK_THROWS_AS(grouped.agg("total"_n = operators::sum_(col("absent"))), WiringError);
    CHECK_THROWS_AS(grouped.agg("total"_n = col("size")), WiringError);
    CHECK_THROWS_AS(operators::agg[type<TS<i64>>](grouped, "total"_n = operators::sum_(col("size"))), WiringError);
}

TEST_CASE("grouped sums require scalar expression structure during wiring even for const expression time series",
          "[feature:operator][feature:wiring][guarantee:const]") {
    auto wiring = GraphWiring{};
    const auto context = WiringContext{wiring};
    const auto source = node([](Out<TSF<Trades>>) {});
    const auto dynamic_expression = node([](Out<TS<Expression>>) {});
    const auto const_expression = node([](Out<TS<Expression, TimeSeriesGuarantee::const_>>) {});
    const auto factor = node([](Out<TS<double>>) {});
    const auto grouped = frame::group_by(source(), "venue");

    CHECK_THROWS_AS(operators::sum_(dynamic_expression()), WiringError);
    const auto mixed = bundle("expression"_n = const_expression(), "binding_0"_n = factor());
    const auto sum = operators::sum_(mixed);
    CHECK_THROWS_MATCHES(grouped.agg("total"_n = sum), WiringError,
                         Catch::Matchers::MessageMatches(Catch::Matchers::ContainsSubstring(
                             "mixed expression bundle has no scalar expression field")));
}

TEST_CASE("grouped sums follow filtered membership and integer wraparound",
          "[feature:operator][scalar:i64][transition:update][transition:removal]") {
    const auto graph = [](wp<TSF<Trades>> trades, wp<TS<i64>> minimum) {
        const auto selected = frame::filter(trades, col("size") > minimum);
        return frame::group_by(selected, "venue").agg("total"_n = operators::sum_(col("size")));
    };
    const auto maximum = std::numeric_limits<i64>::max();
    const auto updates = input<TSF<Trades>>({
        {{{"id", i64{1}}, {"venue", symbol{"X"}}, {"size", maximum}},
         {{"id", i64{2}}, {"venue", symbol{"X"}}, {"size", i64{1}}}},
        literal::SKIP,
        {{{"id", i64{2}}, {"size", i64{3}}}},
        literal::SKIP,
    });
    CHECK(run_graph(graph, updates, input<TS<i64>>({0, 2, literal::SKIP, maximum})).equals({
        {{{"venue", symbol{"X"}}, {"total", std::numeric_limits<i64>::min()}}},
        {{{"venue", symbol{"X"}}, {"total", maximum}}},
        {{{"venue", symbol{"X"}}, {"total", std::numeric_limits<i64>::min() + i64{2}}}},
        {literal::REMOVE({{"venue", symbol{"X"}}})},
    }));
}

struct RecyclingSource {
    In<TS<i64>> tick;
    State<row_id_t> row;
    Out<TSF<Quotes>> output;

    void evaluate() const {
        switch (*tick) {
        case 0:
            *row = output.add(Row<Quotes>{.venue = symbol{"X"}, .size = 5});
            return;
        case 1:
            output.set(*row, RowPatch<Quotes>{.size = 10});
            return;
        case 2:
            output.erase(*row);
            *row = output.add(Row<Quotes>{.venue = symbol{"X"}, .size = 7});
            return;
        case 3:
            output.erase(*row);
            return;
        case 4:
            *row = output.add(Row<Quotes>{.venue = symbol{"X"}, .size = 9});
            return;
        default:
            return;
        }
    }
};

TEST_CASE("group rows keep their identity until the group is empty at invocation end",
          "[feature:operator][transition:update][transition:removal][feature:state]") {
    auto identities = std::vector<std::vector<row_id_t>>{};
    auto values = std::vector<std::vector<i64>>{};
    auto removals = std::vector<std::vector<row_id_t>>{};
    const auto source = node<RecyclingSource>();
    const auto observe = node([&](In<TSF<RESULT>> result, Out<TS<i64>> output) {
        auto rows = std::vector<row_id_t>{};
        auto totals = std::vector<i64>{};
        auto removed = std::vector<row_id_t>{};
        result.for_each_row([&](row_id_t id, std::size_t) {
            rows.push_back(id);
            totals.push_back(*result.column("total").input<i64>().cell(id));
        });
        result.for_each_removed([&](row_id_t id) { removed.push_back(id); });
        identities.push_back(std::move(rows));
        values.push_back(std::move(totals));
        removals.push_back(std::move(removed));
        output.set(static_cast<i64>(result.size()));
    });
    const auto graph = [&](wp<TS<i64>> tick) {
        return observe(frame::group_by(source(tick), "venue").agg("total"_n = operators::sum_(col("size"))));
    };
    CHECK(run_graph(graph, std::array<i64, 5>{0, 1, 2, 3, 4}).equals<i64>({1, 1, 1, 0, 1}));
    REQUIRE(identities.size() == 5);
    CHECK(identities[0] == identities[1]);
    CHECK(identities[0] == identities[2]);
    CHECK(removals[1].empty());
    CHECK(removals[2].empty());
    CHECK(removals[3] == identities[0]);
    CHECK(values == std::vector<std::vector<i64>>{{5}, {10}, {7}, {}, {9}});
}

TEST_CASE("grouped sums combine null grouping cells into one keyed row",
          "[feature:operator][transition:update][transition:removal]") {
    const auto graph = [](wp<TSF<Trades>> trades) {
        return frame::group_by(trades, "venue").agg("total"_n = operators::sum_(col("size")));
    };
    const auto updates = input<TSF<Trades>>({
        {{{"id", i64{1}}, {"venue", NULL_VALUE}, {"size", i64{4}}},
         {{"id", i64{2}}, {"venue", NULL_VALUE}, {"size", i64{5}}}},
        {{{"id", i64{1}}, {"venue", symbol{"X"}}}},
        {literal::REMOVE({{"id", i64{2}}})},
    });
    CHECK(run_graph(graph, updates).equals({
        {{{"venue", NULL_VALUE}, {"total", i64{9}}}},
        {{{"venue", NULL_VALUE}, {"total", i64{5}}}, {{"venue", symbol{"X"}}, {"total", i64{4}}}},
        {literal::REMOVE({{"venue", NULL_VALUE}})},
    }));
}

TEST_CASE("grouped sums preserve group rows when columns rebind within the source row domain",
          "[feature:operator][feature:time-series-view][transition:update]") {
    auto identities = std::vector<row_id_t>{};
    auto removals = std::vector<row_id_t>{};
    const auto select = node([](In<TSF<Trades>> input, In<TS<bool>> use_id,
                                Out<TSF<Quotes>, view> output) {
        const auto indices = std::array<std::size_t, 2>{1, *use_id ? 0U : 2U};
        output.bind_projection(input, indices);
    });
    const auto observe = node([&](In<TSF<RESULT>> input, Out<TS<i64>> output) {
        REQUIRE(input.size() == 1);
        input.for_each_row([&](row_id_t id, std::size_t) {
            identities.push_back(id);
            output.set(*input.column("total").input<i64>().cell(id));
        });
        input.for_each_removed([&](row_id_t id) { removals.push_back(id); });
    });
    const auto graph = [&](wp<TSF<Trades>> input, wp<TS<bool>> use_id) {
        return observe(frame::group_by(select(input, use_id), "venue")
                           .agg("total"_n = operators::sum_(col("size"))));
    };
    const auto updates = input<TSF<Trades>>({
        {{{"id", i64{1}}, {"venue", symbol{"X"}}, {"size", i64{4}}},
         {{"id", i64{2}}, {"venue", symbol{"X"}}, {"size", i64{5}}}},
        literal::SKIP,
        literal::SKIP,
    });
    CHECK(run_graph(graph, updates, std::array{false, true, false}).equals<i64>({9, 3, 9}));
    REQUIRE(identities.size() == 3);
    CHECK(identities[0] == identities[1]);
    CHECK(identities[0] == identities[2]);
    CHECK(removals.empty());
}

TEST_CASE("grouped sums recover after floating-point non-finite contributions and overflow",
          "[feature:operator][scalar:floating-point][transition:update][transition:removal]") {
    const auto maximum = std::numeric_limits<double>::max();
    const auto infinity = std::numeric_limits<double>::infinity();
    const auto nan = std::numeric_limits<double>::quiet_NaN();
    const auto graph = [](wp<TSF<Trades>> trades) {
        const auto result = frame::group_by(trades, "venue").agg("total"_n = operators::sum_(col("price")));
        return operators::sum_(result["total"]).as<TS<double>>();
    };
    const auto updates = input<TSF<Trades>>({
        {{{"id", i64{1}}, {"venue", symbol{"X"}}, {"price", maximum}},
         {{"id", i64{2}}, {"venue", symbol{"X"}}, {"price", maximum}},
         {{"id", i64{3}}, {"venue", symbol{"X"}}, {"price", -maximum}}},
        {literal::REMOVE({{"id", i64{2}}})},
        {literal::REMOVE({{"id", i64{3}}})},
        {{{"id", i64{1}}, {"price", infinity}}},
        {{{"id", i64{2}}, {"venue", symbol{"X"}}, {"price", -infinity}}},
        {literal::REMOVE({{"id", i64{2}}})},
        {{{"id", i64{1}}, {"price", nan}}},
        {{{"id", i64{1}}, {"price", 2.0}}},
    });
    const auto result = run_graph(graph, updates);
    REQUIRE(result.size() == 8);
    REQUIRE(result[0]);
    CHECK(result[0]->view().value() == infinity);
    REQUIRE(result[1]);
    CHECK(result[1]->view().value() == 0.0);
    REQUIRE(result[2]);
    CHECK(result[2]->view().value() == maximum);
    REQUIRE(result[3]);
    CHECK(result[3]->view().value() == infinity);
    REQUIRE(result[4]);
    CHECK(std::isnan(result[4]->view().value()));
    REQUIRE(result[5]);
    CHECK(result[5]->view().value() == infinity);
    REQUIRE(result[6]);
    CHECK(std::isnan(result[6]->view().value()));
    REQUIRE(result[7]);
    CHECK(result[7]->view().value() == 2.0);
}

TEST_CASE("grouped double sums compensate, recover, move, and reset finite contributions",
          "[feature:operator][scalar:floating-point][transition:update][transition:removal][feature:state]") {
    struct GroupValue {
        symbol venue;
        double total;
    };

    auto observed = std::vector<std::vector<GroupValue>>{};
    const auto observe = node([&](In<TSF<RESULT>> result, Out<TS<i64>> output) {
        auto groups = std::vector<GroupValue>{};
        const auto venues = result.column("venue").input<symbol>();
        const auto totals = result.column("total").input<double>();
        result.for_each_row([&](row_id_t id, std::size_t) {
            groups.push_back({*venues.cell(id), *totals.cell(id)});
        });
        observed.push_back(std::move(groups));
        output.set(static_cast<i64>(result.size()));
    });
    const auto graph = [&](wp<TSF<Trades>> input) {
        const auto grouped = frame::group_by(input, "venue").agg("total"_n = operators::sum_(col("price")));
        return observe(grouped);
    };
    const auto maximum = std::numeric_limits<double>::max();
    const auto updates = input<TSF<Trades>>({
        {{{"id", i64{1}}, {"venue", symbol{"X"}}, {"price", maximum}},
         {{"id", i64{2}}, {"venue", symbol{"X"}}, {"price", maximum}},
         {{"id", i64{3}}, {"venue", symbol{"X"}}, {"price", -maximum}},
         {{"id", i64{4}}, {"venue", symbol{"Y"}}, {"price", maximum}},
         {{"id", i64{5}}, {"venue", symbol{"Y"}}, {"price", maximum}},
         {{"id", i64{6}}, {"venue", symbol{"Y"}}, {"price", -maximum}}},
        {literal::REMOVE({{"id", i64{2}}}), literal::REMOVE({{"id", i64{5}}})},
        {{{"id", i64{3}}, {"price", NULL_VALUE}},
         {{"id", i64{6}}, {"venue", symbol{"X"}}, {"price", -maximum / 2}}},
        {literal::REMOVE({{"id", i64{1}}}), literal::REMOVE({{"id", i64{3}}}),
         literal::REMOVE({{"id", i64{6}}})},
        {{{"id", i64{7}}, {"venue", symbol{"X"}}, {"price", 1e16}},
         {{"id", i64{8}}, {"venue", symbol{"X"}}, {"price", 1.0}},
         {{"id", i64{9}}, {"venue", symbol{"X"}}, {"price", -1e16}}},
    });

    CHECK(run_graph(graph, updates).equals<i64>({2, 2, 2, 1, 2}));
    REQUIRE(observed.size() == 5);
    const auto find_group = [](const auto &groups, symbol venue) {
        return std::ranges::find(groups, venue, &GroupValue::venue);
    };
    const auto x_initial = find_group(observed[0], symbol{"X"});
    const auto y_initial = find_group(observed[0], symbol{"Y"});
    REQUIRE(x_initial != observed[0].end());
    REQUIRE(y_initial != observed[0].end());
    CHECK(std::isinf(x_initial->total));
    CHECK(std::isinf(y_initial->total));

    const auto x_recovered = find_group(observed[1], symbol{"X"});
    const auto y_recovered = find_group(observed[1], symbol{"Y"});
    REQUIRE(x_recovered != observed[1].end());
    REQUIRE(y_recovered != observed[1].end());
    CHECK(x_recovered->total == 0.0);
    CHECK(y_recovered->total == 0.0);

    const auto x_moved = find_group(observed[2], symbol{"X"});
    const auto y_moved = find_group(observed[2], symbol{"Y"});
    REQUIRE(x_moved != observed[2].end());
    REQUIRE(y_moved != observed[2].end());
    CHECK(x_moved->total == maximum / 2);
    CHECK(y_moved->total == maximum);
    CHECK(find_group(observed[3], symbol{"X"}) == observed[3].end());
    const auto y_after_removal = find_group(observed[3], symbol{"Y"});
    REQUIRE(y_after_removal != observed[3].end());
    CHECK(y_after_removal->total == maximum);

    const auto x_recreated = find_group(observed[4], symbol{"X"});
    const auto y_retained = find_group(observed[4], symbol{"Y"});
    REQUIRE(x_recreated != observed[4].end());
    REQUIRE(y_retained != observed[4].end());
    CHECK(x_recreated->total == 1.0);
    CHECK(y_retained->total == maximum);
}

TEST_CASE("grouped double sums retain small contributions after removals and null updates",
          "[feature:operator][scalar:floating-point][transition:update][transition:removal]") {
    const auto observe = node([](In<TSF<RESULT>> grouped, Out<TS<double>> output) {
        REQUIRE(grouped.size() == 1);
        grouped.for_each_row([&](row_id_t id, std::size_t) {
            output.set(*grouped.column("total").input<double>().cell(id));
        });
    });
    const auto graph = [&](wp<TSF<Trades>> input) {
        return observe(frame::group_by(input, "venue").agg("total"_n = operators::sum_(col("price"))));
    };
    const auto updates = input<TSF<Trades>>({
        {{{"id", i64{1}}, {"venue", symbol{"X"}}, {"price", 1e16}},
         {{"id", i64{2}}, {"venue", symbol{"X"}}, {"price", 1.0}}},
        {literal::REMOVE({{"id", i64{1}}})},
        {{{"id", i64{1}}, {"venue", symbol{"X"}}, {"price", 1e16}}},
        {{{"id", i64{1}}, {"price", NULL_VALUE}}},
    });

    CHECK(run_graph(graph, updates).equals<double>({1e16, 1.0, 1e16, 1.0}));
}

TEST_CASE("grouped double sum retains compensation across a transient combined overflow",
          "[feature:operator][scalar:floating-point][transition:addition]") {
    const auto graph = [](wp<TSF<Trades>> trades) {
        const auto grouped = frame::group_by(trades, "venue").agg("total"_n = operators::sum_(col("price")));
        return operators::sum_(grouped["total"]).as<TS<double>>();
    };
    const auto maximum = std::numeric_limits<double>::max();
    const auto quarter_ulp = std::ldexp(1.0, 969);
    const auto updates = input<TSF<Trades>>({
        {{{"id", i64{1}}, {"venue", symbol{"X"}}, {"price", maximum}},
         {{"id", i64{2}}, {"venue", symbol{"X"}}, {"price", quarter_ulp}},
         {{"id", i64{3}}, {"venue", symbol{"X"}}, {"price", quarter_ulp}},
         {{"id", i64{4}}, {"venue", symbol{"X"}}, {"price", -quarter_ulp}}},
    });

    CHECK(run_graph(graph, updates).equals<double>({maximum}));
}

TEST_CASE("grouped sums accept wiring-time aggregation names and independent graph instances",
          "[feature:operator][schema:unnamed][declaration:runtime][feature:state]") {
    const auto graph = [](wp<TSF<Trades>> trades) {
        const auto name = symbol{"quantity"};
        const auto sum = operators::sum_(col("size"));
        const auto assignments = std::array{WiringArgument{name, sum}};
        return frame::group_by(trades, "venue").agg(std::span<const WiringArgument>{assignments});
    };
    const auto updates = input<TSF<Trades>>({
        {{{"id", i64{1}}, {"venue", symbol{"X"}}, {"size", i64{4}}}},
        {{{"id", i64{1}}, {"size", i64{8}}}},
    });
    CHECK(run_graph(graph, updates).equals({
        {{{"venue", symbol{"X"}}, {"quantity", i64{4}}}},
        {{{"venue", symbol{"X"}}, {"quantity", i64{8}}}},
    }));
    CHECK(run_graph(graph, updates).equals({
        {{{"venue", symbol{"X"}}, {"quantity", i64{4}}}},
        {{{"venue", symbol{"X"}}, {"quantity", i64{8}}}},
    }));
}
// A separately supplied aggregation exercises the extension contract with a nonnumeric operand.
class NonNullAggregation {
  public:
    static constexpr auto input_retention = AggregationInputRetention::validity;

    NonNullAggregation(allocator, AggregationInput<string> input) : input_{input} {}

    static inline std::size_t updated_rows{};
    static inline std::size_t moved_rows{};

    void add_group(std::uint32_t group) { counts_.emplace(group, 0); }
    void erase_group(std::uint32_t group) { counts_.erase(group); }
    void remove(std::span<const row_id_t> rows, std::span<const std::uint32_t> groups) {
        for (auto position = std::size_t{}; position != rows.size(); ++position)
            if (input_.is_valid(rows[position]))
                --counts_.at(groups[position]);
    }
    void move(std::span<const row_id_t> rows, std::span<const std::uint32_t> previous,
              std::span<const std::uint32_t> groups) {
        moved_rows += rows.size();
        for (auto position = std::size_t{}; position != rows.size(); ++position) {
            if (!input_.is_valid(rows[position]))
                continue;
            --counts_.at(previous[position]);
            ++counts_.at(groups[position]);
        }
    }
    void update(std::span<const row_id_t> rows, std::span<const std::uint32_t> groups,
                const ColumnBatch<string> &values) {
        updated_rows += rows.size();
        remove(rows, groups);
        for (auto position = std::size_t{}; position != rows.size(); ++position) {
            if (!values.is_valid(position))
                continue;
            ++counts_.at(groups[position]);
        }
    }
    i64 result(std::uint32_t group, const AggregationRows &) {
        return counts_.at(group);
    }

  private:
    AggregationInput<string> input_;
    std::unordered_map<std::uint32_t, i64> counts_;
};

const ScalarDispatch<AggregationFunctionAdapter> &nonnull_kernels() {
    static auto registry = ScalarDispatch<AggregationFunctionAdapter>{};
    static const auto registered = [&] {
        static_cast<void>(register_aggregation_function<i64, string, NonNullAggregation>(registry));
        return true;
    }();
    static_cast<void>(registered);
    return registry;
}

TEST_CASE("aggregation kernels update only changed operands and move cached contributions on key changes",
          "[feature:operator][transition:update][transition:removal][scalar:string][feature:state]") {
    struct GroupValues {
        symbol venue;
        i64 total;
        i64 notes;
    };

    NonNullAggregation::updated_rows = 0;
    NonNullAggregation::moved_rows = 0;
    auto processed = std::vector<std::size_t>{};
    auto moved = std::vector<std::size_t>{};
    auto changed_columns = std::vector<std::array<bool, 3>>{};
    auto observed = std::vector<std::vector<GroupValues>>{};
    const auto observe = node([&](In<TSF<RESULT>> input, Out<TS<i64>> output) {
        processed.push_back(NonNullAggregation::updated_rows);
        moved.push_back(NonNullAggregation::moved_rows);
        changed_columns.push_back({input.column("venue").modified(), input.column("total").modified(),
                                   input.column("notes").modified()});
        auto rows = std::vector<GroupValues>{};
        const auto venues = input.column("venue").input<symbol>();
        const auto totals = input.column("total").input<i64>();
        const auto notes = input.column("notes").input<i64>();
        input.for_each_row([&](row_id_t id, std::size_t) {
            rows.push_back({*venues.cell(id), *totals.cell(id), *notes.cell(id)});
        });
        observed.push_back(std::move(rows));
        output.set(static_cast<i64>(input.size()));
    });
    const auto graph = [&](wp<TSF<Trades>> input) {
        const auto count = bundle<AggregationExpression>(
            "operation"_n = ScalarValue<AggregationOperation>{&nonnull_kernels()}, "operand"_n = col("note"));
        const auto result = frame::group_by(input, "venue").agg(
            "total"_n = operators::sum_(col("size")), "notes"_n = count);
        return observe(result);
    };
    CHECK(run_graph(graph, input<TSF<Trades>>({
        {{{"id", i64{1}}, {"venue", symbol{"X"}}, {"size", i64{5}}, {"note", "one"}},
         {{"id", i64{2}}, {"venue", symbol{"X"}}, {"size", i64{7}}, {"note", NULL_VALUE}},
         {{"id", i64{3}}, {"venue", symbol{"Y"}}, {"size", i64{9}}, {"note", "three"}}},
        {{{"id", i64{1}}, {"size", i64{8}}}},
        {{{"id", i64{2}}, {"note", "two"}}},
        {{{"id", i64{1}}, {"venue", symbol{"Y"}}}},
        {literal::REMOVE({{"id", i64{1}}})},
    })).equals<i64>({2, 2, 2, 2, 2}));
    CHECK(processed == std::vector<std::size_t>{3, 3, 4, 4, 4});
    CHECK(moved == std::vector<std::size_t>{0, 0, 0, 1, 1});
    REQUIRE(changed_columns.size() == 5);
    CHECK(changed_columns[1] == std::array{false, true, false});
    CHECK(changed_columns[2] == std::array{false, false, true});
    REQUIRE(observed.size() == 5);
    const auto check_group = [](const auto &groups, symbol venue, i64 total, i64 notes) {
        const auto found = std::ranges::find(groups, venue, &GroupValues::venue);
        REQUIRE(found != groups.end());
        CHECK(found->total == total);
        CHECK(found->notes == notes);
    };
    check_group(observed[0], symbol{"X"}, 12, 1);
    check_group(observed[0], symbol{"Y"}, 9, 1);
    check_group(observed[1], symbol{"X"}, 15, 1);
    check_group(observed[1], symbol{"Y"}, 9, 1);
    check_group(observed[2], symbol{"X"}, 15, 2);
    check_group(observed[2], symbol{"Y"}, 9, 1);
    check_group(observed[3], symbol{"X"}, 7, 1);
    check_group(observed[3], symbol{"Y"}, 17, 2);
    check_group(observed[4], symbol{"X"}, 7, 1);
    check_group(observed[4], symbol{"Y"}, 9, 1);
}

class CountLabelAggregation : public NonNullAggregation {
  public:
    using NonNullAggregation::NonNullAggregation;

    std::optional<std::string_view> result(std::uint32_t group, const AggregationRows &membership) {
        const auto count = NonNullAggregation::result(group, membership);
        if (count == 0)
            return std::nullopt;
        label_ = std::to_string(count) + " non-null values in this group";
        return label_;
    }

  private:
    std::string label_;
};

class ThrowAfterStagedStringsAggregation : public NonNullAggregation {
  public:
    using NonNullAggregation::NonNullAggregation;

    static inline std::size_t result_calls{};

    std::string_view result(std::uint32_t, const AggregationRows &) {
        if (++result_calls == 4)
            throw std::runtime_error{"group result failed after staging three strings"};
        return label_;
    }

  private:
    std::string label_ = std::string(256, 'x');
};

TEST_CASE("grouped publication finalizes staged strings when aggregation throws",
          "[feature:operator][scalar:string][transition:addition][exception]") {
    auto functions = ScalarDispatch<AggregationFunctionAdapter>{};
    static_cast<void>(register_aggregation_function<string, string, ThrowAfterStagedStringsAggregation>(functions));
    ThrowAfterStagedStringsAggregation::result_calls = 0;
    const auto graph = [&](wp<TSF<Trades>> input) {
        const auto labels = bundle<AggregationExpression>(
            "operation"_n = ScalarValue<AggregationOperation>{&functions}, "operand"_n = col("note"));
        return frame::group_by(input, "venue").agg("label"_n = labels);
    };

    CHECK_THROWS_MATCHES(
        run_graph(graph, input<TSF<Trades>>({
                             {{{"id", i64{1}}, {"venue", symbol{"A"}}, {"note", "first"}},
                              {{"id", i64{2}}, {"venue", symbol{"B"}}, {"note", "second"}},
                              {{"id", i64{3}}, {"venue", symbol{"C"}}, {"note", "third"}},
                              {{"id", i64{4}}, {"venue", symbol{"D"}}, {"note", "fourth"}}},
                         })),
        std::runtime_error,
        Catch::Matchers::MessageMatches(
            Catch::Matchers::ContainsSubstring("group result failed after staging three strings")));
    CHECK(ThrowAfterStagedStringsAggregation::result_calls == 4);
}

TEST_CASE("grouped aggregations preserve copied and independent arithmetic expressions",
          "[feature:operator][transition:update]") {
    auto observed = std::vector<std::array<bool, 3>>{};
    auto results = std::vector<std::pair<i64, double>>{};
    const auto observe = node([&](In<TSF<RESULT>> input, In<TS<i64>> tick, Out<TS<i64>> output) {
        observed.push_back({input.column("total").modified(), input.column("mean").modified(),
                            input.column("independent").modified()});
        const auto totals = input.column("total").input<i64>();
        const auto means = input.column("mean").input<double>();
        const auto independent = input.column("independent").input<i64>();
        input.for_each_row([&](row_id_t id, std::size_t) {
            results.emplace_back(*totals.cell(id), *means.cell(id));
            CHECK(*independent.cell(id) == *totals.cell(id));
        });
        output.set(*tick);
    });
    const auto graph = [&](wp<TSF<Trades>> trades, wp<TS<i64>> tick) {
        const auto shared = col("size") * i64{2} + i64{1};
        const auto copied = shared;
        const auto independent = col("size") * i64{2} + i64{1};
        CHECK(shared.identity() == copied.identity());
        CHECK(shared.identity() != independent.identity());
        const auto grouped = frame::group_by(trades, "venue").agg(
            "total"_n = operators::sum_(shared), "mean"_n = operators::mean(copied),
            "independent"_n = operators::sum_(independent));
        return observe(grouped, tick);
    };
    const auto updates = input<TSF<Trades>>({
        {{{"id", i64{1}}, {"venue", symbol{"X"}}, {"size", i64{2}}},
         {{"id", i64{2}}, {"venue", symbol{"X"}}, {"size", i64{4}}}},
        {{{"id", i64{1}}, {"size", i64{3}}}},
    });

    CHECK(run_graph(graph, updates, std::array<i64, 2>{0, 1}).equals<i64>({0, 1}));
    CHECK(observed == std::vector<std::array<bool, 3>>{{true, true, true}, {true, true, true}});
    CHECK(results == std::vector<std::pair<i64, double>>{{14, 7.0}, {16, 8.0}});
}

auto counted_expression_rows = std::vector<std::size_t>{};

void counted_multiply(std::span<const row_id_t> ids, const ColumnOperandBatch<double> &price,
                      const ColumnOperandBatch<double> &factor, MutableColumnBatch<double> output) {
    counted_expression_rows.push_back(ids.size());
    for (auto position = std::size_t{}; position != ids.size(); ++position) {
        const auto valid = price.is_valid(position) && factor.is_valid(position);
        output.set_valid(position, valid);
        if (valid)
            output.set_value(position, price.value(position) * factor.value(position));
    }
}

TEST_CASE("grouped aggregations reuse mixed operands and keep equal operands independent",
          "[feature:operator][transition:update]") {
    register_column_block_function<double, double, double>();
    counted_expression_rows.clear();
    auto observed = std::vector<std::array<bool, 4>>{};
    auto results = std::vector<std::array<double, 4>>{};
    const auto observe = node([&](In<TSF<RESULT>> input, In<TS<i64>> tick, Out<TS<i64>> output) {
        observed.push_back({input.column("total").modified(), input.column("mean").modified(),
                            input.column("equal_a").modified(), input.column("equal_b").modified()});
        auto values = std::array<double, 4>{};
        const auto total = input.column("total").input<double>();
        const auto mean = input.column("mean").input<double>();
        const auto equal_a = input.column("equal_a").input<double>();
        const auto equal_b = input.column("equal_b").input<double>();
        input.for_each_row([&](row_id_t id, std::size_t) {
            values = {*total.cell(id), *mean.cell(id), *equal_a.cell(id), *equal_b.cell(id)};
        });
        results.push_back(values);
        output.set(*tick);
    });
    const auto graph = [&](wp<TSF<Trades>> trades, wp<TS<double>> factor, wp<TS<i64>> tick) {
        const auto price = select_column<"price">(trades);
        const auto multiply = ColumnBlockFunction<double, double, double>{&counted_multiply};
        const auto counted = make_column_expression(multiply, price, factor);
        const auto shared = col("price") + counted;
        const auto shared_copy = shared;
        const auto equal_a = col("price") + counted;
        const auto equal_b = col("price") + counted;
        CHECK(static_cast<WiringPoint>(shared).record()->source_identity() ==
              static_cast<WiringPoint>(shared_copy).record()->source_identity());
        CHECK(static_cast<WiringPoint>(equal_a).record()->source_identity() !=
              static_cast<WiringPoint>(equal_b).record()->source_identity());
        const auto grouped = frame::group_by(trades, "venue").agg(
            "total"_n = operators::sum_(shared), "mean"_n = operators::mean(shared_copy),
            "equal_a"_n = operators::sum_(equal_a), "equal_b"_n = operators::sum_(equal_b));
        return observe(grouped, tick);
    };
    const auto updates = input<TSF<Trades>>({
        {{{"id", i64{1}}, {"venue", symbol{"X"}}, {"price", 2.0}},
         {{"id", i64{2}}, {"venue", symbol{"X"}}, {"price", 4.0}}},
        literal::SKIP,
        {{{"id", i64{1}}, {"price", 5.0}}},
    });

    CHECK(run_graph(graph, updates, input<TS<double>>({2.0, 3.0, literal::SKIP}),
                    std::array<i64, 3>{0, 1, 2})
              .equals<i64>({0, 1, 2}));
    CHECK(observed == std::vector<std::array<bool, 4>>{{true, true, true, true},
                                                        {true, true, true, true},
                                                        {true, true, true, true}});
    CHECK(results == std::vector<std::array<double, 4>>{{18.0, 9.0, 18.0, 18.0},
                                                        {24.0, 12.0, 24.0, 24.0},
                                                        {36.0, 18.0, 36.0, 36.0}});
    CHECK(counted_expression_rows == std::vector<std::size_t>{2, 2, 2, 2, 2, 2, 1, 1, 1});
}

class NonNullFlagAggregation : public NonNullAggregation {
  public:
    using NonNullAggregation::NonNullAggregation;

    bool result(std::uint32_t group, const AggregationRows &membership) {
        return NonNullAggregation::result(group, membership) != 0;
    }
};

class NotePresenceAggregation : public NonNullAggregation {
  public:
    using NonNullAggregation::NonNullAggregation;

    symbol result(std::uint32_t group, const AggregationRows &membership) {
        return NonNullAggregation::result(group, membership) == 0 ? symbol{"missing"} : symbol{"present"};
    }
};

TEST_CASE("grouped publication batches large outputs and preserves sparse typed deltas",
          "[feature:operator][transition:addition][transition:update][transition:removal]") {
    auto flag_kernels = ScalarDispatch<AggregationFunctionAdapter>{};
    auto note_kernels = ScalarDispatch<AggregationFunctionAdapter>{};
    auto label_kernels = ScalarDispatch<AggregationFunctionAdapter>{};
    static_cast<void>(register_aggregation_function<bool, string, NonNullFlagAggregation>(flag_kernels));
    static_cast<void>(register_aggregation_function<symbol, string, NotePresenceAggregation>(note_kernels));
    static_cast<void>(register_aggregation_function<string, string, CountLabelAggregation>(label_kernels));

    auto source_rows = std::vector<row_id_t>{};
    source_rows.reserve(300);
    const auto source = node([&](In<TS<i64>> tick, Out<TSF<Trades>> output) {
        switch (*tick) {
        case 0:
            for (auto index = i64{}; index != 300; ++index) {
                const auto venue = symbol{std::to_string(index)};
                const auto id = output.add(Row<Trades>{.id = index,
                                                       .venue = venue,
                                                       .size = index,
                                                       .price = 0.0,
                                                       .note = std::string_view{"initial"}});
                if (index % 2 == 0)
                    output.set(id, RowPatch<Trades>{.note = std::nullopt});
                source_rows.push_back(id);
            }
            break;
        case 1:
            output.set(source_rows[17], RowPatch<Trades>{.size = 1000});
            break;
        case 2:
            output.set(source_rows[130], RowPatch<Trades>{.note = std::string_view{"updated"}});
            break;
        case 3:
            CHECK(output.erase(source_rows[42]));
            break;
        case 4:
            output.set(source_rows[200], RowPatch<Trades>{.price = 12.5});
            break;
        default:
            break;
        }
    });

    struct GroupValues {
        row_id_t output_row{no_row};
        i64 total{};
        bool flag{};
        symbol note_state;
        std::optional<std::string> label;
    };
    struct Changes {
        std::size_t size{};
        std::vector<row_id_t> total{};
        std::vector<row_id_t> flag{};
        std::vector<row_id_t> note_state{};
        std::vector<row_id_t> label{};
        std::vector<row_id_t> removed{};
        GroupValues seventeen{};
        GroupValues one_thirty{};
        GroupValues forty_two{};
        GroupValues two_fifty_five{};
        GroupValues two_fifty_six{};
        GroupValues two_ninety_nine{};
    };
    auto changes = std::vector<Changes>{};
    const auto observe = node([&](In<TSF<RESULT>> result, In<TS<i64>> tick, Out<TS<i64>> output) {
        auto change = Changes{};
        change.size = result.size();
        const auto venues = result.column("venue").input<symbol>();
        const auto totals = result.column("total").input<i64>();
        const auto flags = result.column("has_note").input<bool>();
        const auto note_states = result.column("note_state").input<symbol>();
        const auto labels = result.column("label").input<string>();
        totals.for_each_changed([&](row_id_t id) { change.total.push_back(id); });
        flags.for_each_changed([&](row_id_t id) { change.flag.push_back(id); });
        note_states.for_each_changed([&](row_id_t id) { change.note_state.push_back(id); });
        labels.for_each_changed([&](row_id_t id) { change.label.push_back(id); });
        result.for_each_removed([&](row_id_t id) { change.removed.push_back(id); });
        result.for_each_row([&](row_id_t id, std::size_t) {
            const auto venue = *venues.cell(id);
            const auto label = labels.cell(id);
            const auto label_value = label ? std::optional<std::string>{std::string{*label}} : std::nullopt;
            const auto values = GroupValues{id, *totals.cell(id), *flags.cell(id), *note_states.cell(id),
                                            label_value};
            if (venue == symbol{"17"})
                change.seventeen = values;
            if (venue == symbol{"130"})
                change.one_thirty = values;
            if (venue == symbol{"42"})
                change.forty_two = values;
            if (venue == symbol{"255"})
                change.two_fifty_five = values;
            if (venue == symbol{"256"})
                change.two_fifty_six = values;
            if (venue == symbol{"299"})
                change.two_ninety_nine = values;
        });
        changes.push_back(std::move(change));
        output.set(*tick);
    });
    const auto graph = [&](wp<TS<i64>> tick) {
        const auto large = bundle<AggregationExpression>(
            "operation"_n = ScalarValue<AggregationOperation>{&flag_kernels}, "operand"_n = col("note"));
        const auto note_state = bundle<AggregationExpression>(
            "operation"_n = ScalarValue<AggregationOperation>{&note_kernels}, "operand"_n = col("note"));
        const auto label = bundle<AggregationExpression>(
            "operation"_n = ScalarValue<AggregationOperation>{&label_kernels}, "operand"_n = col("note"));
        const auto grouped = frame::group_by(source(tick), "venue").agg(
            "total"_n = operators::sum_(col("size")), "has_note"_n = large, "note_state"_n = note_state,
            "label"_n = label);
        return observe(grouped, tick);
    };

    CHECK(run_graph(graph, std::array<i64, 5>{0, 1, 2, 3, 4}).equals<i64>({0, 1, 2, 3, 4}));
    REQUIRE(changes.size() == 5);
    CHECK(changes[0].size == 300);
    CHECK(changes[0].total.size() == 300);
    CHECK(changes[0].flag.size() == 300);
    CHECK(changes[0].note_state.size() == 300);
    CHECK(changes[0].label.size() == 300);
    CHECK(changes[0].two_fifty_five.total == 255);
    CHECK(changes[0].two_fifty_five.flag);
    CHECK(changes[0].two_fifty_five.note_state == symbol{"present"});
    CHECK(changes[0].two_fifty_five.label == "1 non-null values in this group");
    CHECK(changes[0].two_fifty_six.total == 256);
    CHECK_FALSE(changes[0].two_fifty_six.flag);
    CHECK(changes[0].two_fifty_six.note_state == symbol{"missing"});
    CHECK_FALSE(changes[0].two_fifty_six.label);
    CHECK(changes[0].two_ninety_nine.total == 299);
    CHECK(changes[0].two_ninety_nine.flag);
    CHECK(changes[0].two_ninety_nine.note_state == symbol{"present"});
    CHECK(changes[0].two_ninety_nine.label == "1 non-null values in this group");
    CHECK(changes[1].size == 300);
    CHECK(changes[1].total == std::vector<row_id_t>{changes[1].seventeen.output_row});
    CHECK(changes[1].flag.empty());
    CHECK(changes[1].note_state.empty());
    CHECK(changes[1].label.empty());
    CHECK(changes[1].seventeen.total == 1000);
    CHECK(changes[1].seventeen.flag);
    CHECK(changes[2].total.empty());
    CHECK(changes[2].flag == std::vector<row_id_t>{changes[2].one_thirty.output_row});
    CHECK(changes[2].note_state == std::vector<row_id_t>{changes[2].one_thirty.output_row});
    CHECK(changes[2].label == std::vector<row_id_t>{changes[2].one_thirty.output_row});
    CHECK(changes[2].one_thirty.flag);
    CHECK(changes[2].one_thirty.note_state == symbol{"present"});
    CHECK(changes[2].one_thirty.label == "1 non-null values in this group");
    CHECK(changes[3].size == 299);
    CHECK(changes[3].removed == std::vector<row_id_t>{changes[0].forty_two.output_row});
    CHECK(changes[3].total.empty());
    CHECK(changes[3].flag.empty());
    CHECK(changes[3].note_state.empty());
    CHECK(changes[3].label.empty());
    CHECK(changes[4].size == 299);
    CHECK(changes[4].total.empty());
    CHECK(changes[4].flag.empty());
    CHECK(changes[4].note_state.empty());
    CHECK(changes[4].label.empty());
    CHECK(changes[4].removed.empty());
}

TEST_CASE("aggregation registration reports duplicates and retains the first handler", "[feature:dispatch]") {
    auto functions = ScalarDispatch<AggregationFunctionAdapter>{};
    CHECK(register_aggregation_function<i64, string, NonNullAggregation>(functions));
    const auto *first = functions.find(cpp_scalar_type<string>());
    REQUIRE(first != nullptr);
    const auto original = *first;

    CHECK_FALSE(register_aggregation_function<string, string, CountLabelAggregation>(functions));
    const auto *registered = functions.find(cpp_scalar_type<string>());
    REQUIRE(registered != nullptr);
    CHECK(registered->result_type == original.result_type);
    CHECK(registered->create == original.create);
    CHECK(registered->result_type == &cpp_scalar_type<i64>());
}

TEST_CASE("aggregation adapters own nullable string results across groups and ticks",
          "[feature:dispatch][feature:operator][scalar:string][transition:update][transition:removal]") {
    auto functions = ScalarDispatch<AggregationFunctionAdapter>{};
    static_cast<void>(register_aggregation_function<string, string, CountLabelAggregation>(functions));
    const auto graph = [&](wp<TSF<Trades>> input) {
        const auto label = bundle<AggregationExpression>(
            "operation"_n = ScalarValue<AggregationOperation>{&functions}, "operand"_n = col("note"));
        return frame::group_by(input, "venue").agg("label"_n = label);
    };
    CHECK(run_graph(graph, input<TSF<Trades>>({
        {{{"id", i64{1}}, {"venue", symbol{"X"}}, {"note", "one"}},
         {{"id", i64{2}}, {"venue", symbol{"Y"}}, {"note", "two"}},
         {{"id", i64{3}}, {"venue", symbol{"Y"}}, {"note", "three"}},
         {{"id", i64{4}}, {"venue", symbol{"Z"}}, {"note", NULL_VALUE}}},
        {{{"id", i64{1}}, {"note", NULL_VALUE}}, {{"id", i64{4}}, {"note", "four"}}},
        {literal::REMOVE({{"id", i64{3}}})},
    })).equals({
        {{{"venue", symbol{"X"}}, {"label", "1 non-null values in this group"}},
         {{"venue", symbol{"Y"}}, {"label", "2 non-null values in this group"}},
         {{"venue", symbol{"Z"}}, {"label", NULL_VALUE}}},
        {{{"venue", symbol{"X"}}, {"label", NULL_VALUE}},
         {{"venue", symbol{"Z"}}, {"label", "1 non-null values in this group"}}},
        {{{"venue", symbol{"Y"}}, {"label", "1 non-null values in this group"}}},
    }));
}

TEST_CASE("aggregation expressions execute inside the aggregation node",
          "[feature:operator][feature:wiring][schema:unnamed][declaration:runtime]") {
    auto wiring = GraphWiring{};
    const auto context = WiringContext{wiring};
    const auto source = node([](Out<TSF<Trades>>) {});
    const auto grouped = frame::group_by(source(), "venue").agg(
        "notional"_n = operators::sum_(col("price") * frame::convert<double>(col("size"))));
    wiring.require_materialisation(grouped, grouped.type());
    wiring.finalize();
    for (const auto &node : wiring.nodes())
        CHECK(dynamic_cast<const ColumnSeriesType *>(node.signature().output) == nullptr);
}


TEST_CASE("grouped and column sums handle swapped source row IDs without replacing groups",
          "[feature:operator][series:reference][feature:sampling][transition:update]") {
    const auto choose = node([](In<TS<bool>> select, In<REF<TSF<SCHEMA>>> first,
                                In<REF<TSF<SCHEMA>>> second, Out<REF<TSF<SCHEMA>>> output) {
        output.copy(*select ? second : first);
    });
    auto row_ids = std::vector<row_id_t>{};
    auto removals = std::vector<row_id_t>{};
    const auto observe = node([&](In<TSF<RESULT>> grouped, In<TS<i64>> total, Out<TS<i64>> output) {
        REQUIRE(grouped.size() == 1);
        grouped.for_each_row([&](row_id_t id, std::size_t) {
            row_ids.push_back(id);
            CHECK(grouped.column("total").input<i64>().cell(id) == *total);
        });
        grouped.for_each_removed([&](row_id_t id) { removals.push_back(id); });
        output.set(*total);
    });
    const auto graph = [&](wp<TS<bool>> select, wp<TSF<SCHEMA>> first, wp<TSF<SCHEMA>> second) {
        const auto selected = choose(select, first, second);
        const auto grouped = frame::group_by(selected, "venue").agg("total"_n = operators::sum_(col("size")));
        const auto total = operators::sum_(select_column<i64>(selected, symbol{"size"}));
        return observe(grouped, total);
    };
    const auto first = input<TSF<Trades>>({
        {{{"id", i64{1}}, {"venue", symbol{"X"}}, {"size", i64{5}}},
         {{"id", i64{2}}, {"venue", symbol{"X"}}, {"size", i64{7}}}},
        literal::SKIP, literal::SKIP, {{{"id", i64{1}}, {"size", i64{6}}}}});
    const auto second = input<TSF<Trades>>({
        {{{"id", i64{2}}, {"venue", symbol{"X"}}, {"size", i64{11}}},
         {{"id", i64{1}}, {"venue", symbol{"X"}}, {"size", i64{13}}}},
        literal::SKIP, literal::SKIP, literal::SKIP});
    CHECK(run_graph(graph, std::array{false, true, false, false}, first, second).equals<i64>({12, 24, 12, 13}));
    REQUIRE(row_ids.size() == 4);
    CHECK(row_ids[0] == row_ids[1]);
    CHECK(row_ids[0] == row_ids[2]);
    CHECK(row_ids[0] == row_ids[3]);
    CHECK(removals.empty());
}

TEST_CASE("group-by remapping keeps common groups and updates changed group membership",
          "[feature:operator][series:reference][feature:sampling][transition:update][transition:removal]") {
    struct GroupRow {
        symbol venue;
        i64 total;
        row_id_t row;
    };

    auto observed = std::vector<std::vector<GroupRow>>{};
    auto removed = std::vector<std::vector<row_id_t>>{};
    auto source_row_ids = std::vector<std::array<row_id_t, 2>>{};
    const auto choose = node([](In<TS<bool>> select, In<REF<TSF<SCHEMA>>> first,
                                In<REF<TSF<SCHEMA>>> second, Out<REF<TSF<SCHEMA>>> output) {
        output.copy(*select ? second : first);
    });
    const auto observe = node([&](In<TSF<Trades>> source, In<TSF<RESULT>> grouped, Out<TS<i64>> output) {
        auto ids = std::array<row_id_t, 2>{};
        const auto source_keys = source.column("id").input<i64>();
        source.for_each_row([&](row_id_t id, std::size_t) {
            const auto key = *source_keys.cell(id);
            ids[static_cast<std::size_t>(key - 1)] = id;
        });
        source_row_ids.push_back(ids);

        auto rows = std::vector<GroupRow>{};
        const auto venues = grouped.column("venue").input<symbol>();
        const auto totals = grouped.column("total").input<i64>();
        grouped.for_each_row([&](row_id_t id, std::size_t) {
            rows.push_back({*venues.cell(id), *totals.cell(id), id});
        });
        observed.push_back(std::move(rows));

        auto removed_rows = std::vector<row_id_t>{};
        grouped.for_each_removed([&](row_id_t id) { removed_rows.push_back(id); });
        removed.push_back(std::move(removed_rows));
        output.set(static_cast<i64>(grouped.size()));
    });
    const auto graph = [&](wp<TS<bool>> select, wp<TSF<SCHEMA>> first, wp<TSF<SCHEMA>> second) {
        const auto source = choose(select, first, second);
        const auto grouped = frame::group_by(source, "venue").agg("total"_n = operators::sum_(col("size")));
        return observe(source, grouped);
    };
    const auto first = input<TSF<Trades>>({
        {{{"id", i64{1}}, {"venue", symbol{"X"}}, {"size", i64{5}}},
         {{"id", i64{2}}, {"venue", symbol{"Y"}}, {"size", i64{7}}}},
        literal::SKIP,
        literal::SKIP,
    });
    const auto second = input<TSF<Trades>>({
        {{{"id", i64{2}}, {"venue", symbol{"Z"}}, {"size", i64{13}}},
         {{"id", i64{1}}, {"venue", symbol{"Y"}}, {"size", i64{11}}}},
        literal::SKIP,
        literal::SKIP,
    });

    CHECK(run_graph(graph, std::array{false, true, false}, first, second).equals<i64>({2, 2, 2}));
    REQUIRE(observed.size() == 3);
    REQUIRE(source_row_ids.size() == 3);
    CHECK(source_row_ids[0][0] == source_row_ids[1][1]);
    CHECK(source_row_ids[0][1] == source_row_ids[1][0]);
    CHECK(source_row_ids[0][0] == source_row_ids[2][0]);
    CHECK(source_row_ids[0][1] == source_row_ids[2][1]);

    const auto find_group = [](const auto &groups, symbol venue) {
        return std::ranges::find(groups, venue, &GroupRow::venue);
    };
    const auto common_first = find_group(observed[0], symbol{"Y"});
    const auto common_second = find_group(observed[1], symbol{"Y"});
    const auto common_third = find_group(observed[2], symbol{"Y"});
    REQUIRE(common_first != observed[0].end());
    REQUIRE(common_second != observed[1].end());
    REQUIRE(common_third != observed[2].end());
    CHECK(common_first->total == 7);
    CHECK(common_second->total == 11);
    CHECK(common_third->total == 7);
    CHECK(common_first->row == common_second->row);
    CHECK(common_first->row == common_third->row);

    const auto first_x = find_group(observed[0], symbol{"X"});
    REQUIRE(first_x != observed[0].end());
    CHECK(first_x->total == 5);
    CHECK(find_group(observed[1], symbol{"X"}) == observed[1].end());
    const auto second_z = find_group(observed[1], symbol{"Z"});
    REQUIRE(second_z != observed[1].end());
    CHECK(second_z->total == 13);
    const auto third_x = find_group(observed[2], symbol{"X"});
    REQUIRE(third_x != observed[2].end());
    CHECK(third_x->total == 5);
    CHECK(find_group(observed[2], symbol{"Z"}) == observed[2].end());
    REQUIRE(removed.size() == 3);
    REQUIRE(removed[1].size() == 1);
    CHECK(removed[1][0] == first_x->row);
    REQUIRE(removed[2].size() == 1);
    CHECK(removed[2][0] == second_z->row);
}

TEST_CASE("grouped aggregates match a full recomputation after mixed mutations",
          "[feature:operator][transition:addition][transition:update][transition:removal]"
          "[scalar:string][feature:state]") {
    struct ModelRow {
        i64 id;
        std::optional<symbol> venue;
        std::optional<i64> size;
        std::optional<std::string> note;
    };
    struct GroupValue {
        std::optional<symbol> venue;
        i64 total;
        i64 notes;
    };

    const auto full_recompute = [](const std::vector<ModelRow> &rows) {
        auto groups = std::vector<GroupValue>{};
        for (const auto &row : rows) {
            auto group = std::ranges::find(groups, row.venue, &GroupValue::venue);
            if (group == groups.end()) {
                groups.push_back({row.venue, 0, 0});
                group = std::prev(groups.end());
            }
            if (row.size)
                group->total += *row.size;
            if (row.note)
                ++group->notes;
        }
        return groups;
    };

    auto observed = std::vector<std::vector<GroupValue>>{};
    const auto graph = [](wp<TSF<Trades>> input) {
        const auto notes = bundle<AggregationExpression>(
            "operation"_n = ScalarValue<AggregationOperation>{&nonnull_kernels()}, "operand"_n = col("note"));
        return frame::group_by(input, "venue").agg("total"_n = operators::sum_(col("size")), "notes"_n = notes);
    };
    const auto observe = node([&](In<TSF<RESULT>> input, Out<TS<i64>> output) {
        auto groups = std::vector<GroupValue>{};
        const auto venues = input.column("venue").input<symbol>();
        const auto totals = input.column("total").input<i64>();
        const auto notes = input.column("notes").input<i64>();
        input.for_each_row([&](row_id_t id, std::size_t) {
            groups.push_back({venues.cell(id), *totals.cell(id), *notes.cell(id)});
        });
        observed.push_back(std::move(groups));
        output.set(static_cast<i64>(input.size()));
    });
    const auto observed_graph = [&](wp<TSF<Trades>> input) { return observe(graph(input)); };

    const auto updates = input<TSF<Trades>>({
        {{{"id", i64{1}}, {"venue", symbol{"X"}}, {"size", i64{2}}, {"note", "a"}},
         {{"id", i64{2}}, {"venue", NULL_VALUE}, {"size", NULL_VALUE}, {"note", NULL_VALUE}},
         {{"id", i64{3}}, {"venue", symbol{"Y"}}, {"size", i64{4}}, {"note", "b"}}},
        {{{"id", i64{1}}, {"venue", symbol{"Y"}}, {"size", i64{6}}},
         {{"id", i64{2}}, {"venue", symbol{"X"}}, {"size", i64{3}}, {"note", "c"}},
         {{"id", i64{4}}, {"venue", symbol{"X"}}, {"size", i64{-1}}, {"note", NULL_VALUE}}},
        {{{"id", i64{1}}, {"size", i64{7}}, {"note", NULL_VALUE}},
         literal::REMOVE({{"id", i64{3}}}),
         literal::REMOVE({{"id", i64{4}}})},
        {{{"id", i64{2}}, {"venue", NULL_VALUE}, {"size", NULL_VALUE}, {"note", NULL_VALUE}},
         {{"id", i64{3}}, {"venue", NULL_VALUE}, {"size", i64{5}}, {"note", "d"}}},
        {literal::REMOVE({{"id", i64{1}}}),
         literal::REMOVE({{"id", i64{3}}}),
         {{"id", i64{2}}, {"venue", symbol{"Y"}}, {"size", i64{8}}, {"note", "f"}},
         {{"id", i64{5}}, {"venue", symbol{"Y"}}, {"size", i64{-2}}, {"note", "e"}}},
    });
    const auto full_rows = std::array{
        std::vector<ModelRow>{{1, symbol{"X"}, 2, std::string{"a"}},
                              {2, std::nullopt, std::nullopt, std::nullopt},
                              {3, symbol{"Y"}, 4, std::string{"b"}}},
        std::vector<ModelRow>{{1, symbol{"Y"}, 6, std::string{"a"}},
                              {2, symbol{"X"}, 3, std::string{"c"}},
                              {3, symbol{"Y"}, 4, std::string{"b"}},
                              {4, symbol{"X"}, -1, std::nullopt}},
        std::vector<ModelRow>{{1, symbol{"Y"}, 7, std::nullopt}, {2, symbol{"X"}, 3, std::string{"c"}}},
        std::vector<ModelRow>{{1, symbol{"Y"}, 7, std::nullopt},
                              {2, std::nullopt, std::nullopt, std::nullopt},
                              {3, std::nullopt, 5, std::string{"d"}}},
        std::vector<ModelRow>{{2, symbol{"Y"}, 8, std::string{"f"}}, {5, symbol{"Y"}, -2, std::string{"e"}}},
    };

    CHECK(run_graph(observed_graph, updates).equals<i64>({3, 2, 2, 2, 1}));
    REQUIRE(observed.size() == full_rows.size());
    for (auto tick = std::size_t{}; tick != full_rows.size(); ++tick) {
        const auto expected = full_recompute(full_rows[tick]);
        REQUIRE(observed[tick].size() == expected.size());
        for (const auto &group : expected) {
            const auto actual = std::ranges::find(observed[tick], group.venue, &GroupValue::venue);
            REQUIRE(actual != observed[tick].end());
            CHECK(actual->total == group.total);
            CHECK(actual->notes == group.notes);
        }
    }
}

TEST_CASE("grouped replacement reuses output slots before adding new groups",
          "[feature:operator][transition:removal][transition:addition]") {
    constexpr auto group_count = std::size_t{300};
    struct ReplacementObservation {
        std::vector<std::pair<symbol, i64>> groups;
        std::vector<row_id_t> slots;
    };
    struct ReplacementSource {
        In<TS<i64>> tick;
        State<std::array<row_id_t, 300>> rows;
        Out<TSF<Trades>> output;

        void evaluate() const {
            auto &row_ids = *rows;
            if (*tick == 0) {
                for (auto index = std::size_t{}; index != 300; ++index)
                    row_ids[index] = output.add(Row<Trades>{.id = static_cast<i64>(index + 1),
                                                            .venue = symbol{"old-" + std::to_string(index)},
                                                            .size = static_cast<i64>(index + 1),
                                                            .price = 0.0,
                                                            .note = std::string_view{}});
                return;
            }
            for (auto index = std::size_t{}; index != 300; ++index)
                output.set(row_ids[index], RowPatch<Trades>{.venue = symbol{"new-" + std::to_string(index)}});
        }
    };

    auto observed = std::array<ReplacementObservation, 2>{};
    const auto source = node<ReplacementSource>();
    const auto observe = node([&](In<TSF<RESULT>> input, In<TS<i64>> tick, Out<TS<i64>> output) {
        auto &observation = observed[static_cast<std::size_t>(*tick)];
        const auto storage = input.extension_descriptor();
        const auto *physical_rows = storage.column(0).physical_rows;
        const auto venues = input.column("venue").input<symbol>();
        const auto totals = input.column("total").input<i64>();
        input.for_each_row([&](row_id_t id, std::size_t) {
            observation.groups.emplace_back(*venues.cell(id), *totals.cell(id));
            observation.slots.push_back(physical_rows->slot_of(id));
        });
        output.set(*tick);
    });
    const auto graph = [&](wp<TS<i64>> tick) {
        const auto trades = source(tick);
        const auto grouped = frame::group_by(trades, "venue").agg("total"_n = operators::sum_(col("size")));
        return observe(grouped, tick);
    };

    CHECK(run_graph(graph, std::array<i64, 2>{0, 1}).equals<i64>({0, 1}));
    REQUIRE(observed[0].slots.size() == group_count);
    REQUIRE(observed[1].slots.size() == group_count);
    std::ranges::sort(observed[0].slots);
    std::ranges::sort(observed[1].slots);
    CHECK(observed[1].slots == observed[0].slots);
    REQUIRE(observed[1].groups.size() == group_count);
    for (auto index = std::size_t{}; index != group_count; ++index) {
        const auto venue = symbol{"new-" + std::to_string(index)};
        CHECK(std::ranges::find(observed[1].groups, std::pair{venue, static_cast<i64>(index + 1)}) !=
              observed[1].groups.end());
    }
}

} // namespace
