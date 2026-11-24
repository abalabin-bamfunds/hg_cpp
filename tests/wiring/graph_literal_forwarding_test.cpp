#include <hg/hg.hpp>
#include <hg/run_graph.hpp>
#include <hg/testing/test_wiring.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <string>

using namespace hg;
using namespace hg::literals;

template <template <typename, auto...> typename Field> struct ScalarCollectionBundle {
    Field<i64> first;
    Field<i64> second;
};

template <template <typename, auto...> typename Field> struct SeriesLiteralBundle {
    Field<TS<i64>> first;
    Field<TS<i64>> second;
};

namespace {

struct CopyCounted {
    static inline auto copies = 0;

    explicit CopyCounted(i64 value) : value{value} {}
    CopyCounted(const CopyCounted &other) : value{other.value} { ++copies; }
    CopyCounted(CopyCounted &&) noexcept = default;
    CopyCounted &operator=(const CopyCounted &) = default;
    CopyCounted &operator=(CopyCounted &&) noexcept = default;

    i64 value;
};

} // namespace

TEST_CASE("graph returns preserve the scalar origin of a lifted time series",
          "[feature:wiring][feature:graph-argument][scalar:symbol][series:value]") {
    using INPUT = Union<"SCALAR_OR_SERIES", symbol, TS<symbol>>;

    auto select = operator_<auto(INPUT) -> TS<i64>>{"scalar_origin", {"value"}};
    select.overload(graph("name"_n = "scalar", [](Scalar<symbol>) { return operators::const_(i64{1}); }));
    select.overload(graph("name"_n = "series", [](wp<TS<symbol>>) { return operators::const_(i64{2}); }));

    const auto typed = graph([](wp<TS<symbol>> value) { return value; });
    const auto erased = graph([](wp<TS<symbol>> value) -> wp<> { return wp<>{value.as<TS<symbol>>()}; });

    const auto direct_scalar = [&] { return select(typed(symbol{"value"})); };
    const auto direct_series = [&] { return select(typed(operators::const_(symbol{"value"}))); };
    const auto erased_scalar = [&] { return select(erased(symbol{"value"})); };

    CHECK(run_graph(direct_scalar).equals<i64>({1}));
    CHECK(run_graph(direct_series).equals<i64>({2}));
    CHECK(run_graph(erased_scalar).equals<i64>({1}));
}

TEST_CASE("optional annotation survives scalar-origin recovery through a typed graph parameter",
          "[feature:wiring][feature:graph-argument][validity:optional][series:value]") {
    const auto is_valid = node([](In<TS<i64>, optional> value, Out<TS<bool>> output) {
        output.set(value.valid());
    });
    const auto boundary = graph([&](wp<TS<i64>> value) { return is_valid(opt(value)); });
    const auto tested = [&] { return boundary(i64{7}); };

    CHECK(run_graph(tested).equals<bool>({true}));
}

TEST_CASE("map graph parameters preserve scalar origin through time-series forwarding",
          "[feature:map][feature:operator][feature:wiring][feature:graph-argument][scalar:symbol][series:tsd]") {
    using INPUT = Union<"SCALAR_OR_SERIES", symbol, TS<symbol>>;

    auto select = operator_<auto(INPUT) -> TS<i64>>{"map_scalar_origin", {"value"}};
    select.overload(graph("name"_n = "scalar", [](Scalar<symbol>) { return operators::const_(i64{1}); }));
    select.overload(graph("name"_n = "series", [](wp<TS<symbol>>) { return operators::const_(i64{2}); }));

    const auto per_key = graph([&](wp<TS<i64>>, wp<TS<symbol>> value) { return select(value); });
    const auto scalar = [&](wp<TSD<i64, TS<i64>>> values) {
        return map(per_key, values, symbol{"value"})[i64{1}];
    };
    const auto explicit_series = [&](wp<TSD<i64, TS<i64>>> values) {
        return map(per_key, values, operators::const_(symbol{"value"}))[i64{1}];
    };

    CHECK(run_graph(scalar, {{{1, 10}}}).equals<i64>({1}));
    CHECK(run_graph(explicit_series, {{{1, 10}}}).equals<i64>({2}));
}

TEST_CASE("collection literals bind to the declared TSD type",
          "[feature:wiring][feature:graph-argument][series:tsd][scalar:integer]") {
    const auto count = node(eval = [](In<TSD<string, TS<i64>>> values) {
                                return static_cast<i64>(values.size());
                            },
                            schedule_on_start = true);
    const auto read = graph([&](wp<TSD<string, TS<i64>>> values) { return count(values); });
    const auto tested = [&] { return read(Literal{{"key", i64{3}}}); };

    CHECK(run_graph(tested).equals<i64>({1}));
}

TEST_CASE("named collection literals support mutable, const, and empty assignments",
          "[feature:wiring][feature:graph-argument][series:tsd][scalar:integer]") {
    const auto count = node(eval = [](In<TSD<i64, TS<i64>>> values) {
                                return static_cast<i64>(values.size());
                            },
                            schedule_on_start = true);
    const auto read = graph([&](wp<TSD<i64, TS<i64>>, "values"_n> values) { return count(values); });

    auto mutable_name = "values"_n;
    const auto const_name = "values"_n;
    CHECK(run_graph([&] { return read(mutable_name = {{1, 10}}); }).equals<i64>({1}));
    CHECK(run_graph([&] { return read(const_name = {{1, 10}}); }).equals<i64>({1}));
    CHECK(run_graph([&] { return read("values"_n = {}); }).equals<i64>({0}));
}

TEST_CASE("collection literals preserve partial TSL and TSB values",
          "[feature:wiring][feature:graph-argument][series:fixed-tsl][series:tsb][validity:optional]") {
    const auto inspect_list = node(
        eval = [](In<TSL<TS<i64>, 2>> values) { return values[0].valid() && !values[1].valid(); },
        schedule_on_start = true);
    const auto list_graph = graph([&](wp<TSL<TS<i64>, 2>> values) { return inspect_list(values); });

    const auto inspect_bundle = node(
        eval = [](In<TSB<SeriesLiteralBundle>> values) { return values->first.valid() && !values->second.valid(); },
        schedule_on_start = true);
    const auto bundle_graph = graph([&](wp<TSB<SeriesLiteralBundle>> values) { return inspect_bundle(values); });

    CHECK(run_graph([&] { return list_graph(Literal{{0, i64{11}}}); }).equals<bool>({true}));
    CHECK(run_graph([&] { return bundle_graph(Literal{{"first", i64{11}}}); }).equals<bool>({true}));
}

TEST_CASE("nested collection literals retain string values through graph compilation",
          "[feature:wiring][feature:graph-argument][series:tsd][series:tss][scalar:string]") {
    const auto inspect = node([](In<TSD<string, TSS<string>>> values, Out<TS<i64>> output) {
        const auto members = values["outer"];
        output.set(static_cast<i64>(members.size()) + (members.contains("first") ? 100 : 0));
    });
    const auto read = graph([&](wp<TSD<string, TSS<string>>> values) { return inspect(values); });
    const auto tested = [&] {
        auto outer = std::string{"outer"};
        auto first = std::string{"first"};
        auto second = std::string{"second"};
        return read(Literal{{outer, {first, second}}});
    };

    CHECK(run_graph(tested).equals<i64>({102}));
}

TEST_CASE("tagged nested string literals apply TSS removals after graph compilation",
          "[feature:wiring][feature:graph-argument][series:tsd][series:tss][scalar:string]") {
    const auto count = node(eval = [](In<TSD<string, TSS<string>>> values) {
                                return static_cast<i64>(values["outer"].size());
                            },
                            schedule_on_start = true);
    const auto read = graph([&](wp<TSD<string, TSS<string>>> values) { return count(values); });
    const auto tested = [&] {
        auto outer = std::string{"outer"};
        auto member = std::string{"first"};
        auto literal = Literal{{outer, {member, literal::REMOVED(member)}}};
        outer.clear();
        member.clear();
        return read(std::move(literal));
    };

    CHECK(run_graph(tested).equals<i64>({0}));
}

TEST_CASE("collection literal typing uses constraints from sibling graph arguments",
          "[feature:wiring][feature:graph-argument][series:fixed-tsl][declaration:generic]") {
    const auto forward = graph([](wp<TS<SCALAR>> value, wp<TSL<TS<SCALAR>, 2>>) { return value; });
    const auto tested = [&] { return forward(operators::const_(i64{7}), Literal{{0, i64{11}}}); };

    CHECK(run_graph(tested).equals<i64>({7}));
}

TEST_CASE("variadic graph forwarding preserves scalar origin",
          "[feature:wiring][feature:variadic-wiring][feature:operator][feature:graph-argument][scalar:symbol]") {
    using INPUT = Union<"SCALAR_OR_SERIES", symbol, TS<symbol>>;

    auto select = operator_<auto(INPUT) -> TS<i64>>{"variadic_scalar_origin", {"value"}};
    select.overload(graph("name"_n = "scalar", [](Scalar<symbol>) { return operators::const_(i64{1}); }));
    select.overload(graph("name"_n = "series", [](wp<TS<symbol>>) { return operators::const_(i64{2}); }));

    const auto variadic = graph([&](wp<TSB<SCHEMA>, var_args> values) { return select(values[0]); });
    const auto forward = graph([&](wp<TS<symbol>> value) { return variadic(value); });

    CHECK(run_graph([&] { return forward(symbol{"value"}); }).equals<i64>({1}));
    CHECK(run_graph([&] { return forward(operators::const_(symbol{"value"})); }).equals<i64>({2}));
}

TEST_CASE("variadic capture retains a typed collection literal's time-series item type",
          "[feature:wiring][feature:variadic-wiring][feature:graph-argument][scalar:list]") {
    const auto bind = graph([](wp<TS<List<i64>>> value) { return value; });
    const auto capture = graph([](wp<TSB<SCHEMA>, var_args> values) {
        REQUIRE(values.size() == 1);
        const auto &bundle_type = static_cast<const TimeSeriesBundleType &>(values.type());
        CHECK(&bundle_type.item_type(0) == &TS<List<i64>, TimeSeriesGuarantee::const_>::type());
    });

    testing::test_wiring([&] { (void)capture(bind(Literal{i64{3}})); });
}

TEST_CASE("a plain List graph parameter selects its scalar form",
          "[feature:wiring][feature:graph-argument][scalar:list]") {
    const auto sum = node([](List<i64> values) { return values[0] + values[1]; });
    const auto combined_sum = node([](In<TS<i64>> left, In<TS<i64>> right) { return left.value() + right.value(); });
    const auto left_sum = node([](List<i64> values) { return values[0] + values[1]; });
    const auto right_sum = node([](List<i64> values) { return values[0] + values[1]; });
    const auto list_graph = graph([&](List<i64> values) {
        return combined_sum(left_sum(values), right_sum(values));
    });
    CHECK(run_graph([&] { return list_graph(Literal{i64{2}, i64{5}}); }).equals<i64>({14}));
    CHECK(run_graph([&] { return sum(Literal{i64{2}, i64{5}}); }).equals<i64>({7}));
}

TEST_CASE("a plain Set graph parameter selects its scalar form",
          "[feature:wiring][feature:graph-argument][scalar:set]") {
    const auto combined_sum = node([](Set<i64> left, Set<i64> right) {
        const auto sum = [](Set<i64> values) {
            auto result = i64{};
            for (const auto value : values) {
                result += value;
            }
            return result;
        };
        return sum(left) + sum(right);
    });
    const auto set_graph = graph([&](Set<i64> values) { return combined_sum(values, values); });
    CHECK(run_graph([&] { return set_graph(Literal{i64{2}, i64{5}}); }).equals<i64>({14}));
}

TEST_CASE("a plain Dict graph parameter selects its scalar form",
          "[feature:wiring][feature:graph-argument][scalar:dict]") {
    const auto combined_sum = node([](Dict<i64, i64> left, Dict<i64, i64> right) {
        return left.at(1) + left.at(3) + right.at(1) + right.at(3);
    });
    const auto dict_graph = graph([&](Dict<i64, i64> values) { return combined_sum(values, values); });
    CHECK(run_graph([&] { return dict_graph(Literal{{i64{1}, i64{2}}, {i64{3}, i64{5}}}); })
              .equals<i64>({14}));
}

TEST_CASE("a plain Bundle graph parameter selects its scalar form",
          "[feature:wiring][feature:graph-argument][scalar:hierarchical]") {
    const auto combined_sum = node([](Bundle<ScalarCollectionBundle> left, Bundle<ScalarCollectionBundle> right) {
        return scalar_cast<i64>(left[0]).value() + scalar_cast<i64>(left[1]).value() +
               scalar_cast<i64>(right[0]).value() + scalar_cast<i64>(right[1]).value();
    });
    const auto bundle_graph = graph([&](Bundle<ScalarCollectionBundle> values) {
        return combined_sum(values, values);
    });
    CHECK(run_graph([&] { return bundle_graph(Literal{{"first", i64{2}}, {"second", i64{5}}}); })
              .equals<i64>({14}));
}

TEST_CASE("a plain Tuple graph parameter selects its scalar form",
          "[feature:wiring][feature:graph-argument][scalar:tuple]") {
    const auto combined_sum = node([](Tuple<i64, i64> left, Tuple<i64, i64> right) {
        return left.get<0>() + left.get<1>() + right.get<0>() + right.get<1>();
    });
    const auto tuple_graph = graph([&](Tuple<i64, i64> values) { return combined_sum(values, values); });
    CHECK(run_graph([&] { return tuple_graph(Literal{i64{2}, i64{5}}); }).equals<i64>({14}));
}

TEST_CASE("plain optional collection graph parameters retain their scalar view",
          "[feature:wiring][feature:graph-argument][scalar:list][validity:optional]") {
    const auto sum = node([](std::optional<List<i64>> values) {
        return values ? (*values)[0] + (*values)[1] : i64{-1};
    });
    const auto read = graph([&](std::optional<List<i64>> values) { return sum(values); });
    const auto owner = ScalarValue<List<i64>>{std::array<i64, 2>{2, 5}};
    const auto values = std::optional<List<i64>>{owner.view().value()};

    CHECK(run_graph([&] { return read(values); }).equals<i64>({7}));
    CHECK(run_graph([&] { return read(std::optional<List<i64>>{}); }).equals<i64>({-1}));
}

TEST_CASE("wiring arguments preserve the scalar data mode",
          "[feature:wiring][feature:graph-argument][scalar:integer]") {
    const auto value = ScalarValue<i64>{i64{7}};
    const auto source = details::scalar_data(value);
    const auto argument = WiringArgument{value};
    const auto scalar = argument.scalar();

    CHECK(details::scalar_data(scalar).mode() == source.mode());
    CHECK(scalar_cast<i64>(scalar).value() == 7);
}

TEST_CASE("collection literals prefer a scalar overload over its time-series form",
          "[feature:operator][feature:wiring][feature:graph-argument][scalar:list][series:value]") {
    using INPUT = Union<"SCALAR_OR_SERIES_LIST", List<i64>, TS<List<i64>>>;

    auto select = operator_<auto(INPUT) -> TS<i64>>{"list_literal_form", {"value"}};
    select.overload(graph("name"_n = "scalar", [](Scalar<List<i64>>) { return operators::const_(i64{1}); }));
    select.overload(graph("name"_n = "series", [](wp<TS<List<i64>>>) { return operators::const_(i64{2}); }));

    CHECK(run_graph([&] { return select(Literal{i64{1}, i64{2}}); }).equals<i64>({1}));
}

TEST_CASE("time-series-only unions accept scalar arguments",
          "[feature:wiring][feature:type-system][scalar:integer][series:value]") {
    using INPUT = Union<"TIME_SERIES_INPUT", TS<i64>, TS<double>>;

    auto identity = operator_<auto(INPUT) -> TS<i64>>{"time_series_union_scalar", {"value"}};
    identity.overload(graph([](wp<TS<i64>> value) { return value; }));

    CHECK(run_graph([&] { return identity(i64{7}); }).equals<i64>({7}));
}

TEST_CASE("combined scalar and literal preferences keep crossed overloads ambiguous",
          "[feature:operator][feature:wiring][scalar:integer][scalar:list][series:value]") {
    using VALUE = Union<"SCALAR_OR_SERIES", i64, TS<i64>>;
    using ITEMS = Union<"LIST_OR_SERIES", List<i64>, TS<List<i64>>>;

    auto select = operator_<auto(VALUE, ITEMS) -> TS<i64>>{"crossed_literal_forms", {"value", "items"}};
    select.overload(graph("name"_n = "scalar_value", [](Scalar<i64>, wp<TS<List<i64>>>) {
        return operators::const_(i64{1});
    }));
    select.overload(graph("name"_n = "scalar_list", [](wp<TS<i64>>, Scalar<List<i64>>) {
        return operators::const_(i64{2});
    }));

    try {
        testing::test_wiring([&] { (void)select(i64{1}, Literal{i64{2}, i64{3}}); });
        FAIL("expected scalar and literal preferences to remain crossed");
    } catch (const WiringError &error) {
        REQUIRE(error.diagnostic());
        CHECK(error.diagnostic()->ambiguous);
        CHECK(error.diagnostic()->candidates.size() == 2);
    }
}

TEST_CASE("literal overload matching does not reuse a cached selection",
          "[feature:operator][feature:wiring][feature:graph-argument]") {
    using INPUT = Union<"LISTS", TS<List<i64>>, TS<List<string>>>;

    auto select = operator_<auto(INPUT) -> TS<i64>>{"literal_cache_bypass", {"value"}};
    select.overload(graph("name"_n = "integer_list", [](wp<TS<List<i64>>>) {
        return operators::const_(i64{1});
    }));
    select.overload(graph("name"_n = "string_list", [](wp<TS<List<string>>>) {
        return operators::const_(i64{2});
    }));

    const auto combine = node([](i64 integer_result, i64 string_result) {
        return integer_result * 10 + string_result;
    });
    const auto result = [&] {
        auto integers = Literal{i64{1}, i64{2}};
        auto strings = Literal{std::string{"value"}};
        return combine(select(integers), select(strings));
    };

    CHECK(run_graph(result).equals<i64>({12}));
}

TEST_CASE("typed collection literals retain their const guarantee through generic forwarding",
          "[feature:wiring][feature:graph-argument][scalar:list][guarantee:const]") {
    const auto bind = graph([](wp<TS<List<i64>>> value) { return value; });
    auto identity = operator_<auto(TS_T) -> TS_T>{"literal_identity", {"value"}};
    identity.overload(graph([](wp<TS_T> value) { return value; }));

    testing::test_wiring([&] {
        const auto bound = bind(Literal{i64{3}});
        const auto result = identity(bound);
        CHECK(&result.type() == &TS<List<i64>, TimeSeriesGuarantee::const_>::type());
    });
}

TEST_CASE("an explicitly declared time-series node input accepts a scalar",
          "[feature:wiring][feature:graph-argument][scalar:integer][series:value][guarantee:const]") {
    const auto copy = node([](In<TS<i64>> value, Out<TS<i64>> output) { output.set(*value); });

    CHECK(run_graph([&] { return copy(i64{7}); }).equals<i64>({7}));
}

TEST_CASE("an unused collection literal does not wire a source node",
          "[feature:wiring][feature:graph-argument][scalar:list][series:value]") {
    const auto independent = node(eval = [](Out<TS<i64>> output) { output.set(9); }, schedule_on_start = true);
    const auto ignore = graph([&](wp<TS<List<i64>>>) { return independent(); });

    testing::test_wiring([&] {
        const auto result = ignore(Literal{i64{1}, i64{2}});
        REQUIRE(result.has_output());
        auto &wiring = WiringContext::current().wiring();
        (void)wiring.complete_pending_wiring(result);
        CHECK(wiring.nodes().size() == 1);
    });
}

TEST_CASE("an unused opaque list literal does not copy its elements during normalization",
          "[feature:wiring][feature:graph-argument][scalar:list][scalar:opaque][series:value]") {
    using ITEM = Opaque<CopyCounted>;

    auto item = ScalarValue<ITEM>{CopyCounted{1}};
    auto literal = Literal{literal::ScalarLiteral(item.view())};
    const auto copies_after_literal_ownership = CopyCounted::copies;
    const auto independent = node(eval = [](Out<TS<i64>> output) { output.set(9); }, schedule_on_start = true);
    const auto ignore = graph([&](wp<TS<List<ITEM>>>) { return independent(); });

    testing::test_wiring([&] {
        const auto result = ignore(std::move(literal));
        REQUIRE(result.has_output());
        CHECK(CopyCounted::copies == copies_after_literal_ownership);
    });
}

TEST_CASE("a consumed scalar time-series literal is converted during materialization",
          "[feature:wiring][feature:graph-argument][scalar:list][series:value]") {
    const auto sum = node([](In<TS<List<i64>>> values) {
        return values.value_view()[0].value() + values.value_view()[1].value();
    });
    const auto read = graph([&](wp<TS<List<i64>>> values) { return sum(values); });
    const auto tested = [&] { return read(Literal{i64{4}, i64{6}}); };

    CHECK(run_graph(tested).equals<i64>({10}));
}

TEST_CASE("literal matching rejects an underconstrained generic time-series parameter",
          "[feature:wiring][feature:graph-argument][declaration:generic]") {
    auto identity = operator_<auto(TS_T) -> TS_T>{"underconstrained_literal", {"value"}};
    identity.overload(graph([](wp<TS_T> value) { return value; }));

    CHECK_THROWS_AS(testing::test_wiring([&] { (void)identity(Literal(i64{7})); }), WiringError);
}

TEST_CASE("an explicit scalar type seed resolves a generic literal input",
          "[feature:wiring][feature:graph-argument][declaration:generic]") {
    using VALUE = ScalarVariable<"LITERAL_VALUE">;

    auto identity = operator_<VALUE, auto(TS<VALUE>) -> TS<VALUE>>{"seeded_literal", {"value"}};
    identity.overload(graph([](wp<TS<VALUE>> value) { return value; }));
    const auto tested = [&] { return identity[type<VALUE> = type<i64>](Literal(i64{7})); };

    CHECK(run_graph(tested).equals<i64>({7}));
}

TEST_CASE("literal time-series shape errors are reported during wiring",
          "[feature:wiring][feature:graph-argument][series:fixed-tsl]") {
    const auto read = graph([](wp<TSL<TS<i64>, 2>> values) { return values; });

    CHECK_THROWS_AS(testing::test_wiring([&] { (void)read(Literal{{"bad", i64{1}}}); }), WiringError);
    CHECK_THROWS_AS(testing::test_wiring([&] { (void)read(Literal{{2, i64{1}}}); }), WiringError);
}

TEST_CASE("root sentinel literals preserve ordinary guarantee resolution",
          "[feature:wiring][feature:graph-argument][series:value][guarantee:ordinary]") {
    constexpr auto G = guarantee_variable<"ROOT_SENTINEL_GUARANTEE", TimeSeriesGuarantee::ordinary>;
    const auto read = graph([](wp<TS<i64, G>> value) { return value; });

    testing::test_wiring([&] {
        const auto result = read(Literal(literal::INVALID));
        CHECK(&result.type() == &TS<i64, TimeSeriesGuarantee::ordinary>::type());
    });
}

TEST_CASE("root sentinel literals do not satisfy a stronger explicit guarantee",
          "[feature:wiring][feature:graph-argument][series:value][guarantee:const]") {
    const auto read = graph([](wp<TS<i64, TimeSeriesGuarantee::const_>> value) { return value; });

    CHECK_THROWS_AS(testing::test_wiring([&] { (void)read(Literal(literal::INVALID)); }), WiringError);
}

TEST_CASE("literal matching reports structurally ambiguous collection alternatives",
          "[feature:wiring][feature:graph-argument][scalar:dict][series:tsd]") {
    using MAPPING = Union<"MAPPING", TS<Dict<string, i64>>, TSD<string, TS<i64>>>;

    auto read = operator_<auto(MAPPING) -> TS<i64>>{"ambiguous_dictionary_literal", {"value"}};
    read.overload(graph("name"_n = "scalar_dictionary", [](wp<TS<Dict<string, i64>>>) {
        return operators::const_(i64{1});
    }));
    read.overload(graph("name"_n = "time_series_dictionary", [](wp<TSD<string, TS<i64>>>) {
        return operators::const_(i64{2});
    }));

    CHECK_THROWS_AS(testing::test_wiring([&] { (void)read(Literal{{"key", i64{1}}}); }), WiringError);
}
