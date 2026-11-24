#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <catch2/matchers/catch_matchers_exception.hpp>

#include <functional>

#include "join_results.hpp"

#include <hg/library.hpp>
#include <hg/run_graph.hpp>

#include <map>
#include <memory>
#include <numeric>
#include <set>
#include <string>
#include <variant>

namespace {
using namespace hg;
using namespace hg::frame;
using namespace hg::frame::details;

using Cell = std::variant<std::monostate, i64, std::string>;
using Cells = std::vector<Cell>;

template <template <typename, auto...> typename Field>
using RESULT = SchemaVariableDeclaration<"OWNED_JOIN_RESULT">;

struct Table {
    allocator memory;
    const NativeFrameLayout &layout;
    NativeFrameStorage *storage;
    std::vector<row_id_t> ids;
    std::vector<bool> live;

    Table(const Schema &schema, allocator allocation)
        : memory{allocation}, layout{native_frame_layout(schema)},
          storage{static_cast<NativeFrameStorage *>(memory.allocate_bytes(layout.size, layout.alignment))} {
        std::construct_at(storage);
        storage->initialize(layout);
    }
    ~Table() {
        storage->release(memory);
        std::destroy_at(storage);
        memory.deallocate_bytes(storage, layout.size, layout.alignment);
    }
    template <typename Action> void with_cells(const Cells &cells, Action action) {
        auto integers = std::vector<std::optional<i64>>(cells.size());
        auto strings = std::vector<std::optional<std::string_view>>(cells.size());
        auto values = std::vector<const void *>(cells.size());
        for (auto column = std::size_t{}; column != cells.size(); ++column) {
            if (layout.schema->field(column).type == &cpp_scalar_type<i64>()) {
                if (const auto *value = std::get_if<i64>(&cells[column]))
                    integers[column] = *value;
                values[column] = &integers[column];
            } else {
                if (const auto *value = std::get_if<std::string>(&cells[column]))
                    strings[column] = *value;
                values[column] = &strings[column];
            }
        }
        action(values);
    }
    row_id_t add(const Cells &cells, EvaluationTime time) {
        const auto position = static_cast<row_id_t>(ids.size());
        with_cells(cells, [&](const auto &values) { ids.push_back(storage->add(values, time, memory)); });
        live.push_back(true);
        return position;
    }
    void set(row_id_t position, std::size_t column, Cell value, EvaluationTime time) {
        auto cells = Cells(layout.schema->field_count());
        cells[column] = std::move(value);
        with_cells(cells, [&](const auto &values) {
            auto patch = std::vector<NativeFrameCellPatch>(cells.size());
            patch[column] = {true, values[column]};
            storage->set(ids[position], patch, time, memory);
        });
    }
    FrameReadStorage read() const { return frame_read_storage(*storage, storage, nullptr); }
};

// This driver owns change collection and stable cache-position/source-ID mappings. Publication still uses
// a normal graph node's Out<TSF> and the output frame's keyed index and change tracking.
struct Driver {
    allocator memory;
    ResolvedJoinDefinition definition;
    std::unique_ptr<JoinMatchPlan> plan;
    std::vector<std::unique_ptr<Table>> tables;
    std::unique_ptr<JoinMatcher> matcher;
    std::unique_ptr<JoinResults> results;
    std::array<util::index<>, 4> anchors;
    std::array<util::index<>, 4> payload;
    util::index<> dirty;
    std::vector<JoinMatchRow> changed;
    EvaluationTime time{MIN_DT};

    Driver(std::vector<std::vector<std::size_t>> components, std::vector<JoinInputMode> modes,
           bool strings = false, allocator allocation = allocator{}) : memory{allocation} {
        auto schemas = std::vector<const Schema *>{};
        auto matching = std::array{JoinColumnMapping{symbol{"k0"}}, JoinColumnMapping{symbol{"k1"}}};
        auto output = std::vector<JoinColumnMapping>{};
        for (auto input = std::size_t{}; input != components.size(); ++input) {
            auto fields = std::vector<SchemaField>{};
            for (const auto component : components[input]) {
                const auto name = symbol{"k" + std::to_string(component)};
                fields.push_back({name, strings ? &cpp_scalar_type<string>() : &cpp_scalar_type<i64>()});
                matching[component].sources.push_back({input, name});
            }
            fields.push_back({symbol{"value"}, &cpp_scalar_type<i64>()});
            fields.push_back({symbol{"other"}, &cpp_scalar_type<i64>()});
            const auto &schema = anonymous_schema(fields);
            schemas.push_back(&schema);
            tables.push_back(std::make_unique<Table>(schema, memory));
            output.push_back({symbol{"value" + std::to_string(input)}, {{input, symbol{"value"}}}});
            output.push_back({symbol{"other" + std::to_string(input)}, {{input, symbol{"other"}}}});
        }
        output.push_back({symbol{"alias"}, {{0, symbol{"value"}}}});
        const auto keys = std::array{symbol{"k0"}, symbol{"k1"}};
        definition = resolve_join_columns(schemas, matching, output, keys);
        plan = std::make_unique<JoinMatchPlan>(definition, modes);
        matcher = std::make_unique<JoinMatcher>(*plan, memory);
        results = std::make_unique<JoinResults>(definition, *plan, memory);
    }
    ~Driver() {
        for (auto &rows : anchors)
            rows.release(memory.memory_resource());
        for (auto &rows : payload)
            rows.release(memory.memory_resource());
        dirty.release(memory.memory_resource());
    }
    const Schema &schema() const { return definition.resolve_schema(key_metadata<"k0", "k1">()); }
    void begin(i64 cycle) {
        time = MIN_DT + EvaluationTime::duration{cycle + 1};
        dirty.clear();
        for (auto &rows : anchors)
            rows.clear();
        for (auto &rows : payload)
            rows.clear();
        changed.clear();
    }
    void collect(JoinMatchRow row) {
        auto workspace = JoinMatchWorkspace{*std::pmr::get_default_resource()};
        const auto mark = [&](row_id_t result) {
            dirty.set(result, memory.memory_resource());
            const auto tuple = results->contributors(result);
            for (auto input = std::size_t{}; input != tuple.size(); ++input)
                if (tuple[input] != no_row)
                    anchors[input].set(tuple[input], memory.memory_resource());
        };
        results->for_each_result(row, mark);
        for (auto input = std::size_t{}; input != tables.size(); ++input)
            matcher->for_each_compatible(row, input, workspace, [&](row_id_t position) {
                results->for_each_result({input, position}, mark);
                return true;
            });
    }
    void before(std::initializer_list<JoinMatchRow> rows) {
        for (const auto row : rows)
            collect(row);
    }
    row_id_t add(std::size_t input, Cells cells) {
        auto &table = *tables[input];
        const auto position = table.add(cells, time);
        matcher->insert_rows(input, std::span{&position, 1}, std::span{&table.ids[position], 1}, table.read(),
                             *std::pmr::get_default_resource());
        changed.push_back({input, position});
        return position;
    }
    void erase(std::size_t input, row_id_t position) {
        auto &table = *tables[input];
        matcher->withdraw_rows(input, std::span{&position, 1});
        matcher->release_rows(input, std::span{&position, 1});
        table.storage->erase(table.ids[position], time, memory);
        table.ids[position] = no_row;
        table.live[position] = false;
    }
    void set_key(std::size_t input, row_id_t position, std::size_t column, Cell value) {
        auto &table = *tables[input];
        matcher->withdraw_rows(input, std::span{&position, 1});
        matcher->release_rows(input, std::span{&position, 1});
        table.set(position, column, std::move(value), time);
        matcher->insert_rows(input, std::span{&position, 1}, std::span{&table.ids[position], 1}, table.read(),
                             *std::pmr::get_default_resource());
        changed.push_back({input, position});
    }
    void set_payload(std::size_t input, row_id_t position, std::size_t offset, Cell value) {
        tables[input]->set(position, plan->inputs[input].matching.size() + offset, std::move(value), time);
        payload[input].set(position, memory.memory_resource());
    }
    template <typename Output> void publish(const Output &output) {
        for (const auto row : changed) {
            collect(row);
            anchors[row.input].set(row.position, memory.memory_resource());
        }
        auto sources = std::vector<FrameReadStorage>{};
        auto mappings = std::vector<JoinSourceRows>{};
        auto anchor_sets = std::vector<const util::index<> *>{};
        auto payload_sets = std::vector<const util::index<> *>{};
        for (auto input = std::size_t{}; input != tables.size(); ++input) {
            auto removed = std::vector<row_id_t>{};
            for (const auto position : anchors[input])
                if (!tables[input]->live[position])
                    removed.push_back(position);
            for (const auto position : removed)
                anchors[input].reset(position);
            sources.push_back(tables[input]->read());
            mappings.push_back({tables[input].get(), [](const void *owner, row_id_t position) noexcept {
                return static_cast<const Table *>(owner)->ids[position];
            }});
            anchor_sets.push_back(&anchors[input]);
            payload_sets.push_back(&payload[input]);
        }
        auto scratch = std::pmr::monotonic_buffer_resource{};
        results->reconcile(*matcher, sources, mappings, dirty, anchor_sets, payload_sets, output, scratch);
    }
};

struct Snapshot {
    std::map<row_id_t, Cells> rows;
    std::vector<row_id_t> added;
    std::vector<row_id_t> removed;
    std::map<std::size_t, std::vector<row_id_t>> modified;
};

std::vector<Snapshot> run(Driver &driver, i64 cycles, const std::function<void(i64)> &step,
                          const std::function<void(i64)> &after = {}) {
    auto observations = std::vector<Snapshot>{};
    const auto publish = node([&](In<TSF<RESULT>>, In<TS<i64>> tick, Out<TSF<RESULT>> output) {
        driver.begin(*tick);
        step(*tick);
        driver.publish(output);
        if (after)
            after(*tick);
    });
    const auto observe = node([&](In<TSF<RESULT>> input, In<TS<i64>> tick, Out<TS<i64>> output) {
        auto snapshot = Snapshot{};
        if (input.valid()) {
            input.for_each_row([&](row_id_t id, std::size_t) {
                auto &row = snapshot.rows[id];
                for (auto column = std::size_t{}; column != input.schema().field_count(); ++column) {
                    if (input.schema().field(column).type == &cpp_scalar_type<i64>()) {
                        const auto cell = input.column(column).template input<i64>().cell(id);
                        row.push_back(cell ? Cell{*cell} : Cell{});
                    } else {
                        const auto cell = input.column(column).template input<string>().cell(id);
                        row.push_back(cell ? Cell{std::string{*cell}} : Cell{});
                    }
                }
            });
            if (const auto *added = input.changes().added)
                snapshot.added.assign(added->begin(), added->end());
            input.for_each_removed([&](row_id_t id) { snapshot.removed.push_back(id); });
            for (auto column = std::size_t{}; column != input.schema().field_count(); ++column) {
                snapshot.modified[column];
                if (input.schema().field(column).type == &cpp_scalar_type<i64>()) {
                    const auto *rows = input.column(column).template input<i64>().changes().modified;
                    if (rows)
                        snapshot.modified[column].assign(rows->begin(), rows->end());
                } else {
                    const auto *rows = input.column(column).template input<string>().changes().modified;
                    if (rows)
                        snapshot.modified[column].assign(rows->begin(), rows->end());
                }
            }
        }
        observations.push_back(std::move(snapshot));
        output.set(*tick);
    });
    const auto graph = [&](wp<TSF<RESULT>> schema_source, wp<TS<i64>> tick) {
        return observe(publish(schema_source, tick), tick);
    };
    auto ticks = std::vector<i64>(static_cast<std::size_t>(cycles));
    std::iota(ticks.begin(), ticks.end(), i64{});
    const auto &type = frame_series_type(driver.schema(), TimeSeriesGuarantee::ordinary);
    static_cast<void>(run_graph(graph, input(type, {literal::TimeSeriesLiteral{}}), ticks));
    return observations;
}

row_id_t find(const Snapshot &snapshot, Cell first, Cell second) {
    for (const auto &[id, cells] : snapshot.rows)
        if (cells[0] == first && cells[1] == second)
            return id;
    FAIL("expected output key was not published");
    return no_row;
}

TEST_CASE("multi join owned publication combines three inputs and preserves same-key result IDs",
          "[feature:operator][schema:unnamed][declaration:runtime][transition:update][transition:addition][transition:removal]") {
    auto driver = Driver{{{0, 1}, {0}, {1}},
                         {JoinInputMode::outer, JoinInputMode::inner, JoinInputMode::outer}};
    const auto snapshots = run(driver, 4, [&](i64 cycle) {
        if (cycle == 0) {
            driver.add(0, {i64{1}, i64{2}, i64{10}, i64{11}});
            driver.add(1, {i64{1}, i64{20}, i64{21}});
            driver.add(2, {i64{2}, i64{30}, i64{31}});
        } else if (cycle == 1) {
            driver.before({{0, 0}});
            driver.erase(0, 0);
            driver.add(0, {i64{1}, i64{2}, i64{100}, i64{101}});
            driver.set_payload(1, 0, 0, i64{200});
        } else if (cycle == 2) {
            driver.set_payload(1, 0, 1, i64{201});
        } else {
            driver.before({{0, 1}});
            driver.set_key(0, 1, 1, i64{3});
        }
    });
    REQUIRE(snapshots.size() == 4);
    const auto id = find(snapshots[0], i64{1}, i64{2});
    CHECK(snapshots[1].rows.size() == 1);
    CHECK(find(snapshots[1], i64{1}, i64{2}) == id);
    CHECK(snapshots[1].added.empty());
    CHECK(snapshots[1].removed.empty());
    CHECK(snapshots[1].rows.at(id) == Cells{i64{1}, i64{2}, i64{100}, i64{101}, i64{200}, i64{21}, i64{30}, i64{31}, i64{100}});
    CHECK(snapshots[1].modified.at(2) == std::vector<row_id_t>{id});
    CHECK(snapshots[1].modified.at(3) == std::vector<row_id_t>{id});
    CHECK(snapshots[1].modified.at(4) == std::vector<row_id_t>{id});
    CHECK(snapshots[1].modified.at(8) == std::vector<row_id_t>{id});
    CHECK(snapshots[1].modified.at(0).empty());
    CHECK(snapshots[1].modified.at(1).empty());
    CHECK(snapshots[1].modified.at(5).empty());
    CHECK(snapshots[1].modified.at(6).empty());
    CHECK(snapshots[1].modified.at(7).empty());
    CHECK(snapshots[2].modified.at(5) == std::vector<row_id_t>{id});
    CHECK(snapshots[2].modified.at(4).empty());
    CHECK(snapshots[3].rows.size() == 2);
    CHECK(find(snapshots[3], i64{1}, i64{2}) == id);
    CHECK(snapshots[3].rows.at(id)[2] == Cell{});
    CHECK(snapshots[3].rows.at(id)[4] == Cell{i64{200}});
    CHECK(snapshots[3].modified.at(4).empty());
    CHECK(snapshots[3].modified.at(5).empty());
    CHECK(snapshots[3].added.size() == 1);
}

TEST_CASE("multi join owned publication distinguishes absent key routes from mapped null and restores fallback",
          "[feature:operator][schema:unnamed][declaration:runtime][transition:addition][transition:removal]") {
    auto driver = Driver{{{0}, {0, 1}, {1}},
                         {JoinInputMode::inner, JoinInputMode::outer, JoinInputMode::outer}};
    const auto snapshots = run(driver, 4, [&](i64 cycle) {
        if (cycle == 0) {
            driver.add(0, {i64{1}, i64{10}, i64{11}});
        } else if (cycle == 1) {
            driver.add(1, {i64{1}, i64{2}, i64{20}, i64{21}});
        } else if (cycle == 2) {
            driver.before({{1, 0}});
            driver.erase(1, 0);
        } else {
            driver.add(1, {i64{1}, Cell{}, i64{22}, i64{23}});
            driver.add(2, {i64{3}, i64{30}, i64{31}});
        }
    });
    REQUIRE(snapshots.size() == 4);
    const auto fallback = find(snapshots[0], i64{1}, Cell{});
    CHECK(snapshots[1].removed == std::vector<row_id_t>{fallback});
    const auto concrete = find(snapshots[1], i64{1}, i64{2});
    CHECK(snapshots[2].removed == std::vector<row_id_t>{concrete});
    const auto restored = find(snapshots[2], i64{1}, Cell{});
    CHECK(restored != concrete);
    REQUIRE(snapshots[3].rows.size() == 2);
    CHECK(find(snapshots[3], i64{1}, Cell{}) == restored);
    CHECK(snapshots[3].rows.at(restored)[4] == Cell{i64{22}});
    const auto other = find(snapshots[3], i64{1}, i64{3});
    CHECK(snapshots[3].rows.at(other)[4] == Cell{});
    CHECK(snapshots[3].rows.at(other)[6] == Cell{i64{30}});
}

TEST_CASE("multi join owned key changes publish removal and addition without setting keys",
          "[feature:operator][schema:unnamed][declaration:runtime][transition:update]") {
    auto driver = Driver{{{0, 1}, {0}, {0}},
                         {JoinInputMode::inner, JoinInputMode::outer, JoinInputMode::outer}};
    const auto snapshots = run(driver, 2, [&](i64 cycle) {
        if (cycle == 0) {
            driver.add(0, {i64{1}, i64{2}, i64{10}, i64{11}});
            driver.add(1, {i64{1}, i64{20}, i64{21}});
            driver.add(2, {i64{1}, i64{30}, i64{31}});
        } else {
            driver.before({{0, 0}});
            driver.set_key(0, 0, 1, i64{4});
        }
    });
    const auto old = find(snapshots[0], i64{1}, i64{2});
    const auto current = find(snapshots[1], i64{1}, i64{4});
    CHECK(old != current);
    CHECK(snapshots[1].removed == std::vector<row_id_t>{old});
    CHECK(snapshots[1].added == std::vector<row_id_t>{current});
    CHECK(snapshots[1].modified.at(0).empty());
    CHECK(snapshots[1].modified.at(1).empty());
}

TEST_CASE("multi join owned publication batches more than 256 results and updates reverse associations",
          "[feature:operator][schema:unnamed][declaration:runtime][transition:update][transition:removal]") {
    auto driver = Driver{{{0, 1}, {0}, {0}},
                         {JoinInputMode::inner, JoinInputMode::outer, JoinInputMode::outer}};
    const auto snapshots = run(driver, 3, [&](i64 cycle) {
        if (cycle == 0) {
            for (auto key = i64{}; key != 300; ++key)
                driver.add(0, {i64{1}, key, key + 10, key + 11});
            driver.add(1, {i64{1}, i64{20}, i64{21}});
            driver.add(2, {i64{1}, i64{30}, i64{31}});
        } else if (cycle == 1) {
            driver.set_payload(1, 0, 1, i64{200});
        } else {
            driver.before({{0, 0}, {0, 299}});
            driver.erase(0, 0);
            driver.erase(0, 299);
        }
    });
    REQUIRE(snapshots[0].rows.size() == 300);
    REQUIRE(snapshots[1].rows.size() == 300);
    CHECK(snapshots[1].added.empty());
    CHECK(snapshots[1].removed.empty());
    CHECK(snapshots[1].modified.at(5).size() == 300);
    for (const auto &[id, cells] : snapshots[1].rows) {
        CHECK(cells[5] == Cell{i64{200}});
        CHECK(snapshots[0].rows.contains(id));
    }
    CHECK(snapshots[2].rows.size() == 298);
    CHECK(snapshots[2].removed.size() == 2);
}

TEST_CASE("multi join owned duplicate keys are rejected within and across copy blocks",
          "[feature:operator][schema:unnamed][declaration:runtime][transition:addition]") {
    for (const auto count : {2, 257, 258}) {
        auto driver = Driver{{{0, 1}, {0}, {0}},
                             {JoinInputMode::inner, JoinInputMode::outer, JoinInputMode::outer}};
        CHECK_THROWS_MATCHES(run(driver, 1, [&](i64) {
            for (auto index = 0; index != count; ++index)
                driver.add(0, {i64{1}, i64{index == count - 1 ? 0 : index}, i64{10}, i64{11}});
            driver.add(1, {i64{1}, i64{20}, i64{21}});
            driver.add(2, {i64{1}, i64{30}, i64{31}});
        }), std::invalid_argument, Catch::Matchers::MessageMatches(Catch::Matchers::ContainsSubstring(
            count == 2 ? "frame key is not unique" : "frame::join has duplicate output keys")));
    }
}

TEST_CASE("multi join owned string keys survive contributor replacement and cache release",
          "[feature:operator][schema:unnamed][declaration:runtime][scalar:string][transition:update]") {
    auto driver = Driver{{{0, 1}, {0}, {1}},
                         {JoinInputMode::inner, JoinInputMode::outer, JoinInputMode::outer}, true};
    const auto first = std::string(128, 'a');
    const auto second = std::string(128, 'b');
    const auto snapshots = run(driver, 2, [&](i64 cycle) {
        if (cycle == 0) {
            driver.add(0, {first, second, i64{10}, i64{11}});
            driver.add(1, {first, i64{20}, i64{21}});
            driver.add(2, {second, i64{30}, i64{31}});
        } else {
            driver.before({{0, 0}});
            driver.erase(0, 0);
            driver.add(0, {first, second, i64{100}, i64{101}});
        }
    });
    const auto id = find(snapshots[0], first, second);
    CHECK(find(snapshots[1], first, second) == id);
    CHECK(snapshots[1].rows.at(id)[2] == Cell{i64{100}});
    CHECK(snapshots[1].modified.at(0).empty());
    CHECK(snapshots[1].modified.at(1).empty());
}

TEST_CASE("multi join owned publication selects disjoint cells and remaining payload results",
          "[feature:operator][schema:unnamed][declaration:runtime][transition:update]") {
    auto driver = Driver{{{0, 1}, {0}, {1}},
                         {JoinInputMode::inner, JoinInputMode::outer, JoinInputMode::outer}};
    const auto snapshots = run(driver, 3, [&](i64 cycle) {
        if (cycle == 0) {
            driver.add(0, {i64{1}, i64{2}, i64{10}, i64{11}});
            driver.add(0, {i64{3}, i64{4}, i64{12}, i64{13}});
            driver.add(1, {i64{1}, i64{20}, i64{21}});
            driver.add(1, {i64{3}, i64{22}, i64{23}});
            driver.add(2, {i64{2}, i64{30}, i64{31}});
            driver.add(2, {i64{4}, i64{32}, i64{33}});
        } else if (cycle == 1) {
            driver.before({{0, 0}});
            driver.erase(0, 0);
            driver.add(0, {i64{1}, i64{2}, i64{100}, i64{101}});
            driver.set_payload(1, 0, 0, i64{200});
            driver.set_payload(0, 1, 1, i64{130});
        } else {
            driver.set_payload(0, 2, 0, i64{110});
            driver.set_payload(0, 1, 1, i64{131});
            driver.set_payload(1, 1, 0, i64{220});
        }
    });
    const auto first = find(snapshots[0], i64{1}, i64{2});
    const auto second = find(snapshots[0], i64{3}, i64{4});
    CHECK(snapshots[1].added.empty());
    CHECK(snapshots[1].removed.empty());
    CHECK(snapshots[1].modified.at(2) == std::vector<row_id_t>{first});
    auto both = std::vector<row_id_t>{first, second};
    std::ranges::sort(both);
    CHECK(snapshots[1].modified.at(3) == both);
    CHECK(snapshots[1].modified.at(4) == std::vector<row_id_t>{first});
    CHECK(snapshots[1].modified.at(8) == std::vector<row_id_t>{first});
    CHECK(snapshots[1].rows.at(second)[3] == Cell{i64{130}});
    CHECK(snapshots[2].modified.at(2) == std::vector<row_id_t>{first});
    CHECK(snapshots[2].modified.at(3) == std::vector<row_id_t>{second});
    CHECK(snapshots[2].modified.at(4) == std::vector<row_id_t>{second});
    CHECK(snapshots[2].modified.at(8) == std::vector<row_id_t>{first});
    CHECK(snapshots[2].modified.at(0).empty());
    CHECK(snapshots[2].modified.at(1).empty());
    CHECK(snapshots[2].modified.at(5).empty());
    CHECK(snapshots[2].modified.at(6).empty());
    CHECK(snapshots[2].modified.at(7).empty());
}

TEST_CASE("multi join owned publication combines additions removals and remaining value updates",
          "[feature:operator][schema:unnamed][declaration:runtime]"
          "[transition:update][transition:addition][transition:removal]") {
    auto driver = Driver{{{0, 1}, {0, 1}}, {JoinInputMode::outer, JoinInputMode::outer}};
    const auto snapshots = run(driver, 2, [&](i64 cycle) {
        if (cycle == 0) {
            driver.add(0, {i64{1}, i64{2}, i64{10}, i64{11}});
            driver.add(1, {i64{1}, i64{2}, i64{20}, i64{21}});
            driver.add(0, {i64{3}, i64{4}, i64{30}, i64{31}});
            driver.add(1, {i64{3}, i64{4}, i64{40}, i64{41}});
        } else {
            driver.before({{0, 1}, {1, 1}});
            driver.erase(0, 1);
            driver.erase(1, 1);
            driver.add(0, {i64{5}, i64{6}, i64{50}, i64{51}});
            driver.add(1, {i64{5}, i64{6}, i64{60}, i64{61}});
            driver.set_payload(0, 0, 0, i64{100});
            driver.set_payload(1, 0, 1, i64{210});
        }
    });
    const auto retained = find(snapshots[0], i64{1}, i64{2});
    const auto removed = find(snapshots[0], i64{3}, i64{4});
    const auto added = find(snapshots[1], i64{5}, i64{6});
    CHECK(snapshots[1].rows.size() == 2);
    CHECK(find(snapshots[1], i64{1}, i64{2}) == retained);
    CHECK(snapshots[1].added == std::vector<row_id_t>{added});
    CHECK(snapshots[1].removed == std::vector<row_id_t>{removed});
    CHECK(snapshots[1].rows.at(added) == Cells{i64{5}, i64{6}, i64{50}, i64{51}, i64{60}, i64{61}, i64{50}});
    CHECK(snapshots[1].rows.at(retained) == Cells{i64{1}, i64{2}, i64{100}, i64{11}, i64{20}, i64{210}, i64{100}});
    for (const auto column : {2, 5, 6})
        CHECK(snapshots[1].modified.at(column) == std::vector<row_id_t>{retained});
    for (const auto column : {0, 1, 3, 4})
        CHECK(snapshots[1].modified.at(column).empty());
}

TEST_CASE("multi join owned publication initializes an empty result and reattaches unchanged dirty tuples",
          "[feature:operator][schema:unnamed][declaration:runtime][transition:first-tick][transition:addition][transition:update]") {
    auto driver = Driver{{{0, 1}, {0}, {1}},
                         {JoinInputMode::inner, JoinInputMode::outer, JoinInputMode::outer}};
    const auto snapshots = run(driver, 4, [&](i64 cycle) {
        if (cycle == 1) {
            driver.add(0, {i64{1}, i64{2}, i64{10}, i64{11}});
            driver.add(1, {i64{1}, i64{20}, i64{21}});
            driver.add(2, {i64{2}, i64{30}, i64{31}});
        } else if (cycle == 2) {
            driver.before({{0, 0}});
            driver.set_key(0, 0, 1, i64{2});
        } else if (cycle == 3) {
            driver.set_payload(0, 0, 0, i64{100});
        }
    });
    REQUIRE(snapshots.size() == 4);
    CHECK(snapshots[0].rows.empty());
    const auto id = find(snapshots[1], i64{1}, i64{2});
    CHECK(find(snapshots[2], i64{1}, i64{2}) == id);
    CHECK(snapshots[2].added.empty());
    CHECK(snapshots[2].removed.empty());
    for (const auto &[column, modified] : snapshots[2].modified)
        CHECK(modified.empty());
    CHECK(snapshots[3].modified.at(2) == std::vector<row_id_t>{id});
    CHECK(snapshots[3].modified.at(8) == std::vector<row_id_t>{id});
    CHECK(snapshots[3].rows.at(id)[2] == Cell{i64{100}});
}

class AllocationResource final : public std::pmr::memory_resource {
  public:
    std::size_t bytes{};
    std::size_t allocations{};
    std::optional<std::size_t> remaining;

  private:
    void *do_allocate(std::size_t size, std::size_t alignment) override {
        if (remaining) {
            if (*remaining == 0)
                throw std::bad_alloc{};
            --*remaining;
        }
        auto *result = std::pmr::new_delete_resource()->allocate(size, alignment);
        bytes += size;
        ++allocations;
        return result;
    }
    void do_deallocate(void *storage, std::size_t size, std::size_t alignment) override {
        bytes -= size;
        std::pmr::new_delete_resource()->deallocate(storage, size, alignment);
    }
    bool do_is_equal(const std::pmr::memory_resource &other) const noexcept override { return this == &other; }
};

TEST_CASE("multi join owned publication releases retained allocations after insertion failures",
          "[feature:operator][schema:unnamed][declaration:runtime][transition:addition]") {
    auto failed = false;
    auto completed = false;
    for (auto budget = std::size_t{}; budget != 100 && !completed; ++budget) {
        auto resource = AllocationResource{};
        {
            auto driver = Driver{{{0, 1}, {0}, {0}},
                {JoinInputMode::inner, JoinInputMode::outer, JoinInputMode::outer}, false, allocator{resource}};
            try {
                static_cast<void>(run(driver, 1, [&](i64) {
                    for (auto key = i64{}; key != 80; ++key)
                        driver.add(0, {i64{1}, key, i64{10}, i64{11}});
                    driver.add(1, {i64{1}, i64{20}, i64{21}});
                    driver.add(2, {i64{1}, i64{30}, i64{31}});
                    resource.remaining = budget;
                }));
                completed = true;
            } catch (const std::bad_alloc &) {
                failed = true;
            }
            resource.remaining.reset();
        }
        CHECK(resource.bytes == 0);
    }
    CHECK(failed);
    CHECK(completed);
}

TEST_CASE("multi join owned dirty reattachment reuses row heads and retires empty associations",
          "[feature:operator][schema:unnamed][declaration:runtime][transition:update][transition:removal]") {
    auto resource = AllocationResource{};
    auto retained = std::vector<std::size_t>{};
    {
        auto driver = Driver{{{0, 1}, {0}, {0}},
            {JoinInputMode::inner, JoinInputMode::outer, JoinInputMode::outer}, false, allocator{resource}};
        const auto snapshots = run(driver, 3, [&](i64 cycle) {
            if (cycle == 0) {
                for (auto key = i64{}; key != 80; ++key)
                    driver.add(0, {i64{1}, key, i64{10}, i64{11}});
                driver.add(1, {i64{1}, i64{20}, i64{21}});
                driver.add(2, {i64{1}, i64{30}, i64{31}});
            } else if (cycle == 1) {
                driver.before({{0, 0}});
                driver.set_key(0, 0, 1, i64{0});
            } else {
                for (auto position = row_id_t{}; position != 80; ++position)
                    driver.collect({0, position});
                for (auto position = row_id_t{}; position != 80; ++position)
                    driver.erase(0, position);
            }
            resource.allocations = 0;
        }, [&](i64 cycle) {
            if (cycle == 1)
                CHECK(resource.allocations == 0);
            retained.push_back(resource.bytes);
        });
        CHECK(snapshots[1].rows.size() == 80);
        CHECK(snapshots[1].added.empty());
        CHECK(snapshots[1].removed.empty());
        CHECK(snapshots[2].rows.empty());
        CHECK(snapshots[2].removed.size() == 80);
        REQUIRE(retained.size() == 3);
        CHECK(retained[2] < retained[1]);
    }
    CHECK(resource.bytes == 0);
}

} // namespace
