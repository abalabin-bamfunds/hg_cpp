#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_exception.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <hg/frame/frame.hpp>
#include <hg/library.hpp>
#include <hg/run_graph.hpp>
#include <hg/scalar/bundle/scalar_type.hpp>
#include <hg/time_series/schema_variable.hpp>
#include <hg/type/time_series_dict_type.hpp>
#include <hg/type/time_series_value_type.hpp>
#include <hg/type/schema_metadata_values.hpp>

#include <optional>

namespace {

using namespace hg;
using namespace hg::frame;
using namespace hg::literals;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::MessageMatches;

template <template <typename, auto...> typename Field> struct DictionaryPayload {
    Field<double> price;
    Field<bool> active;
};

template <template <typename, auto...> typename Field> struct DictionaryTsbPayload {
    Field<TS<double>> price;
    Field<TS<bool>> active;
};

template <template <typename, auto...> typename Field> struct DictionaryPricePayload {
    Field<double> price;
};

template <template <typename, auto...> typename Field> struct DictionaryKeyPayload {
    Field<i64> id;
    Field<double> price;
};

template <template <typename, auto...> typename Field> struct DictionaryAllCellPayload {
    Field<bool> enabled;
    Field<i64> quantity;
    Field<double> price;
    Field<date_t> day;
    Field<date_time_t> timestamp;
    Field<string> label;
    Field<symbol> code;
};

template <template <typename, auto...> typename Field> struct ConvertedFrame {
    Field<i64> id;
    Field<double> price;
    Field<bool> active;

    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

template <template <typename, auto...> typename Field> struct ConvertedTupleKeyFrame {
    Field<i64> account;
    Field<string> venue;
    Field<double> price;

    static SchemaMetadata metadata() { return key_metadata<"account", "venue">(); }
};

template <template <typename, auto...> typename Field> struct ReverseGroupedCell {
    Field<double> value;
};

template <template <typename, auto...> typename Field> struct ReverseGroupedPayload {
    Field<Bundle<ReverseGroupedCell>> group;
};

template <template <typename, auto...> typename Field> struct ReverseGroupedFrame {
    Field<i64> id;
    Field<Bundle<ReverseGroupedCell>> group;

    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

template <template <typename, auto...> typename Field> struct NullableKeyFrame {
    Field<i64> id;
    Field<double> price;

    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

template <template <typename, auto...> typename Field> struct ReverseAllCellFrame {
    Field<i64> id;
    Field<bool> enabled;
    Field<i64> quantity;
    Field<double> price;
    Field<string> label;
    Field<symbol> code;
    Field<date_t> day;
    Field<date_time_t> timestamp;

    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};

template <template <typename, auto...> typename Field> struct ReverseAllCellTsbPayload {
    Field<TS<bool>> enabled;
    Field<TS<i64>> quantity;
    Field<TS<double>> price;
    Field<TS<string>> label;
    Field<TS<symbol>> code;
    Field<TS<date_t>> day;
    Field<TS<date_time_t>> timestamp;
};

template <template <typename, auto...> typename Field>
using RuntimeReversePayload = BundleSchemaVariableDeclaration<"FRAME_RUNTIME_REVERSE_PAYLOAD", Field>;
template <template <typename, auto...> typename Field>
using InferredReversePayload = BundleSchemaVariableDeclaration<"FRAME_INFERRED_REVERSE_PAYLOAD", Field>;
template <template <typename, auto...> typename Field>
using InferredReverseTsbPayload = BundleSchemaVariableDeclaration<"FRAME_INFERRED_REVERSE_TSB_PAYLOAD", Field>;
using InferredReverseKey = ScalarVariable<"FRAME_INFERRED_REVERSE_KEY", Hashable>;
using InferredReverseAccount = ScalarVariable<"FRAME_INFERRED_REVERSE_ACCOUNT", Hashable>;

template <template <typename, auto...> typename Field>
using RuntimeReverseFrame = SchemaVariableDeclaration<"FRAME_RUNTIME_REVERSE_FRAME">;

template <template <typename, auto...> typename Field>
using InferredDictionaryFrame = SchemaVariableDeclaration<"FRAME_INFERRED_DICTIONARY_FRAME">;

template <template <typename, auto...> typename Field>
using InferredLeftDictionaryFrame = SchemaVariableDeclaration<"FRAME_INFERRED_LEFT_DICTIONARY_FRAME">;

template <template <typename, auto...> typename Field>
using InferredRightDictionaryFrame = SchemaVariableDeclaration<"FRAME_INFERRED_RIGHT_DICTIONARY_FRAME">;

template <template <typename, auto...> typename Field>
using InferredDefaultDictionaryFrame = SchemaVariableDeclaration<"FRAME_INFERRED_DEFAULT_DICTIONARY_FRAME">;

template <template <typename, auto...> typename Field>
using InferredTupleDictionaryFrame = SchemaVariableDeclaration<"FRAME_INFERRED_TUPLE_DICTIONARY_FRAME">;

template <template <typename, auto...> typename Field>
using InferredDefaultTupleDictionaryFrame = SchemaVariableDeclaration<"FRAME_INFERRED_DEFAULT_TUPLE_FRAME">;

template <template <typename, auto...> typename Field>
using RuntimeDictionaryFrame = SchemaVariableDeclaration<"FRAME_RUNTIME_DICTIONARY_FRAME">;

TEST_CASE("convert maps dictionary Bundle rows into a keyed frame", "[feature:frame][feature:operator][conversion]") {
    const auto fields = std::array{SchemaField{symbol{"active"}, &cpp_scalar_type<bool>()},
                                   SchemaField{symbol{"id"}, &cpp_scalar_type<i64>()},
                                   SchemaField{symbol{"price"}, &cpp_scalar_type<double>()}};
    const auto &schema = anonymous_schema(fields, key_metadata<"id">());
    const auto &runtime_type = frame_series_type(schema, TimeSeriesGuarantee::ordinary);
    const auto convert = [&](wp<TSD<i64, TS<Bundle<DictionaryPayload>>>> source) {
        return operators::convert[type<operators::CONVERT_RESULT> = runtime_type](source);
    };

    const auto source = input<TSD<i64, TS<Bundle<DictionaryPayload>>>>({
        literal::TimeSeriesLiteral{},
        {{1, {{"price", 10.0}, {"active", true}}}, {2, {{"price", 20.0}, {"active", false}}}},
        {{1, {{"price", 11.0}, {"active", false}}}},
        {{2, literal::INVALID}},
        {{2, {{"price", 21.0}, {"active", true}}}},
        {{1, literal::REMOVE}},
        literal::INVALID,
        literal::TimeSeriesLiteral{},
        {{3, {{"price", 30.0}, {"active", true}}}},
    });

    CHECK(run_graph(convert, source).equals({
        literal::TimeSeriesLiteral{},
        {{{"id", i64{1}}, {"price", 10.0}, {"active", true}},
         {{"id", i64{2}}, {"price", 20.0}, {"active", false}}},
        {{{"id", i64{1}}, {"price", 11.0}, {"active", false}}},
        {{{"id", i64{2}}, {"price", NULL_VALUE}, {"active", NULL_VALUE}}},
        {{{"id", i64{2}}, {"price", 21.0}, {"active", true}}},
        {literal::REMOVE({{"id", i64{1}}})},
        literal::INVALID,
        literal::TimeSeriesLiteral{},
        {{{"id", i64{3}}, {"price", 30.0}, {"active", true}}},
    }));
}

TEST_CASE("convert infers a dictionary frame schema from its payload and key names",
          "[feature:frame][feature:operator][conversion][declaration:generic]") {
    const auto source = input<TSD<i64, TS<Bundle<DictionaryPricePayload>>>>(
        {{{1, {{"price", 10.0}}}}});
    const auto observe = node([](In<TSF<InferredDictionaryFrame>> first, In<TSF<InferredDictionaryFrame>> second,
                                 Out<TS<i64>> output) {
        const auto first_row = first.value_view().value();
        const auto second_row = second.value_view().value();
        output.set(first_row.field("instrument_id").column<i64>().cell(0).value() +
                   second_row.field("instrument_id").column<i64>().cell(0).value());
    });
    const auto graph = [&](wp<TSD<i64, TS<Bundle<DictionaryPricePayload>>>> value) {
        const auto first = operators::convert[type<TSF<InferredDictionaryFrame>>](
            value, "key_names"_n = std::string{"instrument_id"});
        const auto second = operators::convert[type<TSF<InferredDictionaryFrame>>](
            value, "key_names"_n = std::string{"instrument_id"});
        CHECK(&first.type() == &second.type());
        return observe(first, second);
    };

    CHECK(run_graph(graph, source).equals<i64>({2}));
}

TEST_CASE("convert gives an inferred scalar dictionary key its default name",
          "[feature:frame][feature:operator][conversion][declaration:generic]") {
    const auto source = input<TSD<i64, TS<Bundle<DictionaryPricePayload>>>>(
        {{{1, {{"price", 10.0}}}}});
    const auto observe = node([](In<TSF<InferredDefaultDictionaryFrame>> frame, Out<TS<i64>> output) {
        const auto row = frame.value_view().value();
        output.set(row.field("key").column<i64>().cell(0).value());
    });
    const auto graph = [&](wp<TSD<i64, TS<Bundle<DictionaryPricePayload>>>> value) {
        return observe(operators::convert[type<TSF<InferredDefaultDictionaryFrame>>](value));
    };

    CHECK(run_graph(graph, source).equals<i64>({1}));
}

TEST_CASE("convert infers tuple-key names for TSB dictionary rows",
          "[feature:frame][feature:operator][conversion][declaration:generic][shape:composite-key]") {
    const auto source = input<TSD<Tuple<i64, string>, TSB<DictionaryTsbPayload>>>(
        {{{{1, "X"}, {{"price", 10.0}, {"active", true}}}}});
    const auto inspect_named = node([](In<TSF<InferredTupleDictionaryFrame>> frame, Out<TS<bool>> output) {
        const auto row = frame.value_view().value();
        output.set(row.field("account").column<i64>().cell(0).value() == 1 &&
                   row.field("venue").column<string>().cell(0).value() == "X" &&
                   row.field("price").column<double>().cell(0).value() == 10.0);
    });
    const auto named_graph = [&](wp<TSD<Tuple<i64, string>, TSB<DictionaryTsbPayload>>> value) {
        const auto key_names = std::array<std::string_view, 2>{"account", "venue"};
        const auto frame = operators::convert[type<TSF<InferredTupleDictionaryFrame>>](
            value, "key_names"_n = key_names);
        return inspect_named(frame);
    };
    CHECK(run_graph(named_graph, source).equals<bool>({true}));

    const auto inspect_default = node([](In<TSF<InferredDefaultTupleDictionaryFrame>> frame, Out<TS<bool>> output) {
        const auto row = frame.value_view().value();
        output.set(row.field("key_0").column<i64>().cell(0).value() == 1 &&
                   row.field("key_1").column<string>().cell(0).value() == "X");
    });
    const auto default_graph = [&](wp<TSD<Tuple<i64, string>, TSB<DictionaryTsbPayload>>> value) {
        return inspect_default(operators::convert[type<TSF<InferredDefaultTupleDictionaryFrame>>](value));
    };
    CHECK(run_graph(default_graph, source).equals<bool>({true}));
}

TEST_CASE("convert uses distinct key names for the same dictionary source in one graph",
          "[feature:frame][feature:operator][conversion][declaration:generic]") {
    const auto source = input<TSD<i64, TS<Bundle<DictionaryPricePayload>>>>(
        {{{1, {{"price", 10.0}}}}});
    const auto observe = node([](In<TSF<InferredLeftDictionaryFrame>> left,
                                 In<TSF<InferredRightDictionaryFrame>> right, Out<TS<i64>> output) {
        const auto left_row = left.value_view().value();
        const auto right_row = right.value_view().value();
        output.set(left_row.field("left_id").column<i64>().cell(0).value() +
                   right_row.field("right_id").column<i64>().cell(0).value());
    });
    const auto graph = [&](wp<TSD<i64, TS<Bundle<DictionaryPricePayload>>>> value) {
        const auto left = operators::convert[type<TSF<InferredLeftDictionaryFrame>>](
            value, "key_names"_n = "left_id");
        const auto right = operators::convert[type<TSF<InferredLeftDictionaryFrame>>](
            value, "key_names"_n = "right_id");
        return observe(left, right);
    };

    CHECK(run_graph(graph, source).equals<i64>({2}));
}

TEST_CASE("convert maps dictionary TSB rows into a keyed frame", "[feature:frame][feature:operator][conversion]") {
    const auto fields = std::array{SchemaField{symbol{"active"}, &cpp_scalar_type<bool>()},
                                  SchemaField{symbol{"id"}, &cpp_scalar_type<i64>()},
                                  SchemaField{symbol{"price"}, &cpp_scalar_type<double>()}};
    const auto &schema = anonymous_schema(fields, key_metadata<"id">());
    const auto &runtime_type = frame_series_type(schema, TimeSeriesGuarantee::ordinary);
    const auto convert = [&](wp<TSD<i64, TSB<DictionaryTsbPayload>>> source) {
        return operators::convert[type<operators::CONVERT_RESULT> = runtime_type](
            source, "key_names"_n = std::string{"id"});
    };

    const auto source = input<TSD<i64, TSB<DictionaryTsbPayload>>>({
        literal::TimeSeriesLiteral{},
        {{1, {{"price", 10.0}, {"active", true}}}, {2, {{"price", 20.0}, {"active", false}}}},
        {{1, {{"price", 11.0}}}},
        {{2, literal::REMOVE}},
    });

    CHECK(run_graph(convert, source).equals({
        literal::TimeSeriesLiteral{},
        {{{"id", i64{1}}, {"price", 10.0}, {"active", true}},
         {{"id", i64{2}}, {"price", 20.0}, {"active", false}}},
        {{{"id", i64{1}}, {"price", 11.0}}},
        {literal::REMOVE({{"id", i64{2}}})},
    }));
}

TEST_CASE("convert infers a frame schema from a runtime dictionary payload schema",
          "[feature:frame][feature:operator][conversion][declaration:runtime]") {
    const auto payload_fields = std::array{SchemaField{symbol{"price"}, &cpp_scalar_type<double>()}};
    const auto &payload_schema = anonymous_schema(payload_fields);
    const auto &payload_type = hierarchical_scalar_type(payload_schema);
    const auto &payload_series = time_series_value_type(payload_type, TimeSeriesGuarantee::ordinary);
    const auto &dictionary_type = time_series_dictionary_type(cpp_scalar_type<i64>(), payload_series,
                                                              TimeSeriesGuarantee::ordinary);
    const auto source = input(dictionary_type, {{{1, {{"price", 12.5}}}}});
    const auto observe = node([](In<TSF<RuntimeDictionaryFrame>> frame, Out<TS<double>> output) {
        const auto row = frame.value_view().value();
        output.set(row.field("instrument").column<i64>().cell(0).value() +
                   row.field("price").column<double>().cell(0).value());
    });
    const auto graph = [&](wp<TSD<i64, TS<Bundle<RuntimeReversePayload>>>> value) {
        const auto converted = operators::convert[type<TSF<RuntimeDictionaryFrame>>](
            value, "key_names"_n = std::string{"instrument"});
        return observe(converted);
    };

    CHECK(run_graph(graph, source).equals<double>({13.5}));
}

TEST_CASE("convert maps tuple dictionary keys to ordered frame key columns",
          "[feature:frame][feature:operator][conversion][shape:composite-key]") {
    const auto fields = std::array{SchemaField{symbol{"active"}, &cpp_scalar_type<bool>()},
                                  SchemaField{symbol{"id"}, &cpp_scalar_type<i64>()},
                                  SchemaField{symbol{"price"}, &cpp_scalar_type<double>()},
                                  SchemaField{symbol{"venue"}, &cpp_scalar_type<string>()}};
    const auto &schema = anonymous_schema(fields, key_metadata<"id", "venue">());
    const auto &runtime_type = frame_series_type(schema, TimeSeriesGuarantee::ordinary);
    const auto key_names = std::array<std::string_view, 2>{"id", "venue"};
    const auto convert = [&](wp<TSD<Tuple<i64, string>, TS<Bundle<DictionaryPayload>>>> source) {
        return operators::convert[type<operators::CONVERT_RESULT> = runtime_type](
            source, "key_names"_n = key_names);
    };

    const auto source = input<TSD<Tuple<i64, string>, TS<Bundle<DictionaryPayload>>>>({
        {{{1, "X"}, {{"price", 10.0}, {"active", true}}}, {{2, "Y"}, {{"price", 20.0}, {"active", false}}}},
        {{{1, "X"}, {{"price", 11.0}, {"active", false}}}},
    });

    CHECK(run_graph(convert, source).equals({
        {{{"id", i64{1}}, {"venue", "X"}, {"price", 10.0}, {"active", true}},
         {{"id", i64{2}}, {"venue", "Y"}, {"price", 20.0}, {"active", false}}},
        {{{"id", i64{1}}, {"venue", "X"}, {"price", 11.0}, {"active", false}}},
    }));
}

TEST_CASE("convert supports every frame cell type in dictionary Bundle rows",
          "[feature:frame][feature:operator][conversion][scalar:all-frame-cells]") {
    const auto fields = std::array{SchemaField{symbol{"code"}, &cpp_scalar_type<symbol>()},
                                  SchemaField{symbol{"day"}, &cpp_scalar_type<date_t>()},
                                  SchemaField{symbol{"enabled"}, &cpp_scalar_type<bool>()},
                                  SchemaField{symbol{"id"}, &cpp_scalar_type<i64>()},
                                  SchemaField{symbol{"label"}, &cpp_scalar_type<string>()},
                                  SchemaField{symbol{"price"}, &cpp_scalar_type<double>()},
                                  SchemaField{symbol{"quantity"}, &cpp_scalar_type<i64>()},
                                  SchemaField{symbol{"timestamp"}, &cpp_scalar_type<date_time_t>()}};
    const auto &schema = anonymous_schema(fields, key_metadata<"id">());
    const auto &runtime_type = frame_series_type(schema, TimeSeriesGuarantee::ordinary);
    const auto convert = [&](wp<TSD<i64, TS<Bundle<DictionaryAllCellPayload>>>> source) {
        return operators::convert[type<operators::CONVERT_RESULT> = runtime_type](source);
    };
    const auto day = date_t{} + std::chrono::days{12};
    const auto timestamp = date_time_t{std::chrono::microseconds{123}};

    const auto source = input<TSD<i64, TS<Bundle<DictionaryAllCellPayload>>>>(
        {{{1, {{"enabled", true}, {"quantity", i64{7}}, {"price", 1.25}, {"day", day},
              {"timestamp", timestamp}, {"label", "sample"}, {"code", symbol{"ABC"}}}}}});

    CHECK(run_graph(convert, source).equals({
        {{{"id", i64{1}}, {"enabled", true}, {"quantity", i64{7}}, {"price", 1.25}, {"day", day},
          {"timestamp", timestamp}, {"label", "sample"}, {"code", symbol{"ABC"}}}},
    }));
}

TEST_CASE("convert removes previous dictionary IDs before applying sampled remappings",
          "[feature:frame][feature:operator][conversion][feature:reference][transition:remapping]") {
    const auto fields = std::array{SchemaField{symbol{"active"}, &cpp_scalar_type<bool>()},
                                   SchemaField{symbol{"id"}, &cpp_scalar_type<i64>()},
                                   SchemaField{symbol{"price"}, &cpp_scalar_type<double>()}};
    const auto &schema = anonymous_schema(fields, key_metadata<"id">());
    const auto &runtime_type = frame_series_type(schema, TimeSeriesGuarantee::ordinary);
    const auto select = node([](In<TS<bool>> select_second,
                                In<REF<TSD<i64, TS<Bundle<DictionaryPayload>>>>> first,
                                In<REF<TSD<i64, TS<Bundle<DictionaryPayload>>>>> second,
                                Out<REF<TSD<i64, TS<Bundle<DictionaryPayload>>>>> output) {
        output.copy(*select_second ? second : first);
    });
    const auto convert = [&](wp<TS<bool>> select_second, wp<TSD<i64, TS<Bundle<DictionaryPayload>>>> first,
                             wp<TSD<i64, TS<Bundle<DictionaryPayload>>>> second) {
        const auto selected = select(select_second, first, second);
        return operators::convert[type<operators::CONVERT_RESULT> = runtime_type](selected);
    };

    const auto first = input<TSD<i64, TS<Bundle<DictionaryPayload>>>>({
        {{1, {{"price", 10.0}, {"active", true}}}, {2, {{"price", 20.0}, {"active", false}}}},
        literal::SKIP,
    });
    const auto second = input<TSD<i64, TS<Bundle<DictionaryPayload>>>>({
        {{2, {{"price", 200.0}, {"active", true}}}},
        literal::SKIP,
    });

    CHECK(run_graph(convert, std::array{false, true}, first, second).equals({
        {{{"id", i64{1}}, {"price", 10.0}, {"active", true}},
         {{"id", i64{2}}, {"price", 20.0}, {"active", false}}},
        {literal::REMOVE({{"id", i64{1}}}),
         {{"id", i64{2}}, {"price", 200.0}, {"active", true}}},
    }));
}

TEST_CASE("convert stages sampled ID swaps before updating frame rows",
          "[feature:frame][feature:operator][conversion][feature:reference][transition:remapping]") {
    const auto fields = std::array{SchemaField{symbol{"active"}, &cpp_scalar_type<bool>()},
                                   SchemaField{symbol{"id"}, &cpp_scalar_type<i64>()},
                                   SchemaField{symbol{"price"}, &cpp_scalar_type<double>()}};
    const auto &schema = anonymous_schema(fields, key_metadata<"id">());
    const auto &runtime_type = frame_series_type(schema, TimeSeriesGuarantee::ordinary);
    const auto select = node([](In<TS<bool>> select_second,
                                In<REF<TSD<i64, TS<Bundle<DictionaryPayload>>>>> first,
                                In<REF<TSD<i64, TS<Bundle<DictionaryPayload>>>>> second,
                                Out<REF<TSD<i64, TS<Bundle<DictionaryPayload>>>>> output) {
        output.copy(*select_second ? second : first);
    });
    const auto convert = [&](wp<TS<bool>> select_second, wp<TSD<i64, TS<Bundle<DictionaryPayload>>>> first,
                             wp<TSD<i64, TS<Bundle<DictionaryPayload>>>> second) {
        const auto selected = select(select_second, first, second);
        return operators::convert[type<operators::CONVERT_RESULT> = runtime_type](selected);
    };

    const auto first = input<TSD<i64, TS<Bundle<DictionaryPayload>>>>({
        {{1, {{"price", 10.0}, {"active", true}}}, {2, {{"price", 20.0}, {"active", false}}}},
        literal::SKIP,
    });
    const auto second = input<TSD<i64, TS<Bundle<DictionaryPayload>>>>({
        {{2, {{"price", 200.0}, {"active", true}}}, {1, {{"price", 100.0}, {"active", false}}}},
        literal::SKIP,
    });

    CHECK(run_graph(convert, std::array{false, true}, first, second).equals({
        {{{"id", i64{1}}, {"price", 10.0}, {"active", true}},
         {{"id", i64{2}}, {"price", 20.0}, {"active", false}}},
        {{{"id", i64{1}}, {"price", 100.0}, {"active", false}},
         {{"id", i64{2}}, {"price", 200.0}, {"active", true}}},
    }));
}

TEST_CASE("convert maps keyed frames into dictionary Bundle rows",
          "[feature:frame][feature:operator][conversion][frame-to-dictionary]") {
    const auto convert = [](wp<TSF<ConvertedFrame>> source) {
        return operators::convert[type<TSD<i64, TS<Bundle<DictionaryPayload>>>>](source);
    };
    const auto source = input<TSF<ConvertedFrame>>({
        literal::TimeSeriesLiteral{},
        {{{"id", i64{1}}, {"price", 10.0}, {"active", true}},
         {{"id", i64{2}}, {"price", 20.0}, {"active", false}}},
        {{{"id", i64{1}}, {"price", 11.0}, {"active", false}}},
        {{{"id", i64{2}}, {"price", NULL_VALUE}}},
        {literal::REMOVE({{"id", i64{1}}})},
        literal::INVALID,
        literal::TimeSeriesLiteral{},
        {{{"id", i64{3}}, {"price", 30.0}, {"active", true}}},
    });

    const auto result = run_graph(convert, source);
    CHECK(result.equals({
        literal::TimeSeriesLiteral{},
        {{1, {{"price", 10.0}, {"active", true}}}, {2, {{"price", 20.0}, {"active", false}}}},
        {{1, {{"price", 11.0}, {"active", false}}}},
        {{2, literal::INVALID}},
        {{1, literal::REMOVE}},
        literal::INVALID,
        literal::TimeSeriesLiteral{},
        {{3, {{"price", 30.0}, {"active", true}}}},
    }));
}

TEST_CASE("convert maps keyed frames into dictionary TSB rows",
          "[feature:frame][feature:operator][conversion][frame-to-dictionary]") {
    const auto convert = [](wp<TSF<ConvertedFrame>> source) {
        return operators::convert[type<TSD<i64, TSB<DictionaryTsbPayload>>>](source);
    };
    const auto source = input<TSF<ConvertedFrame>>({
        {{{"id", i64{1}}, {"price", 10.0}, {"active", true}},
         {{"id", i64{2}}, {"price", 20.0}, {"active", false}}},
        {{{"id", i64{1}}, {"price", NULL_VALUE}}},
        {literal::REMOVE({{"id", i64{2}}})},
        literal::INVALID,
        {{{"id", i64{3}}, {"price", 30.0}, {"active", true}}},
    });

    const auto result = run_graph(convert, source);
    CHECK(result.equals({
        {{1, {{"price", 10.0}, {"active", true}}}, {2, {{"price", 20.0}, {"active", false}}}},
        {{1, {{"price", literal::INVALID}}}},
        {{2, literal::REMOVE}},
        literal::INVALID,
        {{3, {{"price", 30.0}, {"active", true}}}},
    }));
}

TEST_CASE("convert infers dictionary Bundle and TSB schemas from frame keys and columns",
          "[feature:frame][feature:operator][conversion][frame-to-dictionary][declaration:partially-generic]") {
    const auto bundle_graph = [](wp<TSF<ConvertedFrame>> source) {
        const auto converted = operators::convert[
            type<TSD<InferredReverseKey, TS<Bundle<InferredReversePayload>>>>](source);
        const auto &dictionary = static_cast<const TimeSeriesDictionaryType &>(converted.type());
        const auto &bundle = static_cast<const HierarchicalScalarType &>(
            static_cast<const TimeSeriesValueType &>(dictionary.value_type()).value_type());
        const auto &schema = static_cast<const Schema &>(bundle.schema_type());
        CHECK(&dictionary.key_type() == &cpp_scalar_type<i64>());
        CHECK(schema.field_count() == 2);
        CHECK(schema.field(0).name == symbol{"price"});
        CHECK(schema.field(0).type == &cpp_scalar_type<double>());
        CHECK(schema.field(0).optional);
        CHECK(schema.field(1).name == symbol{"active"});
        CHECK(schema.field(1).type == &cpp_scalar_type<bool>());
        CHECK(schema.field(1).optional);
        CHECK(schema.metadata().find("hg.frame.key") == nullptr);
        return converted;
    };
    const auto source = input<TSF<ConvertedFrame>>({
        {{{"id", i64{1}}, {"price", 10.0}, {"active", true}}},
        {{{"id", i64{1}}, {"price", NULL_VALUE}}},
    });
    CHECK(run_graph(bundle_graph, source).equals({
        {{1, {{"price", 10.0}, {"active", true}}}},
        {{1, {{"active", true}}}},
    }));

    const auto tsb_graph = [](wp<TSF<ConvertedTupleKeyFrame>> source) {
        const auto converted = operators::convert[
            type<TSD<InferredReverseKey, TSB<InferredReverseTsbPayload>>>](source);
        const auto &dictionary = static_cast<const TimeSeriesDictionaryType &>(converted.type());
        const auto &bundle = static_cast<const TimeSeriesBundleType &>(dictionary.value_type());
        const auto &schema = static_cast<const Schema &>(bundle.schema_type());
        const auto &tuple = static_cast<const TupleScalarType &>(dictionary.key_type());
        CHECK(tuple.size() == 2);
        CHECK(&tuple.item_type(0) == &cpp_scalar_type<i64>());
        CHECK(&tuple.item_type(1) == &cpp_scalar_type<string>());
        CHECK(schema.field_count() == 1);
        CHECK(schema.field(0).name == symbol{"price"});
        CHECK(schema.field(0).type == &TS<double>::type());
        CHECK_FALSE(schema.field(0).optional);
        return converted;
    };
    const auto tuple_source = input<TSF<ConvertedTupleKeyFrame>>({
        {{{"account", i64{1}}, {"venue", "X"}, {"price", 10.0}}},
    });
    CHECK(run_graph(tsb_graph, tuple_source).equals({
        {{{1, "X"}, {{"price", 10.0}}}},
    }));
}

TEST_CASE("convert infers dictionary key and payload schemas independently",
          "[feature:frame][feature:operator][conversion][frame-to-dictionary][declaration:partially-generic]") {
    const auto source = input<TSF<ConvertedFrame>>({
        {{{"id", i64{1}}, {"price", 10.0}, {"active", true}}},
    });
    const auto infer_key = [](wp<TSF<ConvertedFrame>> value) {
        const auto converted = operators::convert[
            type<TSD<InferredReverseKey, TS<Bundle<DictionaryPayload>>>>](value);
        const auto &dictionary = static_cast<const TimeSeriesDictionaryType &>(converted.type());
        CHECK(&dictionary.key_type() == &cpp_scalar_type<i64>());
        return operators::len_(converted).as<TS<i64>>();
    };
    CHECK(run_graph(infer_key, source).equals<i64>({1}));

    const auto infer_payload = [](wp<TSF<ConvertedFrame>> value) {
        const auto converted = operators::convert[
            type<TSD<i64, TS<Bundle<InferredReversePayload>>>>](value);
        const auto &dictionary = static_cast<const TimeSeriesDictionaryType &>(converted.type());
        const auto &bundle = static_cast<const HierarchicalScalarType &>(
            static_cast<const TimeSeriesValueType &>(dictionary.value_type()).value_type());
        const auto &schema = static_cast<const Schema &>(bundle.schema_type());
        CHECK(schema.field_count() == 2);
        CHECK(schema.field(0).name == symbol{"price"});
        CHECK(schema.field(1).name == symbol{"active"});
        return operators::len_(converted).as<TS<i64>>();
    };
    CHECK(run_graph(infer_payload, source).equals<i64>({1}));
}

TEST_CASE("convert preserves an explicitly requested one-field tuple key",
          "[feature:frame][feature:operator][conversion][frame-to-dictionary][shape:tuple]") {
    const auto convert = [](wp<TSF<ConvertedFrame>> source) {
        return operators::convert[type<TSD<Tuple<i64>, TS<Bundle<DictionaryPayload>>>>](source);
    };
    const auto source = input<TSF<ConvertedFrame>>({
        {{{"id", i64{1}}, {"price", 10.0}, {"active", true}}},
    });
    CHECK(run_graph(convert, source).equals({
        {{{1}, {{"price", 10.0}, {"active", true}}}},
    }));
}

TEST_CASE("convert rejects grouped frame columns when building a dictionary",
          "[feature:frame][feature:operator][conversion][frame-to-dictionary][schema:grouped]") {
    const auto convert = [](wp<TSF<ReverseGroupedFrame>> source) {
        return operators::convert[type<TSD<i64, TS<Bundle<ReverseGroupedPayload>>>>](source);
    };
    const auto source = input<TSF<ReverseGroupedFrame>>({});
    CHECK_THROWS_MATCHES(run_graph(convert, source), WiringError,
                         MessageMatches(ContainsSubstring("only flat scalar columns")));
}

TEST_CASE("convert rejects unkeyed frames when building a dictionary",
          "[feature:frame][feature:operator][conversion][frame-to-dictionary][schema:unkeyed]") {
    const auto convert = [](wp<TSF<DictionaryPayload>> source) {
        return operators::convert[type<TSD<i64, TS<Bundle<DictionaryPayload>>>>](source);
    };
    const auto source = input<TSF<DictionaryPayload>>({});
    CHECK_THROWS_MATCHES(run_graph(convert, source), WiringError,
                         MessageMatches(ContainsSubstring("requires a keyed source schema")));
}

TEST_CASE("convert rejects a requested tuple key with incompatible components",
          "[feature:frame][feature:operator][conversion][frame-to-dictionary][shape:tuple]") {
    const auto convert = [](wp<TSF<ConvertedFrame>> source) {
        return operators::convert[type<TSD<Tuple<string>, TS<Bundle<DictionaryPayload>>>>](source);
    };
    const auto source = input<TSF<ConvertedFrame>>({
        {{{"id", i64{1}}, {"price", 10.0}, {"active", true}}},
    });
    CHECK_THROWS_MATCHES(run_graph(convert, source), std::exception,
                         MessageMatches(ContainsSubstring("does not satisfy its resolved output type")));
}

TEST_CASE("convert uses actual runtime frame schemas for inferred dictionary payloads",
          "[feature:frame][feature:operator][conversion][frame-to-dictionary][declaration:runtime]") {
    const auto marker = ScalarValue<i64>{42};
    const auto frame_metadata = key_metadata<"account", "venue">().copy_with(
        make_schema_metadata({schema_metadata_entry("frame.marker", marker)}));
    const auto frame_fields = std::array{SchemaField{symbol{"venue"}, &cpp_scalar_type<string>()},
                                         SchemaField{symbol{"price"}, &cpp_scalar_type<double>()},
                                         SchemaField{symbol{"label"}, &cpp_scalar_type<string>()},
                                         SchemaField{symbol{"account"}, &cpp_scalar_type<i64>()}};
    const auto &frame_schema = anonymous_schema(frame_fields, frame_metadata);
    const auto &frame_runtime_type = frame_series_type(frame_schema, TimeSeriesGuarantee::ordinary);
    const auto source = input(frame_runtime_type,
                              {{{{"venue", "X"}, {"price", 1.25}, {"label", "first"}, {"account", i64{1}}}},
                               {{{"venue", "X"}, {"price", NULL_VALUE}, {"account", i64{1}}}}});
    const auto graph = [](wp<TSF<RuntimeReverseFrame>> value) {
        const auto converted = operators::convert[
            type<TSD<InferredReverseKey, TS<Bundle<InferredReversePayload>>>>](value);
        const auto &dictionary = static_cast<const TimeSeriesDictionaryType &>(converted.type());
        const auto &bundle = static_cast<const HierarchicalScalarType &>(
            static_cast<const TimeSeriesValueType &>(dictionary.value_type()).value_type());
        const auto &schema = static_cast<const Schema &>(bundle.schema_type());
        const auto &tuple = static_cast<const TupleScalarType &>(dictionary.key_type());
        CHECK(tuple.size() == 2);
        CHECK(&tuple.item_type(0) == &cpp_scalar_type<i64>());
        CHECK(&tuple.item_type(1) == &cpp_scalar_type<string>());
        CHECK(schema.field_count() == 2);
        CHECK(schema.field(0).name == symbol{"price"});
        CHECK(schema.field(1).name == symbol{"label"});
        CHECK(schema.metadata().find("hg.frame.key") == nullptr);
        const auto *result_marker = schema.metadata().find("frame.marker");
        REQUIRE(result_marker != nullptr);
        CHECK(Scalar<i64>::from(result_marker->runtime_type(), result_marker->data()).value() == 42);
        return converted;
    };
    CHECK(run_graph(graph, source).equals({
        {{{1, "X"}, {{"price", 1.25}, {"label", "first"}}}},
        {{{1, "X"}, {{"label", "first"}}}},
    }));

    const auto partial_tuple_key_graph = [](wp<TSF<RuntimeReverseFrame>> value) {
        const auto converted = operators::convert[
            type<TSD<Tuple<InferredReverseAccount, string>, TS<Bundle<InferredReversePayload>>>>](value);
        const auto &dictionary = static_cast<const TimeSeriesDictionaryType &>(converted.type());
        const auto &tuple = static_cast<const TupleScalarType &>(dictionary.key_type());
        CHECK(tuple.size() == 2);
        CHECK(&tuple.item_type(0) == &cpp_scalar_type<i64>());
        CHECK(&tuple.item_type(1) == &cpp_scalar_type<string>());
        return converted;
    };
    CHECK(run_graph(partial_tuple_key_graph, source).equals({
        {{{1, "X"}, {{"price", 1.25}, {"label", "first"}}}},
        {{{1, "X"}, {{"label", "first"}}}},
    }));
}

TEST_CASE("convert maps every frame cell type into dictionary Bundle rows",
          "[feature:frame][feature:operator][conversion][frame-to-dictionary][scalar:all-frame-cells]") {
    const auto convert = [](wp<TSF<ReverseAllCellFrame>> source) {
        return operators::convert[type<TSD<i64, TS<Bundle<DictionaryAllCellPayload>>>>](source);
    };
    const auto first_day = date_t{} + std::chrono::days{12};
    const auto second_day = date_t{} + std::chrono::days{13};
    const auto first_timestamp = date_time_t{std::chrono::microseconds{123}};
    const auto second_timestamp = date_time_t{std::chrono::microseconds{456}};
    const auto source = input<TSF<ReverseAllCellFrame>>({
        {{{"id", i64{1}}, {"enabled", true}, {"quantity", i64{7}}, {"price", 1.25},
          {"label", "first"}, {"code", symbol{"A"}}, {"day", first_day}, {"timestamp", first_timestamp}}},
        {{{"id", i64{1}}, {"enabled", false}, {"quantity", i64{8}}, {"price", 2.5},
          {"label", "second"}, {"code", symbol{"B"}}, {"day", second_day}, {"timestamp", second_timestamp}}},
        {{{"id", i64{1}}, {"price", NULL_VALUE}}},
        {{{"id", i64{1}}, {"price", 3.75}}},
    });

    CHECK(run_graph(convert, source).equals({
        {{1, {{"enabled", true}, {"quantity", i64{7}}, {"price", 1.25}, {"label", "first"},
              {"code", symbol{"A"}}, {"day", first_day}, {"timestamp", first_timestamp}}}},
        {{1, {{"enabled", false}, {"quantity", i64{8}}, {"price", 2.5}, {"label", "second"},
              {"code", symbol{"B"}}, {"day", second_day}, {"timestamp", second_timestamp}}}},
        {{1, literal::INVALID}},
        {{1, {{"enabled", false}, {"quantity", i64{8}}, {"price", 3.75}, {"label", "second"},
              {"code", symbol{"B"}}, {"day", second_day}, {"timestamp", second_timestamp}}}},
    }));
}

TEST_CASE("convert maps every frame cell type and null updates into dictionary TSB rows",
          "[feature:frame][feature:operator][conversion][frame-to-dictionary][scalar:all-frame-cells]") {
    const auto convert = [](wp<TSF<ReverseAllCellFrame>> source) {
        return operators::convert[type<TSD<i64, TSB<ReverseAllCellTsbPayload>>>](source);
    };
    const auto first_day = date_t{} + std::chrono::days{12};
    const auto second_day = date_t{} + std::chrono::days{13};
    const auto first_timestamp = date_time_t{std::chrono::microseconds{123}};
    const auto second_timestamp = date_time_t{std::chrono::microseconds{456}};
    const auto source = input<TSF<ReverseAllCellFrame>>({
        {{{"id", i64{1}}, {"enabled", true}, {"quantity", i64{7}}, {"price", 1.25},
          {"label", "first"}, {"code", symbol{"A"}}, {"day", first_day}, {"timestamp", first_timestamp}}},
        {{{"id", i64{1}}, {"enabled", false}, {"quantity", i64{8}}, {"price", 2.5},
          {"label", "second"}, {"code", symbol{"B"}}, {"day", second_day}, {"timestamp", second_timestamp}}},
        {{{"id", i64{1}}, {"price", NULL_VALUE}, {"label", NULL_VALUE}, {"day", NULL_VALUE}}},
        {{{"id", i64{1}}, {"price", 3.75}}},
    });

    CHECK(run_graph(convert, source).equals({
        {{1, {{"enabled", true}, {"quantity", i64{7}}, {"price", 1.25}, {"label", "first"},
              {"code", symbol{"A"}}, {"day", first_day}, {"timestamp", first_timestamp}}}},
        {{1, {{"enabled", false}, {"quantity", i64{8}}, {"price", 2.5}, {"label", "second"},
              {"code", symbol{"B"}}, {"day", second_day}, {"timestamp", second_timestamp}}}},
        {{1, {{"price", literal::INVALID}, {"label", literal::INVALID}, {"day", literal::INVALID}}}},
        {{1, {{"price", 3.75}}}},
    }));
}

TEST_CASE("convert uses a runtime payload schema for frame to dictionary conversion",
          "[feature:frame][feature:operator][conversion][frame-to-dictionary][declaration:runtime]") {
    const auto frame_fields = std::array{SchemaField{symbol{"id"}, &cpp_scalar_type<i64>()},
                                         SchemaField{symbol{"price"}, &cpp_scalar_type<double>()}};
    const auto &frame_schema = anonymous_schema(frame_fields, key_metadata<"id">());
    const auto &frame_runtime_type = frame_series_type(frame_schema, TimeSeriesGuarantee::ordinary);
    const auto payload_fields = std::array{SchemaField{symbol{"price"}, &cpp_scalar_type<double>()}};
    const auto &payload_schema = anonymous_schema(payload_fields);
    const auto &payload_type = hierarchical_scalar_type(payload_schema);
    const auto &payload_series_type = time_series_value_type(payload_type, TimeSeriesGuarantee::ordinary);
    const auto &dictionary_runtime_type = time_series_dictionary_type(
        cpp_scalar_type<i64>(), payload_series_type, TimeSeriesGuarantee::ordinary);

    const auto source = input(frame_runtime_type,
                              {{{{"id", i64{1}}, {"price", 1.25}}},
                               {{{"id", i64{1}}, {"price", NULL_VALUE}}},
                               {{{"id", i64{1}}, {"price", 2.5}}}});
    const auto observe = node([](In<TSD<i64, TS<Bundle<RuntimeReversePayload>>>> input, Out<TS<double>> output) {
        const auto id = input.next_item_id(0);
        if (id == util::occupancy_index::npos) {
            output.invalidate();
            return;
        }

        const auto item = input.item_at(id);
        if (!item.valid()) {
            output.invalidate();
            return;
        }

        output.set(scalar_cast<double>(item.value()[0]).value());
    });
    const auto graph = [&](wp<TSF<RuntimeReverseFrame>> value) {
        const auto converted = operators::convert[type<operators::CONVERT_RESULT> = dictionary_runtime_type](value);
        return observe(converted);
    };

    CHECK(run_graph(graph, source).equals<double>({1.25, std::nullopt, 2.5}));
}

TEST_CASE("convert maps ordered composite frame keys into tuple dictionary keys",
          "[feature:frame][feature:operator][conversion][frame-to-dictionary][shape:composite-key]") {
    const auto convert = [](wp<TSF<ConvertedTupleKeyFrame>> source) {
        return operators::convert[type<TSD<Tuple<i64, string>, TS<Bundle<DictionaryPricePayload>>>>](source);
    };
    const auto source = input<TSF<ConvertedTupleKeyFrame>>({
        {{{"account", i64{1}}, {"venue", "X"}, {"price", 10.0}},
         {{"account", i64{2}}, {"venue", "Y"}, {"price", 20.0}}},
        {{{"account", i64{1}}, {"venue", "X"}, {"price", 11.0}}},
        {literal::REMOVE({{"account", i64{2}}, {"venue", "Y"}})},
    });

    const auto result = run_graph(convert, source);
    CHECK(result.equals({
        {{{1, "X"}, {{"price", 10.0}}}, {{2, "Y"}, {{"price", 20.0}}}},
        {{{1, "X"}, {{"price", 11.0}}}},
        {{{2, "Y"}, literal::REMOVE}},
    }));
}

TEST_CASE("convert updates keyed dictionary rows after frame row ID remapping",
          "[feature:frame][feature:operator][conversion][frame-to-dictionary][transition:remapping]") {
    const auto select = node([](In<TS<bool>> select_second, In<REF<TSF<ConvertedFrame>>> first,
                                In<REF<TSF<ConvertedFrame>>> second, Out<REF<TSF<ConvertedFrame>>> output) {
        output.copy(*select_second ? second : first);
    });
    const auto convert = [&](wp<TS<bool>> select_second, wp<TSF<ConvertedFrame>> first,
                             wp<TSF<ConvertedFrame>> second) {
        const auto selected = select(select_second, first, second);
        return operators::convert[type<TSD<i64, TS<Bundle<DictionaryPayload>>>>](selected);
    };
    const auto first = input<TSF<ConvertedFrame>>({
        {{{"id", i64{1}}, {"price", 10.0}, {"active", true}},
         {{"id", i64{2}}, {"price", 20.0}, {"active", false}}},
        literal::SKIP,
    });
    const auto second = input<TSF<ConvertedFrame>>({
        {{{"id", i64{2}}, {"price", 200.0}, {"active", true}},
         {{"id", i64{1}}, {"price", 100.0}, {"active", false}}},
        literal::SKIP,
    });

    const auto result = run_graph(convert, std::array{false, true}, first, second);
    CHECK(result.equals({
        {{1, {{"price", 10.0}, {"active", true}}}, {2, {{"price", 20.0}, {"active", false}}}},
        {{1, {{"price", 100.0}, {"active", false}}}, {2, {{"price", 200.0}, {"active", true}}}},
    }));
}

TEST_CASE("convert rejects null frame keys only when creating dictionary keys",
          "[feature:frame][feature:operator][conversion][frame-to-dictionary][transition:null]") {
    const auto source = input<TSF<NullableKeyFrame>>({{{{"id", NULL_VALUE}, {"price", 10.0}}}});
    const auto identity = [](wp<TSF<NullableKeyFrame>> value) { return value; };
    CHECK(run_graph(identity, source).equals({{{{"id", NULL_VALUE}, {"price", 10.0}}}}));

    const auto convert = [](wp<TSF<NullableKeyFrame>> value) {
        return operators::convert[type<TSD<i64, TS<Bundle<DictionaryPricePayload>>>>](value);
    };
    CHECK_THROWS_MATCHES(run_graph(convert, source), std::invalid_argument,
                         MessageMatches(ContainsSubstring("frame conversion cannot use a null key")));
}

TEST_CASE("convert rejects incompatible dictionary payload and frame key mappings during wiring",
          "[feature:frame][feature:operator][conversion][wiring]") {
    const auto source = input<TSD<i64, TS<Bundle<DictionaryPayload>>>>({literal::TimeSeriesLiteral{}});
    const auto key_payload = input<TSD<i64, TS<Bundle<DictionaryKeyPayload>>>>({literal::TimeSeriesLiteral{}});
    const auto floating_key = input<TSD<double, TS<Bundle<DictionaryPayload>>>>(
        {{{1.0, {{"price", 10.0}}}}});

    const auto unsupported_inferred_key = [](wp<TSD<double, TS<Bundle<DictionaryPayload>>>> value) {
        return operators::convert[type<TSF<InferredDictionaryFrame>>](value);
    };
    CHECK_THROWS_MATCHES(run_graph(unsupported_inferred_key, floating_key), std::exception,
                         MessageMatches(ContainsSubstring(
                             "frame key columns must have i64, date_t, date_time_t, string, or symbol cell types")));

    const auto payload_maps_to_key = [&] {
        const auto fields = std::array{SchemaField{symbol{"id"}, &cpp_scalar_type<i64>()},
                                       SchemaField{symbol{"price"}, &cpp_scalar_type<double>()},
                                       SchemaField{symbol{"extra"}, &cpp_scalar_type<i64>()}};
        const auto &schema = anonymous_schema(fields, key_metadata<"id">());
        const auto &runtime_type = frame_series_type(schema, TimeSeriesGuarantee::ordinary);
        const auto convert = [&](wp<TSD<i64, TS<Bundle<DictionaryKeyPayload>>>> value) {
            return operators::convert[type<operators::CONVERT_RESULT> = runtime_type](value);
        };
        run_graph(convert, key_payload);
    };
    CHECK_THROWS_MATCHES(payload_maps_to_key(), WiringError,
                         MessageMatches(ContainsSubstring("dictionary payload fields cannot map to frame key columns")));

    const auto key_type_mismatch = [&] {
        const auto fields = std::array{SchemaField{symbol{"id"}, &cpp_scalar_type<string>()},
                                       SchemaField{symbol{"price"}, &cpp_scalar_type<double>()},
                                       SchemaField{symbol{"active"}, &cpp_scalar_type<bool>()}};
        const auto &schema = anonymous_schema(fields, key_metadata<"id">());
        const auto &runtime_type = frame_series_type(schema, TimeSeriesGuarantee::ordinary);
        const auto convert = [&](wp<TSD<i64, TS<Bundle<DictionaryPayload>>>> value) {
            return operators::convert[type<operators::CONVERT_RESULT> = runtime_type](value);
        };
        run_graph(convert, source);
    };
    CHECK_THROWS_MATCHES(key_type_mismatch(), WiringError,
                         MessageMatches(ContainsSubstring("frame key column does not match the corresponding TSD key item")));

    const auto tuple_source = input<TSD<Tuple<i64, string>, TS<Bundle<DictionaryPricePayload>>>>(
        {{{{1, "X"}, {{"price", 10.0}}}}});
    const auto mismatched_names = std::array<std::string_view, 2>{"account", "venue_code"};
    const auto key_names_mismatch = [&](wp<TSD<Tuple<i64, string>, TS<Bundle<DictionaryPricePayload>>>> value) {
        return operators::convert[type<TSF<ConvertedTupleKeyFrame>>](value,
                                                                      "key_names"_n = mismatched_names);
    };
    CHECK_THROWS_MATCHES(run_graph(key_names_mismatch, tuple_source), WiringError,
                         MessageMatches(ContainsSubstring("key_names must match the target schema key columns")));

    const auto too_few_names = std::array<std::string_view, 1>{"account"};
    const auto wrong_width = [&](wp<TSD<Tuple<i64, string>, TS<Bundle<DictionaryPricePayload>>>> value) {
        return operators::convert[type<TSF<InferredTupleDictionaryFrame>>](
            value, "key_names"_n = too_few_names);
    };
    CHECK_THROWS_MATCHES(run_graph(wrong_width, tuple_source), WiringError,
                         MessageMatches(ContainsSubstring("key_names must match the TSD key width")));

    const auto duplicate_names = std::array<std::string_view, 2>{"account", "account"};
    const auto duplicate_keys = [&](wp<TSD<Tuple<i64, string>, TS<Bundle<DictionaryPricePayload>>>> value) {
        return operators::convert[type<TSF<InferredTupleDictionaryFrame>>](
            value, "key_names"_n = duplicate_names);
    };
    CHECK_THROWS_MATCHES(run_graph(duplicate_keys, tuple_source), WiringError,
                         MessageMatches(ContainsSubstring("key_names cannot contain duplicate names")));

    const auto empty_name = std::array<std::string_view, 2>{"", "venue"};
    const auto empty_key_name = [&](wp<TSD<Tuple<i64, string>, TS<Bundle<DictionaryPricePayload>>>> value) {
        return operators::convert[type<TSF<InferredTupleDictionaryFrame>>](value,
                                                                           "key_names"_n = empty_name);
    };
    CHECK_THROWS_MATCHES(run_graph(empty_key_name, tuple_source), WiringError,
                         MessageMatches(ContainsSubstring("key_names cannot contain an empty name")));

    const auto colliding_name = [&](wp<TSD<i64, TS<Bundle<DictionaryPayload>>>> value) {
        return operators::convert[type<TSF<InferredDictionaryFrame>>](
            value, "key_names"_n = std::string{"price"});
    };
    CHECK_THROWS_MATCHES(run_graph(colliding_name, source), WiringError,
                         MessageMatches(ContainsSubstring("payload fields cannot map to frame key columns")));
}

} // namespace
