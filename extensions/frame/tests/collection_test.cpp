#include <catch2/catch_test_macros.hpp>

#include <hg/frame/frame.hpp>
#include <hg/frame/tsc.hpp>
#include <hg/library.hpp>
#include <hg/library/operators.hpp>
#include <hg/operators.hpp>
#include <hg/run_graph.hpp>

#include <array>

namespace {

using namespace hg;
using namespace hg::frame;
using namespace hg::literals;

template <template <typename, auto...> typename Field> struct KeyedValues {
    Field<i64> id;
    Field<i64> value;

    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

template <template <typename, auto...> typename Field> struct CollectRow {
    Field<i64> id;
    Field<i64> value;
};

template <template <typename, auto...> typename Field> struct CollectTsbRow {
    Field<TS<i64>, optional> id;
    Field<TS<i64>> value;
};

template <template <typename, auto...> typename Field> struct KeyedCollectRow {
    Field<i64> id;
    Field<i64> value;

    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

template <template <typename, auto...> typename Field> struct OptionalKeyedCollectRow {
    Field<i64> id;
    Field<i64, optional> value;

    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

template <template <typename, auto...> typename Field> struct KeyedCollectTsbRow {
    Field<TS<i64>> id;
    Field<TS<i64>> value;

    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

struct KeyedCollectTsbNode {
    In<TS<i64>> id;
    In<TS<i64>> value;
    Out<TSB<KeyedCollectTsbRow>> output;

    void evaluate() const {
        output.fields().id.set(id.value());
        output.fields().value.set(value.value());
    }
};

template <template <typename, auto...> typename Field> struct CollectedFrame {
    Field<i64> id;
    Field<i64> value;

    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

template <template <typename, auto...> typename Field> struct UnkeyedCollectedFrame {
    Field<i64> id;
    Field<i64> value;
};

TEST_CASE("len_ and is_empty query native TSC membership", "[feature:frame][feature:operator][series:tsc]") {
    const auto updates = input<TSC<i64>>(
        {literal::TimeSeriesLiteral{}, {i64{10}, NULL_VALUE}, literal::INVALID, literal::TimeSeriesLiteral{},
         {i64{20}}});
    const auto length = [](wp<TSC<i64>> value) { return operators::len_(value).as<TS<i64>>(); };
    const auto empty = [](wp<TSC<i64>> value) { return operators::is_empty(value).as<TS<bool>>(); };
    const auto validity = [](wp<TSC<i64>> value) { return operators::valid(value).as<TS<bool>>(); };
    const auto all_validity = [](wp<TSC<i64>> value) { return operators::all_valid(value).as<TS<bool>>(); };
    const auto count = [](wp<TSC<i64>> value) { return operators::count(value).as<TS<i64>>(); };

    CHECK(run_graph(length, updates).equals<i64>({0, 2, std::nullopt, 0, 1}));
    CHECK(run_graph(empty, updates).equals<bool>({true, false, std::nullopt, true, false}));
    CHECK(run_graph(validity, updates).equals<bool>({true, std::nullopt, false, true, std::nullopt}));
    CHECK(run_graph(all_validity, updates).equals<bool>({true, std::nullopt, false, true, std::nullopt}));
    CHECK(run_graph(count, updates).equals<i64>({1, 2, std::nullopt, 1, 2}));
}

TEST_CASE("len_ and is_empty query declared TSF membership",
          "[feature:frame][feature:operator][series:tsf][transition:addition][transition:update]"
          "[transition:removal][transition:invalidation][transition:revalidation]") {
    const auto updates = input<TSF<KeyedValues>>(
        {{{{"id", i64{1}}, {"value", i64{10}}}, {{"id", i64{2}}, {"value", NULL_VALUE}}},
         {{{"id", i64{1}}, {"value", i64{11}}}},
         {literal::REMOVE({{"id", i64{2}}})},
         literal::INVALID,
         literal::TimeSeriesLiteral{},
         {{{"id", i64{3}}, {"value", NULL_VALUE}}}});
    const auto length = [](wp<TSF<KeyedValues>> value) { return operators::len_(value).as<TS<i64>>(); };
    const auto empty = [](wp<TSF<KeyedValues>> value) { return operators::is_empty(value).as<TS<bool>>(); };
    const auto validity = [](wp<TSF<KeyedValues>> value) { return operators::valid(value).as<TS<bool>>(); };
    const auto all_validity = [](wp<TSF<KeyedValues>> value) {
        return operators::all_valid(value).as<TS<bool>>();
    };
    const auto count = [](wp<TSF<KeyedValues>> value) { return operators::count(value).as<TS<i64>>(); };

    CHECK(run_graph(length, updates).equals<i64>({2, 2, 1, std::nullopt, 0, 1}));
    CHECK(run_graph(empty, updates).equals<bool>({false, false, false, std::nullopt, true, false}));
    CHECK(run_graph(validity, updates).equals<bool>(
        {true, std::nullopt, std::nullopt, false, true, std::nullopt}));
    CHECK(run_graph(all_validity, updates).equals<bool>(
        {true, std::nullopt, std::nullopt, false, true, std::nullopt}));
    CHECK(run_graph(count, updates).equals<i64>({1, 2, 3, std::nullopt, 1, 2}));
}

TEST_CASE("collect accumulates keyed Bundle rows and preserves rows across source invalidation",
          "[feature:frame][feature:operator][series:tsf][series:value]"
          "[transition:addition][transition:update][transition:invalidation]") {
    const auto collect = [](wp<TS<Bundle<CollectRow>>> value) {
        return operators::collect[type<TSF<CollectedFrame>>](value);
    };
    const auto source = input<TS<Bundle<CollectRow>>>({
        {{"id", i64{1}}, {"value", i64{10}}},
        {{"id", i64{1}}, {"value", i64{11}}},
        literal::INVALID,
        {{"id", i64{2}}, {"value", i64{20}}},
    });

    CHECK(run_graph(collect, source).equals({
        {{{"id", i64{1}}, {"value", i64{10}}}},
        {{{"id", i64{1}}, {"value", i64{11}}}},
        literal::SKIP,
        {{{"id", i64{2}}, {"value", i64{20}}}},
    }));
}

TEST_CASE("collect infers a keyed frame schema from scalar Bundle and TSB rows",
          "[feature:frame][feature:operator][series:tsf][series:value][series:tsb]"
          "[declaration:partially-generic]") {
    const auto collect_bundle = [](wp<TS<Bundle<KeyedCollectRow>>> value) {
        const auto frame = operators::collect[type<TSF<SCHEMA>>](value);
        const auto &source_type = static_cast<const TimeSeriesValueType &>(value.type().dereferenced_type());
        const auto &source_schema = static_cast<const HierarchicalScalarType &>(source_type.value_type()).schema_type();
        const auto &frame_schema = static_cast<const FrameSeriesType &>(frame.type()).schema_type();
        CHECK(&frame_schema == &source_schema);
        return operators::len_(frame).as<TS<i64>>();
    };
    const auto bundle_rows = input<TS<Bundle<KeyedCollectRow>>>(
        {{{"id", i64{1}}, {"value", i64{10}}},
         {{"id", i64{1}}, {"value", i64{11}}},
         {{"id", i64{2}}, {"value", i64{20}}}});
    CHECK(run_graph(collect_bundle, bundle_rows).equals<i64>({1, 1, 2}));

    const auto collect_tsb = [](wp<TS<i64>> id, wp<TS<i64>> value) {
        const auto row = node<KeyedCollectTsbNode>()(id, value);
        const auto &row_schema = static_cast<const TimeSeriesBundleType &>(row.type()).schema();
        CHECK(row_schema.metadata().find("hg.frame.key") != nullptr);
        const auto frame = operators::collect[type<TSF<SCHEMA>>](row);
        const auto &schema = static_cast<const Schema &>(
            static_cast<const FrameSeriesType &>(frame.type()).schema_type());
        CHECK(schema.field_count() == 2);
        CHECK(schema.field(0).name == util::symbol{"id"});
        CHECK(schema.field(0).type == &cpp_scalar_type<i64>());
        CHECK(schema.field(1).name == util::symbol{"value"});
        CHECK(schema.field(1).type == &cpp_scalar_type<i64>());
        CHECK(schema.metadata().find("hg.frame.key") != nullptr);
        return operators::sum_(frame["value"]).as<TS<i64>>();
    };
    const auto ids = input<TS<i64>>({i64{1}, i64{1}});
    const auto values = input<TS<i64>>({i64{10}, i64{11}});
    CHECK(run_graph(collect_tsb, ids, values).equals<i64>({10, 11}));
}

TEST_CASE("collect infers present scalar columns from optional Bundle fields",
          "[feature:frame][feature:operator][series:tsf][declaration:partially-generic][transition:update]") {
    const auto collect = [](wp<TS<Bundle<OptionalKeyedCollectRow>>> value) {
        const auto frame = operators::collect[type<TSF<SCHEMA>>](value);
        return frame::count_non_null(frame["value"]).as<TS<i64>>();
    };
    const auto rows = input<TS<Bundle<OptionalKeyedCollectRow>>>(
        {{{"id", i64{1}}, {"value", i64{10}}}, {{"id", i64{1}}}});

    CHECK(run_graph(collect, rows).equals<i64>({1, 0}));
}

TEST_CASE("collect infers an anonymous TSB schema and resets before a simultaneous row",
          "[feature:frame][feature:operator][series:tsf][series:tsb]"
          "[declaration:partially-generic][transition:reset]") {
    const auto collect = [](wp<TS<i64>> id, wp<TS<i64>> value, wp<TS<bool>> reset) {
        const auto row = bundle("id"_n = opt(id), "value"_n = value);
        const auto frame = operators::collect[type<TSF<SCHEMA>>](row, "reset"_n = reset);
        const auto &schema = static_cast<const Schema &>(
            static_cast<const FrameSeriesType &>(frame.type()).schema_type());
        CHECK(schema.field_count() == 2);
        CHECK(schema.field(0).name == util::symbol{"id"});
        CHECK(schema.field(0).type == &cpp_scalar_type<i64>());
        CHECK(schema.field(1).name == util::symbol{"value"});
        CHECK(schema.field(1).type == &cpp_scalar_type<i64>());
        CHECK(schema.metadata().empty());
        return operators::len_(frame).as<TS<i64>>();
    };
    const auto ids = input<TS<i64>>({literal::INVALID, i64{1}, i64{2}});
    const auto values = input<TS<i64>>({i64{10}, i64{11}, i64{12}});
    const auto reset = input<TS<bool>>({literal::SKIP, literal::SKIP, true});

    CHECK(run_graph(collect, ids, values, reset).equals<i64>({1, 2, 1}));
}

TEST_CASE("collect resets before a simultaneous TSB row and accepts null frame keys",
          "[feature:frame][feature:operator][series:tsf][series:tsb][declaration:runtime]"
          "[transition:addition][transition:reset]") {
    const auto fields = std::array{SchemaField{util::symbol{"id"}, &cpp_scalar_type<i64>()},
                                   SchemaField{util::symbol{"value"}, &cpp_scalar_type<i64>()}};
    const auto &schema = anonymous_schema(fields, key_metadata<"id">());
    const auto &runtime_type = frame_series_type(schema, TimeSeriesGuarantee::ordinary);
    const auto collect = [&](wp<TS<i64>> id, wp<TS<i64>> value, wp<TS<bool>> reset) {
        const auto row = operators::combine[type<TSB<CollectTsbRow>>]("id"_n = opt(id), "value"_n = value);
        return operators::collect[type<OUT> = runtime_type](row, "reset"_n = reset);
    };

    const auto ids = input<TS<i64>>({literal::INVALID, i64{1}, i64{2}});
    const auto values = input<TS<i64>>({i64{10}, i64{11}, i64{12}});
    const auto reset = input<TS<bool>>({literal::SKIP, literal::SKIP, true});

    CHECK(run_graph(collect, ids, values, reset)
              .equals({{{{"id", NULL_VALUE}, {"value", i64{10}}}},
                       {{{"id", i64{1}}, {"value", i64{11}}}},
                       {literal::REMOVE({{"id", NULL_VALUE}}), literal::REMOVE({{"id", i64{1}}}),
                        {{"id", i64{2}}, {"value", i64{12}}}}}));
}

TEST_CASE("collect appends repeated unkeyed Bundle rows and reports reset size",
          "[feature:frame][feature:operator][series:tsf][transition:reset]") {
    const auto collect_size = [](wp<TS<Bundle<CollectRow>>> value, wp<TS<bool>> reset) {
        const auto frame = operators::collect[type<TSF<UnkeyedCollectedFrame>>](value, "reset"_n = reset);
        return operators::len_(frame);
    };
    const auto source = input<TS<Bundle<CollectRow>>>({
        {{"id", i64{1}}, {"value", i64{10}}},
        {{"id", i64{1}}, {"value", i64{10}}},
        literal::INVALID,
    });
    const auto reset = input<TS<bool>>({literal::SKIP, literal::SKIP, false});

    CHECK(run_graph(collect_size, source, reset).equals<i64>({1, 2, 0}));
}

TEST_CASE("len_ queries runtime-schema projections, filters, and computed frames",
          "[feature:frame][feature:operator][series:tsf][schema:unnamed][declaration:runtime]") {
    const auto fields = std::array{SchemaField{util::symbol{"id"}, &cpp_scalar_type<i64>()},
                                   SchemaField{util::symbol{"value"}, &cpp_scalar_type<i64>()}};
    const auto &schema = anonymous_schema(fields, key_metadata<"id">());
    const auto &runtime_schema = frame_series_type(schema, TimeSeriesGuarantee::ordinary);
    const auto updates = input(
        runtime_schema,
        {literal::TimeSeriesLiteral{},
         {{{"id", i64{1}}, {"value", i64{10}}}, {{"id", i64{2}}, {"value", NULL_VALUE}}},
         {{{"id", i64{1}}, {"value", i64{11}}}},
         {{{"id", i64{2}}, {"value", i64{12}}}},
         {literal::REMOVE({{"id", i64{2}}})}});
    const auto selected = [](wp<TSF<SCHEMA>> value) {
        return operators::len_(frame::select(value, "value")).as<TS<i64>>();
    };
    const auto filtered = [](wp<TSF<SCHEMA>> value) {
        return operators::len_(frame::filter(value, col("id") > i64{1})).as<TS<i64>>();
    };
    const auto computed = [](wp<TSF<SCHEMA>> value) {
        return operators::len_(frame::with_columns(value, "twice"_n = col("value") * i64{2})).as<TS<i64>>();
    };
    const auto computed_column = [](wp<TSF<SCHEMA>> value) {
        return operators::len_(frame::with_columns(value, "twice"_n = col("value") * i64{2})["twice"])
            .as<TS<i64>>();
    };
    const auto filtered_column = [](wp<TSF<SCHEMA>> value) {
        return operators::is_empty(frame::filter(value, col("id") > i64{1})["value"]).as<TS<bool>>();
    };

    CHECK(run_graph(selected, updates).equals<i64>({0, 2, 2, 2, 1}));
    CHECK(run_graph(filtered, updates).equals<i64>({0, 1, std::nullopt, 1, 0}));
    CHECK(run_graph(computed, updates).equals<i64>({0, 2, 2, 2, 1}));
    CHECK(run_graph(computed_column, updates).equals<i64>({0, 2, 2, 2, 1}));
    CHECK(run_graph(filtered_column, updates).equals<bool>({true, false, std::nullopt, false, true}));
}

template <template <typename, auto...> typename Field> struct EmptyFrame {};

struct EmptyFrameState {
    row_id_t first{no_row};
};

struct EmptyFrameSource {
    In<TS<i64>> command;
    State<EmptyFrameState> state;
    Out<TSF<EmptyFrame>> output;

    void evaluate() const {
        switch (*command) {
        case 1:
            state->first = output.add(EmptyFrame<Cell>{});
            return;
        case 2:
            static_cast<void>(output.add(EmptyFrame<Cell>{}));
            return;
        case 3:
            CHECK(output.erase(state->first));
            return;
        case 4:
            output.clear();
            return;
        default:
            return;
        }
    }
};

TEST_CASE("len_ and is_empty count rows in zero-field TSF", "[feature:frame][feature:operator][series:tsf]") {
    const auto source = node<EmptyFrameSource>();
    const auto length = [&](wp<TS<i64>> command) { return operators::len_(source(command)).as<TS<i64>>(); };
    const auto empty = [&](wp<TS<i64>> command) { return operators::is_empty(source(command)).as<TS<bool>>(); };
    constexpr auto commands = std::array<i64, 4>{1, 2, 3, 4};

    CHECK(run_graph(length, commands).equals<i64>({1, 2, 1, 0}));
    CHECK(run_graph(empty, commands).equals<bool>({false, false, false, true}));
}

} // namespace
