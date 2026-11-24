#include <catch2/catch_test_macros.hpp>

#include <hg/frame/frame.hpp>
#include <hg/graph.hpp>
#include <hg/graph/compiled_graph.hpp>
#include <hg/run_graph.hpp>

#include <array>
#include <string>
#include <vector>

namespace {

using namespace hg;
using namespace hg::frame;
using namespace hg::literals;

template <template <typename, auto...> typename Field> struct Positions {
    Field<i64> account_id;
    Field<i64> quantity;

    static SchemaMetadata metadata() { return key_metadata<"account_id">(); }
};

TEST_CASE("inner frame input specifications forward the original declared frame",
          "[feature:wiring][feature:variadic-wiring][schema:named][transition:update]") {
    const auto read_on = graph([](wp<TSB<SCHEMA>, var_kwargs> fields) {
        REQUIRE(fields.size() == 1);
        REQUIRE(fields["account"].is_scalar());
        CHECK(scalar_cast<string>(fields["account"].scalar()).value() == "account_id");
    });
    const auto read_columns = graph([](wp<TSB<SCHEMA>, var_kwargs> fields) {
        REQUIRE(fields.size() == 1);
        REQUIRE(fields["position"].is_scalar());
        CHECK(scalar_cast<string>(fields["position"].scalar()).value() == "quantity");
    });
    const auto unwrap = graph([&](wp<TSB<SCHEMA>, var_kwargs> specification) {
        REQUIRE(specification.size() == 4);
        REQUIRE(specification["mode"].is_scalar());
        CHECK(scalar_cast<string>(specification["mode"].scalar()).value() == "inner");
        read_on(kwargs(wp<>{specification["on"].time_series()}));
        read_columns(kwargs(wp<>{specification["columns"].time_series()}));
        return wp<>{specification["source"].time_series()};
    });
    const auto tested = [&](wp<TSF<Positions>> positions) {
        const auto specification = frame::inner(
            positions,
            "on"_n = bundle("account"_n = "account_id"),
            "columns"_n = bundle("position"_n = "quantity"));
        const auto selected = unwrap(kwargs(specification));
        CHECK(static_cast<WiringPoint>(selected).record() == static_cast<WiringPoint>(positions).record());
        return selected;
    };

    const auto actual = run_graph(tested, input<TSF<Positions>>({
        {{{"account_id", i64{1}}, {"quantity", i64{5}}}},
        {{{"account_id", i64{1}}, {"quantity", i64{7}}}},
        {literal::REMOVE({{"account_id", i64{1}}})},
    }));
    CHECK(actual.equals({
        {{{"account_id", i64{1}}, {"quantity", i64{5}}}},
        {{{"account_id", i64{1}}, {"quantity", i64{7}}}},
        {literal::REMOVE({{"account_id", i64{1}}})},
    }));
}

TEST_CASE("outer frame input specifications own runtime column names for wiring-time schemas",
          "[feature:wiring][feature:variadic-wiring][schema:unnamed][declaration:runtime][scalar:string][lifetime]") {
    const auto fields = std::array{
        SchemaField{symbol{"account_number"}, &cpp_scalar_type<i64>()},
        SchemaField{symbol{"position_size"}, &cpp_scalar_type<i64>()}};
    const auto &schema = anonymous_schema(fields, key_metadata<"account_number">());
    const auto read_mapping = graph([](std::string expected, wp<TSB<SCHEMA>, "mappings"_n, var_kwargs> mappings) {
        REQUIRE(mappings.size() == 1);
        REQUIRE(mappings[0].is_scalar());
        CHECK(scalar_cast<string>(mappings[0].scalar()).value() == expected);
    });
    const auto unwrap = graph([&](wp<TSB<SCHEMA>, var_kwargs> specification) {
        CHECK(scalar_cast<string>(specification["mode"].scalar()).value() == "outer");
        const auto on = specification["on"].time_series();
        const auto columns = specification["columns"].time_series();
        const auto &on_type = static_cast<const TimeSeriesBundleType &>(on.type());
        const auto &columns_type = static_cast<const TimeSeriesBundleType &>(columns.type());
        CHECK(on_type.item_name(0) == symbol{"account"});
        CHECK(columns_type.item_name(0) == symbol{"position"});
        read_mapping("account_number", "mappings"_n = wp<>{on});
        read_mapping("position_size", "mappings"_n = wp<>{columns});
        return wp<>{specification["source"].time_series()};
    });
    const auto tested = [&](wp<TSF<SCHEMA>> positions) {
        const auto specification = [&] {
            auto account_name = std::string{"account_number"};
            auto on_fields = std::vector<WiringArgument>{};
            on_fields.emplace_back(symbol{std::string{"account"}}, account_name);
            const auto on = bundle(on_fields);
            account_name.assign("changed_after_bundle_construction");

            auto column_fields = std::vector<WiringArgument>{};
            column_fields.emplace_back(symbol{std::string{"position"}}, std::string{"position_"} + "size");
            return frame::outer(positions, "on"_n = on, "columns"_n = bundle(column_fields));
        }();
        const auto selected = unwrap(kwargs(specification));
        CHECK(static_cast<WiringPoint>(selected).record() == static_cast<WiringPoint>(positions).record());
        return selected;
    };

    const auto actual = run_graph(tested, input(frame_series_type(schema, TimeSeriesGuarantee::ordinary), {
        {{{"account_number", i64{1}}, {"position_size", i64{5}}}},
        {{{"account_number", i64{1}}, {"position_size", i64{9}}}},
    }));
    CHECK(actual.equals({
        {{{"account_number", i64{1}}, {"position_size", i64{5}}}},
        {{{"account_number", i64{1}}, {"position_size", i64{9}}}},
    }));
}

TEST_CASE("consuming a frame input specification adds no evaluated helper nodes",
          "[feature:wiring][feature:graph-compilation][representation:free][schema:named][shape:chain]") {
    const auto source = node([](Out<TSF<Positions>>) {});
    const auto consume = node([](In<TSF<Positions>>) {});
    const auto unwrap = graph([](wp<TSB<SCHEMA>, var_kwargs> specification) {
        return wp<>{specification["source"].time_series()};
    });
    for (const auto outer : {false, true}) {
        CAPTURE(outer);
        auto wiring = GraphWiring{};
        {
            const auto context = WiringContext{wiring};
            const auto positions = source();
            const auto on = bundle("account"_n = "account_id");
            const auto columns = bundle("position"_n = "quantity");
            const auto specification = outer
                ? frame::outer(positions, "on"_n = on, "columns"_n = columns)
                : frame::inner(positions, "on"_n = on, "columns"_n = columns);
            consume(unwrap(kwargs(specification)));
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
