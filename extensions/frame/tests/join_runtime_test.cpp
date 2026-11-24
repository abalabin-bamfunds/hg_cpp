#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_exception.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "join_runtime.hpp"
#include "expression_evaluation.hpp"

#include <hg/library.hpp>
#include <hg/nested.hpp>
#include <hg/run_graph.hpp>

#include <map>
#include <numeric>
#include <string>

namespace {
using namespace hg;
using namespace hg::frame;
using namespace hg::frame::details;
using namespace hg::literals;

// GCC 14 emits colliding weak symbols for same-named anonymous alias templates in different translation units.
// Keep these alias names distinct from the other join tests.
template <template <typename, auto...> typename Field>
using RUNTIME_A = SchemaVariableDeclaration<"JOIN_RUNTIME_A">;
template <template <typename, auto...> typename Field>
using RUNTIME_B = SchemaVariableDeclaration<"JOIN_RUNTIME_B">;
template <template <typename, auto...> typename Field>
using RUNTIME_C = SchemaVariableDeclaration<"JOIN_RUNTIME_C">;
template <template <typename, auto...> typename Field>
using RUNTIME_RESULT = SchemaVariableDeclaration<"JOIN_RUNTIME_RESULT">;

template <template <typename, auto...> typename Field> struct RuntimeRows {
    Field<i64> id;
    Field<i64> k;
    Field<i64> value;
    Field<i64> ignored;
    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

struct Configuration {
    ResolvedJoinDefinition definition;
    JoinMatchPlan matching;
    const Schema &output_schema;

    explicit Configuration(std::array<const Schema *, 3> schemas,
                           std::array<JoinInputMode, 3> modes = {JoinInputMode::outer, JoinInputMode::outer,
                                                                JoinInputMode::outer})
        : definition{resolve_join_columns(schemas,
              std::array{JoinColumnMapping{symbol{"k"}, {{0, symbol{"k"}}, {1, symbol{"k"}}, {2, symbol{"k"}}}}},
              std::array{JoinColumnMapping{symbol{"a"}, {{0, symbol{"value"}}}},
                         JoinColumnMapping{symbol{"b"}, {{1, symbol{"value"}}}},
                         JoinColumnMapping{symbol{"c"}, {{2, symbol{"value"}}}},
                         JoinColumnMapping{symbol{"alias"}, {{0, symbol{"value"}}}},
                         JoinColumnMapping{symbol{"a_key"}, {{0, symbol{"k"}}}}}, std::array{symbol{"k"}})},
          matching{definition, modes}, output_schema{definition.resolve_schema(key_metadata<"k">())} {
        definition.resolve_view(modes);
    }
};

template <bool View> struct RuntimeNode {
    In<TSF<RUNTIME_A>> a;
    In<TSF<RUNTIME_B>> b;
    In<TSF<RUNTIME_C>> c;
    In<TS<i64>> tick;
    Scalar<Opaque<const ResolvedJoinDefinition *>> definition;
    Scalar<Opaque<const JoinMatchPlan *>> matching;
    State<JoinRuntime *> runtime;
    std::conditional_t<View, Out<TSF<RUNTIME_RESULT>, computed<>>, Out<TSF<RUNTIME_RESULT>>> output;

    static const TimeSeriesRuntimeType &output_runtime_type(const WiringArguments &arguments) requires View {
        const auto scalar = arguments.scalar("definition");
        const auto definition = Scalar<Opaque<const ResolvedJoinDefinition *>>::from(*scalar).value();
        auto names = std::vector<util::symbol>{};
        for (const auto column : definition->view->computed_columns)
            names.push_back(definition->columns[column].name);
        return frame_computed_time_series_runtime_type(*arguments.resolved_output_type(), names);
    }

    void start(EvaluationContext *context) const {
        auto memory = context->runtime_graph().allocation();
        *runtime = memory.new_object<JoinRuntime>(*definition.value(), *matching.value(), memory);
    }
    void evaluate(EvaluationContext *context) const {
        auto scratch = ScratchResource{context->scratch()};
        const auto inputs = std::array{a.input_data(), b.input_data(), c.input_data()};
        (*runtime)->evaluate(inputs, output, scratch);
    }
    void on_invalidation() const {
        (*runtime)->clear();
        output.invalidate();
    }
    void stop(EvaluationContext *context) const noexcept {
        context->runtime_graph().allocation().delete_object(*runtime);
        *runtime = nullptr;
    }
};

const auto runtime_node = node<RuntimeNode<false>>();
const auto runtime_view_node = node<RuntimeNode<true>>();

wp<TSF<RUNTIME_RESULT>> runtime_join(const Configuration &configuration, WiringPoint a, WiringPoint b, WiringPoint c,
                                    wp<TS<i64>> tick) {
    if (configuration.definition.view)
        return runtime_view_node[type<schema_type<RUNTIME_RESULT>> = configuration.output_schema](
            wp<TSF<RUNTIME_A>>{a}, wp<TSF<RUNTIME_B>>{b}, wp<TSF<RUNTIME_C>>{c}, tick,
            ScalarValue<Opaque<const ResolvedJoinDefinition *>>{&configuration.definition},
            ScalarValue<Opaque<const JoinMatchPlan *>>{&configuration.matching});
    return runtime_node[type<schema_type<RUNTIME_RESULT>> = configuration.output_schema](
        wp<TSF<RUNTIME_A>>{a}, wp<TSF<RUNTIME_B>>{b}, wp<TSF<RUNTIME_C>>{c}, tick,
        ScalarValue<Opaque<const ResolvedJoinDefinition *>>{&configuration.definition},
        ScalarValue<Opaque<const JoinMatchPlan *>>{&configuration.matching});
}

struct RowState {
    row_id_t id;
    std::optional<i64> a;
    std::optional<i64> b;
    std::optional<i64> c;
    std::optional<i64> alias;
    std::optional<i64> a_key;
};
struct Snapshot {
    bool valid{};
    bool modified{};
    std::map<i64, RowState> rows;
    std::vector<row_id_t> added;
    std::vector<row_id_t> removed;
    std::map<std::string, std::vector<row_id_t>> columns;
};

auto observer(std::vector<Snapshot> &snapshots) {
    return node([&](In<TSF<RUNTIME_RESULT>, optional> frame, In<TS<i64>> tick, Out<TS<i64>> output) {
        auto snapshot = Snapshot{.valid = frame.valid(), .modified = frame.modified()};
        if (frame.valid()) {
            const auto key = frame.column("k").input<i64>();
            const auto a = frame.column("a").input<i64>();
            const auto b = frame.column("b").input<i64>();
            const auto c = frame.column("c").input<i64>();
            const auto alias = frame.column("alias").input<i64>();
            const auto a_key = frame.column("a_key").input<i64>();
            frame.for_each_row([&](row_id_t id, std::size_t) {
                snapshot.rows.emplace(*key.cell(id), RowState{id, a.cell(id), b.cell(id), c.cell(id),
                                                              alias.cell(id), a_key.cell(id)});
            });
            if (const auto *added = frame.changes().added)
                snapshot.added.assign(added->begin(), added->end());
            frame.for_each_removed([&](row_id_t id) { snapshot.removed.push_back(id); });
            for (const auto name : {"k", "a", "b", "c", "alias", "a_key"}) {
                auto &rows = snapshot.columns[name];
                if (const auto *modified = frame.column(name).input<i64>().changes().modified)
                    rows.assign(modified->begin(), modified->end());
            }
        }
        snapshots.push_back(std::move(snapshot));
        output.set(*tick);
    });
}

std::array<const Schema *, 3> runtime_schemas() {
    const auto &integer = cpp_scalar_type<i64>();
    const auto &a = anonymous_schema(std::array{SchemaField{symbol{"id"}, &integer},
        SchemaField{symbol{"k"}, &integer}, SchemaField{symbol{"value"}, &integer},
        SchemaField{symbol{"ignored"}, &integer}}, key_metadata<"id">());
    const auto &b = anonymous_schema(std::array{SchemaField{symbol{"ignored"}, &integer},
        SchemaField{symbol{"value"}, &integer}, SchemaField{symbol{"k"}, &integer},
        SchemaField{symbol{"id"}, &integer}}, key_metadata<"id">());
    const auto &c = anonymous_schema(std::array{SchemaField{symbol{"k"}, &integer},
        SchemaField{symbol{"id"}, &integer}, SchemaField{symbol{"value"}, &integer}}, key_metadata<"id">());
    return {&a, &b, &c};
}

TEST_CASE("multi join runtime initializes empty frames and rebuilds after any input invalidates",
          "[feature:operator][schema:unnamed][declaration:runtime][transition:invalidation][transition:revalidation]") {
    const auto schemas = runtime_schemas();
    const auto config = Configuration{schemas};
    auto snapshots = std::vector<Snapshot>{};
    const auto observe = observer(snapshots);
    const auto tested = [&](wp<TSF<RUNTIME_A>> a, wp<TSF<RUNTIME_B>> b, wp<TSF<RUNTIME_C>> c, wp<TS<i64>> tick) {
        return observe(runtime_join(config, a, b, c, tick), tick);
    };
    static_cast<void>(run_graph(tested,
        input(frame_series_type(*schemas[0], TimeSeriesGuarantee::ordinary), {
            literal::TimeSeriesLiteral{},
            {{{"id", i64{1}}, {"k", i64{1}}, {"value", i64{10}}}},
            literal::INVALID,
            {{{"id", i64{2}}, {"k", i64{2}}, {"value", i64{12}}}},
            literal::SKIP, literal::SKIP}),
        input(frame_series_type(*schemas[1], TimeSeriesGuarantee::ordinary), {
            literal::TimeSeriesLiteral{},
            {{{"id", i64{1}}, {"k", i64{1}}, {"value", i64{20}}}},
            {{{"id", i64{1}}, {"value", i64{21}}}}, literal::SKIP,
            literal::INVALID, literal::TimeSeriesLiteral{}}),
        input(frame_series_type(*schemas[2], TimeSeriesGuarantee::ordinary), {
            literal::TimeSeriesLiteral{},
            {{{"id", i64{1}}, {"k", i64{1}}, {"value", i64{30}}}}}),
        std::array<i64, 6>{0, 1, 2, 3, 4, 5}));
    REQUIRE(snapshots.size() == 6);
    CHECK(snapshots[0].valid);
    CHECK(snapshots[0].rows.empty());
    REQUIRE(snapshots[1].rows.size() == 1);
    CHECK(snapshots[1].rows.at(1).a == 10);
    CHECK(snapshots[1].rows.at(1).b == 20);
    CHECK(snapshots[1].rows.at(1).c == 30);
    CHECK_FALSE(snapshots[2].valid);
    REQUIRE(snapshots[3].rows.size() == 2);
    CHECK(snapshots[3].rows.at(1).b == 21);
    CHECK_FALSE(snapshots[3].rows.at(1).a);
    CHECK(snapshots[3].rows.at(2).a == 12);
    CHECK_FALSE(snapshots[4].valid);
    REQUIRE(snapshots[5].rows.size() == 2);
    CHECK_FALSE(snapshots[5].rows.at(1).b);
    CHECK(snapshots[5].rows.at(1).c == 30);
    CHECK(snapshots[5].rows.at(2).a == 12);
}

TEST_CASE("multi join runtime replaces contributors and ignores independently stale column bitmaps",
          "[feature:operator][schema:unnamed][declaration:runtime][transition:update][transition:removal]") {
    const auto schemas = runtime_schemas();
    const auto config = Configuration{schemas};
    auto snapshots = std::vector<Snapshot>{};
    const auto observe = observer(snapshots);
    const auto tested = [&](wp<TSF<RUNTIME_A>> a, wp<TSF<RUNTIME_B>> b, wp<TSF<RUNTIME_C>> c, wp<TS<i64>> tick) {
        return observe(runtime_join(config, a, b, c, tick), tick);
    };
    static_cast<void>(run_graph(tested,
        input(frame_series_type(*schemas[0], TimeSeriesGuarantee::ordinary), {
            {{{"id", i64{1}}, {"k", i64{1}}, {"value", i64{10}}}},
            {literal::REMOVE({{"id", i64{1}}}), {{"id", i64{2}}, {"k", i64{1}}, {"value", i64{100}}}},
            {{{"id", i64{2}}, {"ignored", i64{42}}}}, literal::SKIP}),
        input(frame_series_type(*schemas[1], TimeSeriesGuarantee::ordinary), {
            {{{"id", i64{1}}, {"k", i64{1}}, {"value", i64{20}}}},
            {{{"id", i64{1}}, {"value", i64{200}}}}, literal::SKIP,
            {{{"id", i64{1}}, {"ignored", i64{99}}}}}),
        input(frame_series_type(*schemas[2], TimeSeriesGuarantee::ordinary), {
            {{{"id", i64{1}}, {"k", i64{1}}, {"value", i64{30}}}}, literal::SKIP,
            {{{"id", i64{1}}, {"value", i64{300}}}}, literal::SKIP}),
        std::array<i64, 4>{0, 1, 2, 3}));
    REQUIRE(snapshots.size() == 4);
    const auto id = snapshots[0].rows.at(1).id;
    for (const auto &snapshot : snapshots)
        CHECK(snapshot.rows.at(1).id == id);
    CHECK(snapshots[1].added.empty());
    CHECK(snapshots[1].removed.empty());
    CHECK(snapshots[1].rows.at(1).a == 100);
    CHECK(snapshots[1].rows.at(1).b == 200);
    CHECK(snapshots[1].columns.at("a") == std::vector<row_id_t>{id});
    CHECK(snapshots[1].columns.at("alias") == std::vector<row_id_t>{id});
    CHECK(snapshots[1].columns.at("b") == std::vector<row_id_t>{id});
    CHECK(snapshots[1].columns.at("c").empty());
    CHECK(snapshots[1].columns.at("a_key") == std::vector<row_id_t>{id});
    CHECK(snapshots[1].columns.at("k").empty());
    CHECK(snapshots[2].rows.at(1).c == 300);
    CHECK(snapshots[2].columns.at("c") == std::vector<row_id_t>{id});
    for (const auto name : {"a", "alias", "b", "a_key", "k"})
        CHECK(snapshots[2].columns.at(name).empty());
    CHECK_FALSE(snapshots[3].modified);
    for (const auto &[name, rows] : snapshots[3].columns) {
        INFO(name);
        CHECK(rows.empty());
    }
}

TEST_CASE("multi join runtime reconciles simultaneous key changes and outer fallbacks once",
          "[feature:operator][schema:unnamed][declaration:runtime][transition:update][transition:removal]") {
    const auto schemas = runtime_schemas();
    const auto config = Configuration{schemas};
    auto snapshots = std::vector<Snapshot>{};
    const auto observe = observer(snapshots);
    const auto tested = [&](wp<TSF<RUNTIME_A>> a, wp<TSF<RUNTIME_B>> b, wp<TSF<RUNTIME_C>> c, wp<TS<i64>> tick) {
        return observe(runtime_join(config, a, b, c, tick), tick);
    };
    static_cast<void>(run_graph(tested,
        input(frame_series_type(*schemas[0], TimeSeriesGuarantee::ordinary), {
            {{{"id", i64{1}}, {"k", i64{1}}, {"value", i64{10}}}},
            {{{"id", i64{1}}, {"k", i64{2}}}}, literal::SKIP,
            {literal::REMOVE({{"id", i64{1}}})}}),
        input(frame_series_type(*schemas[1], TimeSeriesGuarantee::ordinary), {
            {{{"id", i64{1}}, {"k", i64{1}}, {"value", i64{20}}}},
            {{{"id", i64{1}}, {"k", i64{2}}}},
            {{{"id", i64{1}}, {"k", i64{4}}}}, {literal::REMOVE({{"id", i64{1}}})}}),
        input(frame_series_type(*schemas[2], TimeSeriesGuarantee::ordinary), {
            {{{"id", i64{1}}, {"k", i64{1}}, {"value", i64{30}}}},
            {{{"id", i64{1}}, {"k", i64{3}}}},
            {{{"id", i64{1}}, {"k", i64{2}}}},
            {{{"id", i64{1}}, {"k", i64{5}}}}}), std::array<i64, 4>{0, 1, 2, 3}));
    REQUIRE(snapshots.size() == 4);
    REQUIRE(snapshots[1].rows.size() == 2);
    CHECK(snapshots[1].removed == std::vector<row_id_t>{snapshots[0].rows.at(1).id});
    CHECK(snapshots[1].rows.at(2).a == 10);
    CHECK(snapshots[1].rows.at(2).b == 20);
    CHECK_FALSE(snapshots[1].rows.at(2).c);
    CHECK(snapshots[1].rows.at(2).a_key == 2);
    CHECK(snapshots[1].rows.at(3).c == 30);
    REQUIRE(snapshots[2].rows.size() == 2);
    CHECK(snapshots[2].rows.at(2).id == snapshots[1].rows.at(2).id);
    CHECK(snapshots[2].rows.at(2).a == 10);
    CHECK_FALSE(snapshots[2].rows.at(2).b);
    CHECK(snapshots[2].rows.at(2).c == 30);
    CHECK(snapshots[2].rows.at(4).b == 20);
    REQUIRE(snapshots[3].rows.size() == 1);
    CHECK(snapshots[3].rows.at(5).c == 30);
    CHECK_FALSE(snapshots[3].rows.at(5).a_key);
}

TEST_CASE("multi join runtime compares matching updates across native batch boundaries",
          "[feature:operator][schema:named][transition:update][shape:fan-out]") {
    const auto &schema = static_cast<const Schema &>(frame_schema_type<RuntimeRows>());
    const auto config = Configuration{{&schema, &schema, &schema},
        {JoinInputMode::inner, JoinInputMode::inner, JoinInputMode::inner}};
    auto snapshots = std::vector<Snapshot>{};
    const auto observe = observer(snapshots);
    const auto source = node([](In<TS<i64>> tick, Out<TSF<RuntimeRows>> output) {
        for (auto index = i64{}; index != 300; ++index) {
            if (*tick == 0)
                output.add(Row<RuntimeRows>{.id = index, .k = index, .value = index * 10, .ignored = 0});
            else if (*tick == 1)
                output.set(static_cast<row_id_t>(index), RowPatch<RuntimeRows>{.k = index + 300});
        }
    });
    const auto tested = [&](wp<TS<i64>> tick) {
        return observe(runtime_join(config, source(tick), source(tick), source(tick), tick), tick);
    };
    static_cast<void>(run_graph(tested, std::array<i64, 3>{0, 1, 2}));
    REQUIRE(snapshots.size() == 3);
    REQUIRE(snapshots[0].rows.size() == 300);
    REQUIRE(snapshots[1].rows.size() == 300);
    CHECK(snapshots[1].removed.size() == 300);
    CHECK(snapshots[1].added.size() == 300);
    for (auto key = i64{300}; key != 600; ++key) {
        const auto &row = snapshots[1].rows.at(key);
        CHECK(row.a == (key - 300) * 10);
        CHECK(row.b == row.a);
        CHECK(row.c == row.a);
        CHECK(row.a_key == key);
    }
    CHECK_FALSE(snapshots[2].modified);
}

TEST_CASE("multi join runtime follows reference swaps and destinations vacated by removed lifetimes",
          "[feature:operator][feature:item-id-remapping][schema:named]"
          "[transition:removal][binding:reference-to-value]") {
    for (const auto remove_last : {false, true}) {
        CAPTURE(remove_last);
        const auto &schema = static_cast<const Schema &>(frame_schema_type<RuntimeRows>());
        const auto config = Configuration{{&schema, &schema, &schema}};
        auto snapshots = std::vector<Snapshot>{};
        auto remappings = std::vector<std::pair<row_id_t, row_id_t>>{};
        const auto observe = observer(snapshots);
        const auto choose = node([](In<TS<bool>> select, In<REF<TSF<RuntimeRows>>> first,
                                    In<REF<TSF<RuntimeRows>>> second, Out<REF<TSF<RuntimeRows>>> output) {
            output.copy(*select ? second : first);
        });
        const auto inspect = node([&](In<TSF<RuntimeRows>> selected, In<TS<i64>> tick, Out<TS<i64>> output) {
            if (*tick == 1)
                selected.for_each_row_id_remapping([&](row_id_t old_id, row_id_t new_id) {
                    remappings.emplace_back(old_id, new_id);
                });
            output.set(*tick);
        });
        const auto inner = graph([&](wp<TS<bool>> select, wp<REF<TSF<RuntimeRows>>> first,
                                      wp<REF<TSF<RuntimeRows>>> second,
                                      wp<TSF<RuntimeRows>> b, wp<TSF<RuntimeRows>> c, wp<TS<i64>> tick) {
            const auto selected = choose(select, first, second);
            return observe(runtime_join(config, selected, b, c, inspect(selected, tick)), tick);
        });
        const auto tested = [&](wp<TS<bool>> run, wp<TS<bool>> select, wp<TSF<RuntimeRows>> first,
                                wp<TSF<RuntimeRows>> second, wp<TSF<RuntimeRows>> b, wp<TSF<RuntimeRows>> c,
                                wp<TS<i64>> tick) {
            return nested(inner, run, select, first, second, b, c, tick);
        };
        const auto second = remove_last
            ? input<TSF<RuntimeRows>>({{{{"id", i64{2}}, {"k", i64{20}}, {"value", i64{200}}},
                                  {{"id", i64{4}}, {"k", i64{40}}, {"value", i64{400}}},
                                  {{"id", i64{1}}, {"k", i64{10}}, {"value", i64{100}}}}})
            : input<TSF<RuntimeRows>>({{{{"id", i64{2}}, {"k", i64{99}}, {"value", i64{200}}},
                                  {{"id", i64{1}}, {"k", i64{40}}, {"value", i64{100}}},
                                  {{"id", i64{3}}, {"k", i64{30}}, {"value", i64{30}}}}});
        static_cast<void>(run_graph(tested, std::array{true, true}, std::array{false, true},
            input<TSF<RuntimeRows>>({{{{"id", i64{1}}, {"k", i64{10}}, {"value", i64{10}}},
                                {{"id", i64{2}}, {"k", i64{20}}, {"value", i64{20}}},
                                {{"id", i64{3}}, {"k", i64{30}}, {"value", i64{30}}}}}), second,
            input<TSF<RuntimeRows>>({{{{"id", i64{1}}, {"k", i64{10}}, {"value", i64{1}}},
                                {{"id", i64{2}}, {"k", i64{20}}, {"value", i64{2}}},
                                {{"id", i64{3}}, {"k", i64{30}}, {"value", i64{3}}},
                                {{"id", i64{4}}, {"k", i64{40}}, {"value", i64{4}}},
                                {{"id", i64{5}}, {"k", i64{99}}, {"value", i64{5}}}}}),
            input<TSF<RuntimeRows>>({literal::TimeSeriesLiteral{}}), std::array<i64, 2>{0, 1}));
        REQUIRE(snapshots.size() == 2);
        REQUIRE(snapshots[1].rows.size() == 5);
        for (const auto &[key, row] : snapshots[0].rows)
            CHECK(snapshots[1].rows.at(key).id == row.id);
        CHECK(snapshots[1].added.empty());
        CHECK(snapshots[1].removed.empty());
        std::ranges::sort(remappings);
        if (remove_last) {
            CHECK(remappings == std::vector<std::pair<row_id_t, row_id_t>>{{0, 2}, {1, 0}});
            CHECK(snapshots[1].rows.at(10).a == 100);
            CHECK(snapshots[1].rows.at(20).a == 200);
            CHECK_FALSE(snapshots[1].rows.at(30).a);
            CHECK(snapshots[1].rows.at(40).a == 400);
        } else {
            CHECK(remappings == std::vector<std::pair<row_id_t, row_id_t>>{{0, 1}, {1, 0}});
            CHECK_FALSE(snapshots[1].rows.at(10).a);
            CHECK_FALSE(snapshots[1].rows.at(20).a);
            CHECK(snapshots[1].rows.at(30).a == 30);
            CHECK(snapshots[1].rows.at(40).a == 100);
            CHECK(snapshots[1].rows.at(99).a == 200);
        }
    }
}

TEST_CASE("multi join runtime reports duplicate output keys through normal graph inputs",
          "[feature:operator][schema:unnamed][declaration:runtime][transition:addition]") {
    const auto schemas = runtime_schemas();
    const auto config = Configuration{schemas};
    const auto tested = [&](wp<TSF<RUNTIME_A>> a, wp<TSF<RUNTIME_B>> b, wp<TSF<RUNTIME_C>> c, wp<TS<i64>> tick) {
        return runtime_join(config, a, b, c, tick);
    };
    CHECK_THROWS_MATCHES(run_graph(tested,
        input(frame_series_type(*schemas[0], TimeSeriesGuarantee::ordinary), {
            {{{"id", i64{1}}, {"k", i64{1}}, {"value", i64{10}}},
             {{"id", i64{2}}, {"k", i64{1}}, {"value", i64{20}}}}}),
        input(frame_series_type(*schemas[1], TimeSeriesGuarantee::ordinary), {literal::TimeSeriesLiteral{}}),
        input(frame_series_type(*schemas[2], TimeSeriesGuarantee::ordinary), {literal::TimeSeriesLiteral{}}),
        std::array<i64, 1>{0}), std::invalid_argument,
        Catch::Matchers::MessageMatches(Catch::Matchers::ContainsSubstring("frame key is not unique")));
}

TEST_CASE("multi join runtime reconciles sparse matching components and retains same-key identity",
          "[feature:operator][schema:unnamed][declaration:runtime][transition:update][transition:removal]") {
    const auto &integer = cpp_scalar_type<i64>();
    const auto &positions_schema = anonymous_schema(std::array{
        SchemaField{symbol{"account"}, &integer}, SchemaField{symbol{"position"}, &integer}},
        key_metadata<"account">());
    const auto &quotes_schema = anonymous_schema(std::array{
        SchemaField{symbol{"id"}, &integer}, SchemaField{symbol{"venue"}, &integer},
        SchemaField{symbol{"account"}, &integer}, SchemaField{symbol{"price"}, &integer}}, key_metadata<"id">());
    const auto &orders_schema = anonymous_schema(std::array{
        SchemaField{symbol{"account"}, &integer}, SchemaField{symbol{"quantity"}, &integer},
        SchemaField{symbol{"id"}, &integer}, SchemaField{symbol{"venue"}, &integer}}, key_metadata<"id">());
    const auto definition = resolve_join_columns(std::array{&positions_schema, &quotes_schema, &orders_schema},
        std::array{JoinColumnMapping{symbol{"account"},
                       {{0, symbol{"account"}}, {1, symbol{"account"}}, {2, symbol{"account"}}}},
                   JoinColumnMapping{symbol{"venue"}, {{1, symbol{"venue"}}, {2, symbol{"venue"}}}}},
        std::array{JoinColumnMapping{symbol{"position"}, {{0, symbol{"position"}}}},
                   JoinColumnMapping{symbol{"quote"}, {{1, symbol{"price"}}}},
                   JoinColumnMapping{symbol{"order"}, {{2, symbol{"quantity"}}}}},
        std::array{symbol{"account"}, symbol{"venue"}});
    const auto matching = JoinMatchPlan{definition,
        std::array{JoinInputMode::inner, JoinInputMode::outer, JoinInputMode::outer}};
    const auto &result_schema = definition.resolve_schema(key_metadata<"account", "venue">());
    struct SparseSnapshot {
        std::map<std::optional<i64>, row_id_t> ids;
        std::map<std::optional<i64>, std::array<std::optional<i64>, 3>> values;
        std::vector<row_id_t> added;
        std::vector<row_id_t> removed;
        std::array<std::vector<row_id_t>, 3> modified;
    };
    auto snapshots = std::vector<SparseSnapshot>{};
    const auto observe = node([&](In<TSF<RUNTIME_RESULT>> frame, In<TS<i64>> tick, Out<TS<i64>> output) {
        auto snapshot = SparseSnapshot{};
        const auto accounts = frame.column("account").input<i64>();
        const auto venues = frame.column("venue").input<i64>();
        const auto positions = frame.column("position").input<i64>();
        const auto quotes = frame.column("quote").input<i64>();
        const auto orders = frame.column("order").input<i64>();
        frame.for_each_row([&](row_id_t id, std::size_t) {
            CHECK(accounts.cell(id) == 1);
            const auto venue = venues.cell(id);
            snapshot.ids.emplace(venue, id);
            snapshot.values.emplace(venue, std::array{positions.cell(id), quotes.cell(id), orders.cell(id)});
        });
        if (const auto *added = frame.changes().added)
            snapshot.added.assign(added->begin(), added->end());
        frame.for_each_removed([&](row_id_t id) { snapshot.removed.push_back(id); });
        auto index = std::size_t{};
        for (const auto column : {positions, quotes, orders}) {
            if (const auto *rows = column.changes().modified)
                snapshot.modified[index].assign(rows->begin(), rows->end());
            ++index;
        }
        snapshots.push_back(std::move(snapshot));
        output.set(*tick);
    });
    const auto tested = [&](wp<TSF<RUNTIME_A>> positions, wp<TSF<RUNTIME_B>> quotes, wp<TSF<RUNTIME_C>> orders,
                            wp<TS<i64>> tick) {
        const auto joined = runtime_node[type<schema_type<RUNTIME_RESULT>> = result_schema](
            positions, quotes, orders, tick,
            ScalarValue<Opaque<const ResolvedJoinDefinition *>>{&definition},
            ScalarValue<Opaque<const JoinMatchPlan *>>{&matching});
        return observe(joined, tick);
    };
    static_cast<void>(run_graph(tested,
        input(frame_series_type(positions_schema, TimeSeriesGuarantee::ordinary), {
            {{{"account", i64{1}}, {"position", i64{10}}}}}),
        input(frame_series_type(quotes_schema, TimeSeriesGuarantee::ordinary), {
            literal::TimeSeriesLiteral{},
            {{{"id", i64{11}}, {"account", i64{1}}, {"venue", i64{100}}, {"price", i64{20}}}},
            literal::SKIP, {literal::REMOVE({{"id", i64{11}}})}, literal::SKIP}),
        input(frame_series_type(orders_schema, TimeSeriesGuarantee::ordinary), {
            literal::TimeSeriesLiteral{}, literal::SKIP,
            {{{"id", i64{21}}, {"account", i64{1}}, {"venue", i64{200}}, {"quantity", i64{30}}}},
            {{{"id", i64{21}}, {"venue", i64{100}}}}, {literal::REMOVE({{"id", i64{21}}})}}),
        std::array<i64, 5>{0, 1, 2, 3, 4}));
    REQUIRE(snapshots.size() == 5);
    using Values = std::map<std::optional<i64>, std::array<std::optional<i64>, 3>>;
    CHECK(snapshots[0].values == Values{{std::nullopt, {10, std::nullopt, std::nullopt}}});
    CHECK(snapshots[1].values == Values{{100, {10, 20, std::nullopt}}});
    CHECK(snapshots[2].values == Values{{100, {10, 20, std::nullopt}}, {200, {10, std::nullopt, 30}}});
    CHECK(snapshots[3].values == Values{{100, {10, std::nullopt, 30}}});
    CHECK(snapshots[4].values == Values{{std::nullopt, {10, std::nullopt, std::nullopt}}});
    const auto x = snapshots[1].ids.at(100);
    CHECK(snapshots[2].ids.at(100) == x);
    CHECK(snapshots[3].ids.at(100) == x);
    CHECK(snapshots[0].added == std::vector<row_id_t>{snapshots[0].ids.at(std::nullopt)});
    CHECK(snapshots[0].removed.empty());
    CHECK(snapshots[1].added == std::vector<row_id_t>{x});
    CHECK(snapshots[1].removed == std::vector<row_id_t>{snapshots[0].ids.at(std::nullopt)});
    CHECK(snapshots[2].added == std::vector<row_id_t>{snapshots[2].ids.at(200)});
    CHECK(snapshots[2].removed.empty());
    CHECK(snapshots[3].added.empty());
    CHECK(snapshots[3].removed == std::vector<row_id_t>{snapshots[2].ids.at(200)});
    CHECK(snapshots[3].modified[0].empty());
    CHECK(snapshots[3].modified[1] == std::vector<row_id_t>{x});
    CHECK(snapshots[3].modified[2] == std::vector<row_id_t>{x});
    CHECK(snapshots[4].added == std::vector<row_id_t>{snapshots[4].ids.at(std::nullopt)});
    CHECK(snapshots[4].removed == std::vector<row_id_t>{x});
}

std::array<const Schema *, 3> view_runtime_schemas() {
    const auto original = runtime_schemas();
    return {&anonymous_schema(original[0]->fields(), key_metadata<"k">()),
            &anonymous_schema(original[1]->fields(), key_metadata<"k">()),
            &anonymous_schema(original[2]->fields(), key_metadata<"k">())};
}

TEST_CASE("multi join view borrows domain columns and copies only current selected payload cells",
          "[feature:operator][feature:time-series-view][schema:unnamed][declaration:runtime]"
          "[transition:update][transition:removal]") {
    const auto schemas = view_runtime_schemas();
    const auto config = Configuration{schemas,
        {JoinInputMode::inner, JoinInputMode::outer, JoinInputMode::outer}};
    REQUIRE(config.definition.view);
    CHECK(config.definition.view->domain_input == 0);
    auto snapshots = std::vector<Snapshot>{};
    const auto observe = observer(snapshots);
    const auto inspect = node([](In<TSF<RUNTIME_A>> a, In<TSF<RUNTIME_B>> b, In<TSF<RUNTIME_C>> c,
                                In<TSF<RUNTIME_RESULT>> frame, In<TS<i64>> tick, Out<TS<i64>> output) {
        const auto source = a.extension_descriptor();
        const auto result = frame.extension_descriptor();
        CHECK(result.rows.identity == source.rows.identity);
        for (const auto &[target, original] : std::array{
                 std::pair{"k", "k"}, std::pair{"a", "value"},
                 std::pair{"alias", "value"}, std::pair{"a_key", "k"}}) {
            const auto from = source.column(source.field_index(symbol{original}));
            const auto to = result.column(result.field_index(symbol{target}));
            CHECK(from.native == to.native);
            CHECK(from.physical_rows == to.physical_rows);
        }
        for (const auto &[target, original] : std::array{
                 std::pair{"b", b.extension_descriptor()}, std::pair{"c", c.extension_descriptor()}}) {
            const auto from = original.column(original.field_index(symbol{"value"}));
            const auto to = result.column(result.field_index(symbol{target}));
            CHECK(from.native != to.native);
            CHECK(from.physical_rows != to.physical_rows);
        }
        output.set(*tick);
    });
    const auto tested = [&](wp<TSF<RUNTIME_A>> a, wp<TSF<RUNTIME_B>> b, wp<TSF<RUNTIME_C>> c, wp<TS<i64>> tick) {
        const auto joined = runtime_join(config, a, b, c, tick);
        return observe(joined, inspect(a, b, c, joined, tick));
    };
    static_cast<void>(run_graph(tested,
        input(frame_series_type(*schemas[0], TimeSeriesGuarantee::ordinary), {
            {{{"k", i64{2}}, {"value", i64{12}}}, {{"k", i64{1}}, {"value", i64{10}}}},
            {{{"k", i64{1}}, {"value", i64{100}}}}, literal::SKIP, literal::SKIP, literal::SKIP,
            {{{"k", i64{1}}, {"ignored", i64{42}}}}}),
        input(frame_series_type(*schemas[1], TimeSeriesGuarantee::ordinary), {
            {{{"k", i64{1}}, {"value", i64{20}}}}, literal::SKIP,
            {{{"k", i64{1}}, {"value", i64{200}}}}, literal::SKIP,
            {{{"k", i64{1}}, {"ignored", i64{99}}}}, literal::SKIP,
            {literal::REMOVE({{"k", i64{1}}})}, {{{"k", i64{1}}, {"value", i64{222}}}}}),
        input(frame_series_type(*schemas[2], TimeSeriesGuarantee::ordinary), {
            {{{"k", i64{1}}, {"value", i64{30}}}}, literal::SKIP, literal::SKIP,
            {{{"k", i64{1}}, {"value", i64{300}}}}}), std::array<i64, 9>{0, 1, 2, 3, 4, 5, 6, 7, 8}));
    REQUIRE(snapshots.size() == 9);
    const auto id = snapshots[0].rows.at(1).id;
    CHECK(id == 1);
    for (const auto &snapshot : snapshots) {
        REQUIRE(snapshot.rows.size() == 2);
        CHECK(snapshot.rows.at(1).id == id);
        CHECK_FALSE(snapshot.rows.at(2).b);
        CHECK_FALSE(snapshot.rows.at(2).c);
    }
    CHECK(snapshots[1].rows.at(1).a == 100);
    CHECK(snapshots[1].columns.at("a") == std::vector<row_id_t>{id});
    CHECK(snapshots[1].columns.at("alias") == std::vector<row_id_t>{id});
    for (const auto name : {"k", "a_key", "b", "c"})
        CHECK(snapshots[1].columns.at(name).empty());
    for (const auto &[cycle, column] : std::array{std::pair{2, "b"}, std::pair{3, "c"},
                                               std::pair{6, "b"}, std::pair{7, "b"}}) {
        CHECK(snapshots[cycle].columns.at(column) == std::vector<row_id_t>{id});
        CHECK(snapshots[cycle].added.empty());
        CHECK(snapshots[cycle].removed.empty());
        for (const auto &[name, rows] : snapshots[cycle].columns)
            if (name != column)
                CHECK(rows.empty());
    }
    CHECK(snapshots[2].rows.at(1).b == 200);
    CHECK(snapshots[3].rows.at(1).c == 300);
    CHECK_FALSE(snapshots[6].rows.at(1).b);
    CHECK(snapshots[7].rows.at(1).b == 222);
    for (const auto cycle : {4, 5, 8})
        CHECK_FALSE(snapshots[cycle].modified);
}

TEST_CASE("multi join view combines simultaneous copied columns and refills unchanged sources",
          "[feature:operator][feature:time-series-view][schema:unnamed][declaration:runtime]"
          "[transition:update][transition:addition]") {
    const auto schemas = view_runtime_schemas();
    struct Values {
        std::map<i64, std::vector<std::optional<i64>>> rows;
        std::map<i64, row_id_t> ids;
        std::map<std::string, std::vector<row_id_t>> columns;
        std::vector<row_id_t> added;
        bool modified{};
    };
    auto snapshots = std::vector<Values>{};
    const auto observe = node([&](In<TSF<RUNTIME_RESULT>> frame, In<TS<i64>> tick, Out<TS<i64>> output) {
        auto &snapshot = snapshots.emplace_back();
        snapshot.modified = frame.modified();
        const auto key = frame.column("k").input<i64>();
        frame.for_each_row([&](row_id_t id, std::size_t) {
            const auto k = *key.cell(id);
            snapshot.ids.emplace(k, id);
            auto &values = snapshot.rows[k];
            for (const auto name : {"b", "b_alias", "b_other", "c"})
                values.push_back(frame.column(name).input<i64>().cell(id));
        });
        for (const auto name : {"k", "b", "b_alias", "b_other", "c"}) {
            auto &rows = snapshot.columns[name];
            if (const auto *modified = frame.column(name).input<i64>().changes().modified)
                rows.assign(modified->begin(), modified->end());
        }
        if (const auto *added = frame.changes().added)
            snapshot.added.assign(added->begin(), added->end());
        output.set(*tick);
    });
    const auto tested = [&](wp<TSF<RUNTIME_A>> a, wp<TSF<RUNTIME_B>> b, wp<TSF<RUNTIME_C>> c, wp<TS<i64>> tick) {
        const auto joined = frame::join("keys"_n = ScalarValue<List<symbol>>{std::array{symbol{"k"}}},
            "domain"_n = frame::inner(a, "columns"_n = bundle(std::span<const WiringArgument>{})),
            "b"_n = frame::outer(b, "columns"_n = bundle(
                "b"_n = "value", "b_alias"_n = "value", "b_other"_n = "ignored")),
            "c"_n = frame::outer(c, "columns"_n = bundle("c"_n = "value")));
        return observe(joined, tick);
    };
    static_cast<void>(run_graph(tested,
        input(frame_series_type(*schemas[0], TimeSeriesGuarantee::ordinary), {
            {{{"k", i64{1}}}, {{"k", i64{2}}}, {{"k", i64{3}}}}, literal::SKIP, literal::SKIP,
            {{{"k", i64{4}}}}}),
        input(frame_series_type(*schemas[1], TimeSeriesGuarantee::ordinary), {
            {{{"k", i64{1}}, {"value", i64{20}}, {"ignored", i64{21}}},
             {{"k", i64{2}}, {"value", i64{22}}, {"ignored", i64{23}}}},
            {{{"k", i64{1}}, {"value", NULL_VALUE}}, {{"k", i64{2}}, {"ignored", i64{230}}}},
            {{{"k", i64{1}}, {"ignored", i64{2100}}}},
            {{{"k", i64{4}}, {"value", i64{44}}, {"ignored", i64{45}}}}}),
        input(frame_series_type(*schemas[2], TimeSeriesGuarantee::ordinary), {
            {{{"k", i64{1}}, {"value", i64{30}}}, {{"k", i64{2}}, {"value", i64{32}}}},
            {{{"k", i64{1}}, {"value", i64{300}}}, {{"k", i64{2}}, {"value", i64{320}}}},
            {{{"k", i64{1}}, {"value", i64{301}}}, {{"k", i64{3}}, {"value", i64{330}}}},
            {{{"k", i64{4}}, {"value", i64{54}}}}}), std::array<i64, 5>{0, 1, 2, 3, 4}));
    REQUIRE(snapshots.size() == 5);
    const auto first = snapshots[0].ids.at(1);
    const auto second = snapshots[0].ids.at(2);
    const auto third = snapshots[0].ids.at(3);
    CHECK(snapshots[1].rows.at(1) == std::vector<std::optional<i64>>{std::nullopt, std::nullopt, 21, 300});
    CHECK(snapshots[1].rows.at(2) == std::vector<std::optional<i64>>{22, 22, 230, 320});
    CHECK(snapshots[1].columns.at("b") == std::vector<row_id_t>{first});
    CHECK(snapshots[1].columns.at("b_alias") == std::vector<row_id_t>{first});
    CHECK(snapshots[1].columns.at("b_other") == std::vector<row_id_t>{second});
    CHECK(snapshots[1].columns.at("c") == std::vector<row_id_t>{first, second});
    CHECK(snapshots[1].columns.at("k").empty());
    CHECK(snapshots[1].added.empty());
    CHECK(snapshots[2].rows.at(1) == std::vector<std::optional<i64>>{std::nullopt, std::nullopt, 2100, 301});
    CHECK(snapshots[2].rows.at(3) == std::vector<std::optional<i64>>{std::nullopt, std::nullopt, std::nullopt, 330});
    CHECK(snapshots[2].columns.at("b").empty());
    CHECK(snapshots[2].columns.at("b_alias").empty());
    CHECK(snapshots[2].columns.at("b_other") == std::vector<row_id_t>{first});
    CHECK(snapshots[2].columns.at("c") == std::vector<row_id_t>{first, third});
    CHECK(snapshots[2].columns.at("k").empty());
    CHECK(snapshots[2].added.empty());
    CHECK(snapshots[3].rows.at(4) == std::vector<std::optional<i64>>{44, 44, 45, 54});
    CHECK(snapshots[3].added == std::vector<row_id_t>{snapshots[3].ids.at(4)});
    CHECK_FALSE(snapshots[4].modified);
    CHECK(snapshots[4].rows == snapshots[3].rows);
}

TEST_CASE("multi join view filters inner membership and refills reentry after invalidation",
          "[feature:operator][feature:time-series-view][schema:unnamed][declaration:runtime]"
          "[transition:removal][transition:invalidation][transition:revalidation]") {
    const auto schemas = view_runtime_schemas();
    const auto config = Configuration{schemas,
        {JoinInputMode::inner, JoinInputMode::inner, JoinInputMode::inner}};
    REQUIRE(config.definition.view);
    CHECK(config.definition.view->filtering);
    auto snapshots = std::vector<Snapshot>{};
    const auto observe = observer(snapshots);
    const auto tested = [&](wp<TSF<RUNTIME_A>> a, wp<TSF<RUNTIME_B>> b, wp<TSF<RUNTIME_C>> c, wp<TS<i64>> tick) {
        return observe(runtime_join(config, a, b, c, tick), tick);
    };
    static_cast<void>(run_graph(tested,
        input(frame_series_type(*schemas[0], TimeSeriesGuarantee::ordinary), {
            {{{"k", i64{2}}, {"value", i64{12}}}, {{"k", i64{1}}, {"value", i64{10}}}}}),
        input(frame_series_type(*schemas[1], TimeSeriesGuarantee::ordinary), {
            {{{"k", i64{1}}, {"value", i64{20}}}}, {literal::REMOVE({{"k", i64{1}}})},
            {{{"k", i64{1}}, {"value", i64{222}}}}}),
        input(frame_series_type(*schemas[2], TimeSeriesGuarantee::ordinary), {
            {{{"k", i64{1}}, {"value", i64{30}}}}, literal::SKIP, literal::SKIP,
            literal::INVALID, literal::TimeSeriesLiteral{}, {{{"k", i64{1}}, {"value", i64{333}}}}}),
        std::array<i64, 6>{0, 1, 2, 3, 4, 5}));
    REQUIRE(snapshots.size() == 6);
    REQUIRE(snapshots[0].rows.size() == 1);
    const auto id = snapshots[0].rows.at(1).id;
    CHECK(id == 1);
    CHECK(snapshots[1].rows.empty());
    CHECK(snapshots[1].removed == std::vector<row_id_t>{id});
    REQUIRE(snapshots[2].rows.size() == 1);
    CHECK(snapshots[2].rows.at(1).id == id);
    CHECK(snapshots[2].added == std::vector<row_id_t>{id});
    CHECK(snapshots[2].rows.at(1).b == 222);
    CHECK(snapshots[2].rows.at(1).c == 30);
    CHECK_FALSE(snapshots[3].valid);
    CHECK(snapshots[4].valid);
    CHECK(snapshots[4].rows.empty());
    REQUIRE(snapshots[5].rows.size() == 1);
    CHECK(snapshots[5].rows.at(1).a == 10);
    CHECK(snapshots[5].rows.at(1).b == 222);
    CHECK(snapshots[5].rows.at(1).c == 333);
}

template <template <typename, auto...> typename Field> struct ViewRuntimeRows {
    Field<i64> k;
    Field<i64> id;
    Field<i64> value;
    Field<i64> ignored;
    static SchemaMetadata metadata() { return key_metadata<"k">(); }
};

TEST_CASE("multi join view batches filtered construction and selected copied changes beyond 256 rows",
          "[feature:operator][feature:time-series-view][schema:named][transition:update][shape:fan-out]") {
    const auto &schema = static_cast<const Schema &>(frame_schema_type<ViewRuntimeRows>());
    const auto config = Configuration{{&schema, &schema, &schema},
        {JoinInputMode::inner, JoinInputMode::inner, JoinInputMode::inner}};
    REQUIRE(config.definition.view);
    auto snapshots = std::vector<Snapshot>{};
    const auto observe = observer(snapshots);
    const auto source = node([](In<TS<i64>> tick, Scalar<i64> multiplier, Out<TSF<ViewRuntimeRows>> output) {
        for (auto index = i64{}; index != 300; ++index) {
            if (*tick == 0)
                output.add(Row<ViewRuntimeRows>{.k = index, .id = index, .value = index * *multiplier, .ignored = 0});
            else if (*tick == 1 && *multiplier == 20)
                output.set(static_cast<row_id_t>(index), RowPatch<ViewRuntimeRows>{.value = index + 1000});
        }
    });
    const auto tested = [&](wp<TS<i64>> tick) {
        return observe(runtime_join(config, source(tick, i64{10}), source(tick, i64{20}), source(tick, i64{30}), tick),
                       tick);
    };
    static_cast<void>(run_graph(tested, std::array<i64, 3>{0, 1, 2}));
    REQUIRE(snapshots.size() == 3);
    REQUIRE(snapshots[0].rows.size() == 300);
    REQUIRE(snapshots[1].rows.size() == 300);
    CHECK(snapshots[1].columns.at("b").size() == 300);
    CHECK(snapshots[1].added.empty());
    CHECK(snapshots[1].removed.empty());
    for (const auto name : {"k", "a", "c", "alias", "a_key"})
        CHECK(snapshots[1].columns.at(name).empty());
    for (auto key = i64{}; key != 300; ++key) {
        const auto &row = snapshots[1].rows.at(key);
        CHECK(row.id == snapshots[0].rows.at(key).id);
        CHECK(row.a == key * 10);
        CHECK(row.b == key + 1000);
        CHECK(row.c == key * 30);
    }
    CHECK_FALSE(snapshots[2].modified);
}

TEST_CASE("multi join view refills remapped and rebound domains with unchanged contributor tuples",
          "[feature:operator][feature:time-series-view][feature:item-id-remapping][schema:named]"
          "[transition:removal][binding:reference-to-value]") {
    for (const auto scenario : {0, 1, 2}) {
        CAPTURE(scenario);
        const auto &schema = static_cast<const Schema &>(frame_schema_type<ViewRuntimeRows>());
        const auto config = Configuration{{&schema, &schema, &schema},
            {JoinInputMode::inner, JoinInputMode::inner, JoinInputMode::outer}};
        REQUIRE(config.definition.view);
        auto snapshots = std::vector<Snapshot>{};
        auto remappings = std::vector<std::pair<row_id_t, row_id_t>>{};
        const auto observe = observer(snapshots);
        const auto choose = node([](In<TS<bool>> select, In<REF<TSF<ViewRuntimeRows>>> first,
                                    In<REF<TSF<ViewRuntimeRows>>> second, Out<REF<TSF<ViewRuntimeRows>>> output) {
            output.copy(*select ? second : first);
        });
        const auto inspect = node([&](In<TSF<ViewRuntimeRows>> selected, In<TS<i64>> tick, Out<TS<i64>> output) {
            if (*tick == 1)
                selected.for_each_row_id_remapping([&](row_id_t old_id, row_id_t new_id) {
                    remappings.emplace_back(old_id, new_id);
                });
            output.set(*tick);
        });
        const auto inner = graph([&](wp<TS<bool>> select, wp<REF<TSF<ViewRuntimeRows>>> first,
                                      wp<REF<TSF<ViewRuntimeRows>>> second, wp<TSF<ViewRuntimeRows>> b,
                                      wp<TSF<ViewRuntimeRows>> c, wp<TS<i64>> tick) {
            const auto selected = choose(select, first, second);
            return observe(runtime_join(config, selected, b, c, inspect(selected, tick)), tick);
        });
        const auto tested = [&](wp<TS<bool>> run, wp<TS<bool>> select, wp<TSF<ViewRuntimeRows>> first,
                                wp<TSF<ViewRuntimeRows>> second, wp<TSF<ViewRuntimeRows>> b,
                                wp<TSF<ViewRuntimeRows>> c, wp<TS<i64>> tick) {
            return nested(inner, run, select, first, second, b, c, tick);
        };
        const auto second = scenario == 0
            ? input<TSF<ViewRuntimeRows>>({{{{"k", i64{20}}, {"value", i64{200}}},
                                          {{"k", i64{10}}, {"value", i64{100}}},
                                          {{"k", i64{30}}, {"value", i64{300}}}}})
            : scenario == 1
                ? input<TSF<ViewRuntimeRows>>({{{{"k", i64{10}}, {"value", i64{100}}},
                                              {{"k", i64{20}}, {"value", i64{200}}},
                                              {{"k", i64{30}}, {"value", i64{300}}}}})
                : input<TSF<ViewRuntimeRows>>({{{{"k", i64{20}}, {"value", i64{200}}},
                                              {{"k", i64{40}}, {"value", i64{400}}},
                                              {{"k", i64{10}}, {"value", i64{100}}}}});
        static_cast<void>(run_graph(tested, std::array{true, true}, std::array{false, true},
            input<TSF<ViewRuntimeRows>>({{{{"k", i64{10}}, {"value", i64{10}}},
                                         {{"k", i64{20}}, {"value", i64{20}}},
                                         {{"k", i64{30}}, {"value", i64{30}}}}}), second,
            input<TSF<ViewRuntimeRows>>({{{{"k", i64{10}}, {"value", i64{101}}},
                                         {{"k", i64{20}}, {"value", i64{202}}},
                                         {{"k", i64{30}}, {"value", i64{303}}},
                                         {{"k", i64{40}}, {"value", i64{404}}}}}),
            input<TSF<ViewRuntimeRows>>({{{{"k", i64{10}}, {"value", i64{1001}}},
                                         {{"k", i64{20}}, {"value", i64{2002}}},
                                         {{"k", i64{30}}, {"value", i64{3003}}},
                                         {{"k", i64{40}}, {"value", i64{4004}}}}}), std::array<i64, 2>{0, 1}));
        REQUIRE(snapshots.size() == 2);
        REQUIRE(snapshots[1].rows.size() == 3);
        CHECK(snapshots[1].rows.at(10).a == 100);
        CHECK(snapshots[1].rows.at(10).b == 101);
        CHECK(snapshots[1].rows.at(10).c == 1001);
        CHECK(snapshots[1].rows.at(20).a == 200);
        CHECK(snapshots[1].rows.at(20).b == 202);
        CHECK(snapshots[1].rows.at(20).c == 2002);
        std::ranges::sort(remappings);
        if (scenario == 0) {
            CHECK(remappings == std::vector<std::pair<row_id_t, row_id_t>>{{0, 1}, {1, 0}});
            CHECK(snapshots[1].rows.at(10).id == 1);
            CHECK(snapshots[1].rows.at(20).id == 0);
            CHECK(snapshots[1].rows.at(30).b == 303);
            CHECK(snapshots[1].rows.at(30).c == 3003);
        } else if (scenario == 1) {
            CHECK(remappings.empty());
            CHECK(snapshots[1].rows.at(10).id == 0);
            CHECK(snapshots[1].rows.at(20).id == 1);
            CHECK(snapshots[1].rows.at(30).b == 303);
            CHECK(snapshots[1].rows.at(30).c == 3003);
        } else {
            CHECK(remappings == std::vector<std::pair<row_id_t, row_id_t>>{{0, 2}, {1, 0}});
            CHECK(snapshots[1].rows.at(10).id == 2);
            CHECK(snapshots[1].rows.at(20).id == 0);
            CHECK(snapshots[1].rows.at(40).a == 400);
            CHECK(snapshots[1].rows.at(40).b == 404);
            CHECK(snapshots[1].rows.at(40).c == 4004);
        }
    }
}

TEST_CASE("multi join view supports valid empty and borrowed-only output schemas",
          "[feature:operator][feature:time-series-view][schema:unnamed][declaration:runtime]"
          "[transition:addition][transition:update]") {
    const auto schemas = view_runtime_schemas();
    auto config = Configuration{schemas,
        {JoinInputMode::inner, JoinInputMode::outer, JoinInputMode::outer}};
    config.definition.columns[2].sources.front().input = 0;
    config.definition.columns[2].sources.front().column = 2;
    config.definition.columns[3].sources = config.definition.columns[2].sources;
    config.definition.resolve_view(std::array{JoinInputMode::inner, JoinInputMode::outer, JoinInputMode::outer});
    REQUIRE(config.definition.view);
    CHECK(config.definition.view->computed_columns.empty());
    auto snapshots = std::vector<Snapshot>{};
    const auto observe = observer(snapshots);
    const auto tested = [&](wp<TSF<RUNTIME_A>> a, wp<TSF<RUNTIME_B>> b, wp<TSF<RUNTIME_C>> c, wp<TS<i64>> tick) {
        return observe(runtime_join(config, a, b, c, tick), tick);
    };
    static_cast<void>(run_graph(tested,
        input(frame_series_type(*schemas[0], TimeSeriesGuarantee::ordinary), {
            literal::TimeSeriesLiteral{}, {{{"k", i64{1}}, {"value", i64{10}}}},
            {{{"k", i64{1}}, {"value", i64{100}}}}, literal::SKIP}),
        input(frame_series_type(*schemas[1], TimeSeriesGuarantee::ordinary), {literal::TimeSeriesLiteral{}}),
        input(frame_series_type(*schemas[2], TimeSeriesGuarantee::ordinary), {literal::TimeSeriesLiteral{}}),
        std::array<i64, 4>{0, 1, 2, 3}));
    REQUIRE(snapshots.size() == 4);
    CHECK(snapshots[0].valid);
    CHECK(snapshots[0].rows.empty());
    REQUIRE(snapshots[1].rows.size() == 1);
    CHECK(snapshots[1].rows.at(1).a == 10);
    CHECK(snapshots[1].rows.at(1).b == 10);
    CHECK(snapshots[1].rows.at(1).c == 10);
    CHECK(snapshots[2].rows.at(1).a == 100);
    CHECK(snapshots[2].rows.at(1).b == 100);
    CHECK(snapshots[2].rows.at(1).c == 100);
    CHECK_FALSE(snapshots[3].modified);
}

TEST_CASE("multi join view shares partial-key associations and filters a nonfirst composite domain",
          "[feature:operator][feature:time-series-view][schema:unnamed][declaration:runtime]"
          "[transition:update][transition:removal][shape:fan-out]") {
    const auto &integer = cpp_scalar_type<i64>();
    const auto &accounts_schema = anonymous_schema(std::array{
        SchemaField{symbol{"account"}, &integer}, SchemaField{symbol{"value"}, &integer}},
        key_metadata<"account">());
    const auto &domain_schema = anonymous_schema(std::array{
        SchemaField{symbol{"account"}, &integer}, SchemaField{symbol{"venue"}, &integer},
        SchemaField{symbol{"value"}, &integer}}, key_metadata<"account", "venue">());
    const auto &venues_schema = anonymous_schema(std::array{
        SchemaField{symbol{"venue"}, &integer}, SchemaField{symbol{"value"}, &integer}}, key_metadata<"venue">());
    auto definition = resolve_join_columns(std::array{&accounts_schema, &domain_schema, &venues_schema},
        std::array{JoinColumnMapping{symbol{"account"}, {{0, symbol{"account"}}, {1, symbol{"account"}}}},
                   JoinColumnMapping{symbol{"venue"}, {{1, symbol{"venue"}}, {2, symbol{"venue"}}}}},
        std::array{JoinColumnMapping{symbol{"account_value"}, {{0, symbol{"value"}}}},
                   JoinColumnMapping{symbol{"domain_value"}, {{1, symbol{"value"}}}},
                   JoinColumnMapping{symbol{"venue_value"}, {{2, symbol{"value"}}}}},
        std::array{symbol{"account"}, symbol{"venue"}});
    const auto modes = std::array{JoinInputMode::inner, JoinInputMode::inner, JoinInputMode::outer};
    definition.resolve_view(modes);
    REQUIRE(definition.view);
    CHECK(definition.view->domain_input == 1);
    const auto matching = JoinMatchPlan{definition, modes};
    const auto &result_schema = definition.resolve_schema(key_metadata<"account", "venue">());
    struct CompositeSnapshot {
        std::map<std::pair<i64, i64>, std::pair<row_id_t, std::array<std::optional<i64>, 3>>> rows;
        std::array<std::vector<row_id_t>, 5> modified;
        std::vector<row_id_t> added;
        std::vector<row_id_t> removed;
    };
    auto snapshots = std::vector<CompositeSnapshot>{};
    const auto observe = node([&](In<TSF<RUNTIME_RESULT>> frame, In<TS<i64>> tick, Out<TS<i64>> output) {
        auto snapshot = CompositeSnapshot{};
        const auto accounts = frame.column("account").input<i64>();
        const auto venues = frame.column("venue").input<i64>();
        const auto account_values = frame.column("account_value").input<i64>();
        const auto domain_values = frame.column("domain_value").input<i64>();
        const auto venue_values = frame.column("venue_value").input<i64>();
        frame.for_each_row([&](row_id_t id, std::size_t) {
            snapshot.rows.emplace(std::pair{*accounts.cell(id), *venues.cell(id)},
                std::pair{id, std::array{account_values.cell(id), domain_values.cell(id), venue_values.cell(id)}});
        });
        for (auto column = std::size_t{}; column != snapshot.modified.size(); ++column)
            if (const auto *rows = frame.column(column).template input<i64>().changes().modified)
                snapshot.modified[column].assign(rows->begin(), rows->end());
        if (const auto *rows = frame.changes().added)
            snapshot.added.assign(rows->begin(), rows->end());
        frame.for_each_removed([&](row_id_t id) { snapshot.removed.push_back(id); });
        snapshots.push_back(std::move(snapshot));
        output.set(*tick);
    });
    const auto tested = [&](wp<TSF<RUNTIME_A>> accounts, wp<TSF<RUNTIME_B>> domain,
                            wp<TSF<RUNTIME_C>> venues, wp<TS<i64>> tick) {
        const auto joined = runtime_view_node[type<schema_type<RUNTIME_RESULT>> = result_schema](
            accounts, domain, venues, tick, ScalarValue<Opaque<const ResolvedJoinDefinition *>>{&definition},
            ScalarValue<Opaque<const JoinMatchPlan *>>{&matching});
        return observe(joined, tick);
    };
    static_cast<void>(run_graph(tested,
        input(frame_series_type(accounts_schema, TimeSeriesGuarantee::ordinary), {
            {{{"account", i64{1}}, {"value", i64{100}}}, {{"account", i64{2}}, {"value", i64{200}}}},
            {{{"account", i64{1}}, {"value", i64{1000}}}}, literal::SKIP, literal::SKIP,
            {literal::REMOVE({{"account", i64{1}}})}, {{{"account", i64{1}}, {"value", i64{1111}}}},
            {{{"account", i64{1}}, {"value", i64{1122}}}}}),
        input(frame_series_type(domain_schema, TimeSeriesGuarantee::ordinary), {
            {{{"account", i64{1}}, {"venue", i64{10}}, {"value", i64{110}}},
             {{"account", i64{1}}, {"venue", i64{20}}, {"value", i64{120}}},
             {{"account", i64{2}}, {"venue", i64{10}}, {"value", i64{210}}}}}),
        input(frame_series_type(venues_schema, TimeSeriesGuarantee::ordinary), {
            {{{"venue", i64{10}}, {"value", i64{10}}}, {{"venue", i64{20}}, {"value", i64{20}}}},
            literal::SKIP, {literal::REMOVE({{"venue", i64{10}}})},
            {{{"venue", i64{10}}, {"value", i64{1010}}}}}), std::array<i64, 7>{0, 1, 2, 3, 4, 5, 6}));
    REQUIRE(snapshots.size() == 7);
    REQUIRE(snapshots[0].rows.size() == 3);
    const auto first = std::pair<i64, i64>{1, 10};
    const auto second = std::pair<i64, i64>{1, 20};
    const auto third = std::pair<i64, i64>{2, 10};
    const auto first_id = snapshots[0].rows.at(first).first;
    const auto second_id = snapshots[0].rows.at(second).first;
    const auto third_id = snapshots[0].rows.at(third).first;
    CHECK(snapshots[1].rows.at(first).second[0] == 1000);
    CHECK(snapshots[1].rows.at(second).second[0] == 1000);
    CHECK(snapshots[1].modified[2] == std::vector<row_id_t>{first_id, second_id});
    CHECK(snapshots[1].modified[3].empty());
    CHECK(snapshots[1].modified[4].empty());
    CHECK_FALSE(snapshots[2].rows.at(first).second[2]);
    CHECK_FALSE(snapshots[2].rows.at(third).second[2]);
    CHECK(snapshots[2].rows.at(second).second[2] == 20);
    CHECK(snapshots[2].modified[2].empty());
    CHECK(snapshots[2].modified[4] == std::vector<row_id_t>{first_id, third_id});
    CHECK(snapshots[3].rows.at(first).second[2] == 1010);
    CHECK(snapshots[3].rows.at(third).second[2] == 1010);
    REQUIRE(snapshots[4].rows.size() == 1);
    CHECK(snapshots[4].rows.contains(third));
    CHECK(snapshots[4].removed == std::vector<row_id_t>{first_id, second_id});
    REQUIRE(snapshots[5].rows.size() == 3);
    CHECK(snapshots[5].rows.at(first).first == first_id);
    CHECK(snapshots[5].rows.at(second).first == second_id);
    CHECK(snapshots[5].rows.at(first).second == std::array<std::optional<i64>, 3>{1111, 110, 1010});
    CHECK(snapshots[5].rows.at(second).second == std::array<std::optional<i64>, 3>{1111, 120, 20});
    CHECK(snapshots[6].modified[2] == std::vector<row_id_t>{first_id, second_id});
    CHECK(snapshots[6].modified[4].empty());
}

} // namespace
