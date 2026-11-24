#include <hg/library.hpp>
#include <hg/run_graph.hpp>
#include <hg/scalar/enum/scalar_type.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>

enum class Side : std::int8_t { BUY = -2, SELL = 7 };

template <> struct hg::enum_traits<Side> : hg::enum_members<Side::BUY, Side::SELL> {};

TEST_CASE("enum ordering compares values", "[feature:operator][scalar:enum]") {
    using namespace hg;

    CHECK(operators::ORDERED_SCALAR::type().accepts(cpp_scalar_type<i64>()));
    CHECK(operators::ORDERED_SCALAR::type().accepts(cpp_scalar_type<Side>()));

    const auto compare = [](wp<TS<Side>> lhs, wp<TS<Side>> rhs) { return operators::cmp_(lhs, rhs); };
    CHECK(run_graph(compare, std::array{Side::BUY, Side{0}, Side::SELL},
                    std::array{Side::SELL, Side{0}, Side::BUY})
              .equals<i64>({operators::CmpResult::LT, operators::CmpResult::EQ, operators::CmpResult::GT}));
}

TEST_CASE("enum conversion preserves values and checks the underlying range", "[feature:operator][scalar:enum]") {
    using namespace hg;

    const auto to_integer = [](wp<TS<Side>> value) { return operators::convert[type<TS<i64>>](value); };
    CHECK(run_graph(to_integer, std::array{Side::BUY, Side::SELL, Side{0}}).equals<i64>({-2, 7, 0}));

    const auto to_enum = [](wp<TS<i64>> value) { return operators::convert[type<TS<Side>>](value); };
    CHECK(run_graph(to_enum, std::array<i64, 3>{-2, 7, 0}).equals<Side>({Side::BUY, Side::SELL, Side{0}}));
    CHECK_THROWS_AS(run_graph(to_enum, std::array<i64, 1>{128}), std::overflow_error);
}

TEST_CASE("enum formatting uses member names and numeric values", "[feature:operator][scalar:enum]") {
    using namespace hg;

    CHECK(run_graph([] { return operators::str_(Side::BUY); }).equals<string>({"Side.BUY"}));
    CHECK(run_graph([] { return operators::str_(Side{-3}); }).equals<string>({"-3"}));
}

TEST_CASE("generic enum input accepts native enum series", "[feature:type-system][scalar:enum]") {
    using namespace hg;

    const auto bits = node([](In<TS<ENUM>> value) { return static_cast<i64>(value.value_view().value_bits()); });
    const auto graph = [&](wp<TS<Side>> value) { return bits(value); };
    CHECK(run_graph(graph, {Side::BUY, Side::SELL}).equals<i64>({254, 7}));

    const auto wrong_type = [&](wp<TS<i64>> value) { return bits(value); };
    CHECK_THROWS(run_graph(wrong_type, {1}));
}

TEST_CASE("enum set deltas preserve additions and removals",
          "[feature:collection-change][series:tss][scalar:enum]") {
    using namespace hg;

    const auto identity = [](wp<TSS<Side>> value) { return value; };
    CHECK(run_graph(identity, {{Side::BUY}, {literal::REMOVED(Side::BUY), Side::SELL}})
              .equals({{Side::BUY}, {literal::REMOVED(Side::BUY), Side::SELL}}));
}

TEST_CASE("enum dictionary keys preserve updates and removals",
          "[feature:collection-change][series:tsd][scalar:enum]") {
    using namespace hg;

    const auto identity = [](wp<TSD<Side, TS<i64>>> value) { return value; };
    CHECK(run_graph(identity, {{{Side::BUY, 10}}, {{Side::BUY, 11}}, {{Side::BUY, literal::REMOVE}}})
              .equals({{{Side::BUY, 10}}, {{Side::BUY, 11}}, {{Side::BUY, literal::REMOVE}}}));
}
