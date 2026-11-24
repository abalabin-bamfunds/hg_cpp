#include <catch2/catch_test_macros.hpp>

#include "join_matcher.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <memory>
#include <memory_resource>
#include <numeric>
#include <optional>
#include <random>
#include <vector>

namespace {

using namespace hg;
using namespace hg::frame;
using namespace hg::frame::details;

struct ModelInput {
    std::vector<std::size_t> components;
    std::vector<std::vector<std::optional<i64>>> rows;
    JoinInputMode mode{JoinInputMode::outer};
};

// Owns actual native storage, including its layout-dependent inline columns.
struct NativeTable {
    allocator memory;
    const NativeFrameLayout &layout;
    NativeFrameStorage *storage;
    std::vector<row_id_t> rows;

    NativeTable(const Schema &schema, allocator allocation)
        : memory{allocation}, layout{native_frame_layout(schema)},
          storage{static_cast<NativeFrameStorage *>(memory.allocate_bytes(layout.size, layout.alignment))} {
        std::construct_at(storage);
        storage->initialize(layout);
    }
    ~NativeTable() {
        storage->release(memory);
        std::destroy_at(storage);
        memory.deallocate_bytes(storage, layout.size, layout.alignment);
    }
    void add(std::span<const void *const> cells) {
        rows.push_back(storage->add(cells, MIN_DT + EvaluationTime::duration{1}, memory));
    }
    FrameReadStorage read() const { return frame_read_storage(*storage, storage, nullptr); }
};

struct MatcherFixture {
    std::vector<std::unique_ptr<NativeTable>> tables;
    ResolvedJoinDefinition definition;
    std::unique_ptr<JoinMatchPlan> plan;
    std::unique_ptr<JoinMatcher> matcher;

    explicit MatcherFixture(const std::vector<ModelInput> &model,
                            allocator memory = allocator{}) {
        auto schemas = std::vector<const Schema *>{};
        auto matching = std::vector<JoinColumnMapping>{};
        auto modes = std::vector<JoinInputMode>{};
        for (auto input = std::size_t{}; input != model.size(); ++input) {
            auto fields = std::vector<SchemaField>{};
            for (const auto component : model[input].components) {
                const auto name = symbol{"key" + std::to_string(component)};
                fields.push_back({name, &cpp_scalar_type<i64>()});
                auto found = std::ranges::find(matching, name, &JoinColumnMapping::name);
                if (found == matching.end()) {
                    matching.push_back({name, {}});
                    found = matching.end() - 1;
                }
                found->sources.push_back({input, name});
            }
            const auto &schema = anonymous_schema(fields);
            schemas.push_back(&schema);
            modes.push_back(model[input].mode);
            auto table = std::make_unique<NativeTable>(schema, memory);
            for (const auto &row : model[input].rows) {
                auto cells = std::vector<const void *>{};
                for (const auto &cell : row)
                    cells.push_back(&cell);
                table->add(cells);
            }
            tables.push_back(std::move(table));
        }
        auto keys = std::vector<symbol>{};
        for (const auto &component : matching)
            keys.push_back(component.name);
        definition = resolve_join_columns(schemas, matching, {}, keys);
        plan = std::make_unique<JoinMatchPlan>(definition, modes);
        matcher = std::make_unique<JoinMatcher>(*plan, memory);
        for (auto input = std::size_t{}; input != model.size(); ++input) {
            auto positions = std::vector<row_id_t>(model[input].rows.size());
            std::iota(positions.begin(), positions.end(), row_id_t{});
            matcher->insert_rows(input, positions, tables[input]->rows, tables[input]->read(),
                                 *std::pmr::get_default_resource());
        }
    }
};

using Tuple = std::vector<row_id_t>;
using Tuples = std::vector<Tuple>;

Tuples enumerate(const JoinMatcher &matcher, std::optional<JoinMatchRow> anchor = {}) {
    auto workspace = JoinMatchWorkspace{*std::pmr::get_default_resource()};
    auto tuples = Tuples{};
    const auto visit = [&](std::span<const row_id_t> tuple) { tuples.emplace_back(tuple.begin(), tuple.end()); };
    if (anchor)
        matcher.enumerate_from(*anchor, workspace, visit);
    else
        matcher.enumerate_all(workspace, visit);
    std::ranges::sort(tuples);
    return tuples;
}

// Enumerate the Cartesian product, then test compatibility and maximality independently of search order.
Tuples oracle(const std::vector<ModelInput> &model) {
    auto tuple = Tuple(model.size(), no_row);
    auto result = Tuples{};
    const auto compatible = [&](std::size_t input, row_id_t row) {
        for (auto other = std::size_t{}; other != model.size(); ++other) {
            if (other == input || tuple[other] == no_row)
                continue;
            for (auto column = std::size_t{}; column != model[input].components.size(); ++column)
                for (auto other_column = std::size_t{}; other_column != model[other].components.size(); ++other_column)
                    if (model[input].components[column] == model[other].components[other_column] &&
                        model[input].rows[row][column] != model[other].rows[tuple[other]][other_column])
                        return false;
        }
        return true;
    };
    const auto search = [&](auto &&self, std::size_t input) -> void {
        if (input != model.size()) {
            if (model[input].mode == JoinInputMode::outer)
                self(self, input + 1);
            for (auto row = row_id_t{}; row != model[input].rows.size(); ++row) {
                tuple[input] = row;
                self(self, input + 1);
            }
            tuple[input] = no_row;
            return;
        }
        auto nonempty = false;
        for (auto source = std::size_t{}; source != model.size(); ++source) {
            if (tuple[source] != no_row) {
                nonempty = true;
                if (!compatible(source, tuple[source]))
                    return;
            } else {
                for (auto row = row_id_t{}; row != model[source].rows.size(); ++row)
                    if (compatible(source, row))
                        return;
            }
        }
        if (nonempty)
            result.push_back(tuple);
    };
    search(search, 0);
    std::ranges::sort(result);
    return result;
}

TEST_CASE("join matcher enumerates mixed sparse constraints with null equality",
          "[feature:operator][schema:unnamed][declaration:runtime][scalar:i64][validity:optional]") {
    const auto model = std::vector<ModelInput>{
        {{0}, {{1}, {std::nullopt}, {2}}},
        {{0, 1}, {{1, 5}, {std::nullopt, 7}, {1, 8}}},
        {{1}, {{5}, {9}}},
        {{}, {{}}, JoinInputMode::inner}};
    auto fixture = MatcherFixture{model};
    CHECK(enumerate(*fixture.matcher) == oracle(model));
    const auto result = enumerate(*fixture.matcher);
    CHECK(std::ranges::find(result, Tuple{0, 0, 0, 0}) != result.end());
    CHECK(std::ranges::find(result, Tuple{2, no_row, 1, 0}) != result.end());
}

TEST_CASE("join matcher matches exhaustive maximal tuples across input permutations",
          "[feature:operator][schema:unnamed][declaration:runtime][scalar:i64][validity:optional]") {
    const auto original = std::vector<ModelInput>{
        {{0}, {{1}, {std::nullopt}}}, {{0, 1}, {{1, 2}, {1, 2}, {std::nullopt, 0}}},
        {{1, 2}, {{2, 0}, {0, std::nullopt}}}, {{2}, {{1}, {std::nullopt}}}};
    auto order = std::vector<std::size_t>{0, 1, 2, 3};
    do {
        auto model = std::vector<ModelInput>{};
        for (const auto input : order)
            model.push_back(original[input]);
        auto fixture = MatcherFixture{model};
        CHECK(enumerate(*fixture.matcher) == oracle(model));
    } while (std::ranges::next_permutation(order).found);

    auto random = std::mt19937{741903};
    for (auto trial = 0; trial != 300; ++trial) {
        auto model = std::vector<ModelInput>(1 + random() % 5);
        for (auto &input : model) {
            input.mode = random() % 3 ? JoinInputMode::outer : JoinInputMode::inner;
            for (auto component = std::size_t{}; component != 3; ++component)
                if (random() % 2)
                    input.components.push_back(component);
            input.rows.resize(random() % 4);
            for (auto &row : input.rows)
                for (auto column = std::size_t{}; column != input.components.size(); ++column) {
                    const auto value = random() % 3;
                    row.push_back(value == 2 ? std::nullopt : std::optional<i64>{value});
                }
        }
        for (auto permutation = 0; permutation != 2; ++permutation) {
            auto fixture = MatcherFixture{model};
            INFO(trial);
            CHECK(enumerate(*fixture.matcher) == oracle(model));
            std::ranges::reverse(model);
        }
    }
}

TEST_CASE("join matcher anchors select exactly the maximal tuples containing one live row",
          "[feature:operator][schema:unnamed][declaration:runtime][scalar:i64]") {
    const auto model = std::vector<ModelInput>{
        {{0}, {{1}, {2}}, JoinInputMode::inner},
        {{0, 1}, {{1, 3}, {2, 4}}}, {{1}, {{3}, {5}}}};
    auto fixture = MatcherFixture{model};
    const auto expected = oracle(model);
    for (auto input = std::size_t{}; input != model.size(); ++input)
        for (auto row = row_id_t{}; row != model[input].rows.size(); ++row) {
            auto selected = Tuples{};
            std::ranges::copy_if(expected, std::back_inserter(selected),
                                 [&](const Tuple &tuple) { return tuple[input] == row; });
            CHECK(enumerate(*fixture.matcher, JoinMatchRow{input, row}) == selected);
        }
}

TEST_CASE("join matcher restores wildcard fallback without binding withdrawn constraints",
          "[feature:operator][transition:removal][transition:resurrection][scalar:i64]") {
    const auto model = std::vector<ModelInput>{
        {{0}, {{1}}}, {{0, 1}, {{1, 7}}}, {{1}, {{9}}}};
    auto fixture = MatcherFixture{model};
    const auto removed = std::array<row_id_t, 1>{0};
    fixture.matcher->withdraw_rows(1, removed);
    auto workspace = JoinMatchWorkspace{*std::pmr::get_default_resource()};
    auto candidates = std::vector<row_id_t>{};
    fixture.matcher->for_each_compatible({1, 0}, 0, workspace, [&](row_id_t row) {
        candidates.push_back(row);
        return true;
    });
    REQUIRE(candidates == std::vector<row_id_t>{0});
    CHECK(enumerate(*fixture.matcher, JoinMatchRow{0, candidates[0]}) == Tuples{{0, no_row, 0}});
    fixture.matcher->for_each_compatible({1, 0}, 1, workspace, [&](row_id_t row) {
        FAIL("withdrawn rows cannot be probe results");
        return true;
    });
    fixture.matcher->release_rows(1, removed);
    fixture.matcher->insert_rows(1, removed, fixture.tables[1]->rows, fixture.tables[1]->read(),
                                 *std::pmr::get_default_resource());
    CHECK(enumerate(*fixture.matcher) == oracle(model));
}

TEST_CASE("join matcher restores an unresolved wildcard when its only venue contributor is withdrawn",
          "[feature:operator][transition:removal][transition:resurrection][scalar:i64]") {
    const auto model = std::vector<ModelInput>{
        {{0}, {{1}}}, {{0, 1}, {{1, 7}}}, {{1}, {}}};
    auto fixture = MatcherFixture{model};
    CHECK(enumerate(*fixture.matcher) == Tuples{{0, 0, no_row}});
    const auto removed = std::array<row_id_t, 1>{0};
    fixture.matcher->withdraw_rows(1, removed);
    auto workspace = JoinMatchWorkspace{*std::pmr::get_default_resource()};
    auto candidates = std::vector<row_id_t>{};
    fixture.matcher->for_each_compatible({1, 0}, 0, workspace, [&](row_id_t row) {
        candidates.push_back(row);
        return true;
    });
    REQUIRE(candidates == std::vector<row_id_t>{0});
    CHECK(enumerate(*fixture.matcher, JoinMatchRow{0, 0}) == Tuples{{0, no_row, no_row}});
    fixture.matcher->release_rows(1, removed);
    fixture.matcher->insert_rows(1, removed, fixture.tables[1]->rows, fixture.tables[1]->read(),
                                 *std::pmr::get_default_resource());
    CHECK(enumerate(*fixture.matcher) == Tuples{{0, 0, no_row}});
}

TEST_CASE("join matcher uses venue indexes after a required account row binds only account",
          "[feature:operator][schema:unnamed][declaration:runtime][scalar:i64]") {
    auto model = std::vector<ModelInput>{
        {{0}, {{1}}, JoinInputMode::inner}, ModelInput{{0, 1}, {}}, ModelInput{{0, 1}, {}}};
    constexpr auto count = row_id_t{50000};
    for (auto row = row_id_t{}; row != count; ++row) {
        model[1].rows.push_back({1, i64{row}});
        model[2].rows.push_back({1, i64{row}});
    }
    auto fixture = MatcherFixture{model};
    auto workspace = JoinMatchWorkspace{*std::pmr::get_default_resource()};
    auto seen = std::vector<bool>(count);
    auto correct = true;
    auto emitted = std::size_t{};
    const auto begin = std::chrono::steady_clock::now();
    fixture.matcher->enumerate_all(workspace, [&](std::span<const row_id_t> tuple) {
        ++emitted;
        if (tuple[0] != 0 || tuple[1] >= count || tuple[2] != tuple[1]) {
            correct = false;
            return;
        }
        if (seen[tuple[1]])
            correct = false;
        seen[tuple[1]] = true;
    });
    INFO(std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count());
    CHECK(correct);
    CHECK(emitted == count);
    CHECK(std::ranges::all_of(seen, std::identity{}));
}

TEST_CASE("join matcher keeps account venue matching indexed for fifty thousand rows",
          "[feature:operator][schema:unnamed][declaration:runtime][scalar:i64]") {
    auto model = std::vector<ModelInput>{ModelInput{{0}, {}}, ModelInput{{0, 1}, {}}, ModelInput{{1}, {}}};
    constexpr auto count = row_id_t{50000};
    for (auto row = row_id_t{}; row != count; ++row) {
        model[0].rows.push_back({i64{row}});
        model[1].rows.push_back({i64{row}, i64{row % 17}});
    }
    for (auto venue = i64{}; venue != 17; ++venue)
        model[2].rows.push_back({venue});
    auto fixture = MatcherFixture{model};
    auto workspace = JoinMatchWorkspace{*std::pmr::get_default_resource()};
    auto seen = std::vector<bool>(count * 17);
    auto correct = true;
    auto emitted = std::size_t{};
    const auto begin = std::chrono::steady_clock::now();
    fixture.matcher->enumerate_all(workspace, [&](std::span<const row_id_t> tuple) {
        ++emitted;
        if (tuple[0] >= count || tuple[2] >= 17 ||
            tuple[1] != (tuple[2] == tuple[0] % 17 ? tuple[0] : no_row)) {
            correct = false;
            return;
        }
        const auto position = tuple[0] * 17 + tuple[2];
        if (seen[position])
            correct = false;
        seen[position] = true;
    });
    INFO(std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count());
    CHECK(correct);
    CHECK(emitted == count * 17);
    CHECK(std::ranges::all_of(seen, std::identity{}));
}

class ObservedResource final : public std::pmr::memory_resource {
  public:
    std::size_t allocations{};
    std::size_t bytes{};
    std::optional<std::size_t> remaining;

  private:
    void *do_allocate(std::size_t size, std::size_t alignment) override {
        if (remaining) {
            if (*remaining == 0)
                throw std::bad_alloc{};
            --*remaining;
        }
        auto *result = std::pmr::new_delete_resource()->allocate(size, alignment);
        ++allocations;
        bytes += size;
        return result;
    }
    void do_deallocate(void *storage, std::size_t size, std::size_t alignment) override {
        bytes -= size;
        std::pmr::new_delete_resource()->deallocate(storage, size, alignment);
    }
    bool do_is_equal(const std::pmr::memory_resource &other) const noexcept override { return this == &other; }
};

TEST_CASE("join matcher bounds projections and proves partial uniqueness from declared keys",
          "[feature:operator][schema:unnamed][declaration:runtime][scalar:i64]") {
    const auto fields = std::array{SchemaField{symbol{"id"}, &cpp_scalar_type<i64>()},
                                   SchemaField{symbol{"venue"}, &cpp_scalar_type<i64>()},
                                   SchemaField{symbol{"region"}, &cpp_scalar_type<i64>()}};
    const auto &schema = anonymous_schema(fields, key_metadata<"id">());
    const auto schemas = std::array{&schema, &schema, &schema, &schema};
    const auto matching = std::array{
        JoinColumnMapping{symbol{"id"}, {{0, symbol{"id"}}, {1, symbol{"id"}}, {3, symbol{"id"}}}},
        JoinColumnMapping{symbol{"venue"}, {{0, symbol{"venue"}}, {2, symbol{"venue"}}}},
        JoinColumnMapping{symbol{"region"}, {{0, symbol{"region"}}, {3, symbol{"region"}}}}};
    const auto keys = std::array{symbol{"id"}, symbol{"venue"}, symbol{"region"}};
    const auto definition = resolve_join_columns(schemas, matching, {}, keys);
    const auto modes = std::array{JoinInputMode::outer, JoinInputMode::outer,
                                   JoinInputMode::outer, JoinInputMode::outer};
    const auto plan = JoinMatchPlan{definition, modes};
    const auto &projections = plan.inputs[0].projections;
    REQUIRE(projections.size() == 4);
    const auto projection = [&](std::vector<std::size_t> columns) -> const JoinMatchProjection & {
        const auto found = std::ranges::find(projections, columns, &JoinMatchProjection::columns);
        REQUIRE(found != projections.end());
        return *found;
    };
    CHECK(projection({0, 1, 2}).residual_columns.empty());
    CHECK(projection({0, 1, 2}).unique);
    CHECK(projection({0}).residual_columns == std::vector<std::size_t>{1, 2});
    CHECK(projection({0}).unique);
    CHECK_FALSE(projection({1}).unique);
    CHECK(projection({0, 2}).unique);
    CHECK(std::ranges::is_sorted(projections, [](const auto &left, const auto &right) {
        if (left.unique != right.unique)
            return left.unique;
        return left.columns.size() > right.columns.size();
    }));
    for (const auto &input : plan.inputs)
        CHECK(input.projections.size() <= plan.inputs.size());
}

TEST_CASE("join matcher maps stable source row ids through compacted native owners",
          "[feature:operator][feature:item-id-remapping][schema:unnamed][declaration:runtime][scalar:i64]") {
    const auto fields = std::array{SchemaField{symbol{"id"}, &cpp_scalar_type<i64>()},
                                   SchemaField{symbol{"venue"}, &cpp_scalar_type<i64>()}};
    const auto &schema = anonymous_schema(fields, key_metadata<"id">());
    const auto schemas = std::array{&schema, &schema};
    const auto matching = std::array{
        JoinColumnMapping{symbol{"id"}, {{0, symbol{"id"}}, {1, symbol{"id"}}}},
        JoinColumnMapping{symbol{"venue"}, {{0, symbol{"venue"}}}}};
    const auto keys = std::array{symbol{"id"}, symbol{"venue"}};
    const auto definition = resolve_join_columns(schemas, matching, {}, keys);
    const auto modes = std::array{JoinInputMode::inner, JoinInputMode::outer};
    const auto plan = JoinMatchPlan{definition, modes};
    auto table = NativeTable{schema, allocator{}};
    for (auto row = i64{}; row != 3; ++row) {
        const auto id = std::optional<i64>{row + 1};
        const auto venue = std::optional<i64>{(row + 1) * 10};
        const auto cells = std::array<const void *, 2>{&id, &venue};
        table.add(cells);
    }
    REQUIRE(table.storage->erase(table.rows[0], MIN_DT + EvaluationTime::duration{2}, table.memory));
    table.storage->compact(table.memory);
    const auto source_rows = std::array{table.rows[2], table.rows[1]};
    const auto positions = std::array<row_id_t, 2>{42, 8};
    const auto other_positions = std::array<row_id_t, 2>{0, 1};
    auto matcher = JoinMatcher{plan, allocator{}};
    matcher.insert_rows(0, positions, source_rows, table.read(), *std::pmr::get_default_resource());
    matcher.insert_rows(1, other_positions, source_rows, table.read(), *std::pmr::get_default_resource());
    CHECK(enumerate(matcher) == Tuples{{8, 1}, {42, 0}});
}

TEST_CASE("join matcher owns string symbol and null keys after native sources are destroyed",
          "[feature:operator][feature:scalar-storage][scalar:string][scalar:symbol][validity:optional]") {
    auto resource = ObservedResource{};
    {
        const auto fields = std::array{SchemaField{symbol{"text"}, &cpp_scalar_type<string>()},
                                       SchemaField{symbol{"code"}, &cpp_scalar_type<symbol>()}};
        const auto &schema = anonymous_schema(fields);
        const auto schemas = std::array{&schema, &schema};
        const auto matching = std::array{
            JoinColumnMapping{symbol{"text"}, {{0, symbol{"text"}}, {1, symbol{"text"}}}},
            JoinColumnMapping{symbol{"code"}, {{0, symbol{"code"}}, {1, symbol{"code"}}}}};
        const auto keys = std::array{symbol{"text"}, symbol{"code"}};
        const auto definition = resolve_join_columns(schemas, matching, {}, keys);
        const auto modes = std::array{JoinInputMode::outer, JoinInputMode::outer};
        const auto plan = JoinMatchPlan{definition, modes};
        auto matcher = JoinMatcher{plan, allocator{resource}};
        const auto positions = std::array<row_id_t, 4>{0, 1, 2, 3};
        for (auto input = std::size_t{}; input != 2; ++input) {
            auto table = NativeTable{schema, allocator{}};
            const auto text = std::string(4096, 'x');
            for (auto row = 0; row != 4; ++row) {
                const auto value = row % 2 ? std::optional<std::string_view>{}
                                           : std::optional<std::string_view>{text};
                const auto code = row / 2 ? std::optional<symbol>{}
                                          : std::optional<symbol>{symbol{"LSE"}};
                const auto cells = std::array<const void *, 2>{&value, &code};
                table.add(cells);
            }
            matcher.insert_rows(input, positions, table.rows, table.read(), *std::pmr::get_default_resource());
        }
        CHECK(enumerate(matcher) == Tuples{{0, 0}, {1, 1}, {2, 2}, {3, 3}});
        const auto withdrawn = std::array<row_id_t, 1>{0};
        matcher.withdraw_rows(0, withdrawn);
        auto workspace = JoinMatchWorkspace{*std::pmr::get_default_resource()};
        auto found = std::vector<row_id_t>{};
        matcher.for_each_compatible({0, 0}, 1, workspace, [&](row_id_t row) {
            found.push_back(row);
            return false;
        });
        CHECK(found == std::vector<row_id_t>{0});
        matcher.release_rows(0, withdrawn);
    }
    CHECK(resource.bytes == 0);
}

TEST_CASE("join matcher rolls back partial native insertion after allocation failure",
          "[feature:operator][feature:lifecycle][transition:addition][scalar:i64][validity:optional]") {
    const auto model = std::vector<ModelInput>{
        {{0}, {{1}, {1}, {2}, {2}, {std::nullopt}, {std::nullopt}}},
        {{0}, {{1}, {2}, {std::nullopt}}}};
    auto expected = oracle(model);
    for (auto &tuple : expected)
        if (tuple[0] != no_row && tuple[0] != 0)
            tuple[0] += 255;
    std::ranges::sort(expected);
    auto succeeded = false;
    auto failures = std::size_t{};
    for (auto failure = std::size_t{}; failure != 200 && !succeeded; ++failure) {
        auto resource = ObservedResource{};
        {
            auto fixture = MatcherFixture{model, allocator{resource}};
            const auto old_positions = std::array<row_id_t, 5>{1, 2, 3, 4, 5};
            const auto positions = std::array<row_id_t, 5>{256, 257, 258, 259, 260};
            fixture.matcher->withdraw_rows(0, old_positions);
            fixture.matcher->release_rows(0, old_positions);
            const auto before = enumerate(*fixture.matcher);
            resource.remaining = failure;
            try {
                fixture.matcher->insert_rows(0, positions, std::span{fixture.tables[0]->rows}.subspan(1),
                                             fixture.tables[0]->read(), *std::pmr::get_default_resource());
                succeeded = true;
            } catch (const std::bad_alloc &) {
                ++failures;
                resource.remaining.reset();
                CHECK(enumerate(*fixture.matcher) == before);
                fixture.matcher->insert_rows(0, positions, std::span{fixture.tables[0]->rows}.subspan(1),
                                             fixture.tables[0]->read(), *std::pmr::get_default_resource());
            }
            resource.remaining.reset();
            CHECK(enumerate(*fixture.matcher) == expected);
        }
        CHECK(resource.bytes == 0);
    }
    CHECK(succeeded);
    CHECK(failures > 0);
}

TEST_CASE("join matcher releases partial construction after allocation failure",
          "[feature:operator][feature:lifecycle][scalar:i64]") {
    const auto model = std::vector<ModelInput>{
        {{0, 1}, {{1, 2}}}, {{0}, {{1}}}, {{1}, {{2}}}};
    const auto fixture = MatcherFixture{model};
    auto succeeded = false;
    auto failures = std::size_t{};
    for (auto failure = std::size_t{}; failure != 100 && !succeeded; ++failure) {
        auto resource = ObservedResource{};
        resource.remaining = failure;
        try {
            auto matcher = JoinMatcher{*fixture.plan, allocator{resource}};
            CHECK(enumerate(matcher).empty());
            succeeded = true;
        } catch (const std::bad_alloc &) {
            ++failures;
        }
        CHECK(resource.bytes == 0);
    }
    CHECK(succeeded);
    CHECK(failures > 0);
}

TEST_CASE("join matcher enumerates many compatible optional inputs without result allocations",
          "[feature:operator][feature:evaluation-scratch][scalar:i64]") {
    auto model = std::vector<ModelInput>(24, ModelInput{{0}, {{1}}});
    for (auto input = std::size_t{}; input != 8; ++input)
        model[input].rows.push_back({1});
    auto retained = ObservedResource{};
    auto scratch = ObservedResource{};
    {
        auto fixture = MatcherFixture{model, allocator{retained}};
        auto workspace = JoinMatchWorkspace{scratch};
        auto emitted = std::size_t{};
        auto correct = true;
        const auto visit = [&](std::span<const row_id_t> tuple) {
            ++emitted;
            for (auto input = std::size_t{}; input != tuple.size(); ++input)
                if (tuple[input] >= model[input].rows.size())
                    correct = false;
        };
        fixture.matcher->enumerate_all(workspace, visit);
        const auto retained_allocations = retained.allocations;
        const auto scratch_allocations = scratch.allocations;
        for (auto repeat = 0; repeat != 25; ++repeat)
            fixture.matcher->enumerate_all(workspace, visit);
        CHECK(correct);
        CHECK(emitted == 26 * 256);
        CHECK(retained.allocations == retained_allocations);
        CHECK(scratch.allocations == scratch_allocations);
    }
    CHECK(retained.bytes == 0);
    CHECK(scratch.bytes == 0);
}

} // namespace
