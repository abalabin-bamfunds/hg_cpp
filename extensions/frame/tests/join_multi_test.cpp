#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_exception.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <hg/frame/frame.hpp>
#include <hg/graph.hpp>
#include <hg/graph/compiled_graph.hpp>
#include <hg/library.hpp>
#include <hg/run_graph.hpp>

#include <array>
#include <map>
#include <optional>
#include <span>
#include <vector>

namespace {
using namespace hg;
using namespace hg::frame;
using namespace hg::literals;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::MessageMatches;

template <template <typename, auto...> typename Field> struct PublicJoinPositions {
    Field<i64> account;
    Field<i64> quantity;
    static SchemaMetadata metadata() { return key_metadata<"account">(); }
};
template <template <typename, auto...> typename Field> struct PublicJoinPrices {
    Field<i64> account;
    Field<i64> price;
    static SchemaMetadata metadata() { return key_metadata<"account">(); }
};

TEST_CASE("public named frame join owns its runtime configuration after wiring returns",
          "[feature:operator][feature:variadic-wiring][schema:named][lifetime][transition:update]") {
    const auto tested = [](wp<TSF<PublicJoinPositions>> positions, wp<TSF<PublicJoinPrices>> prices) {
        return frame::join("keys"_n = ScalarValue<List<symbol>>{std::array{symbol{"account"}}},
                           "positions"_n = frame::inner(positions), "prices"_n = frame::outer(prices));
    };
    const auto actual = run_graph(tested,
        input<TSF<PublicJoinPositions>>({{{{"account", i64{1}}, {"quantity", i64{10}}}}}),
        input<TSF<PublicJoinPrices>>({{{{"account", i64{1}}, {"price", i64{20}}}},
                                      {{{"account", i64{1}}, {"price", i64{21}}}}}));
    CHECK(actual.equals({{{{"account", i64{1}}, {"quantity", i64{10}}, {"price", i64{20}}}},
                         {{{"account", i64{1}}, {"price", i64{21}}}}}));
}

template <template <typename, auto...> typename Field>
using PUBLIC_MULTI_JOIN_FRAME = SchemaVariableDeclaration<"PUBLIC_MULTI_JOIN_FRAME">;
template <template <typename, auto...> typename Field>
using PUBLIC_MULTI_JOIN_PRICES = SchemaVariableDeclaration<"PUBLIC_MULTI_JOIN_PRICES">;
template <template <typename, auto...> typename Field>
using PUBLIC_MULTI_JOIN_ARGUMENTS = BundleSchemaVariableDeclaration<"PUBLIC_MULTI_JOIN_ARGUMENTS", Field>;

struct PublicJoinSnapshot {
    bool valid{};
    std::map<std::optional<i64>, std::vector<std::optional<i64>>> rows;
    std::map<std::optional<i64>, row_id_t> ids;
    std::size_t added{};
    std::size_t removed{};
};

auto public_join_observer(std::vector<PublicJoinSnapshot> &snapshots) {
    return node([&](In<TSF<PUBLIC_MULTI_JOIN_FRAME>, optional> joined, In<TS<i64>> tick,
                    Out<TS<i64>> output) {
        auto snapshot = PublicJoinSnapshot{.valid = joined.valid()};
        if (joined.valid()) {
            joined.for_each_row([&](row_id_t id, std::size_t) {
                const auto key = joined.column("account").input<i64>().cell(id);
                auto values = std::vector<std::optional<i64>>{};
                for (auto field = std::size_t{}; field != joined.schema().field_count(); ++field)
                    values.push_back(joined.column(field).input<i64>().cell(id));
                snapshot.rows.emplace(key, std::move(values));
                snapshot.ids.emplace(key, id);
            });
            if (const auto *added = joined.changes().added)
                snapshot.added = added->count();
            joined.for_each_removed([&](row_id_t) { ++snapshot.removed; });
        }
        snapshots.push_back(std::move(snapshot));
        output.set(*tick);
    });
}

TEST_CASE("public four input outer join replaces and restores wildcard fallback rows",
          "[feature:operator][feature:variadic-wiring][schema:named][transition:addition][transition:removal]") {
    auto snapshots = std::vector<PublicJoinSnapshot>{};
    const auto observe = public_join_observer(snapshots);
    const auto tested = [&](wp<TSF<PublicJoinPositions>> positions, wp<TSF<PublicJoinPrices>> prices,
                            wp<TSF<PublicJoinPrices>> fees, wp<TSF<PublicJoinPrices>> taxes, wp<TS<i64>> tick) {
        const auto wildcard = bundle(std::span<const WiringArgument>{});
        return observe(wp<TSF<PUBLIC_MULTI_JOIN_FRAME>>{operators::join(
            "keys"_n = ScalarValue<List<symbol>>{std::array{symbol{"account"}}},
            "positions"_n = frame::outer(positions),
            "prices"_n = frame::outer(prices, "on"_n = wildcard, "columns"_n = bundle("price"_n = "price")),
            "fees"_n = frame::outer(fees, "on"_n = wildcard, "columns"_n = bundle("fee"_n = "price")),
            "taxes"_n = frame::outer(taxes, "on"_n = wildcard, "columns"_n = bundle("tax"_n = "price")))}, tick);
    };
    static_cast<void>(run_graph(tested,
        input<TSF<PublicJoinPositions>>({literal::TimeSeriesLiteral{},
            {{{"account", i64{1}}, {"quantity", i64{10}}}}, {literal::REMOVE({{"account", i64{1}}})}}),
        input<TSF<PublicJoinPrices>>({{{{"account", i64{20}}, {"price", i64{20}}}}}),
        input<TSF<PublicJoinPrices>>({{{{"account", i64{30}}, {"price", i64{30}}}}}),
        input<TSF<PublicJoinPrices>>({{{{"account", i64{40}}, {"price", i64{40}}}}}),
        std::array<i64, 3>{0, 1, 2}));
    REQUIRE(snapshots.size() == 3);
    REQUIRE(snapshots[0].rows.size() == 1);
    CHECK(snapshots[0].rows.at(std::nullopt) ==
          std::vector<std::optional<i64>>{std::nullopt, std::nullopt, 20, 30, 40});
    REQUIRE(snapshots[1].rows.size() == 1);
    CHECK(snapshots[1].rows.at(1) == std::vector<std::optional<i64>>{1, 10, 20, 30, 40});
    CHECK(snapshots[1].added == 1);
    CHECK(snapshots[1].removed == 1);
    CHECK(snapshots[2].rows == snapshots[0].rows);
    CHECK(snapshots[2].added == 1);
    CHECK(snapshots[2].removed == 1);
}

template <template <typename, auto...> typename Field> struct PublicJoinVenues {
    Field<i64> account;
    Field<i64> venue;
    Field<i64> price;
    static SchemaMetadata metadata() { return key_metadata<"account", "venue">(); }
};

TEST_CASE("public partial key join replaces an account fallback with venue rows and restores it",
          "[feature:operator][schema:named][transition:addition][transition:removal]") {
    using Values = std::map<std::optional<i64>, std::array<std::optional<i64>, 3>>;
    auto snapshots = std::vector<Values>{};
    auto changes = std::vector<std::pair<std::size_t, std::size_t>>{};
    const auto observe = node([&](In<TSF<PUBLIC_MULTI_JOIN_FRAME>> joined, In<TS<i64>> tick,
                                  Out<TS<i64>> output) {
        auto rows = Values{};
        joined.for_each_row([&](row_id_t id, std::size_t) {
            CHECK(joined.column("account").input<i64>().cell(id) == 1);
            rows.emplace(joined.column("venue").input<i64>().cell(id), std::array{
                joined.column("quantity").input<i64>().cell(id), joined.column("price").input<i64>().cell(id),
                joined.column("order_size").input<i64>().cell(id)});
        });
        auto added = std::size_t{};
        auto removed = std::size_t{};
        if (const auto *rows = joined.changes().added)
            added = rows->count();
        joined.for_each_removed([&](row_id_t) { ++removed; });
        snapshots.push_back(std::move(rows));
        changes.emplace_back(added, removed);
        output.set(*tick);
    });
    const auto tested = [&](wp<TSF<PublicJoinPositions>> positions, wp<TSF<PublicJoinVenues>> prices,
                            wp<TSF<PublicJoinVenues>> orders, wp<TS<i64>> tick) {
        return observe(frame::join(
            "keys"_n = ScalarValue<List<symbol>>{std::array{symbol{"account"}, symbol{"venue"}}},
            "positions"_n = frame::inner(positions), "prices"_n = frame::outer(prices),
            "orders"_n = frame::outer(orders, "columns"_n = bundle("order_size"_n = "price"))), tick);
    };
    static_cast<void>(run_graph(tested,
        input<TSF<PublicJoinPositions>>({{{{"account", i64{1}}, {"quantity", i64{10}}}}}),
        input<TSF<PublicJoinVenues>>({literal::TimeSeriesLiteral{},
            {{{"account", i64{1}}, {"venue", i64{7}}, {"price", i64{20}}}},
            {literal::REMOVE({{"account", i64{1}}, {"venue", i64{7}}})}}),
        input<TSF<PublicJoinVenues>>({literal::TimeSeriesLiteral{},
            {{{"account", i64{1}}, {"venue", i64{8}}, {"price", i64{30}}}},
            {literal::REMOVE({{"account", i64{1}}, {"venue", i64{8}}})}}), std::array<i64, 3>{0, 1, 2}));
    REQUIRE(snapshots.size() == 3);
    CHECK(snapshots[0] == Values{{std::nullopt, {10, std::nullopt, std::nullopt}}});
    CHECK(snapshots[1] == Values{{7, {10, 20, std::nullopt}}, {8, {10, std::nullopt, 30}}});
    CHECK(snapshots[2] == snapshots[0]);
    CHECK(changes == std::vector<std::pair<std::size_t, std::size_t>>{{1, 0}, {2, 1}, {1, 2}});
}

TEST_CASE("public multi input join filters a preserved domain and follows borrowed updates",
          "[feature:operator][feature:time-series-view][schema:named][transition:update][transition:removal]") {
    auto snapshots = std::vector<PublicJoinSnapshot>{};
    const auto observe = public_join_observer(snapshots);
    const auto tested = [&](wp<TSF<PublicJoinPositions>> positions, wp<TSF<PublicJoinPrices>> prices,
                            wp<TSF<PublicJoinPrices>> fees, wp<TS<i64>> tick) {
        return observe(frame::join("keys"_n = ScalarValue<List<symbol>>{std::array{symbol{"account"}}},
            "positions"_n = frame::inner(positions), "prices"_n = frame::inner(prices),
            "fees"_n = frame::outer(fees, "columns"_n = bundle("fee"_n = "price"))), tick);
    };
    static_cast<void>(run_graph(tested,
        input<TSF<PublicJoinPositions>>({
            {{{"account", i64{2}}, {"quantity", i64{20}}}, {{"account", i64{1}}, {"quantity", i64{10}}}},
            {{{"account", i64{2}}, {"quantity", i64{22}}}}, literal::SKIP, literal::SKIP}),
        input<TSF<PublicJoinPrices>>({{{{"account", i64{2}}, {"price", i64{200}}}},
            {{{"account", i64{1}}, {"price", i64{100}}}},
            {literal::REMOVE({{"account", i64{2}}})}, {{{"account", i64{2}}, {"price", i64{222}}}}}),
        input<TSF<PublicJoinPrices>>({{{{"account", i64{2}}, {"price", i64{2}}}},
            {{{"account", i64{2}}, {"price", i64{3}}}}}), std::array<i64, 4>{0, 1, 2, 3}));
    REQUIRE(snapshots.size() == 4);
    CHECK(snapshots[0].rows.at(2) == std::vector<std::optional<i64>>{2, 20, 200, 2});
    CHECK(snapshots[0].ids.at(2) == 0);
    CHECK(snapshots[1].rows.at(2) == std::vector<std::optional<i64>>{2, 22, 200, 3});
    CHECK(snapshots[1].rows.at(1) == std::vector<std::optional<i64>>{1, 10, 100, std::nullopt});
    CHECK(snapshots[1].ids.at(1) == 1);
    CHECK(snapshots[1].ids.at(2) == snapshots[0].ids.at(2));
    REQUIRE(snapshots[2].rows.size() == 1);
    CHECK(snapshots[2].rows.contains(1));
    CHECK(snapshots[2].removed == 1);
    CHECK(snapshots[3].rows.at(2) == std::vector<std::optional<i64>>{2, 22, 222, 3});
    CHECK(snapshots[3].ids.at(2) == snapshots[0].ids.at(2));
}

TEST_CASE("public named join rebuilds owned and preserved results after invalidation",
          "[feature:operator][schema:named][transition:invalidation][transition:revalidation]") {
    for (const auto view : {false, true}) {
        CAPTURE(view);
        auto snapshots = std::vector<PublicJoinSnapshot>{};
        const auto observe = public_join_observer(snapshots);
        const auto tested = [&](wp<TSF<PublicJoinPositions>> positions, wp<TSF<PublicJoinPrices>> prices,
                                wp<TS<i64>> tick) {
            const auto domain = view ? frame::inner(positions) : frame::outer(positions);
            return observe(frame::join("keys"_n = ScalarValue<List<symbol>>{std::array{symbol{"account"}}},
                "positions"_n = domain, "prices"_n = frame::outer(prices)), tick);
        };
        static_cast<void>(run_graph(tested,
            input<TSF<PublicJoinPositions>>({{{{"account", i64{1}}, {"quantity", i64{10}}}}, literal::INVALID,
                {{{"account", i64{1}}, {"quantity", i64{11}}}}, literal::SKIP, literal::SKIP}),
            input<TSF<PublicJoinPrices>>({{{{"account", i64{1}}, {"price", i64{20}}}},
                {{{"account", i64{1}}, {"price", i64{21}}}}, literal::SKIP, literal::INVALID,
                {{{"account", i64{1}}, {"price", i64{22}}}}}), std::array<i64, 5>{0, 1, 2, 3, 4}));
        REQUIRE(snapshots.size() == 5);
        CHECK(snapshots[0].rows.at(1) == std::vector<std::optional<i64>>{1, 10, 20});
        CHECK_FALSE(snapshots[1].valid);
        CHECK(snapshots[2].rows.at(1) == std::vector<std::optional<i64>>{1, 11, 21});
        CHECK_FALSE(snapshots[3].valid);
        CHECK(snapshots[4].rows.at(1) == std::vector<std::optional<i64>>{1, 11, 22});
    }
}

TEST_CASE("public join accepts runtime schemas and a requested runtime result through forwarded keyword arguments",
          "[feature:operator][feature:variadic-wiring][schema:unnamed][declaration:runtime][lifetime]") {
    const auto &integer = cpp_scalar_type<i64>();
    const auto &positions_schema = anonymous_schema(std::array{
        SchemaField{symbol{"amount"}, &integer}, SchemaField{symbol{"account_number"}, &integer}},
        key_metadata<"account_number">());
    const auto &prices_schema = anonymous_schema(std::array{
        SchemaField{symbol{"quote"}, &integer}, SchemaField{symbol{"acct"}, &integer}}, key_metadata<"acct">());
    const auto fields = std::array{SchemaField{symbol{"account"}, &integer},
        SchemaField{symbol{"quantity"}, &integer}, SchemaField{symbol{"price"}, &integer}};
    const auto &result_schema = schema(symbol{"PublicRuntimeJoinResult"}, new_runtime_schema_id(), nullptr,
                                       fields, key_metadata<"account">());
    const auto &result_type = frame_series_type(result_schema, TimeSeriesGuarantee::ordinary);
    const auto forward = graph([&](wp<TSB<PUBLIC_MULTI_JOIN_ARGUMENTS>, var_kwargs> arguments) {
        const auto result = operators::join[type<OUT> = result_type](kwargs(arguments));
        CHECK(&static_cast<WiringPoint>(result).type() == &result_type);
        return result;
    });
    const auto tested = [&](wp<TSF<PUBLIC_MULTI_JOIN_FRAME>> positions,
                            wp<TSF<PUBLIC_MULTI_JOIN_PRICES>> prices) {
        return forward(kwargs(bundle(
            "keys"_n = ScalarValue<List<symbol>>{std::array{symbol{"account"}}},
            "positions"_n = frame::inner(positions,
                "on"_n = bundle("account"_n = "account_number"), "columns"_n = bundle("quantity"_n = "amount")),
            "prices"_n = frame::outer(prices,
                "on"_n = bundle("account"_n = "acct"), "columns"_n = bundle("price"_n = "quote")))));
    };
    const auto actual = run_graph(tested,
        input(frame_series_type(positions_schema, TimeSeriesGuarantee::ordinary), {
            {{{"account_number", i64{1}}, {"amount", i64{10}}}}}),
        input(frame_series_type(prices_schema, TimeSeriesGuarantee::ordinary), {
            {{{"acct", i64{1}}, {"quote", i64{20}}}}, {{{"acct", i64{1}}, {"quote", i64{21}}}}}));
    CHECK(actual.equals({{{{"account", i64{1}}, {"quantity", i64{10}}, {"price", i64{20}}}},
                         {{{"account", i64{1}}, {"price", i64{21}}}}}));
}

template <template <typename, auto...> typename Field> struct PublicJoinResult {
    Field<i64> account;
    Field<i64> quantity;
    Field<i64> price;
    static SchemaMetadata metadata() { return key_metadata<"account">(); }
};

TEST_CASE("public join preserves an explicitly requested declared result schema",
          "[feature:operator][schema:named][declaration:concrete]") {
    const auto tested = [](wp<TSF<PublicJoinPositions>> positions, wp<TSF<PublicJoinPrices>> prices) {
        const auto result = operators::join[type<OUT> = type<TSF<PublicJoinResult>>](
            "keys"_n = ScalarValue<List<symbol>>{std::array{symbol{"account"}}},
            "positions"_n = frame::outer(positions), "prices"_n = frame::outer(prices));
        CHECK(&static_cast<WiringPoint>(result).type() == &TSF<PublicJoinResult>::type());
        return result;
    };
    CHECK(run_graph(tested,
        input<TSF<PublicJoinPositions>>({{{{"account", i64{1}}, {"quantity", i64{10}}}}}),
        input<TSF<PublicJoinPrices>>({{{{"account", i64{1}}, {"price", i64{20}}}}})).equals(
            {{{{"account", i64{1}}, {"quantity", i64{10}}, {"price", i64{20}}}}}));
}

TEST_CASE("public join rejects duplicate result keys from arbitrary source schemas",
          "[feature:operator][schema:unnamed][declaration:runtime][transition:addition]") {
    const auto &integer = cpp_scalar_type<i64>();
    const auto &source_schema = anonymous_schema(std::array{SchemaField{symbol{"id"}, &integer},
        SchemaField{symbol{"account"}, &integer}, SchemaField{symbol{"quantity"}, &integer}}, key_metadata<"id">());
    const auto tested = [](wp<TSF<PUBLIC_MULTI_JOIN_FRAME>> source, wp<TSF<PublicJoinPrices>> prices) {
        return frame::join("keys"_n = ScalarValue<List<symbol>>{std::array{symbol{"account"}}},
            "positions"_n = frame::inner(source, "on"_n = bundle("account"_n = "account"),
                                        "columns"_n = bundle("quantity"_n = "quantity")),
            "prices"_n = frame::outer(prices));
    };
    CHECK_THROWS_MATCHES(run_graph(tested,
        input(frame_series_type(source_schema, TimeSeriesGuarantee::ordinary), {
            {{{"id", i64{1}}, {"account", i64{1}}, {"quantity", i64{10}}},
             {{"id", i64{2}}, {"account", i64{1}}, {"quantity", i64{11}}}}}),
        input<TSF<PublicJoinPrices>>({literal::TimeSeriesLiteral{}})), std::invalid_argument,
        MessageMatches(ContainsSubstring("frame key is not unique")));
}

TEST_CASE("public join removes specification bundles and column mappings during wiring",
          "[feature:wiring][feature:graph-compilation][representation:free][schema:named]") {
    auto wiring = GraphWiring{};
    {
        const auto context = WiringContext{wiring};
        const auto positions = node([](Out<TSF<PublicJoinPositions>>) {})();
        const auto prices = node([](Out<TSF<PublicJoinPrices>>) {})();
        const auto result = frame::join("keys"_n = ScalarValue<List<symbol>>{std::array{symbol{"account"}}},
            "positions"_n = frame::inner(positions, "columns"_n = bundle("quantity"_n = "quantity")),
            "prices"_n = frame::outer(prices, "on"_n = bundle("account"_n = "account")));
        node([](In<TSF<PUBLIC_MULTI_JOIN_FRAME>>) {})(result);
    }
    wiring.finalize();
    const auto compiled = CompiledGraph{wiring};
    REQUIRE(wiring.nodes().size() == 5);
    CHECK(compiled.node_count() == 5);
    CHECK(wiring.nodes()[0].signature().output == &TSF<PublicJoinPositions>::type());
    CHECK(wiring.nodes()[1].signature().output == &TSF<PublicJoinPrices>::type());
    const auto &source_bundle = wiring.nodes()[2];
    REQUIRE(source_bundle.inputs().size() == 2);
    for (auto index = std::size_t{}; index != 2; ++index) {
        const auto &input = source_bundle.inputs()[index];
        REQUIRE(input.is_output());
        CHECK(wiring.outputs()[input.index()].node_index == index);
    }
    const auto &joined = wiring.nodes()[3];
    REQUIRE(joined.inputs().size() == 1);
    CHECK(wiring.outputs()[joined.inputs()[0].index()].node_index == 2);
    REQUIRE(joined.scalar_values().size() == 1);
    REQUIRE(joined.signature().parameters.size() == 2);
    CHECK(joined.signature().parameters[0].name == symbol{"sources"});
    CHECK(joined.signature().parameters[1].name == symbol{"configuration"});
    const auto &bundle_type = static_cast<const TimeSeriesBundleType &>(*joined.signature().parameters[0].type);
    REQUIRE(bundle_type.item_count() == 2);
    CHECK(bundle_type.item_name(0) == symbol{"positions"});
    CHECK(bundle_type.item_name(1) == symbol{"prices"});
    CHECK(&bundle_type.item_type(0) == &TSF<PublicJoinPositions>::type());
    CHECK(&bundle_type.item_type(1) == &TSF<PublicJoinPrices>::type());
}

TEST_CASE("public join adapts selected reference sources through its source bundle",
          "[feature:operator][feature:reference][schema:named][binding:reference-to-value][transition:update]") {
    auto wiring = GraphWiring{};
    {
        const auto context = WiringContext{wiring};
        const auto positions = node([](Out<REF<TSF<PublicJoinPositions>>>) {})();
        const auto prices = node([](Out<TSF<PublicJoinPrices>>) {})();
        node([](In<TSF<PUBLIC_MULTI_JOIN_FRAME>>) {})(frame::join(
            "keys"_n = ScalarValue<List<symbol>>{std::array{symbol{"account"}}},
            "positions"_n = frame::inner(positions), "prices"_n = frame::outer(prices)));
    }
    wiring.finalize();
    const auto &joined = wiring.nodes()[wiring.nodes().size() - 2];
    const auto &bundle_type = static_cast<const TimeSeriesBundleType &>(*joined.signature().parameters[0].type);
    REQUIRE(&bundle_type.item_type(0) == &TSF<PublicJoinPositions>::type());

    const auto choose = node([](In<TS<bool>> select, In<REF<TSF<PublicJoinPositions>>> first,
                                In<REF<TSF<PublicJoinPositions>>> second,
                                Out<REF<TSF<PublicJoinPositions>>> output) {
        output.copy(*select ? second : first);
    });
    for (const auto view : {false, true}) {
        CAPTURE(view);
        auto snapshots = std::vector<PublicJoinSnapshot>{};
        const auto observe = public_join_observer(snapshots);
        const auto tested = [&](wp<TS<bool>> select, wp<TSF<PublicJoinPositions>> first,
                                wp<TSF<PublicJoinPositions>> second, wp<TSF<PublicJoinPrices>> prices,
                                wp<TS<i64>> tick) {
            const auto selected = choose(select, first, second);
            const auto domain = view ? frame::inner(selected) : frame::outer(selected);
            return observe(frame::join("keys"_n = ScalarValue<List<symbol>>{std::array{symbol{"account"}}},
                "positions"_n = domain, "prices"_n = frame::outer(prices)), tick);
        };
        static_cast<void>(run_graph(tested, std::array{false, true},
            input<TSF<PublicJoinPositions>>({{{{"account", i64{1}}, {"quantity", i64{10}}},
                                             {{"account", i64{2}}, {"quantity", i64{20}}}}}),
            input<TSF<PublicJoinPositions>>({{{{"account", i64{2}}, {"quantity", i64{22}}},
                                             {{"account", i64{1}}, {"quantity", i64{11}}}}}),
            input<TSF<PublicJoinPrices>>({{{{"account", i64{1}}, {"price", i64{100}}},
                                          {{"account", i64{2}}, {"price", i64{200}}}}}),
            std::array<i64, 2>{0, 1}));
        REQUIRE(snapshots.size() == 2);
        CHECK(snapshots[0].rows.at(1) == std::vector<std::optional<i64>>{1, 10, 100});
        CHECK(snapshots[0].rows.at(2) == std::vector<std::optional<i64>>{2, 20, 200});
        CHECK(snapshots[1].rows.at(1) == std::vector<std::optional<i64>>{1, 11, 100});
        CHECK(snapshots[1].rows.at(2) == std::vector<std::optional<i64>>{2, 22, 200});
    }
}

TEST_CASE("public named join reports invalid specifications without displacing binary and text joins",
          "[feature:operator][feature:variadic-wiring][schema:named][scalar:string]") {
    const auto keys = ScalarValue<List<symbol>>{std::array{symbol{"account"}}};
    const auto invalid = [&](wp<TSF<PublicJoinPositions>> positions) {
        return frame::join("keys"_n = keys.view(),
            "positions"_n = frame::inner(positions, "on"_n = "account"));
    };
    CHECK_THROWS_MATCHES(run_graph(invalid,
        input<TSF<PublicJoinPositions>>({literal::TimeSeriesLiteral{}})), WiringError,
        MessageMatches(ContainsSubstring("input 'positions' on must be a wiring bundle")));
    const auto duplicate = [&](wp<TSF<PublicJoinPrices>> first, wp<TSF<PublicJoinPrices>> second) {
        return frame::join("keys"_n = keys.view(),
            "first"_n = frame::inner(first), "second"_n = frame::outer(second));
    };
    CHECK_THROWS_MATCHES(run_graph(duplicate,
        input<TSF<PublicJoinPrices>>({literal::TimeSeriesLiteral{}}),
        input<TSF<PublicJoinPrices>>({literal::TimeSeriesLiteral{}})), WiringError,
        MessageMatches(ContainsSubstring("duplicate output column name 'price'")));
    const auto wrong_result = [&](wp<TSF<PublicJoinPositions>> positions, wp<TSF<PublicJoinPrices>> prices) {
        return operators::join[type<OUT> = type<TSF<PublicJoinPositions>>](
            "keys"_n = keys.view(),
            "positions"_n = frame::inner(positions), "prices"_n = frame::outer(prices));
    };
    CHECK_THROWS_MATCHES(run_graph(wrong_result,
        input<TSF<PublicJoinPositions>>({literal::TimeSeriesLiteral{}}),
        input<TSF<PublicJoinPrices>>({literal::TimeSeriesLiteral{}})), WiringError,
        MessageMatches(ContainsSubstring("output schema has a different number of columns")));
    const auto binary = [](wp<TSF<PublicJoinPositions>> positions, wp<TSF<PublicJoinPrices>> prices) {
        return frame::join(positions, prices, "on"_n = "account");
    };
    CHECK(run_graph(binary,
        input<TSF<PublicJoinPositions>>({{{{"account", i64{1}}, {"quantity", i64{10}}}}}),
        input<TSF<PublicJoinPrices>>({{{{"account", i64{1}}, {"price", i64{20}}}}})).size() == 1);
    CHECK(run_graph([] { return operators::join(operators::split("a,b", ","), "|"); })
              .equals<string>({"a|b"}));
}

} // namespace
