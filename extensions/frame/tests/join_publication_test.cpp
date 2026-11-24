#include <catch2/catch_test_macros.hpp>

#include <hg/frame/frame.hpp>
#include <hg/library.hpp>
#include <hg/run_graph.hpp>

#include <algorithm>
#include <array>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace hg;
using namespace hg::frame;
using namespace hg::literals;

template <template <typename, auto...> typename Field>
using PUBLICATION_LEFT = SchemaVariableDeclaration<"JOIN_PUBLICATION_LEFT">;
template <template <typename, auto...> typename Field>
using PUBLICATION_RIGHT = SchemaVariableDeclaration<"JOIN_PUBLICATION_RIGHT">;
template <template <typename, auto...> typename Field>
using PUBLICATION_RESULT = SchemaVariableDeclaration<"JOIN_PUBLICATION_RESULT">;

template <template <typename, auto...> typename Field> struct PublicationRows {
    Field<i64> id;
    Field<i64> group;
    Field<double> a;
    Field<double> b;

    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

template <template <typename, auto...> typename Field> struct PublicationUniqueRows {
    Field<i64> group;
    Field<double> value;

    static SchemaMetadata metadata() { return key_metadata<"group">(); }
};

template <template <typename, auto...> typename Field> struct PublicationComputedRows {
    Field<i64> group;
    Field<double> a;
    Field<double> b;

    static SchemaMetadata metadata() { return key_metadata<"group">(); }
};

TEST_CASE("owned join publishes exact disjoint column changes with runtime schemas",
          "[feature:operator][schema:unnamed][declaration:runtime][transition:update]"
          "[transition:addition][transition:removal]") {
    using Pair = std::pair<std::optional<i64>, std::optional<i64>>;
    struct Row {
        row_id_t id;
        std::optional<double> left_a;
        std::optional<double> left_b;
        std::optional<double> right_a;
        std::optional<double> right_b;
    };
    struct Observation {
        bool modified;
        std::map<Pair, Row> rows;
        std::vector<row_id_t> added;
        std::vector<row_id_t> removed;
        std::vector<row_id_t> changed;
        std::vector<item_id_t> updated_columns;
        std::map<std::string, std::vector<row_id_t>> column_modified;
    };
    auto observations = std::vector<Observation>{};
    const auto fields = std::array{
        SchemaField{symbol{"id"}, &cpp_scalar_type<i64>()},
        SchemaField{symbol{"group"}, &cpp_scalar_type<i64>()},
        SchemaField{symbol{"a"}, &cpp_scalar_type<double>()},
        SchemaField{symbol{"b"}, &cpp_scalar_type<double>()}};
    const auto &schema = anonymous_schema(fields, key_metadata<"id">());
    const auto &type = frame_series_type(schema, TimeSeriesGuarantee::ordinary);
    const auto observe = node([&](In<TSF<PUBLICATION_RESULT>> joined, In<TS<i64>> tick,
                                  Out<TS<i64>> output) {
        auto result = Observation{.modified = joined.modified()};
        if (const auto *added = joined.changes().added)
            result.added.assign(added->begin(), added->end());
        joined.for_each_changed([&](row_id_t id) { result.changed.push_back(id); });
        joined.for_each_removed([&](row_id_t id) { result.removed.push_back(id); });
        joined.for_each_updated([&](item_id_t field) { result.updated_columns.push_back(field); });
        for (auto field = std::size_t{}; field != joined.schema().field_count(); ++field) {
            const auto &definition = joined.schema().field(field);
            auto &modified = result.column_modified[std::string{definition.name.text()}];
            visit_cell_type(*definition.type, [&]<typename Cell>(std::type_identity<Cell>) {
                const auto column = joined.column(field).template input<Cell>();
                if (const auto *changes = column.changes().modified)
                    modified.assign(changes->begin(), changes->end());
            });
        }
        const auto left_ids = joined.column("id").input<i64>();
        const auto right_ids = joined.column("id_right").input<i64>();
        const auto left_a = joined.column("a").input<double>();
        const auto left_b = joined.column("b").input<double>();
        const auto right_a = joined.column("a_right").input<double>();
        const auto right_b = joined.column("b_right").input<double>();
        joined.for_each_row([&](row_id_t id, std::size_t) {
            result.rows.emplace(Pair{left_ids.cell(id), right_ids.cell(id)},
                                Row{id, left_a.cell(id), left_b.cell(id), right_a.cell(id), right_b.cell(id)});
        });
        observations.push_back(std::move(result));
        output.set(*tick);
    });
    const auto graph = [&](wp<TSF<PUBLICATION_LEFT>> left, wp<TSF<PUBLICATION_RIGHT>> right,
                           wp<TS<i64>> tick) {
        return observe(frame::join(left, right, "on"_n = "group", "how"_n = "full", "coalesce"_n = true), tick);
    };
    const auto result = run_graph(
        graph,
        input(type, {
            {{{"id", i64{1}}, {"group", i64{10}}, {"a", 1.0}, {"b", 2.0}},
             {{"id", i64{2}}, {"group", i64{20}}, {"a", 3.0}, {"b", 4.0}}},
            {{{"id", i64{1}}, {"a", 11.0}}, {{"id", i64{2}}, {"b", 14.0}}},
            literal::SKIP,
            {literal::REMOVE({{"id", i64{1}}})},
            {{{"id", i64{3}}, {"group", i64{30}}, {"a", 5.0}, {"b", 6.0}}},
        }),
        input(type, {
            {{{"id", i64{7}}, {"group", i64{10}}, {"a", 100.0}, {"b", 200.0}},
             {{"id", i64{8}}, {"group", i64{20}}, {"a", 300.0}, {"b", 400.0}}},
            {{{"id", i64{7}}, {"a", 110.0}}, {{"id", i64{8}}, {"b", NULL_VALUE}}},
            literal::SKIP,
            {{{"id", i64{8}}, {"a", 330.0}},
             {{"id", i64{9}}, {"group", i64{30}}, {"a", 500.0}, {"b", 600.0}}},
            literal::SKIP,
        }),
        std::array<i64, 5>{0, 1, 2, 3, 4});

    CHECK(result.equals<i64>({0, 1, 2, 3, 4}));
    REQUIRE(observations.size() == 5);
    const auto first = Pair{1, 7};
    const auto second = Pair{2, 8};
    const auto first_id = observations[0].rows.at(first).id;
    const auto second_id = observations[0].rows.at(second).id;
    const auto first_changed = std::vector<row_id_t>{first_id};
    const auto second_changed = std::vector<row_id_t>{second_id};
    auto both_changed = std::vector<row_id_t>{first_id, second_id};
    std::ranges::sort(both_changed);
    CHECK(observations[1].rows.at(first).id == first_id);
    CHECK(observations[1].rows.at(second).id == second_id);
    CHECK(observations[1].added.empty());
    CHECK(observations[1].removed.empty());
    CHECK(observations[1].changed == both_changed);
    CHECK(observations[1].updated_columns == std::vector<item_id_t>{2, 3, 5, 6});
    CHECK(observations[1].column_modified.at("a") == first_changed);
    CHECK(observations[1].column_modified.at("b") == second_changed);
    CHECK(observations[1].column_modified.at("a_right") == first_changed);
    CHECK(observations[1].column_modified.at("b_right") == second_changed);
    CHECK(observations[1].column_modified.at("id").empty());
    CHECK(observations[1].column_modified.at("group").empty());
    CHECK(observations[1].column_modified.at("id_right").empty());
    CHECK(observations[1].rows.at(first).left_a == 11.0);
    CHECK(observations[1].rows.at(first).left_b == 2.0);
    CHECK(observations[1].rows.at(first).right_a == 110.0);
    CHECK(observations[1].rows.at(second).left_a == 3.0);
    CHECK(observations[1].rows.at(second).left_b == 14.0);
    CHECK_FALSE(observations[1].rows.at(second).right_b);

    CHECK_FALSE(observations[2].modified);
    CHECK(observations[2].added.empty());
    CHECK(observations[2].removed.empty());
    CHECK(observations[2].changed.empty());
    CHECK(observations[2].updated_columns.empty());
    for (const auto &[name, modified] : observations[2].column_modified) {
        INFO(name);
        CHECK(modified.empty());
    }

    CHECK(observations[3].removed == first_changed);
    CHECK(observations[3].added.size() == 2);
    CHECK(observations[3].rows.at(second).id == second_id);
    CHECK(observations[3].rows.at(second).right_a == 330.0);
    CHECK(observations[3].column_modified.at("a_right") == second_changed);
    for (const auto &[name, modified] : observations[3].column_modified) {
        if (name == "a_right")
            continue;
        INFO(name);
        CHECK(modified.empty());
    }
    const auto unmatched = Pair{std::nullopt, 9};
    const auto unmatched_id = observations[3].rows.at(unmatched).id;
    CHECK(observations[4].removed == std::vector<row_id_t>{unmatched_id});
    CHECK(observations[4].added.size() == 1);
    CHECK(observations[4].rows.at(second).id == second_id);
    CHECK(observations[4].rows.at(Pair{3, 9}).left_a == 5.0);
    CHECK(observations[4].rows.at(Pair{3, 9}).right_b == 600.0);
    for (const auto &[name, modified] : observations[4].column_modified) {
        INFO(name);
        CHECK(modified.empty());
    }
}

TEST_CASE("owned full join updates one coalesced matching column when both sides change together",
          "[feature:operator][transition:update][transition:matching]") {
    using Pair = std::pair<i64, i64>;
    struct Observation {
        bool modified{};
        std::map<Pair, row_id_t> rows;
        std::map<Pair, std::optional<i64>> groups;
        std::vector<row_id_t> added;
        std::vector<row_id_t> removed;
        std::vector<row_id_t> changed;
        std::vector<row_id_t> group_modified;
        std::vector<item_id_t> updated_columns;
        std::map<std::string, std::vector<row_id_t>> payload_modified;
    };
    auto observations = std::vector<Observation>{};
    const auto fields = std::array{
        SchemaField{symbol{"id"}, &cpp_scalar_type<i64>()},
        SchemaField{symbol{"group"}, &cpp_scalar_type<i64>()},
        SchemaField{symbol{"a"}, &cpp_scalar_type<double>()},
        SchemaField{symbol{"b"}, &cpp_scalar_type<double>()}};
    const auto &schema = anonymous_schema(fields, key_metadata<"id">());
    const auto &type = frame_series_type(schema, TimeSeriesGuarantee::ordinary);
    const auto observe = node([&](In<TSF<PUBLICATION_RESULT>> joined, In<TS<i64>> tick, Out<TS<i64>> output) {
        auto result = Observation{};
        result.modified = joined.modified();
        if (const auto *added = joined.changes().added)
            result.added.assign(added->begin(), added->end());
        if (const auto *removed = joined.changes().removed)
            result.removed.assign(removed->begin(), removed->end());
        joined.for_each_changed([&](row_id_t id) { result.changed.push_back(id); });
        joined.for_each_updated([&](item_id_t field) { result.updated_columns.push_back(field); });

        const auto left_ids = joined.column("id").input<i64>();
        const auto right_ids = joined.column("id_right").input<i64>();
        const auto group = joined.column("group").input<i64>();
        joined.for_each_row([&](row_id_t id, std::size_t) {
            const auto pair = Pair{*left_ids.cell(id), *right_ids.cell(id)};
            result.rows.emplace(pair, id);
            result.groups.emplace(pair, group.cell(id));
        });
        if (const auto *modified = group.changes().modified)
            result.group_modified.assign(modified->begin(), modified->end());
        for (const auto name : {"id", "a", "b", "id_right", "a_right", "b_right"}) {
            auto &modified_rows = result.payload_modified[name];
            const auto &column = joined.column(name);
            if (std::string_view{name} == "id" || std::string_view{name} == "id_right") {
                const auto changes = column.input<i64>().changes();
                if (changes.modified != nullptr)
                    modified_rows.assign(changes.modified->begin(), changes.modified->end());
            } else {
                const auto changes = column.input<double>().changes();
                if (changes.modified != nullptr)
                    modified_rows.assign(changes.modified->begin(), changes.modified->end());
            }
        }
        observations.push_back(std::move(result));
        output.set(*tick);
    });
    const auto graph = [&](wp<TS<i64>> tick, wp<TSF<PUBLICATION_LEFT>> left, wp<TSF<PUBLICATION_RIGHT>> right) {
        return observe(frame::join(left, right, "on"_n = "group", "how"_n = "full", "coalesce"_n = true), tick);
    };
    const auto left = input(type, {
        {{{"id", i64{1}}, {"group", i64{10}}, {"a", 1.0}, {"b", 2.0}},
         {{"id", i64{2}}, {"group", i64{10}}, {"a", 3.0}, {"b", 4.0}}},
        {{{"id", i64{1}}, {"group", i64{10}}}, {{"id", i64{2}}, {"group", i64{10}}}},
        {{{"id", i64{1}}, {"group", i64{11}}}, {{"id", i64{2}}, {"group", i64{11}}}},
    });
    const auto right = input(type, {
        {{{"id", i64{101}}, {"group", i64{10}}, {"a", 101.0}, {"b", 102.0}},
         {{"id", i64{102}}, {"group", i64{10}}, {"a", 103.0}, {"b", 104.0}}},
        {{{"id", i64{101}}, {"group", i64{10}}}, {{"id", i64{102}}, {"group", i64{10}}}},
        {{{"id", i64{101}}, {"group", i64{11}}}, {{"id", i64{102}}, {"group", i64{11}}}},
    });

    CHECK(run_graph(graph, std::array<i64, 3>{0, 1, 2}, left, right).equals<i64>({0, 1, 2}));
    REQUIRE(observations.size() == 3);
    const auto &initial = observations[0];
    REQUIRE(initial.rows.size() == 4);
    for (const auto tick : {std::size_t{1}, std::size_t{2}}) {
        const auto &published = observations[tick];
        CHECK(published.modified);
        CHECK(published.rows == initial.rows);
        CHECK(published.added.empty());
        CHECK(published.removed.empty());
        CHECK(published.updated_columns == std::vector<item_id_t>{1});
        for (const auto &[pair, row_id] : initial.rows) {
            INFO(pair.first << ", " << pair.second);
            CHECK(published.rows.at(pair) == row_id);
            CHECK(published.groups.at(pair) == (tick == 1 ? i64{10} : i64{11}));
            CHECK(std::ranges::find(published.group_modified, row_id) != published.group_modified.end());
        }
        auto changed = published.changed;
        auto group_modified = published.group_modified;
        std::ranges::sort(changed);
        std::ranges::sort(group_modified);
        CHECK(changed == group_modified);
        for (const auto &[name, modified] : published.payload_modified) {
            INFO(name);
            CHECK(modified.empty());
        }
    }
}

TEST_CASE("one source row publishes sparse changes across several join blocks",
          "[feature:operator][transition:update][transition:addition][transition:removal]") {
    constexpr auto fanout = std::size_t{259};
    auto left_id = row_id_t{};
    auto right_ids = std::array<row_id_t, fanout>{};
    auto result_ids = std::map<i64, row_id_t>{};
    const auto left_source = node([&](In<TS<i64>> tick, Out<TSF<PublicationRows>> output) {
        if (*tick == 0)
            left_id = output.add(Row<PublicationRows>{.id = 1, .group = 10, .a = 1.0, .b = 2.0});
        else if (*tick == 1)
            output.set(left_id, RowPatch<PublicationRows>{.a = 11.0});
        else if (*tick == 2)
            output.set(left_id, RowPatch<PublicationRows>{.b = 22.0});
    });
    const auto right_source = node([&](In<TS<i64>> tick, Out<TSF<PublicationRows>> output) {
        if (*tick == 0) {
            for (auto position = std::size_t{}; position != fanout; ++position)
                right_ids[position] = output.add(Row<PublicationRows>{
                    .id = static_cast<i64>(1000 + position), .group = 10,
                    .a = static_cast<double>(position), .b = static_cast<double>(position + 1)});
        } else if (*tick == 1) {
            output.set(right_ids.back(), RowPatch<PublicationRows>{.b = std::nullopt});
        } else if (*tick == 2) {
            REQUIRE(output.erase_batch(std::span{right_ids}.first(130)));
            output.add(Row<PublicationRows>{.id = 2000, .group = 10, .a = 1000.0, .b = 1001.0});
        }
    });
    const auto observe = node([&](In<TSF<PUBLICATION_RESULT>> joined, In<TS<i64>> tick, Out<TS<i64>> output) {
        const auto ids = joined.column("id_right").input<i64>();
        const auto left_a = joined.column("a").input<double>();
        const auto left_b = joined.column("b").input<double>();
        const auto right_b = joined.column("b_right").input<double>();
        auto changed_rows = std::vector<row_id_t>{};
        joined.for_each_row([&](row_id_t id, std::size_t) {
            const auto key = *ids.cell(id);
            if (*tick == 0) {
                CHECK(result_ids.emplace(key, id).second);
            } else if (key != 2000) {
                CHECK(result_ids.at(key) == id);
                changed_rows.push_back(id);
            }
            CHECK(left_a.cell(id) == (*tick == 0 ? 1.0 : 11.0));
            CHECK(left_b.cell(id) == (*tick < 2 ? 2.0 : 22.0));
            if (key == 1258 && *tick > 0)
                CHECK_FALSE(right_b.cell(id));
            else
                CHECK(right_b.cell(id) == (key == 2000 ? 1001.0 : static_cast<double>(key - 999)));
        });
        if (*tick > 0) {
            std::ranges::sort(changed_rows);
            const auto column = *tick == 1 ? left_a : left_b;
            REQUIRE(column.changes().modified != nullptr);
            const auto actual = std::vector<row_id_t>{column.changes().modified->begin(),
                                                       column.changes().modified->end()};
            CHECK(actual == changed_rows);
            auto changed_fields = std::vector<item_id_t>{};
            joined.for_each_updated([&](item_id_t field) { changed_fields.push_back(field); });
            CHECK(changed_fields == (*tick == 1 ? std::vector<item_id_t>{2, 6}
                                               : std::vector<item_id_t>{0, 1, 2, 3, 4, 5, 6}));
        }
        if (*tick == 1) {
            REQUIRE(right_b.changes().modified != nullptr);
            CHECK(std::vector<row_id_t>{right_b.changes().modified->begin(), right_b.changes().modified->end()} ==
                  std::vector<row_id_t>{result_ids.at(1258)});
            CHECK(joined.size() == fanout);
            CHECK(joined.changes().added->empty());
            CHECK(joined.changes().removed->empty());
        } else if (*tick == 2) {
            CHECK(joined.size() == fanout - 130 + 1);
            CHECK(joined.changes().added->count() == 1);
            CHECK(joined.changes().removed->count() == 130);
        }
        output.set(*tick);
    });
    const auto graph = [&](wp<TS<i64>> tick) {
        return observe(frame::join(left_source(tick), right_source(tick), "on"_n = "group", "how"_n = "left"), tick);
    };

    CHECK(run_graph(graph, std::array<i64, 3>{0, 1, 2}).equals<i64>({0, 1, 2}));
}

TEST_CASE("join view publishes one contributor update across several blocks",
          "[feature:operator][feature:time-series-view][transition:update][transition:removal]") {
    constexpr auto fanout = std::size_t{259};
    auto left_ids = std::array<row_id_t, fanout>{};
    auto right_id = row_id_t{};
    const auto left_source = node([&](In<TS<i64>> tick, Out<TSF<PublicationRows>> output) {
        if (*tick == 0) {
            for (auto position = std::size_t{}; position != fanout; ++position)
                left_ids[position] = output.add(Row<PublicationRows>{
                    .id = static_cast<i64>(position), .group = 10, .a = 1.0, .b = 2.0});
        } else if (*tick == 1) {
            output.set(left_ids[128], RowPatch<PublicationRows>{.a = 11.0});
        } else if (*tick == 2) {
            REQUIRE(output.erase_batch(std::span{left_ids}.first(130)));
            output.add(Row<PublicationRows>{.id = 2000, .group = 10, .a = 1.0, .b = 2.0});
        }
    });
    const auto right_source = node([&](In<TS<i64>> tick, Out<TSF<PublicationUniqueRows>> output) {
        if (*tick == 0)
            right_id = output.add(Row<PublicationUniqueRows>{.group = 10, .value = 7.0});
        else if (*tick == 1)
            output.set(right_id, RowPatch<PublicationUniqueRows>{.value = std::nullopt});
        else if (*tick == 2)
            output.set(right_id, RowPatch<PublicationUniqueRows>{.value = 9.0});
    });
    const auto observe = node([&](In<TSF<PublicationRows>> left, In<TSF<PUBLICATION_RESULT>> joined,
                                  In<TS<i64>> tick, Out<TS<i64>> output) {
        CHECK(joined.row_domain() == left.row_domain());
        CHECK(joined.size() == left.size());
        const auto keys = joined.column("id").input<i64>();
        const auto borrowed = joined.column("a").input<double>();
        const auto computed = joined.column("value").input<double>();
        auto surviving = std::vector<row_id_t>{};
        joined.for_each_row([&](row_id_t id, std::size_t) {
            const auto key = *keys.cell(id);
            if (key != 2000) {
                CHECK(id == left_ids[static_cast<std::size_t>(key)]);
                surviving.push_back(id);
            }
            CHECK(borrowed.cell(id) == (key == 128 && *tick > 0 ? 11.0 : 1.0));
            if (*tick == 1)
                CHECK_FALSE(computed.cell(id));
            else
                CHECK(computed.cell(id) == (*tick == 0 ? 7.0 : 9.0));
        });
        if (*tick == 1 || *tick == 2) {
            std::ranges::sort(surviving);
            REQUIRE(computed.changes().modified != nullptr);
            CHECK(std::vector<row_id_t>{computed.changes().modified->begin(), computed.changes().modified->end()} ==
                  surviving);
        }
        if (*tick == 1) {
            REQUIRE(borrowed.changes().modified != nullptr);
            CHECK(std::vector<row_id_t>{borrowed.changes().modified->begin(), borrowed.changes().modified->end()} ==
                  std::vector<row_id_t>{left_ids[128]});
        } else if (*tick == 2) {
            CHECK(joined.changes().added->count() == 1);
            CHECK(joined.changes().removed->count() == 130);
        } else if (*tick == 3) {
            CHECK_FALSE(joined.modified());
            CHECK(computed.changes().modified == nullptr);
            CHECK(borrowed.changes().modified == nullptr);
        }
        output.set(*tick);
    });
    const auto graph = [&](wp<TS<i64>> tick) {
        const auto left = left_source(tick);
        return observe(left, frame::join(left, right_source(tick), "on"_n = "group", "how"_n = "left"), tick);
    };

    CHECK(run_graph(graph, std::array<i64, 4>{0, 1, 2, 3}).equals<i64>({0, 1, 2, 3}));
}

TEST_CASE("join view skips computed copies for unmatched matching-column ticks and refills every computed column",
          "[feature:operator][feature:time-series-view][transition:update][transition:addition]"
          "[transition:removal]") {
    struct Observation {
        row_id_t row{};
        std::optional<i64> group;
        std::optional<double> a;
        std::optional<double> b;
        std::vector<row_id_t> a_modified;
        std::vector<row_id_t> b_modified;
    };
    auto observations = std::vector<Observation>{};
    auto left_id = row_id_t{};
    auto right_id = row_id_t{};
    const auto left_source = node([&](In<TS<i64>> tick, Out<TSF<PublicationRows>> output) {
        if (*tick == 0)
            left_id = output.add(Row<PublicationRows>{.id = 1, .group = 10, .a = 1.0, .b = 2.0});
        else if (*tick == 1)
            output.set(left_id, RowPatch<PublicationRows>{.group = 11});
        else if (*tick == 2)
            output.set(left_id, RowPatch<PublicationRows>{.group = 11});
    });
    const auto right_source = node([&](In<TS<i64>> tick, Out<TSF<PublicationComputedRows>> output) {
        if (*tick == 0) {
            output.clear();
        } else if (*tick == 3) {
            right_id = output.add(Row<PublicationComputedRows>{.group = 11, .a = 7.0, .b = 70.0});
        } else if (*tick == 4) {
            REQUIRE(output.erase(right_id));
            right_id = output.add(Row<PublicationComputedRows>{.group = 11, .a = 9.0, .b = 90.0});
        } else if (*tick == 5) {
            REQUIRE(output.erase(right_id));
        }
    });
    const auto observe = node([&](In<TSF<PublicationRows>> left, In<TSF<PUBLICATION_RESULT>> joined,
                                  In<TS<i64>> tick, Out<TS<i64>> output) {
        CHECK(joined.row_domain() == left.row_domain());
        REQUIRE(joined.size() == 1);
        auto result = Observation{};
        joined.for_each_row([&](row_id_t id, std::size_t) {
            result.row = id;
            result.group = joined.column("group").input<i64>().cell(id);
            result.a = joined.column("a_right").input<double>().cell(id);
            result.b = joined.column("b_right").input<double>().cell(id);
        });
        const auto a = joined.column("a_right").input<double>();
        const auto b = joined.column("b_right").input<double>();
        if (const auto *modified = a.changes().modified)
            result.a_modified.assign(modified->begin(), modified->end());
        if (const auto *modified = b.changes().modified)
            result.b_modified.assign(modified->begin(), modified->end());
        observations.push_back(std::move(result));
        output.set(*tick);
    });
    const auto graph = [&](wp<TS<i64>> tick) {
        const auto left = left_source(tick);
        return observe(left, frame::join(left, right_source(tick), "on"_n = "group", "how"_n = "left"), tick);
    };

    CHECK(run_graph(graph, std::array<i64, 6>{0, 1, 2, 3, 4, 5}).equals<i64>({0, 1, 2, 3, 4, 5}));
    REQUIRE(observations.size() == 6);
    for (const auto tick : {std::size_t{1}, std::size_t{2}}) {
        CHECK(observations[tick].row == left_id);
        CHECK(observations[tick].group == 11);
        CHECK_FALSE(observations[tick].a);
        CHECK_FALSE(observations[tick].b);
        CHECK(observations[tick].a_modified.empty());
        CHECK(observations[tick].b_modified.empty());
    }
    for (const auto tick : {std::size_t{3}, std::size_t{4}}) {
        CHECK(observations[tick].row == left_id);
        CHECK(observations[tick].a == (tick == 3 ? 7.0 : 9.0));
        CHECK(observations[tick].b == (tick == 3 ? 70.0 : 90.0));
        CHECK(observations[tick].a_modified == std::vector<row_id_t>{left_id});
        CHECK(observations[tick].b_modified == std::vector<row_id_t>{left_id});
    }
    CHECK(observations[5].row == left_id);
    CHECK_FALSE(observations[5].a);
    CHECK_FALSE(observations[5].b);
    CHECK(observations[5].a_modified == std::vector<row_id_t>{left_id});
    CHECK(observations[5].b_modified == std::vector<row_id_t>{left_id});
}
} // namespace
