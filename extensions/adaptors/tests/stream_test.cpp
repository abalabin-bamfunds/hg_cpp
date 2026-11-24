#include <hg/adaptors/stream.hpp>
#include <hg/run_graph.hpp>
#include <hg/scalar/cpp_runtime_type.hpp>
#include <hg/testing/test_wiring.hpp>
#include <hg/time_series/tsl/tsl.hpp>
#include <hg/type/schema_metadata_values.hpp>

#include <catch2/catch_test_macros.hpp>

#include <stdexcept>
#include <string>

using namespace hg;
using namespace hg::adaptors;

namespace {

template <template <typename, auto...> typename Field> struct SimplePayload {
    Field<TS<i64>> value;
};

} // namespace

TEST_CASE("a native node reads Stream header and payload fields",
          "[feature:wiring][series:tsb][schema:named][scalar:enum][shape:single-node]") {
    const auto inspect = node([](In<TSB<Stream<SimplePayload>::schema>> stream) {
        return stream->status.value() == StreamStatus::OK && stream->value.value() == 12;
    });

    CHECK(run_graph(inspect, {{{"status", StreamStatus::OK}, {"status_msg", "ready"}, {"value", 12}}})
              .equals<bool>({true}));
}

TEST_CASE("combine_statuses returns the more severe current status",
          "[feature:operator][shape:single-node][series:value][scalar:enum]") {
    const auto severity = [](wp<TS<StreamStatus>> first, wp<TS<StreamStatus>> second) {
        return combine_statuses(first, second);
    };

    CHECK(run_graph(severity, {StreamStatus::OK, StreamStatus::ERROR},
                    {StreamStatus::STALE, StreamStatus::WAITING})
              .equals<StreamStatus>({StreamStatus::STALE, StreamStatus::ERROR}));
}

TEST_CASE("merge_join invalidates when both inputs are invalid and revalidates",
          "[feature:operator][shape:single-node][series:value][scalar:string][validity:optional]"
          "[transition:invalidation][transition:revalidation]") {
    const auto origins = [](wp<TS<string>> first, wp<TS<string>> second) {
        return merge_join(first, second, "/");
    };

    CHECK(run_graph(origins,
                    {"west/east", literal::SKIP, literal::INVALID, "", "north"},
                    {"east/north", literal::INVALID, literal::INVALID, literal::INVALID, "south"})
              .equals({"east/north/west", "west/east", literal::INVALID, "", "north/south"}));

    const auto raw = run_graph(origins, {" west / east ", " west / east "},
                               {literal::INVALID, literal::SKIP});
    CHECK(raw.event_count() == 2);
    CHECK(raw.equals<string>({" west / east ", " west / east "}));

    const auto empty_separator = [](wp<TS<string>> first, wp<TS<string>> second) {
        return merge_join(first, second, "");
    };
    CHECK(run_graph(empty_separator, {literal::INVALID}, {literal::INVALID}).equals<string>({std::nullopt}));
    CHECK_THROWS_AS(run_graph(empty_separator, {"west"}, {literal::INVALID}), std::invalid_argument);

    const auto multi_character_separator = [](wp<TS<string>> first, wp<TS<string>> second) {
        return merge_join(first, second, "::");
    };
    CHECK(run_graph(multi_character_separator, {"a::b:::c"}, {":c::a"}).equals<string>({":c::a::b"}));
}

TEST_CASE("combine_status_messages joins message components",
          "[feature:operator][shape:single-node][series:value][scalar:string]") {
    const auto messages = [](wp<TS<string>> first, wp<TS<string>> second) {
        return combine_status_messages(first, second);
    };

    CHECK(run_graph(messages, {"failed a"}, {"failed b"}).equals<string>({"failed a; failed b"}));
}

TEST_CASE("reduce_statuses recomputes after dictionary item removal",
          "[feature:reduce][shape:single-node][series:tsd][scalar:enum][transition:removal]"
          "[transition:addition]") {
    const auto worst_status = [](wp<TSD<i64, TS<StreamStatus>>> values) { return reduce_statuses(values); };

    CHECK(run_graph(worst_status,
                    {{{1, StreamStatus::OK}, {2, StreamStatus::ERROR}},
                     {{2, literal::REMOVE}},
                     {{2, StreamStatus::ERROR}},
                     {{1, literal::REMOVE}, {2, literal::REMOVE}},
                     {{2, StreamStatus::STALE}}})
              .equals<StreamStatus>({StreamStatus::ERROR, StreamStatus::OK, StreamStatus::ERROR,
                                    StreamStatus::WAITING, StreamStatus::STALE}));
}

TEST_CASE("reduce_statuses skips invalid dictionary items",
          "[feature:reduce][shape:single-node][series:tsd][scalar:enum][transition:invalidation]") {
    const auto worst_status = [](wp<TSD<i64, TS<StreamStatus>>> values) { return reduce_statuses(values); };

    CHECK(run_graph(worst_status,
                    {{{1, StreamStatus::ERROR}, {2, StreamStatus::OK}},
                     {{1, literal::INVALID}}})
              .equals<StreamStatus>({StreamStatus::ERROR, StreamStatus::OK}));
}

TEST_CASE("reduce_statuses preserves unnamed enum values",
          "[feature:reduce][shape:single-node][series:tsd][scalar:enum]") {
    const auto worst_status = [](wp<TSD<i64, TS<StreamStatus>>> values) { return reduce_statuses(values); };
    const auto negative_status = static_cast<StreamStatus>(-1);
    const auto larger_status = static_cast<StreamStatus>(99);

    CHECK(run_graph(worst_status,
                    {{{1, StreamStatus::ERROR}, {2, negative_status}},
                     {{1, literal::REMOVE}},
                     {{2, literal::REMOVE}},
                     {{3, larger_status}},
                     {{3, StreamStatus::OK}}})
              .equals<StreamStatus>({StreamStatus::ERROR, negative_status, StreamStatus::WAITING,
                                     larger_status, StreamStatus::OK}));
}

TEST_CASE("reduce_statuses rebuilds after sampled dictionary item ID remapping",
          "[feature:reduce][series:tsd][series:reference][feature:item-id-remapping][transition:update]"
          "[transition:removal][transition:addition][shape:chain]") {
    const auto select_dictionary = node(
        [](In<TS<bool>> use_second, In<REF<TSD<i64, TS<StreamStatus>>>> first,
           In<REF<TSD<i64, TS<StreamStatus>>>> second, Out<REF<TSD<i64, TS<StreamStatus>>>> output) {
            output.copy(*use_second ? second : first);
        });

    const auto tested = [=](wp<TSD<i64, TS<StreamStatus>>> first, wp<TSD<i64, TS<StreamStatus>>> second,
                            wp<TS<bool>> use_second) {
        return reduce_statuses(select_dictionary(use_second, first, second));
    };

    CHECK(run_graph(tested,
                    {{{10, StreamStatus::ERROR}, {20, StreamStatus::OK}},
                     {{10, StreamStatus::ERROR}, {20, StreamStatus::OK}},
                     {{10, StreamStatus::FATAL}, {20, StreamStatus::OK}},
                     literal::SKIP},
                    {{{20, StreamStatus::NA}, {10, StreamStatus::OK}},
                     literal::SKIP,
                     {{20, literal::REMOVE}},
                     {{10, literal::REMOVE}, {30, StreamStatus::STALE}}},
                    {false, true, true, true})
              .equals<StreamStatus>({StreamStatus::ERROR, StreamStatus::NA, StreamStatus::OK, StreamStatus::STALE}));
}

TEST_CASE("reduce_statuses rebuilds when sampled dictionaries remap shared targets",
          "[feature:reduce][series:tsd][series:reference][feature:item-id-remapping][transition:removal]"
          "[shape:chain]") {
    const auto retain_first = node([](In<REF<TS<StreamStatus>>> key_ten,
                                      In<REF<TS<StreamStatus>>, passive> key_twenty,
                                      Out<TSD<i64, REF<TS<StreamStatus>>>> output) {
        output[10].copy(key_ten);
        output[20].copy(key_twenty);
    });

    const auto retain_second = node([](In<TS<i64>> phase, In<REF<TS<StreamStatus>>, passive> key_ten,
                                       In<REF<TS<StreamStatus>>, passive> key_twenty,
                                       Out<TSD<i64, REF<TS<StreamStatus>>>> output) {
        if (*phase == 0) {
            output[20].copy(key_twenty);
            output[10].copy(key_ten);
            return;
        }
        output.erase(10);
    });

    const auto select_dictionary = node(
        [](In<TS<bool>> use_second, In<REF<TSD<i64, REF<TS<StreamStatus>>>>> first,
           In<REF<TSD<i64, REF<TS<StreamStatus>>>>> second,
           Out<REF<TSD<i64, REF<TS<StreamStatus>>>>> output) {
            output.copy(*use_second ? second : first);
        });

    const auto tested = [=](wp<TS<StreamStatus>> key_ten, wp<TS<StreamStatus>> key_twenty, wp<TS<i64>> phase,
                            wp<TS<bool>> use_second) {
        const auto first = retain_first(key_ten, key_twenty);
        const auto second = retain_second(phase, key_ten, key_twenty);
        return reduce_statuses(select_dictionary(use_second, first, second));
    };

    CHECK(run_graph(tested, {StreamStatus::ERROR, literal::SKIP, literal::SKIP},
                    {StreamStatus::OK, literal::SKIP, literal::SKIP}, {0, literal::SKIP, 1},
                    {false, true, true})
              .equals<StreamStatus>({StreamStatus::ERROR, StreamStatus::ERROR, StreamStatus::OK}));
}

TEST_CASE("reduce_statuses keeps equal contributors and resets after root invalidation",
          "[feature:reduce][series:tsd][scalar:enum][transition:update][transition:removal]"
          "[transition:invalidation][transition:revalidation]") {
    const auto worst_status = [](wp<TSD<i64, TS<StreamStatus>>> values) { return reduce_statuses(values); };

    CHECK(run_graph(worst_status,
                    {{{1, StreamStatus::ERROR}, {2, StreamStatus::ERROR}, {3, StreamStatus::OK}},
                     {{1, literal::REMOVE}},
                     {{2, StreamStatus::OK}},
                     literal::INVALID,
                     {{5, StreamStatus::STALE}, {6, StreamStatus::STALE}},
                     {{5, literal::REMOVE}},
                     {{6, literal::REMOVE}}})
              .equals<StreamStatus>({StreamStatus::ERROR, StreamStatus::ERROR, StreamStatus::OK, StreamStatus::WAITING,
                                     StreamStatus::STALE, StreamStatus::STALE, StreamStatus::WAITING}));
}

TEST_CASE("reduce_status_messages follows dictionary removal",
          "[feature:reduce][shape:single-node][series:tsd][scalar:string][transition:removal]") {
    const auto messages = [](wp<TSD<i64, TS<string>>> values) { return reduce_status_messages(values); };

    CHECK(run_graph(messages, {{{1, "failed a"}, {2, "failed b"}}, {{1, literal::REMOVE}}})
              .equals<string>({"failed a; failed b", "failed b"}));
}

TEST_CASE("reduce_status_messages preserves ordered substring and raw input behavior",
          "[feature:reduce][shape:single-node][series:fixed-tsl][scalar:string][transition:first-tick]") {
    const auto messages = [](wp<TS<string>> first, wp<TS<string>> second, wp<TS<string>> third) {
        return reduce_status_messages(tsl(first, second, third));
    };

    CHECK(run_graph(messages, {"z; a"}, {literal::INVALID}, {literal::INVALID}).equals<string>({"z; a"}));
    CHECK(run_graph(messages, {"z; a"}, {"; a"}, {literal::INVALID}).equals<string>({"z; a"}));
    CHECK(run_graph(messages, {"abc"}, {"b"}, {"z"}).equals<string>({"abc; z"}));

    const auto repeated = run_graph(messages, {"same", "same"},
                                    {literal::INVALID, literal::INVALID},
                                    {literal::INVALID, literal::INVALID});
    CHECK(repeated.event_count() == 2);
    CHECK(repeated.equals<string>({"same", "same"}));
}

TEST_CASE("reduce_status_messages resplits generated pattern delimiters on the next fold",
          "[feature:reduce][shape:single-node][series:fixed-tsl][scalar:string]") {
    register_status_message_pattern("zz_stream_fold;(\\w+)");
    const auto messages = [](wp<TS<string>> first, wp<TS<string>> second, wp<TS<string>> third) {
        return reduce_status_messages(tsl(first, second, third));
    };

    CHECK(run_graph(messages,
                    {"zz_stream_fold;,  b", literal::SKIP},
                    {"zz_stream_fold;,  a", literal::SKIP},
                    {literal::INVALID, "aaa"})
              .equals<string>({"zz_stream_fold; a,  b", "a,  b; aaa; zz_stream_fold"}));
}

TEST_CASE("registered status patterns match literal byte prefixes and suffixes",
          "[coverage-exempt][scalar:string]") {
    register_status_message_pattern("zz.literal[.*](\\w+)end?");
    register_status_message_pattern("zz.empty[.*](\\w+)end?");
    register_status_message_pattern("zz.line[.*](\\w+)!)");
    register_status_message_pattern("zz.order(\\w+)!");
    register_status_message_pattern("zz.ordera(\\w+)!");

    CHECK(combine_status_messages_values("zz.literal[.*]alphaend?", "zz.literal[.*]betaend?") ==
          "zz.literal[.*]alpha, betaend?");
    CHECK(combine_status_messages_values("zz.empty[.*]end?", "other") == "other");

    const auto newline = std::string{"zz.line[.*]alpha\nbeta!)"};
    CHECK(combine_status_messages_values(newline, "zz.line[.*]gamma!)") == newline + "; zz.line[.*]gamma!)");

    CHECK(combine_status_messages_values("zz.orderalpha!", "zz.orderbeta!") == "zz.orderalpha, beta!");

    auto with_nul = std::string{"zz.literal[.*]x"};
    with_nul.push_back('\0');
    with_nul += "yend?";
    auto expected_with_nul = std::string{"zz.literal[.*]x"};
    expected_with_nul.push_back('\0');
    expected_with_nul += "y, zend?";
    CHECK(combine_status_messages_values(with_nul, "zz.literal[.*]zend?") == expected_with_nul);
}

TEST_CASE("reduce_status_messages follows item invalidation, revalidation, and removal",
          "[feature:reduce][shape:single-node][series:tsd][scalar:string][transition:invalidation]"
          "[transition:revalidation][transition:removal][transition:addition]") {
    const auto messages = [](wp<TSD<i64, TS<string>>> values) { return reduce_status_messages(values); };

    CHECK(run_graph(messages, {{{1, "red"}, {2, "blue"}},
                               {{1, literal::INVALID}, {2, literal::INVALID}},
                               {{1, "green"}},
                               {{1, literal::REMOVE}},
                               {{2, "yellow"}},
                               literal::INVALID,
                               {},
                               {{3, "violet"}}})
              .equals<string>({"blue; red", "", "green", "", "yellow", "", "", "violet"}));
}

TEST_CASE("reduce_statuses skips invalid free fixed-list items",
          "[feature:reduce][shape:single-node][series:fixed-tsl][representation:free][scalar:enum]"
          "[transition:invalidation]") {
    const auto worst_status = [](wp<TS<StreamStatus>> first, wp<TS<StreamStatus>> second) {
        return reduce_statuses(tsl(first, second));
    };

    CHECK(run_graph(worst_status,
                    {StreamStatus::ERROR, literal::INVALID, literal::INVALID},
                    {StreamStatus::OK, StreamStatus::STALE, literal::INVALID})
              .equals<StreamStatus>({StreamStatus::ERROR, StreamStatus::STALE, StreamStatus::WAITING}));
}

TEST_CASE("reduce_statuses preserves unnamed enum values in a free fixed-list",
          "[feature:reduce][shape:single-node][series:fixed-tsl][representation:free][scalar:enum]") {
    const auto worst_status = [](wp<TS<StreamStatus>> first, wp<TS<StreamStatus>> second) {
        return reduce_statuses(tsl(first, second));
    };
    const auto negative_status = static_cast<StreamStatus>(-1);
    const auto larger_status = static_cast<StreamStatus>(99);

    CHECK(run_graph(worst_status,
                    {StreamStatus::ERROR, negative_status, negative_status, literal::INVALID, literal::INVALID},
                    {negative_status, negative_status, StreamStatus::OK, larger_status, literal::INVALID})
              .equals<StreamStatus>({StreamStatus::ERROR, negative_status, StreamStatus::OK,
                                     larger_status, StreamStatus::WAITING}));
}

TEST_CASE("reduce_statuses scans sparse-list storage at high item IDs",
          "[feature:reduce][shape:single-node][series:sparse-tsl][scalar:enum]"
          "[transition:addition][transition:update][transition:removal]") {
    const auto worst_status = [](wp<TSL<TS<StreamStatus>>> values) { return reduce_statuses(values); };

    CHECK(run_graph(worst_status,
                    {{{5, StreamStatus::ERROR}, {1'000'000, StreamStatus::OK}},
                     {{1'000'000, StreamStatus::FATAL}},
                     {{5, literal::REMOVE}},
                     {{1'000'000, literal::REMOVE}}})
              .equals<StreamStatus>({StreamStatus::ERROR, StreamStatus::FATAL, StreamStatus::FATAL, StreamStatus::WAITING}));
}

TEST_CASE("reduce_statuses follows bound fixed-list invalidation",
          "[feature:reduce][shape:single-node][series:fixed-tsl][representation:native][scalar:enum]"
          "[transition:update][transition:invalidation]") {
    const auto worst_status = [](wp<TSL<TS<StreamStatus>, 2>> values) { return reduce_statuses(values); };

    CHECK(run_graph(worst_status,
                    {{{0, StreamStatus::ERROR}, {1, StreamStatus::OK}},
                     {{0, literal::INVALID}},
                     {{0, StreamStatus::STALE}}})
              .equals<StreamStatus>({StreamStatus::ERROR, StreamStatus::OK, StreamStatus::STALE}));
}

TEST_CASE("Data and Stream schemas preserve their fields and identity",
          "[feature:type-system][series:tsb][schema:named]") {
    const auto data = data_schema(cpp_scalar_type<i64>());
    REQUIRE(data.scalar != nullptr);
    REQUIRE(data.time_series != nullptr);

    const auto &static_data = TSB<Data<i64>::template schema>::type().schema();
    CHECK(&static_data == data.time_series);

    const auto &stream = stream_schema(*data.time_series);
    const auto &static_stream = TSB<Stream<Data<i64>::schema>::schema>::type().schema();
    CHECK(&static_stream == &stream);
    REQUIRE(stream.fields().size() == 4);
    CHECK(stream.fields()[0].name == util::symbol{"status"});
    CHECK(stream.fields()[1].name == util::symbol{"status_msg"});
    CHECK(stream.fields()[2].name == util::symbol{"values"});
    CHECK(stream.fields()[3].name == util::symbol{"timestamp"});
    CHECK(stream.fields()[0].type == &TS<StreamStatus>::type());
    CHECK(stream.fields()[1].type == &TS<string>::type());
}

namespace {

template <template <typename, auto...> typename Field> struct NestedPayload {
    static SchemaMetadata metadata() {
        return make_schema_metadata({schema_metadata_entry("extension.payload", ScalarValue<i64>{1})});
    }

    Field<TS<i64>> value;
    Field<TSD<string, TS<i64>>> levels;
    Field<TSL<TS<i64>, 2>> windows;
};

} // namespace

TEST_CASE("native and runtime Stream schemas agree for nested payloads",
          "[feature:type-system][series:tsb][schema:named]") {
    const auto &payload = TSB<NestedPayload>::type().schema();
    const auto &stream = stream_schema(payload);
    const auto &static_stream = TSB<Stream<NestedPayload>::schema>::type().schema();

    CHECK(&static_stream == &stream);
    CHECK_FALSE(payload.metadata().empty());
    CHECK(stream.metadata().empty());
    REQUIRE(stream.fields().size() == 5);
    CHECK(stream.fields()[0].name == util::symbol{"status"});
    CHECK(stream.fields()[1].name == util::symbol{"status_msg"});
    CHECK(stream.fields()[2].name == util::symbol{"value"});
    CHECK(stream.fields()[3].name == util::symbol{"levels"});
    CHECK(stream.fields()[4].name == util::symbol{"windows"});
    CHECK(stream.fields()[2].type == &TS<i64>::type());
    CHECK(stream.fields()[3].type == &TSD<string, TS<i64>>::type());
    CHECK(stream.fields()[4].type == &TSL<TS<i64>, 2>::type());
}

namespace {

template <template <typename, auto...> typename Field> struct GenericPayload {
    Field<TS<ScalarVariable<"VALUE">>> value;
};

} // namespace

TEST_CASE("generic Stream resolves with its payload schema",
          "[feature:type-system][series:generic][schema:generic][declaration:generic]") {
    using GenericStream = TSB<Stream<GenericPayload>::schema>;
    STATIC_CHECK(details::time_series_type_traits<GenericStream>::generic);

    const auto &generic_payload = TSB<GenericPayload>::type();
    const auto &generic_stream = GenericStream::type();
    auto type_map = TypeMap{};
    type_map.set(details::scalar_variable_instance<ScalarVariable<"VALUE">>(), &cpp_scalar_type<i64>());
    const auto &resolved_payload = static_cast<const TimeSeriesBundleType &>(generic_payload.resolve(type_map));
    const auto &resolved_stream = static_cast<const TimeSeriesBundleType &>(generic_stream.resolve(type_map));

    CHECK(&resolved_stream.schema() == &stream_schema(resolved_payload.schema()));
}

TEST_CASE("Stream schema rejects scalar payload fields", "[coverage-exempt]") {
    const auto data = data_schema(cpp_scalar_type<i64>());

    CHECK_THROWS_AS(stream_schema(*data.scalar), std::invalid_argument);
}

TEST_CASE("Stream status and message helpers combine current values", "[coverage-exempt]") {
    CHECK(combine_statuses_values(StreamStatus::OK, StreamStatus::ERROR) == StreamStatus::ERROR);
    CHECK(combine_statuses_values(std::nullopt, StreamStatus::OK) == StreamStatus::WAITING);
    CHECK(combine_status_messages_values("source failed", "source failed") == "source failed");
    CHECK(merge_join_values("west/east", "east/north", "/") == "east/north/west");
    CHECK(merge_join_values(" west / east / ", "east/\tnorth\r", "/") == "east/north/west");
    CHECK(merge_join_values("a::b:::c", ":c::a", "::") == ":c::a::b");
    CHECK_THROWS_AS(merge_join_values("west", "east", ""), std::invalid_argument);
}
