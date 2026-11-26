#include <hg/graph.hpp>
#include <hg/map.hpp>
#include <hg/node.hpp>
#include <hg/operators.hpp>
#include <hg/reduce.hpp>
#include <hg/reduce/details/default_reduce_wiring.hpp>
#include <hg/reduce/details/reduce_graph_argument.hpp>
#include <hg/run_graph.hpp>
#include <hg/switch.hpp>
#include <hg/testing/test_wiring.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/tsd/tsd_type.hpp>
#include <hg/time_series/tsl/tsl.hpp>
#include <hg/type/type_of.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <optional>

namespace {

using namespace hg;
using namespace hg::literals;

template <template <typename, auto...> typename Field> struct ReduceBundle {
    Field<TS<i64>> left;
    Field<TS<i64>> right;
};

const auto add_values = node([](i64 left, i64 right) { return left + right; });

const auto add_graph = graph("name"_n = "add_values_for_reduce", [](wp<TS<i64>> left, wp<TS<i64>> right) {
    return add_values(left, right);
});

const auto defaulted_type_add_graph = graph(
    {"left"_n, "type"_n = AUTO_RESOLVE, "right"_n},
    [](wp<TS<SCALAR>> left, TypeOf<SCALAR> type, wp<TS<SCALAR>> right) {
        CHECK(&type.type() == &cpp_scalar_type<i64>());
        return add_values(left, right);
    });

TEST_CASE("reduce combines all valid TSD items through nested reducer graphs",
          "[feature:reduce][feature:nested-graph][series:tsd][shape:nested]") {
    const auto tested = [](wp<TSD<i64, TS<i64>>> values) {
        return reduce(add_graph, values);
    };

    const auto actual = hg::run_graph(tested, {{{1, 1}, {2, 4}}, {{1, 2}, {2, 5}}, {{1, 3}, {2, 6}}});

    CHECK(actual.equals<i64>({5, 7, 9}));
}

TEST_CASE("reduce passes inputs positionally to positional-only reducer parameters",
          "[feature:reduce][feature:nested-graph][feature:wiring-defaults][series:tsd]") {
    const auto positional_add = graph(
        {{"left"_n, positional_only}, {"right"_n, positional_only}},
        [](wp<TS<i64>> left, wp<TS<i64>> right) { return add_values(left, right); });
    const auto tested = [&](wp<TSD<i64, TS<i64>>> values) { return reduce(positional_add, values); };

    CHECK(hg::run_graph(tested, {{{1, 2}, {2, 4}}, {{1, 3}, {2, 5}}}).equals<i64>({6, 8}));
}

TEST_CASE("reduce accepts a reducer graph with a lowered constant result",
          "[feature:reduce][feature:nested-graph][feature:constant][series:tsd]") {
    const auto constant = graph([](wp<TS<i64>>, wp<TS<i64>>) { return operators::const_(i64{7}); });
    const auto tested = [&](wp<TSD<i64, TS<i64>>> values) { return reduce(constant, values); };
    CHECK(hg::run_graph(tested, {{{1, 1}, {2, 4}}, {{1, 2}, {2, 5}}, {{2, literal::REMOVE}}, {{2, 8}}})
              .equals<i64>({7, std::nullopt, 2, 7}));
}

TEST_CASE("reduce infers a defaulted reducer type on compact and nested paths",
          "[feature:reduce][feature:nested-graph][series:tsd]") {
    const auto compact_tested = [](wp<TSD<i64, TS<i64>>> values) {
        return reduce(defaulted_type_add_graph, values);
    };
    const auto compact_result =
        hg::run_graph(compact_tested, {{{1, 1}, {2, 4}}, {{1, 2}, {2, 5}}});
    CHECK(compact_result.equals<i64>({5, 7}));

    const auto final_values = node([](Out<TSD<i64, TS<i64, TimeSeriesGuarantee::final>>> output) {
        output[1].set(3);
        output[2].set(4);
    });
    const auto nested_tested = [&] { return reduce(defaulted_type_add_graph, final_values()); };

    CHECK(hg::run_graph(nested_tested).equals<i64>({7}));
}

TEST_CASE("reduce accepts a reducer graph with an inferred output type",
          "[feature:reduce][feature:nested-graph][feature:graph-compilation][series:tsd][series:value]") {
    const auto add = graph(
        "name"_n = "inferred_reduce_output",
        [](wp<TS<i64>> left, wp<TS<i64>> right) -> wp<> { return wp<>{add_values(left, right)}; });

    const auto tested = [&](wp<TSD<i64, TS<i64>>> values) { return reduce(add, values); };

    CHECK(hg::run_graph(tested, {{{1, 1}, {2, 4}}, {{1, 2}, {2, 5}}, {{1, 3}, {2, 6}}})
              .equals<i64>({5, 7, 9}));
}

TEST_CASE("reduce carries an odd item to the next level of its tree",
          "[feature:reduce][feature:nested-graph][series:tsd][shape:nested]") {
    const auto tested = [](wp<TSD<i64, TS<i64>>> values) {
        return reduce(add_graph, values);
    };

    const auto actual = hg::run_graph(tested, {{{1, 1}, {2, 4}, {3, 7}}, {{1, 2}, {2, 5}, {3, 8}}});

    CHECK(actual.equals<i64>({12, 15}));
}

TEST_CASE("compact reduce updates carried leaves at every odd level",
          "[feature:reduce][series:tsd][shape:single-node][transition:update][odd-size]") {
    const auto make_dictionary = node([](In<TS<i64>> count, In<TS<bool>> update,
                                         Out<TSD<i64, TS<i64>>> output) {
        if (*update) {
            output[*count].set(*count + 100);
            return;
        }

        for (auto key = i64{1}; key <= *count; ++key) {
            output[key].set(key);
        }
    });
    const auto tested = [=](wp<TS<i64>> count, wp<TS<bool>> update) {
        return reduce(add_graph, make_dictionary(count, update));
    };

    testing::test_wiring([&] {
        const auto candidate = details::build_reduce_graph_argument_wiring(add_graph, TS<i64>::type(), TypeMap{});
        REQUIRE(std::holds_alternative<details::ReduceCompactGraphWiring>(candidate.graph));
    });

    for (const auto count : {i64{0}, i64{1}, i64{2}, i64{3}, i64{5}, i64{8}, i64{9}, i64{16}}) {
        const auto initial_sum = count * (count + 1) / 2;
        const auto actual = hg::run_graph(tested, {count, count}, {false, true});
        if (count == 0) {
            CHECK(actual.equals<i64>({std::nullopt, i64{100}}));
        } else {
            CHECK(actual.equals<i64>({initial_sum, initial_sum + 100}));
        }
    }
}

TEST_CASE("compact reduce matches a sum oracle across batch membership changes",
          "[feature:reduce][series:tsd][shape:single-node][transition:removal][transition:addition][batch]") {
    const auto make_dictionary = node([](In<TS<i64>> phase, Out<TSD<i64, TS<i64>>> output) {
        if (*phase == 0) {
            for (auto key = i64{1}; key <= 9; ++key) {
                output[key].set(key);
            }
            return;
        }

        if (*phase == 1) {
            output.erase(1);
            output.erase(4);
            output[9].set(109);
            output[10].set(10);
            return;
        }

        if (*phase == 2) {
            output.erase(2);
            output[9].set(209);
            output[11].set(11);
            return;
        }

        output.clear();
    });
    const auto tested = [=](wp<TS<i64>> phase) { return reduce(add_graph, make_dictionary(phase)); };

    const auto actual = hg::run_graph(tested, {0, 1, 2, 3});

    CHECK(actual.equals<i64>({45, 150, 259, std::nullopt}));
}

TEST_CASE("reduce combines final TSD items with a nested reducer",
          "[feature:reduce][feature:nested-graph][series:tsd][shape:nested][guarantee:final]") {
    const auto final_values = node([](Out<TSD<i64, TS<i64, TimeSeriesGuarantee::final>>> output) {
        output[1].set(3);
        output[2].set(4);
    });

    const auto tested = [&] {
        return reduce(add_graph, final_values());
    };

    const auto actual = hg::run_graph(tested);

    CHECK(actual.equals<i64>({7}));
}

TEST_CASE("compact reduce does not propagate a dirty path when a child reducer does not publish",
          "[feature:reduce][series:tsd][shape:single-node][transition:update][notification-suppressed]") {
    const auto suppress_selected_value = graph(
        "name"_n = "suppress_selected_reduce_value", [](wp<TS<i64>> left, wp<TS<i64>> right) -> wp<TS<i64>> {
            const auto selected = node([](In<TS<i64>> left_value, In<TS<i64>> right_value, Out<TS<i64>> output) {
                if (*left_value != 99) {
                    output.set(*left_value + *right_value);
                }
            })(left, right);
            return selected;
        });

    const auto tested = [=](wp<TSD<i64, TS<i64>>> dictionary) {
        return reduce(suppress_selected_value, dictionary);
    };

    const auto actual = hg::run_graph(tested, {{{1, 1}, {2, 2}, {3, 3}, {4, 4}}, {{1, 99}}});

    CHECK(actual.equals<i64>({10, std::nullopt}));
}

TEST_CASE("compact reduce does not republish an unchanged root when membership changes",
          "[feature:reduce][series:tsd][shape:single-node][transition:removal][notification-suppressed]") {
    const auto make_dictionary = node([](In<TS<bool>> initialize, Out<TSD<i64, TS<i64>>> output) {
        if (*initialize) {
            output[10].set(1);
            output[20].set(2);
            output[30].set(3);
            output[40].set(4);
            return;
        }

        const auto updated_key = output.key(1);
        const auto removed_key = output.key(0);
        output[updated_key].set(99);
        output.erase(removed_key);
    });

    const auto suppress_item = node([](In<TS<i64>> left, In<TS<i64>> right, Out<TS<i64>> output) {
        if (*left + *right != 106) {
            output.set(*left + *right);
        }
    });

    const auto suppress_item_with_context = node(
        [](In<TS<i64>> left, In<TS<i64>> right, In<TS<i64>, "factor"_n, context> factor,
           Out<TS<i64>> output) {
            if (*left + *right + *factor != 106) {
                output.set(*left + *right + *factor);
            }
        });

    const auto suppress_selected_value = graph("name"_n = "suppress_selected_reduce_value",
                                               [=](wp<TS<i64>> left, wp<TS<i64>> right) {
                                                   return suppress_item(left, right);
                                               });

    const auto suppress_selected_value_with_context = graph(
        "name"_n = "suppress_selected_reduce_value_with_context",
        [=](wp<TS<i64>> left, wp<TS<i64>> right) { return suppress_item_with_context(left, right); });

    const auto compact_graph = [=](wp<TS<bool>> initialize) {
        return reduce(suppress_selected_value, make_dictionary(initialize));
    };

    const auto fallback_graph = [=](wp<TS<bool>> initialize, wp<TS<i64>> factor) {
        auto context_scope = with_context("factor"_n = factor);
        return reduce(suppress_selected_value_with_context, make_dictionary(initialize));
    };
    const auto compact_output = hg::run_graph(compact_graph, {true, false});
    const auto fallback_output = hg::run_graph(fallback_graph, {true, false}, {0, 0});

    CHECK(compact_output.equals<i64>({10, std::nullopt}));
    CHECK(fallback_output.equals<i64>({10, std::nullopt}));
}

TEST_CASE("nested reduce preserves the reducer selected for reference-backed inputs",
          "[feature:reduce][series:tsd][shape:nested][binding:reference-to-value]") {
    const auto multiply_values = node([](i64 left, i64 right) { return left * right; });

    const auto representation_sensitive_graph = graph(
        "name"_n = "representation_sensitive_reduce",
        [&](wp<TS<i64>> left, wp<TS<i64>> right) {
            if (type_cast<TimeSeriesReferenceType>(&left.type()) != nullptr) {
                return add_values(left, right);
            }
            return multiply_values(left, right);
        });

    const auto tested = [&](wp<TSD<i64, TS<i64>>> dictionary) {
        return reduce(representation_sensitive_graph, dictionary);
    };

    const auto actual = hg::run_graph(tested, {{{1, 3}, {2, 4}}});

    CHECK(actual.equals<i64>({7}));
}

TEST_CASE("nested reduce tracks keys when a sampled TSD reassigns physical item IDs",
          "[feature:reduce][series:tsd][series:reference][feature:item-id-remapping][transition:update][rebind]"
          "[shape:nested]") {
    const auto select_dictionary = node(
        [](In<TS<bool>> use_second, In<REF<TSD<i64, TS<i64>>>> first,
           In<REF<TSD<i64, TS<i64>>>> second, Out<REF<TSD<i64, TS<i64>>>> output) {
            output.copy(*use_second ? second : first);
        });

    const auto tested = [=](wp<TSD<i64, TS<i64>>> first, wp<TSD<i64, TS<i64>>> second,
                            wp<TS<bool>> use_second) {
        const auto selected = select_dictionary(use_second, first, second);
        return reduce(add_graph, selected);
    };

    const auto actual = hg::run_graph(
        tested, {{{10, 2}, {20, 3}, {30, 5}}, {{10, 2}, {20, 3}, {30, 5}},
                 {{10, 2}, {20, 3}, {30, 5}}, {{10, 2}, {20, 3}, {30, 5}}},
        {{{30, 6}, {20, 4}, {10, 3}}, {{30, 6}, {20, 4}, {10, 3}},
         {{30, 6}, {20, 4}, {10, 3}}, {{30, 6}, {20, 4}, {10, 3}}},
        {false, true, false, true});

    CHECK(actual.equals<i64>({10, 13, 10, 13}));
}

TEST_CASE("compact reduce handles addition that reuses an expired physical item ID",
          "[feature:reduce][series:tsd][transition:removal][transition:addition][item-id-reuse]") {
    const auto make_dictionary = node([](In<TS<i64>> phase, Out<TSD<i64, TS<i64>>> output) {
        if (*phase == 0) {
            output[10].set(2);
            output[20].set(3);
            return;
        }

        if (*phase == 1) {
            output.erase(10);
            output[30].set(7);
            return;
        }

        output.erase(30);
        const auto new_item = output[40];
        const auto reused_id = output.item_id(40) == 0;
        new_item.set(reused_id ? i64{11} : i64{1'011});
    });

    const auto tested = [=](wp<TS<i64>> phase) { return reduce(add_graph, make_dictionary(phase)); };

    const auto actual = hg::run_graph(tested, {0, 1, 2});

    REQUIRE(actual.size() == 3);
    CHECK((actual[0] && scalar_cast<i64>(actual[0]->view()).value() == 5));
    CHECK((actual[1] && scalar_cast<i64>(actual[1]->view()).value() == 10));
    CHECK((actual[2] && scalar_cast<i64>(actual[2]->view()).value() == 14));
}

TEST_CASE("compact reduce updates a sparse path in a larger TSD",
          "[feature:reduce][series:tsd][shape:single-node][transition:update][sparse]") {
    const auto make_dictionary = node([](In<TS<bool>> initialize, In<TS<i64>> changed_key,
                                         In<TS<i64>> changed_value, Out<TSD<i64, TS<i64>>> output) {
        if (*initialize) {
            for (auto key = i64{1}; key <= 64; ++key) {
                output[key].set(key);
            }
            return;
        }

        output[*changed_key].set(*changed_value);
    });

    const auto tested = [=](wp<TS<bool>> initialize, wp<TS<i64>> changed_key, wp<TS<i64>> changed_value) {
        return reduce(add_graph, make_dictionary(initialize, changed_key, changed_value));
    };

    const auto actual = hg::run_graph(tested, {true, false}, {32, 32}, {100, 100});

    CHECK(actual.equals<i64>({2080, 2148}));
}

TEST_CASE("compact reduce timestamps a replacement input in its cycle and leaves it unchanged afterward",
          "[feature:reduce][series:tsd][shape:single-node][transition:removal][transition:update]") {
    const auto cycle_two = MIN_DT + EvaluationTime::duration{2};
    const auto cycle_three = MIN_DT + EvaluationTime::duration{3};
    auto retained_cycle_two_timestamp = false;

    const auto observe_inputs = node([&](In<TS<i64>> left, In<TS<i64>> right, Out<TS<i64>> output) {
        retained_cycle_two_timestamp =
            retained_cycle_two_timestamp ||
            ((left.last_updated() == cycle_two && right.last_updated() == cycle_three) ||
             (left.last_updated() == cycle_three && right.last_updated() == cycle_two));
        output.set(*left + *right);
    });

    const auto timestamp_reducer = graph("name"_n = "reduce_input_timestamp", [=](wp<TS<i64>> left,
                                                                                     wp<TS<i64>> right) {
        return observe_inputs(left, right);
    });

    const auto tested = [=](wp<TSD<i64, TS<i64>>> dictionary) {
        return reduce(timestamp_reducer, dictionary);
    };

    testing::test_wiring([&] {
        const auto candidate = details::build_reduce_graph_argument_wiring(
            timestamp_reducer, TS<i64>::type(), TypeMap{});
        CHECK(std::holds_alternative<details::ReduceCompactGraphWiring>(candidate.graph));
    });

    const auto actual = hg::run_graph(
        tested, {{{1, 1}, {2, 2}, {3, 3}}, {{1, literal::REMOVE}}, {{2, 30}}});

    CHECK(actual.equals<i64>({6, 5, 33}));
    CHECK(retained_cycle_two_timestamp);
}

const auto add_values_and_context = node([](i64 left, i64 right, In<TS<i64>, "factor"_n, context> factor) {
    return left + right + *factor;
});

const auto context_add_graph = graph("name"_n = "context_add_for_reduce", [](wp<TS<i64>> left,
                                                                               wp<TS<i64>> right) {
    return add_values_and_context(left, right);
});

TEST_CASE("reduce combines final TSD items through a context-dependent fallback reducer",
          "[feature:reduce][feature:context-time-series][feature:nested-graph][series:tsd][shape:nested]"
          "[guarantee:final]") {
    const auto final_values = node([](Out<TSD<i64, TS<i64, TimeSeriesGuarantee::final>>> output) {
        output[1].set(3);
        output[2].set(4);
    });

    const auto tested = [=](wp<TS<i64>> factor) {
        auto context_scope = with_context("factor"_n = factor);
        return reduce(context_add_graph, final_values());
    };

    const auto actual = hg::run_graph(tested, {10});

    CHECK(actual.equals<i64>({17}));
}

TEST_CASE("reduce retains untouched multi-node results and passive input state",
          "[feature:reduce][series:tsd][shape:chain][activity:passive][validity:optional][transition:update]") {
    // Add a sentinel when the passive input is modified so stale modification state is observable.

    const auto sum_active_left_and_passive_right = node(
        [](In<TS<i64>> left, In<TS<i64>, passive, optional> right, Out<TS<i64>> output) {
            if (left.modified()) {
                output.set(*left + (right.valid() ? *right : i64{}) + (right.modified() ? i64{100} : i64{}));
            }
        });
    const auto copy_reduce_intermediate =
        node([](i64 input) { return input; });

    const auto multi_node_passive_reducer = graph(
        "name"_n = "multi_node_passive_reducer", [=](wp<TS<i64>> left, wp<TS<i64>> right) {
            return copy_reduce_intermediate(sum_active_left_and_passive_right(left, opt(right)));
        });

    const auto tested = [=](wp<TSD<i64, TS<i64>>> dictionary) {
        return reduce(multi_node_passive_reducer, dictionary);
    };

    const auto actual = hg::run_graph(tested, {{{1, 1}, {2, 2}, {3, 3}, {4, 4}}, {{1, 10}}});

    CHECK(actual.equals<i64>({310, 119}));
}

TEST_CASE("reduce adapts a generic lambda to the TSD item type",
          "[feature:reduce][feature:operator][series:tsd][definition:function]") {
    const auto tested = [](wp<TSD<i64, TS<i64>>> values) {
        return reduce([](auto first, auto second) { return add_values(first, second); }, values);
    };

    const auto actual = hg::run_graph(tested, {{{1, 1}, {2, 4}}, {{1, 2}, {2, 5}}});

    CHECK(actual.equals<i64>({5, 7}));
}

TEST_CASE("reduce carries inherited context references into its reducer graphs",
          "[feature:reduce][feature:context-time-series][feature:nested-graph]") {
    const auto tested = [](wp<TSD<i64, TS<i64>>> dictionary, wp<TS<i64>> factor) {
        auto context_scope = with_context("factor"_n = factor);
        return reduce(context_add_graph, dictionary);
    };

    const auto actual = hg::run_graph(tested, {{{1, 1}, {2, 4}}, {{1, 2}, {2, 5}}},
                                            {10, 20});

    CHECK(actual.equals<i64>({15, 27}));
}

TEST_CASE("reduce fallback reads values from reference TSD items with inherited context",
          "[feature:reduce][feature:context-time-series][feature:nested-graph][series:tsd]"
          "[series:reference][binding:reference-to-value][transition:update]") {
    const auto retain_references = node([](In<TS<bool>> install, In<REF<TS<i64>>, passive> first,
                                           In<REF<TS<i64>>, passive> second,
                                           Out<TSD<i64, REF<TS<i64>>>> output) {
        if (*install) {
            output[1].copy(first);
            output[2].copy(second);
        }
    });

    const auto tested = [=](wp<TS<i64>> first_value, wp<TS<i64>> second_value, wp<TS<bool>> install,
                            wp<TS<i64>> factor) {
        auto context_scope = with_context("factor"_n = factor);
        return reduce(context_add_graph, retain_references(install, first_value, second_value));
    };

    const auto actual = hg::run_graph(tested, {3, 4, 5}, {8, 9, 10}, {true, false, false}, {2, 2, 2});

    CHECK(actual.equals<i64>({13, 15, 17}));
}

TEST_CASE("reduce publishes a singleton fallback value after retiring a pair graph",
          "[feature:reduce][feature:nested-graph][series:tsd][shape:nested]"
          "[transition:removal][transition:update]") {
    const auto tested = [=](wp<TSD<i64, TS<i64>>> dictionary, wp<TS<i64>> factor) {
        auto context_scope = with_context("factor"_n = factor);
        return reduce(context_add_graph, dictionary);
    };

    const auto actual = hg::run_graph(tested,
                                            {{{1, 3}, {2, 5}}, {{1, 4}, {2, literal::REMOVE}}, {{1, 7}}},
                                            {2, 2, 2});

    CHECK(actual.equals<i64>({10, 4, 7}));
}

TEST_CASE("reduce fallback refreshes a singleton reference item after selection cleanup",
          "[feature:reduce][feature:context-time-series][feature:nested-graph][series:tsd]"
          "[series:reference][binding:reference-to-value][transition:update][transition:invalidation]"
          "[transition:revalidation]") {
    const auto retain_reference = node([](In<TS<bool>> install, In<REF<TS<i64>>, passive> target,
                                          Out<TSD<i64, REF<TS<i64>>>> output) {
        if (*install) {
            output[1].copy(target);
        }
    });

    const auto tested = [=](wp<TS<i64>> command, wp<TS<bool>> install, wp<TS<i64>> factor) {
        auto context_scope = with_context("factor"_n = factor);
        return reduce(context_add_graph, retain_reference(install, command));
    };

    const auto actual = hg::run_graph(tested, {5, literal::INVALID, 9}, {true, false, false}, {2, 2, 2});

    CHECK(actual.equals<i64>({5, std::nullopt, 9}));
}

TEST_CASE("reduce updates its tree when TSD membership changes and uses the default only when empty",
          "[feature:reduce][feature:nested-graph][series:tsd][validity:optional]") {
    const auto tested = [](wp<TSD<i64, TS<i64>>> dictionary) {
        return reduce(add_graph, dictionary, "default"_n = i64{20});
    };

    const auto actual = hg::run_graph(
        tested, {{{1, 1}, {2, 4}}, {{1, 2}, {2, literal::REMOVE}}, {{1, 3}, {2, 6}},
                 {{1, literal::REMOVE}, {2, literal::REMOVE}}});

    REQUIRE(actual.size() == 4);
    CHECK(actual[0].has_value());
    CHECK(actual[1].has_value());
    CHECK(actual[2].has_value());
    CHECK(actual[3].has_value());
    CHECK(scalar_cast<i64>(actual[0]->view()).value() == 5);
    CHECK(scalar_cast<i64>(actual[1]->view()).value() == 2);
    CHECK(scalar_cast<i64>(actual[2]->view()).value() == 9);
    CHECK(scalar_cast<i64>(actual[3]->view()).value() == 20);
}

TEST_CASE("reduce omits invalid items while valid items remain",
          "[feature:reduce][series:tsd][validity:optional][transition:invalidation]") {
    const auto tested = [](wp<TSD<i64, TS<i64>>> dictionary) {
        return reduce(add_graph, dictionary, "default"_n = i64{20});
    };
    const auto actual = hg::run_graph(tested, {{{1, 5}, {2, literal::INVALID}}});

    CHECK(actual.equals<i64>({5}));
}

TEST_CASE("reduce uses the default when a valid TSD has keys but no valid items",
          "[feature:reduce][series:tsd][validity:optional][transition:invalidation]") {
    const auto tested = [](wp<TSD<i64, TS<i64>>> dictionary) {
        return reduce(add_graph, dictionary, "default"_n = i64{20});
    };
    const auto actual = hg::run_graph(tested, {{{1, literal::INVALID}, {2, literal::INVALID}}});

    CHECK(actual.equals<i64>({20}));
}

const auto namespace_scope_reduce_with_default = graph(
    "name"_n = "namespace_scope_reduce_with_default",
    [](wp<TSD<i64, TS<i64>>> dictionary) -> wp<TS<i64>> {
        return wp<TS<i64>>{reduce(add_graph, dictionary, "default"_n = i64{20})};
    });

TEST_CASE("reduce uses the default when a valid TSD is empty",
          "[feature:reduce][series:tsd][validity:optional][transition:removal]") {
    const auto actual = hg::run_graph(namespace_scope_reduce_with_default, {{}});

    CHECK(actual.equals<i64>({20}));
}

TEST_CASE("reduce does not use the default when the TSD is invalid",
          "[feature:reduce][series:tsd][validity:optional][transition:invalidation]") {
    const auto tested = [](wp<TSD<i64, TS<i64>>> dictionary) {
        return reduce(add_graph, dictionary, "default"_n = i64{20});
    };
    const auto actual = hg::run_graph(tested, {literal::SKIP});

    CHECK(actual.equals<i64>({std::nullopt}));
}

TEST_CASE("reduce follows a stable reference to a single TSD item",
          "[feature:reduce][series:tsd][series:reference][transition:update][transition:invalidation]"
          "[transition:revalidation]") {
    const auto retain_reference = node([](In<TS<bool>> install, In<REF<TS<i64>>, passive> target,
                                          Out<TSD<i64, REF<TS<i64>>>> output) {
        if (*install) {
            output[1].copy(target);
        }
    });

    const auto tested = graph(
        "name"_n = "reduce_tracks_single_referenced_item",
        [&](wp<TS<i64>> command, wp<TS<bool>> install) -> wp<TS<i64>> {
            return wp<TS<i64>>{reduce(add_graph, retain_reference(install, command))};
        });

    const auto actual = hg::run_graph(tested, {5, literal::INVALID, 9}, {true, false, false});

    CHECK(actual.equals<i64>({5, std::nullopt, 9}));
}

TEST_CASE("reduce follows stable TSD references as initially invalid items become valid",
          "[feature:reduce][series:tsd][series:reference][transition:update][transition:invalidation]"
          "[transition:revalidation][shape:nested]") {
    const auto retain_references = node([](In<TS<bool>> install, In<REF<TS<i64>>, passive> first,
                                           In<REF<TS<i64>>, passive> second,
                                           Out<TSD<i64, REF<TS<i64>>>> output) {
        if (*install) {
            output[1].copy(first);
            output[2].copy(second);
        }
    });

    const auto tested = graph(
        "name"_n = "reduce_tracks_referenced_items",
        [&](wp<TS<i64>> first_command, wp<TS<i64>> second_command, wp<TS<bool>> install) -> wp<TS<i64>> {
            return wp<TS<i64>>{reduce(add_graph, retain_references(install, first_command, second_command))};
        });

    const auto actual = hg::run_graph(tested, {5, 6, 7, 8},
                                      {literal::INVALID, 9, literal::INVALID, 11}, {true, false, false, false});

    REQUIRE(actual.size() == 4);
    CHECK((actual[0] && scalar_cast<i64>(actual[0]->view()).value() == 5));
    CHECK((actual[1] && scalar_cast<i64>(actual[1]->view()).value() == 15));
    CHECK((actual[2] && scalar_cast<i64>(actual[2]->view()).value() == 7));
    CHECK((actual[3] && scalar_cast<i64>(actual[3]->view()).value() == 19));
}

TEST_CASE("reduce forwards non-scalar TSD item references",
          "[feature:reduce][series:tsd][series:fixed-tsl][shape:nested][binding:reference-to-value]") {
    const auto add_lists = node([](In<TSL<TS<i64>, 2>> left, In<TSL<TS<i64>, 2>> right,
                                   Out<TSL<TS<i64>, 2>> output) {
        for (auto index = std::size_t{}; index < 2; ++index) {
            if (left[index].valid() && right[index].valid()) {
                output[index].set(*left[index] + *right[index]);
            }
        }
    });
    const auto add_lists_graph = graph("name"_n = "add_lists_for_reduce",
                                      [add_lists](wp<TSL<TS<i64>, 2>> left, wp<TSL<TS<i64>, 2>> right) {
                                          return add_lists(left, right);
                                      });
    const auto tested = [&](wp<TSD<i64, TSL<TS<i64>, 2>>> values) {
        return reduce(add_lists_graph, values);
    };

    const auto actual = hg::run_graph(
        tested, {{{1, {{0, 10}, {1, 20}}}}, {{2, {{0, 30}, {1, 40}}}}, {{1, literal::REMOVE}}});

    CHECK(actual.equals({{{0, 10}, {1, 20}}, {{0, 40}, {1, 60}}, {{0, 30}, {1, 40}}}));
}

TEST_CASE("reduce accepts reference-wrapped non-scalar TSD items",
          "[feature:reduce][series:tsd][series:fixed-tsl][series:reference][shape:nested]"
          "[binding:reference-to-value][transition:update]") {
    const auto retain_lists = node([](In<TS<bool>> install, In<REF<TSL<TS<i64>, 2>>, passive> first,
                                      In<REF<TSL<TS<i64>, 2>>, passive> second,
                                      Out<TSD<i64, REF<TSL<TS<i64>, 2>>>> output) {
        if (*install) {
            output[1].copy(first);
            output[2].copy(second);
        }
    });
    const auto add_lists = node([](In<TSL<TS<i64>, 2>> left, In<TSL<TS<i64>, 2>> right,
                                   Out<TSL<TS<i64>, 2>> output) {
        for (auto index = std::size_t{}; index < 2; ++index) {
            if (left[index].valid() && right[index].valid()) {
                output[index].set(*left[index] + *right[index]);
            }
        }
    });
    const auto add_lists_graph = graph("name"_n = "add_referenced_lists_for_reduce",
                                       [add_lists](wp<TSL<TS<i64>, 2>> left,
                                                  wp<TSL<TS<i64>, 2>> right) { return add_lists(left, right); });
    const auto tested = [&](wp<TSL<TS<i64>, 2>> first, wp<TSL<TS<i64>, 2>> second, wp<TS<bool>> install) {
        const auto values = retain_lists(install, first, second);
        return reduce(add_lists_graph, values);
    };

    const auto actual = hg::run_graph(tested,
                                      ticks({{{0, 1}, {1, 1}}, {{0, 2}, {1, 2}}}),
                                      ticks({{{0, 10}, {1, 10}}, {{0, 20}, {1, 20}}}),
                                      ticks({true, false}));

    CHECK(actual.equals({{{0, 11}, {1, 11}}, {{0, 22}, {1, 22}}}));
}

TEST_CASE("reduce accepts TSD values",
          "[feature:reduce][series:tsd][shape:nested]") {
    const auto merge_dictionaries = node([](In<TSD<i64, TS<i64>>> left, In<TSD<i64, TS<i64>>> right,
                                            Out<TSD<i64, TS<i64>>> output) {
        output.clear();
        const auto merge = [&](const auto &input) {
            input.for_each_key_value([&](const auto &key, const auto &value) {
                if (!value.valid()) {
                    return;
                }
                auto target = output[key];
                if (!target.valid() || value.value() < target.value()) {
                    target.set(value.value());
                }
            });
        };
        merge(left);
        merge(right);
    });
    const auto merge_graph = graph("name"_n = "merge_dictionaries_for_reduce",
                                   [merge_dictionaries](wp<TSD<i64, TS<i64>>> left,
                                                        wp<TSD<i64, TS<i64>>> right) {
                                       return merge_dictionaries(left, right);
                                   });
    const auto tested = [&](wp<TSD<i64, TSD<i64, TS<i64>>>> values) {
        return reduce(merge_graph, values);
    };

    const auto actual = hg::run_graph(tested, {{{1, {{1, 2}, {2, 3}}}, {2, {{1, 5}, {3, 7}}}}});

    CHECK(actual.equals({{{1, 2}, {2, 3}, {3, 7}}}));
}

TEST_CASE("reduce consumes dictionary references returned by a map",
          "[feature:reduce][feature:map][feature:reference][series:tsd]"
          "[shape:nested][transition:update][transition:removal][transition:addition]") {
    const auto identity = graph("name"_n = "identity_value_for_reduce",
                                [](wp<TS<i64>> value) { return value; });

    const auto tested = [&](wp<TSD<i64, TS<i64>>> values) {
        return reduce(add_graph, map(identity, values), "default"_n = i64{0});
    };

    const auto actual = hg::run_graph(
        tested,
        {{{1, 1}, {2, 2}},
         {{1, 3}, {2, literal::REMOVE}},
         {{2, 4}, {3, 5}},
         {{1, literal::REMOVE}, {2, literal::REMOVE}}});

    CHECK(actual.equals<i64>({3, 3, 12, 5}));
}

TEST_CASE("reduce combines same-cycle updates in different subtrees of mapped items",
          "[feature:reduce][feature:map][feature:reference][series:tsd][shape:nested][transition:update]") {
    const auto identity = graph("name"_n = "identity_value_for_subtree_reduce",
                                [](wp<TS<i64>> value) { return add_values(value, value); });

    const auto tested = [&](wp<TSD<i64, TS<i64>>> values) {
        return reduce(add_graph, map(identity, values), "default"_n = i64{0});
    };

    const auto actual = hg::run_graph(
        tested,
        {{{0, 0}, {1, 0}, {2, 0}, {3, 0}, {4, 0}},
         {{0, 1}, {2, 1}},
         {{1, 5}, {3, 5}, {4, 7}},
         {{0, 2}, {1, 2}, {2, 2}, {3, 2}, {4, 2}}});

    CHECK(actual.equals<i64>({0, 4, 38, 20}));
}

TEST_CASE("reduce combines same-cycle updates in different subtrees of a reference-wrapped TSD",
          "[feature:reduce][feature:reference][series:tsd][binding:reference-to-value][shape:nested]"
          "[transition:update]") {
    const auto forward_dictionary = node(
        [](In<REF<TSD<i64, TS<i64>>>> values, Out<REF<TSD<i64, TS<i64>>>> output) { output.copy(values); });

    const auto tested = [=](wp<TSD<i64, TS<i64>>> values) {
        return reduce(add_graph, forward_dictionary(values), "default"_n = i64{0});
    };

    const auto actual = hg::run_graph(
        tested,
        {{{0, 0}, {1, 0}, {2, 0}, {3, 0}, {4, 0}},
         {{0, 1}, {2, 1}},
         {{1, 5}, {3, 5}, {4, 7}},
         {{0, 2}, {1, 2}, {2, 2}, {3, 2}, {4, 2}}});

    CHECK(actual.equals<i64>({0, 2, 19, 10}));
}

TEST_CASE("reduce observes simultaneous updates through mapped computations",
          "[feature:reduce][feature:map][feature:reference][series:tsd][shape:nested][transition:update]") {
    const auto copy_value = node([](i64 value) { return value; });
    const auto copy_graph = graph("name"_n = "copy_for_reduce",
                                  [copy_value](wp<TS<i64>> value) { return copy_value(value); });

    const auto tested = [&](wp<TSD<i64, TS<i64>>> values) {
        return reduce(add_graph, map(copy_graph, values), "default"_n = i64{0});
    };

    const auto actual = hg::run_graph(
        tested,
        {{{0, 0}, {1, 0}, {2, 0}, {3, 0}}, {{0, 1}, {2, 1}}, {{1, 2}, {3, 3}}});

    CHECK(actual.equals<i64>({0, 2, 7}));
}

TEST_CASE("reduce observes simultaneous updates and validity changes through four reference targets",
          "[feature:reduce][feature:reference][series:tsd][transition:update][transition:invalidation]"
          "[transition:revalidation]") {
    const auto retain_references = node([](In<TS<i64>> install, In<REF<TS<i64>>, passive> first,
                                           In<REF<TS<i64>>, passive> second, In<REF<TS<i64>>, passive> third,
                                           In<REF<TS<i64>>, passive> fourth,
                                           Out<TSD<i64, REF<TS<i64>>>> output) {
        if (*install != 1) {
            return;
        }
        output[0].copy(first);
        output[1].copy(second);
        output[2].copy(third);
        output[3].copy(fourth);
    });
    const auto tested = [&](wp<TS<i64>> install, wp<TS<i64>> first, wp<TS<i64>> second,
                            wp<TS<i64>> third, wp<TS<i64>> fourth) {
        return reduce(add_graph, retain_references(install, first, second, third, fourth),
                      "default"_n = i64{0});
    };

    const auto updates = hg::run_graph(tested, ticks({1, 2, 3}), ticks({10, 11, 12}), ticks({20, 21, 22}),
                                       ticks({30, 31, 32}), ticks({40, 41, 42}));

    CHECK(updates.equals<i64>({100, 104, 108}));

    const auto actual = hg::run_graph(tested, ticks({1, 2, 3}), ticks({10, literal::INVALID, 12}),
                                      ticks({20, literal::INVALID, 22}), ticks({30, literal::INVALID, 32}),
                                      ticks({40, literal::INVALID, 42}));

    CHECK(actual.equals<i64>({100, 0, 108}));
}

TEST_CASE("reduce maps and combines nested dictionaries",
          "[feature:reduce][feature:map][series:tsd][shape:doubly-nested]") {
    const auto add = graph("name"_n = "add_defaulted_values",
                           [](wp<TS<i64>> left, wp<TS<i64>> right) {
                               return add_values(operators::default_(left, i64{0}),
                                                 operators::default_(right, i64{0}));
                           });
    const auto merge = graph("name"_n = "merge_nested_dictionaries",
                             [add](wp<TSD<i64, TS<i64>>> left, wp<TSD<i64, TS<i64>>> right) {
                                 return map(add, left, right).as<TSD<i64, TS<i64>>>();
                             });

    const auto tested = [&](wp<TSD<i64, TSD<i64, TS<i64>>>> values) { return reduce(merge, values); };

    const auto actual = hg::run_graph(
        tested,
        {{{1, {{1, 1}, {2, 2}}}},
         {{2, {{1, 3}, {2, 4}}}},
         {{3, {{2, 1}, {3, 3}}}}});

    CHECK(actual.equals({{{1, 1}, {2, 2}}, {{1, 4}, {2, 6}}, {{1, 4}, {2, 7}, {3, 3}}}));
}

template <template <typename, auto...> typename Field> struct ReduceMapBundle {
    Field<TSD<i64, TS<i64>>> values;
};

TEST_CASE("reduce maps a projected bundle of nested dictionaries",
          "[feature:reduce][feature:map][series:tsd][series:tsb][shape:doubly-nested]") {
    const auto add = graph("name"_n = "add_nested_dictionary_values",
                           [](wp<TS<i64>> left, wp<TS<i64>> right) { return add_values(left, right); });

    const auto merge = graph("name"_n = "merge_projected_nested_dictionaries",
                             [add](wp<TSD<i64, TS<i64>>> left, wp<TSD<i64, TS<i64>>> right) {
                                 return map(add, left, right).as<TSD<i64, TS<i64>>>();
                             });

    const auto wrap = graph("name"_n = "wrap_nested_dictionary",
                            [](wp<TSD<i64, TS<i64>>> values) {
                                return bundle<ReduceMapBundle>("values"_n = values);
                            });
    const auto project = graph("name"_n = "project_nested_dictionary",
                               [](wp<TSB<ReduceMapBundle>> row) { return row->values; });

    const auto tested = [&](wp<TSD<i64, TSD<i64, TS<i64>>>> values) {
        const auto projected = map(project, map(wrap, values));
        return reduce(merge, projected);
    };

    const auto actual = hg::run_graph(tested, {{{1, {{1, 1}}}, {2, {{1, 2}}}}});

    CHECK(actual.equals({{{1, 3}}}));
}

TEST_CASE("reduce accepts TSS values",
          "[feature:reduce][series:tsd][series:tss][shape:nested]") {
    const auto merge_sets = node([](In<TSS<i64>> left, In<TSS<i64>> right, Out<TSS<i64>> output) {
        output.clear();
        left.for_each([&](const auto &item) { output.insert(item); });
        right.for_each([&](const auto &item) { output.insert(item); });
    });
    const auto merge_graph = graph("name"_n = "merge_sets_for_reduce",
                                   [merge_sets](wp<TSS<i64>> left, wp<TSS<i64>> right) {
                                       return merge_sets(left, right);
                                   });
    const auto tested = [&](wp<TSD<i64, TSS<i64>>> values) { return reduce(merge_graph, values); };

    const auto actual = hg::run_graph(tested, {{{1, {1, 2}}, {2, {2, 3}}}});

    CHECK(actual.equals({{1, 2, 3}}));
}

TEST_CASE("reduce accepts TSB values",
          "[feature:reduce][series:tsd][series:tsb][shape:nested]") {
    const auto add_bundles = node([](In<TSB<ReduceBundle>> left, In<TSB<ReduceBundle>> right,
                                     Out<TSB<ReduceBundle>> output) {
        output->left.set(*left->left + *right->left);
        output->right.set(*left->right + *right->right);
    });
    const auto add_bundles_graph = graph("name"_n = "add_bundles_for_reduce",
                                         [add_bundles](wp<TSB<ReduceBundle>> left,
                                                       wp<TSB<ReduceBundle>> right) {
                                             return add_bundles(left, right);
                                         });
    const auto tested = [&](wp<TSD<i64, TSB<ReduceBundle>>> values) {
        return reduce(add_bundles_graph, values);
    };

    const auto actual = hg::run_graph(
        tested, {{{1, {{"left", 1}, {"right", 2}}}, {2, {{"left", 10}, {"right", 20}}}}});

    CHECK(actual.equals({{{"left", 11}, {"right", 22}}}));
}

TEST_CASE("reduce accepts a non-scalar default whose type is also TSD",
          "[feature:reduce][series:tsd][shape:nested]") {
    const auto empty_reducer = graph("name"_n = "empty_nested_dictionary_reducer",
                                     [](wp<TSD<i64, TS<i64>>> left, wp<TSD<i64, TS<i64>>>) { return left; });

    const auto tested = [&](wp<TSD<i64, TSD<i64, TS<i64>>>> empty_values,
                            wp<TSD<i64, TS<i64>>> fallback) {
        return reduce(empty_reducer, empty_values, "default"_n = fallback);
    };

    const auto actual = hg::run_graph(tested, {{}}, {{{1, 42}}});

    CHECK(actual.equals({{{1, 42}}}));
}

TEST_CASE("prepared reduce wiring uses each dictionary and default argument",
          "[feature:reduce][series:tsd][default][shape:single-node]") {
    auto selected_compact_wiring = false;
    const auto tested = [&](wp<TSD<i64, TS<i64>>> first, wp<TSD<i64, TS<i64>>> second) {
        const auto first_default = WiringArgument{i64{10}};
        const auto second_default = WiringArgument{i64{20}};
        const auto prepared = details::build_reduce_graph_argument(
            add_graph, WiringArgument{first}, first_default, TypeMap{});
        const auto &wiring = details::DefaultReduceWiring::from(prepared);
        selected_compact_wiring = std::holds_alternative<details::ReduceCompactGraphWiring>(wiring.graph);

        const auto first_result = wiring.wire(WiringArgument{first}, &first_default);
        const auto second_result = wiring.wire(WiringArgument{second}, &second_default);
        return add_values(*first_result, *second_result);
    };

    const auto actual = hg::run_graph(tested, {{{1, 3}}}, {});

    CHECK(selected_compact_wiring);
    CHECK(actual.equals<i64>({23}));
}

TEST_CASE("reduce forwards updates from a non-scalar default while empty",
          "[feature:reduce][series:tsd][shape:nested][transition:update]") {
    const auto empty_reducer = graph("name"_n = "empty_nested_dictionary_reducer",
                                     [](wp<TSD<i64, TS<i64>>> left, wp<TSD<i64, TS<i64>>>) { return left; });

    const auto tested = [&](wp<TSD<i64, TSD<i64, TS<i64>>>> empty_values,
                            wp<TSD<i64, TS<i64>>> fallback) {
        return reduce(empty_reducer, empty_values, "default"_n = fallback);
    };

    const auto actual = hg::run_graph(tested, {{}}, {{{1, 11}}, {{1, 22}}, {{1, 33}}, {{1, 44}}});

    CHECK(actual.equals({{{1, 11}}, {{1, 22}}, {{1, 33}}, {{1, 44}}}));
}

TEST_CASE("reduce republishes a changed non-scalar default reference",
          "[feature:reduce][series:tsd][series:reference][shape:nested][binding:reference-to-reference]"
          "[transition:update]") {
    const auto empty_reducer = graph("name"_n = "empty_nested_dictionary_reducer",
                                     [](wp<TSD<i64, TS<i64>>> left, wp<TSD<i64, TS<i64>>>) { return left; });
    const auto select_default = node([](In<TS<bool>> select_second, In<REF<TSD<i64, TS<i64>>>> first,
                                        In<REF<TSD<i64, TS<i64>>>> second,
                                        Out<REF<TSD<i64, TS<i64>>>> output) {
        output.copy(*select_second ? second : first);
    });

    const auto tested = [&](wp<TS<bool>> select_second, wp<TSD<i64, TSD<i64, TS<i64>>>> empty_values,
                            wp<TSD<i64, TS<i64>>> first_target, wp<TSD<i64, TS<i64>>> second_target) {
        const auto fallback = select_default(select_second, first_target, second_target);
        return reduce(empty_reducer, empty_values, "default"_n = fallback);
    };

    const auto actual = hg::run_graph(tested, {false, true}, {{}}, {{{1, 11}}}, {{{1, 22}}});

    CHECK(actual.equals({{{1, 11}}, {{1, 22}}}));
}

TEST_CASE("reduce invalidates and revalidates a non-scalar default reference",
          "[feature:reduce][series:tsd][series:reference][shape:nested][transition:invalidation]"
          "[transition:revalidation]") {
    const auto empty_reducer = graph("name"_n = "empty_nested_dictionary_reducer",
                                     [](wp<TSD<i64, TS<i64>>> left, wp<TSD<i64, TS<i64>>>) { return left; });
    const auto select_default = node([](In<TS<bool>> available, In<REF<TSD<i64, TS<i64>>>, passive> fallback,
                                        Out<REF<TSD<i64, TS<i64>>>> output) {
        if (*available) {
            output.copy(fallback);
        } else {
            output.invalidate();
        }
    });

    const auto tested = [&](wp<TS<bool>> available, wp<TSD<i64, TSD<i64, TS<i64>>>> empty_values,
                            wp<TSD<i64, TS<i64>>> fallback) {
        const auto selected = select_default(available, fallback);
        return reduce(empty_reducer, empty_values, "default"_n = selected);
    };

    const auto actual = hg::run_graph(tested, {true, false, true}, {{}}, {{{1, 11}}, {{1, 22}}, {{1, 33}}});

    CHECK(actual.equals({{{1, 11}}, literal::INVALID, {{1, 33}}}));
}

TEST_CASE("reduce preserves a non-scalar default reference while its target invalidates and revalidates",
          "[feature:reduce][series:tsd][series:reference][shape:nested][transition:invalidation]"
          "[transition:revalidation]") {
    const auto identity_list_reducer = graph(
        "name"_n = "identity_two_item_list_reducer",
        [](wp<TSL<TS<i64>, 2>> left, wp<TSL<TS<i64>, 2>>) { return left; });
    const auto observe = node([](In<REF<TSL<TS<i64>, 2>>, optional> reference,
                                 In<TSL<TS<i64>, 2>, optional> value, Out<TS<i64>> output) {
        output.set(static_cast<i64>(reference.valid() * 10 + value.valid()));
    });

    const auto tested = [&](wp<TSD<i64, TSL<TS<i64>, 2>>> empty_values, wp<TSL<TS<i64>, 2>> target) {
        const auto reduced = reduce(identity_list_reducer, empty_values, "default"_n = target);
        return observe(reduced, reduced);
    };

    const auto actual = hg::run_graph(tested, {{}},
                                      {{{0, 11}, {1, 22}},
                                       {{0, literal::INVALID}, {1, literal::INVALID}},
                                       {{0, 11}, {1, 22}},
                                       {{0, literal::INVALID}, {1, literal::INVALID}}});

    CHECK(actual.equals<i64>({11, 10, 11, 10}));
}

const auto add_amount = node([](i64 value, int amount) { return value + amount; });

TEST_CASE("reduce combines values selected by a switch in each mapped item",
          "[feature:reduce][feature:map][feature:switch][feature:nested-graph]"
          "[series:tsd][shape:deeply-nested][transition:removal][transition:addition]") {
    const auto tested = [](wp<TSD<i64, TS<i64>>> values) {
        const auto selected = map(
            [](auto value) {
                return switch_(value,
                               cases{case_(i64{1}, [](auto input) { return add_amount(input, 100); }),
                                     case_(DEFAULT, [](auto input) { return add_amount(input, 10); })},
                               value);
            },
            values);
        return reduce(add_graph, selected, "default"_n = i64{0});
    };

    const auto actual = hg::run_graph(
        tested, {{{1, 1}, {2, 2}}, {{1, 2}, {2, literal::REMOVE}},
                 {{1, 0}, {2, 1}}, {{1, literal::REMOVE}, {2, literal::REMOVE}}});

    CHECK(actual.equals<i64>({113, 12, 111, 0}));
}

TEST_CASE("nested reductions update independently as outer dictionary entries change",
          "[feature:reduce][feature:map][feature:nested-graph][series:tsd]"
          "[shape:deeply-nested][transition:update][transition:removal]") {
    const auto tested = [](wp<TSD<i64, TSD<i64, TS<i64>>>> values) {
        const auto totals = map(
            [](auto items) { return reduce(add_graph, items, "default"_n = i64{0}); },
            values);
        return reduce(add_graph, totals, "default"_n = i64{0});
    };

    const auto actual = hg::run_graph(
        tested,
        {{{1, {{1, 1}, {2, 2}}}, {2, {{1, 10}}}},
         {{1, {{2, 5}}}, {2, {{1, 20}}}},
         {{1, literal::REMOVE}, {2, {{1, 30}}}},
         {{2, literal::REMOVE}}});

    CHECK(actual.equals<i64>({13, 26, 30, 0}));
}

TEST_CASE("switch can select a graph that reduces its dictionary input",
          "[feature:reduce][feature:switch][feature:nested-graph][series:tsd]"
          "[shape:doubly-nested][transition:update]") {
    const auto tested = [](wp<TS<i64>> key, wp<TSD<i64, TS<i64>>> values) {
        return switch_(key,
                       cases{case_(i64{1}, [](auto items) {
                                 return reduce(add_graph, items, "default"_n = i64{0});
                             }),
                             case_(i64{2}, [](auto items) {
                                 return add_amount(reduce(add_graph, items, "default"_n = i64{0}), 10);
                             })},
                       values);
    };

    const auto actual = hg::run_graph(
        tested, {1, 2, 1}, {{{1, 1}, {2, 2}}, {{1, 3}, {2, literal::REMOVE}}, {{2, 4}}});

    CHECK(actual.equals<i64>({3, 13, 7}));
}

TEST_CASE("an empty reduction uses its default again after an outputless switch branch",
          "[feature:reduce][feature:switch][feature:nested-graph][series:tsd]"
          "[shape:doubly-nested][transition:invalidation][transition:revalidation]") {
    const auto tested = [](wp<TS<i64>> key, wp<TSD<i64, TS<i64>>> values) {
        return switch_(key,
                       cases{case_(i64{1}, [](auto items) {
                                 return reduce(add_graph, items, "default"_n = i64{20});
                             }),
                             case_(DEFAULT, [](auto) {})},
                       values);
    };

    const auto actual = hg::run_graph(tested, ticks({1, 2, 1}), ticks({{}, {}, {}}));

    CHECK(actual.equals<i64>({20, std::nullopt, 20}));
}

TEST_CASE("mapped reductions apply each parent's switch to its own total across removal and recreation",
          "[feature:reduce][feature:map][feature:switch][feature:nested-graph]"
          "[series:tsd][shape:deeply-nested][transition:update][transition:removal]"
          "[transition:addition]") {
    const auto tested = [](wp<TSD<i64, TSD<i64, TS<i64>>>> values,
                           wp<TSD<i64, TS<i64>>> selectors) {
        const auto selected = map(
            [](auto items, auto selector) {
                const auto total = reduce(add_graph, items, "default"_n = i64{0});
                return switch_(selector,
                               cases{case_(i64{1}, [](auto value) { return add_amount(value, 10); }),
                                     case_(DEFAULT, [](auto value) { return value; })},
                               total);
            },
            values, selectors);
        return reduce(add_graph, selected, "default"_n = i64{0});
    };

    const auto actual = hg::run_graph(
        tested,
        {{{1, {{10, 1}}}, {2, {{10, 2}}}},
         {{1, {{10, 3}}}, {2, {{10, 4}}}},
         {{1, literal::REMOVE}, {2, {{10, 5}}}},
         {{1, {{10, 6}}}, {2, {{10, 5}}}}},
        {{{1, 1}, {2, 0}}, {{1, 0}, {2, 1}}, {{1, literal::REMOVE}, {2, 1}}, {{1, 1}, {2, 0}}});

    CHECK(actual.equals<i64>({13, 17, 15, 21}));
}

} // namespace
