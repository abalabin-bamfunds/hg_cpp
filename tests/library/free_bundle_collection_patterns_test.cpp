#include <hg/graph.hpp>
#include <hg/library.hpp>
#include <hg/map.hpp>
#include <hg/nested.hpp>
#include <hg/node.hpp>
#include <hg/operators.hpp>
#include <hg/reduce.hpp>
#include <hg/run_graph.hpp>
#include <hg/service.hpp>
#include <hg/service_catalogue.hpp>
#include <hg/switch.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/tsd/tsd_type.hpp>

#include <catch2/catch_test_macros.hpp>

#include <optional>

using namespace hg;
using namespace hg::literals;

namespace {

template <template <typename, auto...> typename Field> struct CollectionFields {
    Field<TSD<i64, TS<i64>>> left;
    Field<TSD<i64, TS<i64>>> right;
};

template <template <typename, auto...> typename Field> struct CapturedOrder {
    Field<TS<i64>> value;
    Field<TSS<i64>> keys;
    Field<TS<bool>> ready;
};

template <template <typename, auto...> typename Field> struct SameTypeOrder {
    Field<TS<i64>> left;
    Field<TS<i64>> right;
};

template <template <typename, auto...> typename Field> struct NestedOrder {
    Field<TS<i64>> first;
    Field<TS<i64>> second;
};

template <template <typename, auto...> typename Field> struct OuterOrder {
    Field<TSB<NestedOrder>> child;
    Field<TS<i64>> marker;
};

const auto add_values = node([](i64 left, i64 right) { return left + right; });

const auto add_graph = graph([](wp<TS<i64>> left, wp<TS<i64>> right) { return add_values(left, right); });

const auto sum_values = graph([](wp<TSD<i64, TS<i64>>> values) {
    return reduce(add_graph, values, "default"_n = i64{0});
});

const auto make_fields = graph([](wp<TSD<i64, TS<i64>>> left, wp<TSD<i64, TS<i64>>> right) {
    return bundle<CollectionFields>("left"_n = left, "right"_n = right);
});

const auto sum_fields = graph([](wp<TSB<CollectionFields>> fields) {
    return add_graph(sum_values(fields->left), sum_values(fields->right));
});

const auto copy_scalar_dictionary = node([](In<TSD<i64, TS<i64>>> input, Out<TSD<i64, TS<i64>>> output) {
    output.copy_tick(input);
});

const auto copy_nested_values = node([](In<TSD<i64, TSD<i64, TSD<i64, TS<i64>>>>> input,
                                        Out<TSD<i64, TSD<i64, TSD<i64, TS<i64>>>>> output) {
    output.copy_tick(input);
});

} // namespace

TEST_CASE("a nested graph reads independent collection fields from a free bundle",
          "[feature:nested-graph][feature:reduce][series:tsb][series:tsd][representation:free]"
          "[shape:nested][transition:update]") {
    const auto tested = [=](wp<TSD<i64, TS<i64>>> left, wp<TSD<i64, TS<i64>>> right) {
        return nested(sum_fields, operators::const_(true), make_fields(left, right));
    };

    const auto actual = run_graph(tested,
                                  {{{1, 10}}, {{1, 11}}, literal::SKIP},
                                  {{{2, 20}}, literal::SKIP, {{2, 22}}});

    CHECK(actual.equals<i64>({30, 31, 33}));
}

TEST_CASE("a reference service returns reordered fields from a free bundle",
          "[feature:service][series:tsb][series:tss][representation:free][schema:named]") {
    const auto states = reference_service<auto()->TSB<CapturedOrder>>{"reordered_states"};
    const auto verify = [&](auto implementation) {
        auto catalogue = ServiceCatalogue{};
        const auto tested = [&](wp<TS<i64>> value, wp<TSS<i64>> keys, wp<TS<bool>> ready) {
            catalogue.register_impl(states, implementation, value, keys, ready);
            return states();
        };
        const auto actual = run_graph(tested, GraphRunOptions{.services = &catalogue}, {10}, {{1, 2}}, {true});
        CHECK(actual.equals({{{"value", 10}, {"keys", {1, 2}}, {"ready", true}}}));
    };

    SECTION("typed combine") {
        const auto implementation = graph([](wp<TS<i64>> value, wp<TSS<i64>> keys, wp<TS<bool>> ready) {
            const auto combined = operators::combine[type<TSB<CapturedOrder>>]("ready"_n = ready, "value"_n = value,
                                                                                "keys"_n = keys);
            const auto *type = type_cast<TimeSeriesBundleType>(&combined.type());
            REQUIRE(type != nullptr);
            CHECK(type->item_name(0).text() == "value");
            CHECK(type->item_name(1).text() == "keys");
            CHECK(type->item_name(2).text() == "ready");
            return combined;
        });
        verify(implementation);
    }

    SECTION("anonymous free bundle") {
        const auto implementation = graph([](wp<TS<i64>> value, wp<TSS<i64>> keys, wp<TS<bool>> ready) {
            return bundle("ready"_n = ready, "value"_n = value, "keys"_n = keys);
        });
        verify(implementation);
    }
}

TEST_CASE("a reference service returns same-typed fields in declared order",
          "[feature:service][series:tsb][representation:free][schema:named]") {
    const auto states = reference_service<auto()->TSB<SameTypeOrder>>{"same_type_states"};
    const auto implementation = graph([](wp<TS<i64>> left, wp<TS<i64>> right) {
        return bundle("right"_n = right, "left"_n = left);
    });
    auto catalogue = ServiceCatalogue{};

    const auto tested = [&](wp<TS<i64>> left, wp<TS<i64>> right) {
        catalogue.register_impl(states, implementation, left, right);
        return states();
    };
    const auto actual = run_graph(tested, GraphRunOptions{.services = &catalogue}, {10}, {20});

    CHECK(actual.equals({{{"left", 10}, {"right", 20}}}));
}

TEST_CASE("a reordered typed TSB exposes nested fields in declaration order",
          "[feature:wiring][series:tsb][representation:free][schema:named][shape:nested]") {
    const auto observe = node([](i64 first, i64 second, i64 marker) { return first * 100 + second * 10 + marker; });
    const auto tested = [&](wp<TS<i64>> first, wp<TS<i64>> second, wp<TS<i64>> marker) {
        const auto child = bundle("second"_n = second, "first"_n = first);
        const auto source = bundle("marker"_n = marker, "child"_n = child);
        const auto value = wp<TSB<OuterOrder>>{source};
        const auto nested = value->child;

        CHECK(type_cast<TimeSeriesBundleType>(&value.type())->item_name(0).text() == "child");
        CHECK(type_cast<TimeSeriesBundleType>(&nested.type())->item_name(0).text() == "first");
        return observe(nested->first, nested->second, value->marker);
    };

    CHECK(run_graph(tested, {1}, {2}, {3}).equals<i64>({123}));
}

TEST_CASE("args expands a reordered typed TSB in declaration order and preserves scalars",
          "[feature:wiring][feature:variadic-wiring][series:tsb][schema:named][representation:free]") {
    const auto receive = graph([](wp<TS<i64>> left, i64 right) { return add_values(left, right); });
    const auto tested = [&](wp<TS<i64>> left) {
        const auto source = bundle("right"_n = i64{5}, "left"_n = left);
        const auto value = wp<TSB<SameTypeOrder>>{source};
        return receive(args(value));
    };

    CHECK(run_graph(tested, {1, 2}).equals<i64>({6, 7}));
}

TEST_CASE("mapped free bundle collection fields update independently per outer key",
          "[feature:map][feature:reduce][series:tsb][series:tsd][representation:free]"
          "[shape:nested][transition:update][transition:removal]") {
    const auto tested = [=](wp<TSD<i64, TSD<i64, TS<i64>>>> left,
                            wp<TSD<i64, TSD<i64, TS<i64>>>> right) {
        return copy_scalar_dictionary(map(sum_fields, map(make_fields, left, right)));
    };

    const auto actual = run_graph(tested,
                                  {{{1, {{1, 10}}}, {2, {{1, 5}}}},
                                   {{1, {{1, 12}}}},
                                   {{2, literal::REMOVE}}},
                                  {{{1, {{2, 20}}}, {2, {{2, 2}}}}, literal::SKIP, {{2, literal::REMOVE}}});

    CHECK(actual.equals({{{1, 30}, {2, 7}}, {{1, 32}}, {{2, literal::REMOVE}}}));
}

TEST_CASE("nested maps preserve free bundle collection field removals at each key level",
          "[feature:map][series:tsb][series:tsd][representation:free][shape:deeply-nested]"
          "[transition:removal]") {
    const auto map_fields = graph([](wp<TSD<i64, TSD<i64, TS<i64>>>> left,
                                    wp<TSD<i64, TSD<i64, TS<i64>>>> right) {
        return map(make_fields, left, right);
    });

    const auto project_left = graph([](wp<TSB<CollectionFields>> fields) { return fields->left; });

    const auto project_inner = graph([=](wp<TSD<i64, TSB<CollectionFields>>> fields) {
        return map(project_left, fields);
    });

    const auto tested = [=](wp<TSD<i64, TSD<i64, TSD<i64, TS<i64>>>>> left,
                            wp<TSD<i64, TSD<i64, TSD<i64, TS<i64>>>>> right) {
        return copy_nested_values(map(project_inner, map(map_fields, left, right)));
    };

    const auto actual = run_graph(tested,
                                  {{{1, {{10, {{1, 10}, {2, 20}}}, {20, {{3, 30}}}}}},
                                   {{1, {{10, {{2, literal::REMOVE}}}}}},
                                   {{1, {{10, {{1, literal::REMOVE}}}}}},
                                   literal::SKIP,
                                   {{1, {{20, literal::REMOVE}}}},
                                   literal::SKIP,
                                   {{1, {{10, {{1, 40}}}, {20, {{3, 50}}}}}}},
                                  {{{1, {{10, {{1, 100}}}, {20, {{3, 300}}}}}},
                                   literal::SKIP,
                                   literal::SKIP,
                                   {{1, {{10, {{1, 101}}}}}},
                                   {{1, {{20, literal::REMOVE}}}},
                                   {{1, {{10, {{2, 200}}}}}},
                                   literal::SKIP});

    CHECK(actual.equals({{{1, {{10, {{1, 10}, {2, 20}}}, {20, {{3, 30}}}}}},
                         {{1, {{10, {{2, literal::REMOVE}}}}}},
                         {{1, {{10, {{1, literal::REMOVE}}}}}},
                         literal::SKIP,
                         {{1, {{20, literal::REMOVE}}}},
                         literal::SKIP,
                         {{1, {{10, {{1, 40}}}, {20, {{3, 50}}}}}}}));
}

TEST_CASE("a switched free bundle collection field samples updates on reentry",
          "[feature:nested-graph][feature:switch][feature:reduce][series:tsb][series:tsd]"
          "[representation:free][feature:sampling][transition:update]") {
    const auto consume_selected = graph([](wp<TS<bool>> choose_left,
                                           wp<TSB<CollectionFields>> first,
                                           wp<TSB<CollectionFields>> second) {
        const auto selected = switch_(choose_left,
                                      cases{case_(true, [](auto row, auto) { return row->left; }),
                                            case_(false, [](auto, auto row) { return row->left; })},
                                      first, second);
        return sum_values(selected);
    });

    const auto tested = [=](wp<TS<bool>> choose_left,
                            wp<TSD<i64, TS<i64>>> left, wp<TSD<i64, TS<i64>>> right) {
        const auto first = make_fields(left, left);
        const auto second = make_fields(right, right);
        return nested(consume_selected, operators::const_(true), choose_left, first, second);
    };

    const auto actual = run_graph(tested,
                                  {true, literal::SKIP, false, literal::SKIP, true},
                                  {{{1, 10}}, literal::SKIP, literal::SKIP, {{1, 11}}, literal::SKIP},
                                  {{{1, 100}}, {{1, 101}}, literal::SKIP, literal::SKIP, literal::SKIP});

    CHECK(actual.equals({10, literal::SKIP, 101, literal::SKIP, 11}));
}

TEST_CASE("a stopped nested graph samples the current free bundle collection field on restart",
          "[feature:nested-graph][feature:reduce][series:tsb][series:tsd][representation:free]"
          "[shape:nested][transition:stop][transition:restart]") {
    const auto consume = graph([](wp<TSB<CollectionFields>> fields) { return sum_values(fields->left); });

    const auto tested = [=](wp<TS<bool>> run, wp<TSD<i64, TS<i64>>> values) {
        return nested(consume, run, make_fields(values, values));
    };

    const auto actual = run_graph(tested,
                                  {true, true, false, false, true},
                                  {{{1, 10}}, {{1, 11}}, {{1, 12}}, {{1, 13}}, literal::SKIP});

    CHECK(actual.equals<i64>({10, 11, std::nullopt, std::nullopt, 13}));
    CHECK(actual.event_count() == 4);
    CHECK(actual.visit_tick(2, [](const TimeSeriesType &, bool valid, util::buffer_reader &) { CHECK_FALSE(valid); }));
    CHECK_FALSE(actual.visit_tick(3, [](const TimeSeriesType &, bool, util::buffer_reader &) {}));
}

TEST_CASE("two free bundle fields keep observing their shared collection source",
          "[feature:nested-graph][feature:reduce][series:tsb][series:tsd][representation:free]"
          "[transition:update][transition:removal]") {
    const auto tested = [=](wp<TSD<i64, TS<i64>>> values) {
        return nested(sum_fields, operators::const_(true), make_fields(values, values));
    };

    const auto actual = run_graph(tested, {{{1, 10}}, {{1, 12}}, {{1, literal::REMOVE}}, {{1, 5}}});

    CHECK(actual.equals<i64>({20, 24, 0, 10}));
}

TEST_CASE("a free bundle collection field crosses two nested graph boundaries",
          "[feature:nested-graph][feature:reduce][series:tsb][series:tsd][representation:free]"
          "[shape:doubly-nested][transition:update]") {
    const auto inner = graph([](wp<TSB<CollectionFields>> fields) {
        return nested(sum_fields, operators::const_(true), fields);
    });

    const auto tested = [=](wp<TS<bool>> outer_run, wp<TSD<i64, TS<i64>>> values) {
        return nested(inner, outer_run, make_fields(values, values));
    };

    const auto actual = run_graph(tested,
                                  {true, true, false, true},
                                  {{{1, 10}}, {{1, 11}}, {{1, 12}}, {{1, 13}}});

    CHECK(actual.equals<i64>({20, 22, std::nullopt, 26}));
    CHECK(actual.event_count() == 4);
}
