#include <hg/frame/frame.hpp>
#include <hg/frame/literal.hpp>
#include <hg/run_graph.hpp>
#include <hg/scalar/format.hpp>
#include <hg/time_series/tick_format.hpp>
#include <hg/time_series/tick_serializer.hpp>
#include <catch2/catch_test_macros.hpp>
#include <fmt/format.h>

using namespace hg;
using namespace hg::frame;

namespace {
template <template <typename, auto...> typename Field> struct Measure {
    Field<i64> amount;
    Field<string> text;
};
template <template <typename, auto...> typename Field> struct Accounts {
    Field<i64> id;
    Field<Dict<string, Bundle<Measure>>> groups;
    static SchemaMetadata metadata() { return key_metadata<"id">(); }
};
template <template <typename, auto...> typename Field> struct Unkeyed {
    Field<Dict<string, Bundle<Measure>>> groups;
};
}

TEST_CASE("grouped Frame scalar literals construct ordinary Dict and Bundle column values",
          "[feature:frame][scalar:frame][feature:constant]") {
    auto memory = allocator{};
    const auto value = ScalarValue<Frame<Accounts>>::from_literal({
        {"id", {i64{1}, i64{2}}},
        {"groups", {{"X", {{"amount", {i64{3}, NULL_VALUE}}, {"text", {"owned long scalar text", NULL_VALUE}}}}}}}, memory);
    const auto &runtime = static_cast<const FrameScalarRuntimeType &>(value.runtime_type());
    const auto storage = runtime.read_storage(hg::details::scalar_data(value));
    REQUIRE(storage.size == 2);
    const auto group = storage.field(symbol{"groups"}).at(std::string_view{"X"});
    CHECK(group.field("amount").column<i64>().cell(0) == 3);
    CHECK_FALSE(group.field("amount").column<i64>().cell(1));
    CHECK(group.field("text").column<string>().cell(0) == "owned long scalar text");
    CHECK(fmt::format("{}", value.view()) ==
        "Frame(rows=2, columns={\"id\": [1, 2], \"groups\": {\"X\": {\"amount\": [3, NULL_VALUE], \"text\": [\"owned long scalar text\", NULL_VALUE]}}})");
}

TEST_CASE("grouped TSF literals and expectations separate rows from zero-row structural changes",
          "[feature:frame][series:tsf][feature:test-graph][transition:removal][transition:revalidation]") {
    const auto graph = [](wp<TSF<Accounts>> source) { return source; };
    const auto values = input<TSF<Accounts>>({
        GROUPED({{"groups", {{"groups", {{"X", {}}}}}}}),
        GROUPED({{"rows", {{{"id", i64{1}}, {"groups", {{"X", {{"amount", i64{3}}, {"text", "owned long live text"}}}}}}}}}),
        GROUPED({{"groups", {{"groups", {{"X", literal::REMOVE}}}}}}),
        GROUPED({{"groups", {{"groups", {{"Y", {}}}}}},
                 {"rows", {{{"id", i64{1}}, {"groups", {{"Y", {{"amount", NULL_VALUE}, {"text", "another owned long text"}}}}}}}}}),
        GROUPED({{"rows", {literal::REMOVE({{"id", i64{1}}})}}}),
        literal::INVALID,
        GROUPED({}),
    });
    const auto actual = run_graph(graph, values);
    CHECK(actual.equals({
        GROUPED({{"groups", {{"groups", {{"X", {}}}}}}}),
        GROUPED({{"rows", {{{"id", i64{1}}, {"groups", {{"X", {{"amount", i64{3}}, {"text", "owned long live text"}}}}}}}}}),
        GROUPED({{"groups", {{"groups", {{"X", literal::REMOVED}}}}}}),
        GROUPED({{"groups", {{"groups", {{"Y", {}}}}}},
                 {"rows", {{{"id", i64{1}}, {"groups", {{"Y", {{"amount", NULL_VALUE}, {"text", "another owned long text"}}}}}}}}}),
        GROUPED({{"rows", {literal::REMOVE({{"id", i64{1}}})}}}),
        literal::INVALID,
        GROUPED({}),
    }));
}

TEST_CASE("grouped unkeyed expectations keep row captures separate from field names",
          "[feature:frame][series:tsf][feature:test-graph][transition:update]") {
    const auto graph = [](wp<TSF<Unkeyed>> source) { return source; };
    const auto actual = run_graph(graph, input<TSF<Unkeyed>>({
        GROUPED({{"groups", {{"groups", {{"X", {}}}}}},
                 {"rows", {{{"groups", {{"X", {{"amount", i64{4}}, {"text", NULL_VALUE}}}}}}}}}),
    }));
    CHECK(actual.equals({GROUPED({
        {"groups", {{"groups", {{"X", {}}}}}},
        {"rows", {{"groups", {{"groups", {{"X", {{"amount", i64{4}}, {"text", NULL_VALUE}}}}}}}}}
    })}));
}

TEST_CASE("live and retained grouped formatting agree on structural and row deltas",
          "[feature:frame][series:tsf][feature:test-graph]") {
    struct Formatter {
        In<TSF<Accounts>> input;
        Out<TS<string>> output;
        void evaluate(EvaluationContext *context) const {
            const auto time = context->evaluation_time();
            const auto live = fmt::format("{}", tick(input, time));
            const auto buffer = util::buffer::contiguous(4096);
            auto writer = TimeSeriesTickWriter{buffer};
            REQUIRE(writer.write(input, time));
            auto cleanup = TimeSeriesTickReader{buffer, input.runtime_type().type()};
            const auto retained = fmt::format("{}", tick(input.runtime_type().type(), util::buffer_reader{buffer}));
            CHECK(live == retained);
            output.set(live);
        }
    };
    const auto format = node<Formatter>();
    const auto graph = [&](wp<TSF<Accounts>> source) { return format(source); };
    const auto actual = run_graph(graph, input<TSF<Accounts>>({
        GROUPED({{"groups", {{"groups", {{"X", {}}}}}}}),
        GROUPED({{"groups", {{"groups", {{"X", literal::REMOVE}}}}}}),
    }));
    CHECK(actual.equals<string>({
        "GROUPED(rows={}, groups={\"groups\": {\"X\": {}}})",
        "GROUPED(rows={}, groups={\"groups\": {\"X\": REMOVED}})",
    }));
}

TEST_CASE("grouped literals publish only current changed leaves and structural mutations",
          "[feature:frame][feature:test-graph][transition:update]") {
    const auto graph = [](wp<TSF<Accounts>> source) { return source; };
    const auto result = run_graph(graph, input<TSF<Accounts>>({
        GROUPED({{"rows", {{{"id", i64{1}}, {"groups", {{"X", {{"amount", i64{3}}, {"text", "first"}}}}}}}}}),
        GROUPED({{"rows", {{{"id", i64{1}}, {"groups", {{"X", {{"amount", i64{4}}}}}}}}}}),
        GROUPED({{"rows", {{{"id", i64{1}}, {"groups", {{"X", {{"text", "second"}}}}}}}}}),
        GROUPED({{"groups", {{"groups", {{"X", {}}}}}}}),
        GROUPED({}),
    }));
    CHECK(result.equals({
        GROUPED({{"groups", {{"groups", {{"X", {}}}}}},
                 {"rows", {{{"id", i64{1}}, {"groups", {{"X", {{"amount", i64{3}}, {"text", "first"}}}}}}}}}),
        GROUPED({{"rows", {{{"id", i64{1}}, {"groups", {{"X", {{"amount", i64{4}}}}}}}}}}),
        GROUPED({{"rows", {{{"id", i64{1}}, {"groups", {{"X", {{"text", "second"}}}}}}}}}),
        literal::SKIP,
        literal::SKIP,
    }));
}

TEST_CASE("grouped scalar literals reject incomplete columns and inconsistent shapes",
          "[feature:frame][scalar:frame][feature:constant]") {
    auto memory = allocator{};
    CHECK_THROWS(ScalarValue<Frame<Accounts>>::from_literal({
        {"id", {i64{1}}}, {"groups", {{"X", {{"amount", {i64{3}}}}}}}}, memory));
    CHECK_THROWS(ScalarValue<Frame<Accounts>>::from_literal({
        {"id", {i64{1}}}, {"groups", {{"X", {{"amount", {i64{3}, i64{4}}}, {"text", {"x"}}}}}}}, memory));
    CHECK_THROWS(ScalarValue<Frame<Accounts>>::from_literal({
        {"id", {i64{1}}}, {"groups", {{"X", {{"unknown", {i64{3}}}, {"text", {"x"}}}}}}}, memory));
    CHECK_THROWS(ScalarValue<Frame<Accounts>>::from_literal({
        {"id", {i64{1}}}, {"groups", {{"X", {{"amount", {i64{3}}}, {"amount", {i64{4}}}, {"text", {"x"}}}}}}}, memory));
}

TEST_CASE("grouped capture follows keyed reference remapping with overlapping row IDs",
          "[feature:frame][feature:reference][feature:sampling][transition:update]") {
    const auto choose = node([](In<TS<bool>> selected, In<REF<TSF<Accounts>>> first,
                                In<REF<TSF<Accounts>>> second, Out<REF<TSF<Accounts>>> output) {
        output.copy(*selected ? second : first);
    });
    const auto graph = [&](wp<TS<bool>> selected, wp<TSF<Accounts>> first, wp<TSF<Accounts>> second) {
        return choose(selected, first, second).as<TSF<Accounts>>();
    };
    const auto first = input<TSF<Accounts>>({GROUPED({{"rows", {
        {{"id", i64{1}}, {"groups", {{"X", {{"amount", i64{3}}, {"text", "first"}}}}}},
        {{"id", i64{2}}, {"groups", {{"X", {{"amount", i64{5}}, {"text", "other"}}}}}},
    }}})});
    const auto second = input<TSF<Accounts>>({GROUPED({{"rows", {
        {{"id", i64{2}}, {"groups", {{"X", {{"amount", i64{7}}, {"text", "changed"}}}}}},
        {{"id", i64{1}}, {"groups", {{"X", {{"amount", i64{9}}, {"text", "last"}}}}}},
    }}})});
    const auto result = run_graph(graph, std::array{false, true, false}, first, second);
    CHECK(result.equals({
        GROUPED({{"groups", {{"groups", {{"X", {}}}}}}, {"rows", {
            {{"id", i64{1}}, {"groups", {{"X", {{"amount", i64{3}}, {"text", "first"}}}}}},
            {{"id", i64{2}}, {"groups", {{"X", {{"amount", i64{5}}, {"text", "other"}}}}}},
        }}}),
        GROUPED({{"rows", {
            {{"id", i64{2}}, {"groups", {{"X", {{"amount", i64{7}}, {"text", "changed"}}}}}},
            {{"id", i64{1}}, {"groups", {{"X", {{"amount", i64{9}}, {"text", "last"}}}}}},
        }}}),
        GROUPED({{"rows", {
            {{"id", i64{1}}, {"groups", {{"X", {{"amount", i64{3}}, {"text", "first"}}}}}},
            {{"id", i64{2}}, {"groups", {{"X", {{"amount", i64{5}}, {"text", "other"}}}}}},
        }}}),
    }));
}
