#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_exception.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "join_definition.hpp"

#include <hg/graph.hpp>
#include <hg/graph/compiled_graph.hpp>
#include <hg/run_graph.hpp>

#include <array>
#include <string>
#include <vector>

namespace {

using namespace hg;
using namespace hg::frame;
using namespace hg::frame::details;
using namespace hg::literals;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::MessageMatches;

template <template <typename, auto...> typename Field> struct Positions {
    Field<i64> account_id;
    Field<i64> quantity;

    static SchemaMetadata metadata() { return key_metadata<"account_id">(); }
};

template <template <typename, auto...> typename Field> struct Quotes {
    Field<i64> account_id;
    Field<double> bid;

    static SchemaMetadata metadata() { return key_metadata<"account_id">(); }
};

TEST_CASE("named join wiring resolves declared key and column defaults in source order",
          "[feature:wiring][schema:named][declaration:concrete]") {
    auto wiring = GraphWiring{};
    const auto context = WiringContext{wiring};
    const auto positions = node([](Out<TSF<Positions>>) {})();
    const auto quotes = node([](Out<TSF<Quotes>>) {})();
    const auto keys = std::array{symbol{"account_id"}};
    const auto result = resolve_named_join(
        bundle("positions"_n = frame::inner(positions), "quotes"_n = frame::outer(quotes)), keys);

    REQUIRE(result.inputs.size() == 2);
    CHECK(result.inputs[0].name == symbol{"positions"});
    CHECK(result.inputs[0].source.record() == static_cast<WiringPoint>(positions).record());
    CHECK(result.inputs[0].mode == JoinInputMode::inner);
    CHECK(result.inputs[1].source.record() == static_cast<WiringPoint>(quotes).record());
    CHECK(result.inputs[1].mode == JoinInputMode::outer);
    REQUIRE(result.definition.inputs.size() == 2);
    CHECK(result.definition.inputs[0].matching_unique);
    CHECK(result.definition.inputs[1].matching_unique);
    REQUIRE(result.definition.columns.size() == 3);
    CHECK(result.definition.columns[0].name == symbol{"account_id"});
    CHECK(result.definition.columns[0].matching_component == 0);
    CHECK(result.definition.columns[0].sources.empty());
    CHECK(result.definition.columns[1].name == symbol{"quantity"});
    REQUIRE(result.definition.columns[1].sources.size() == 1);
    CHECK(result.definition.columns[1].sources[0].input == 0);
    CHECK(result.definition.columns[1].sources[0].column == 1);
    CHECK(result.definition.columns[2].name == symbol{"bid"});
    CHECK(declared_frame_key(*result.result_schema) == std::vector<std::string>{"account_id"});
    REQUIRE(result.definition.view);
    CHECK(result.definition.view->domain_input == 0);
    CHECK(result.definition.view->computed_columns == std::vector<std::size_t>{2});
    CHECK_FALSE(result.definition.view->filtering);
}

template <template <typename, auto...> typename Field>
struct DerivedPositions : schema_extends<Positions, Field> {
    Field<symbol> venue;
};

TEST_CASE("named join wiring uses the actual derived schema through a base annotation",
          "[feature:wiring][schema:named][declaration:concrete]") {
    auto wiring = GraphWiring{};
    const auto context = WiringContext{wiring};
    const auto derived = node([](Out<TSF<DerivedPositions>>) {})();
    const auto base = derived.as<TSF<Positions>>();
    const auto keys = std::array{symbol{"account_id"}};
    for (const auto outer : {false, true}) {
        CAPTURE(outer);
        const auto specification = outer ? frame::outer(base) : frame::inner(base);
        const auto result = resolve_named_join(bundle("positions"_n = specification), keys);
        CHECK(result.inputs[0].source.record() == static_cast<WiringPoint>(derived).record());
        CHECK(result.definition.inputs[0].schema == &frame_schema_type<DerivedPositions>());
        REQUIRE(result.definition.columns.size() == 3);
        CHECK(result.definition.columns[2].name == symbol{"venue"});
        REQUIRE(result.definition.columns[2].sources.size() == 1);
        CHECK(result.definition.columns[2].sources[0].column == 2);
    }
}

TEST_CASE("named join wiring applies independent omissions and explicit empty mappings",
          "[feature:wiring][schema:named][declaration:concrete]") {
    auto wiring = GraphWiring{};
    const auto context = WiringContext{wiring};
    const auto positions = node([](Out<TSF<Positions>>) {})();
    const auto empty = bundle(std::span<const WiringArgument>{});
    const auto keys = std::array{symbol{"account_id"}};
    const auto matching_only = resolve_named_join(
        bundle("positions"_n = frame::inner(positions, "columns"_n = empty)), keys);
    REQUIRE(matching_only.definition.columns.size() == 1);
    CHECK(matching_only.definition.inputs[0].matching_unique);

    const auto anchor = frame::inner(
        positions, "on"_n = bundle("account"_n = "account_id"), "columns"_n = empty);
    const auto account_keys = std::array{symbol{"account"}};
    const auto columns_only = resolve_named_join(bundle(
        "positions"_n = frame::inner(positions, "on"_n = empty), "anchor"_n = anchor), account_keys);
    CHECK(columns_only.definition.inputs[0].matching.empty());
    CHECK_FALSE(columns_only.definition.inputs[0].matching_unique);
    REQUIRE(columns_only.definition.columns.size() == 3);
    CHECK(columns_only.definition.columns[1].name == symbol{"account_id"});
    CHECK_FALSE(columns_only.definition.columns[1].matching_component);
    const auto neither = resolve_named_join(bundle("positions"_n = frame::inner(
        positions, "on"_n = empty, "columns"_n = empty), "anchor"_n = anchor), account_keys);
    CHECK(neither.definition.inputs[0].matching.empty());
    CHECK(neither.definition.columns.size() == 1);

    const auto aliases = [&] {
        auto account = std::string{"account_id"};
        auto mappings = std::vector<WiringArgument>{};
        mappings.emplace_back(symbol{"account"}, account);
        const auto on = bundle(mappings);
        account.assign("changed_after_bundle_construction");
        return bundle("positions"_n = frame::outer(positions, "on"_n = on,
            "columns"_n = bundle("size"_n = std::string{"quantity"}, "size_copy"_n = "quantity")));
    }();
    const auto alias_keys = std::array{symbol{"account"}};
    const auto selected = resolve_named_join(aliases, alias_keys);
    REQUIRE(selected.definition.columns.size() == 3);
    CHECK(selected.definition.columns[0].name == symbol{"account"});
    CHECK(selected.definition.columns[1].name == symbol{"size"});
    CHECK(selected.definition.columns[2].name == symbol{"size_copy"});
    CHECK(selected.definition.columns[1].sources[0].column == 1);
    CHECK(selected.definition.columns[2].sources[0].column == 1);
    CHECK(selected.definition.inputs[0].matching_unique);

    const auto quantity_keys = std::array{symbol{"amount"}};
    const auto overridden = resolve_named_join(bundle("positions"_n = frame::inner(
        positions, "on"_n = bundle("amount"_n = "quantity"))), quantity_keys);
    CHECK_FALSE(overridden.definition.inputs[0].matching_unique);
    REQUIRE(overridden.definition.columns.size() == 3);
    CHECK(overridden.definition.columns[0].name == symbol{"amount"});
    CHECK(overridden.definition.columns[1].name == symbol{"account_id"});
    CHECK(overridden.definition.columns[2].name == symbol{"quantity"});
}

TEST_CASE("named join wiring reads actual runtime schemas and constructs explicit result metadata",
          "[feature:wiring][schema:unnamed][schema:named][declaration:runtime]") {
    const auto fields = std::array{
        SchemaField{symbol{"id"}, &cpp_scalar_type<i64>()},
        SchemaField{symbol{"price"}, &cpp_scalar_type<double>()}};
    const auto label = ScalarValue<string>{"source only"};
    const auto custom = make_schema_metadata({schema_metadata_entry("source.label", label)});
    const auto keyed_metadata = key_metadata<"id">().copy_with(custom);
    for (const auto keyed : {false, true}) {
        CAPTURE(keyed);
        const auto &source_schema = anonymous_schema(fields, keyed ? keyed_metadata : custom);
        const auto keys = std::array{symbol{keyed ? "id" : "account"}};
        const auto tested = [&](wp<TSF<SCHEMA>> source) {
            const auto anchor = node([](Out<TSF<Positions>>) {})();
            const auto empty = bundle(std::span<const WiringArgument>{});
            const auto inputs = keyed ? bundle("runtime"_n = frame::inner(source)) : bundle(
                "runtime"_n = frame::inner(source),
                "anchor"_n = frame::inner(
                    anchor, "on"_n = bundle("account"_n = "account_id"), "columns"_n = empty));
            const auto result = resolve_named_join(inputs, keys);
            CHECK(result.inputs[0].source.record() == static_cast<WiringPoint>(source).record());
            CHECK(result.definition.inputs[0].schema == &source_schema);
            CHECK(result.definition.inputs[0].matching_unique == keyed);
            CHECK(result.definition.inputs[0].matching.size() == (keyed ? 1 : 0));
            CHECK(result.result_schema->metadata().find("source.label") == nullptr);
            REQUIRE(result.result_schema->metadata().find("hg.frame.key") != nullptr);
            CHECK(declared_frame_key(*result.result_schema) ==
                  std::vector<std::string>{keyed ? "id" : "account"});
            REQUIRE(result.result_schema->field_count() == fields.size() + (keyed ? 0 : 1));
            const auto &requested = schema(symbol{keyed ? "KeyedNamedJoinResult" : "UnkeyedNamedJoinResult"},
                new_runtime_schema_id(), nullptr, result.result_schema->fields(), result.result_schema->metadata());
            CHECK(resolve_named_join(inputs, keys, &requested).result_schema == &requested);
            const auto &wrong = anonymous_schema(result.result_schema->fields());
            CHECK_THROWS_MATCHES(resolve_named_join(inputs, keys, &wrong), WiringError,
                                 MessageMatches(ContainsSubstring("incompatible key metadata")));
            return source;
        };
        static_cast<void>(run_graph(tested, input(frame_series_type(source_schema, TimeSeriesGuarantee::ordinary), {
            {{{"id", i64{1}}, {"price", 2.5}}},
        })));
    }
}

TEST_CASE("named join wiring reports malformed specifications and runtime metadata with context",
          "[feature:wiring][schema:named][declaration:concrete][scalar:string]") {
    auto wiring = GraphWiring{};
    const auto context = WiringContext{wiring};
    const auto positions = node([](Out<TSF<Positions>>) {})();
    const auto text = node([](Out<TS<string>>) {})();
    const auto empty = bundle(std::span<const WiringArgument>{});
    const auto keys = std::array{symbol{"account_id"}};
    const auto check = [&](WiringPoint inputs, std::string_view message) {
        CHECK_THROWS_MATCHES(resolve_named_join(inputs, keys), WiringError,
                             MessageMatches(ContainsSubstring(std::string{message})));
    };
    check(text, "frame::join inputs must be a wiring bundle");
    check(bundle("positions"_n = i64{1}), "input 'positions' must be a wiring bundle");
    check(bundle("positions"_n = positions), "input 'positions' must be a wiring bundle");
    check(bundle("positions"_n = bundle("mode"_n = "inner")), "input 'positions' requires a source TSF");
    check(bundle("positions"_n = bundle("source"_n = i64{1}, "mode"_n = "inner")),
          "input 'positions' requires a source TSF");
    check(bundle("positions"_n = frame::inner(text)), "input 'positions' source requires TSF inputs");
    check(bundle("positions"_n = bundle("source"_n = positions)), "input 'positions' requires a mode");
    check(bundle("positions"_n = bundle("source"_n = positions, "mode"_n = "left")),
          "input 'positions' mode must be 'inner' or 'outer'");
    for (const auto &mode : {WiringArgument{i64{1}}, WiringArgument{text}, WiringArgument{std::nullopt}}) {
        const auto fields = std::array{WiringArgument{symbol{"source"}, positions}, [&] {
            auto argument = mode;
            argument.set_name(symbol{"mode"});
            return argument;
        }()};
        check(bundle("positions"_n = bundle(fields)),
              "input 'positions' mode must be a scalar string known during wiring");
    }
    check(bundle("positions"_n = frame::inner(positions, "unknown"_n = "value")),
          "input 'positions' has unknown option 'unknown'");
    check(bundle("positions"_n = frame::inner(positions, "on"_n = "account_id")),
          "input 'positions' on must be a wiring bundle");
    check(bundle("positions"_n = frame::inner(positions, "columns"_n = text)),
          "input 'positions' columns must be a wiring bundle");
    check(bundle("positions"_n = frame::inner(positions, "on"_n = bundle("account_id"_n = text))),
          "input 'positions' on column 'account_id' must be a scalar string known during wiring");
    check(bundle("positions"_n = frame::inner(positions, "columns"_n = bundle("size"_n = text))),
          "input 'positions' columns column 'size' must be a scalar string known during wiring");
    check(bundle("positions"_n = frame::inner(positions, "on"_n = bundle("account_id"_n = "missing"))),
          "matching component 'account_id' names unknown source column 'missing' in input 0");
    check(bundle("positions"_n = frame::inner(positions, "columns"_n = bundle("size"_n = "missing"))),
          "output column 'size' names unknown source column 'missing' in input 0");
    CHECK_THROWS_MATCHES(resolve_named_join(bundle("positions"_n = frame::inner(positions)), {}), WiringError,
                         MessageMatches(ContainsSubstring("requires a nonempty output key")));
    const auto unrelated_keys = std::array{symbol{"unrelated"}};
    CHECK_THROWS_MATCHES(resolve_named_join(bundle("positions"_n = frame::inner(positions)), unrelated_keys),
                         WiringError, MessageMatches(ContainsSubstring("input 'positions' on component 'account_id'")));
    check(bundle("positions"_n = frame::inner(positions, "on"_n = empty)),
          "output key names unknown matching component 'account_id'");
    check(bundle("positions"_n = frame::inner(positions, "on"_n = bundle("account_id"_n = "quantity"))),
          "duplicate output column name 'account_id'");
}

TEST_CASE("named join wiring preserves original source topology without evaluated helpers",
          "[feature:wiring][feature:graph-compilation][schema:named][representation:free][shape:chain]") {
    for (const auto outer : {false, true}) {
        CAPTURE(outer);
        auto wiring = GraphWiring{};
        {
            const auto context = WiringContext{wiring};
            const auto positions = node([](Out<TSF<Positions>>) {})();
            const auto specification = outer ? frame::outer(positions) : frame::inner(positions);
            const auto keys = std::array{symbol{"account_id"}};
            const auto result = resolve_named_join(bundle("positions"_n = specification), keys);
            node([](In<TSF<Positions>>) {})(result.inputs[0].source);
        }
        wiring.finalize();
        const auto compiled = CompiledGraph{wiring};
        REQUIRE(compiled.node_count() == 2);
        const auto subscribers = compiled.node(0).subscribers();
        REQUIRE(subscribers.size() == 1);
        CHECK(subscribers[0].node_index() == 1);
    }
}

} // namespace
