#include <hg/graph.hpp>
#include <hg/graph/context.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/node.hpp>
#include <hg/nested.hpp>
#include <hg/run_graph.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/tsb/details/wiring.hpp>
#include <hg/time_series/tsd/tsd_type.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <vector>

using namespace hg;

TEST_CASE("all_valid on a valid_items dictionary input requires only a valid dictionary",
          "[evaluation][tsd][feature:validity][series:tsd][validity:all-valid]"
          "[input-guarantee:valid-items][transition:invalidation][binding:direct]") {
    const auto count = node([](In<TSD<i64, TS<i64>>, valid_items, all_valid> input) {
        return static_cast<i64>(input.size());
    });

    const auto graph = [&](wp<TSD<i64, TS<i64>>> input) { return count(input); };

    const auto actual = hg::run_graph(graph, {{{1, 10}, {2, 20}}, {{1, literal::INVALID}}});

    CHECK(actual.equals<i64>({2, 1}));
}

TEST_CASE("a TSD output invalidates its root and filters removals by previous item validity",
          "[feature:invalidation][feature:collection-change][series:tsd][scalar:integer]"
          "[input-guarantee:valid-items][transition:invalidation][transition:revalidation]"
          "[transition:removal][transition:addition][definition:function]") {
    const auto update = node([](In<TS<i64>> command, Out<TSD<i64, TS<i64>>> output) {
        if (*command == 0) {
            output[1].set(10);
            output[2].invalidate();
            output[3].set(30);
            return;
        }
        if (*command == 3) {
            output[1].set(10);
            output[2].set(20);
            output[3].set(30);
            return;
        }

        output.invalidate();
    });

    const auto inspect = node([](In<TSD<i64, TS<i64>>, optional> physical,
                                 In<TSD<i64, TS<i64>>, valid_items, optional> valid_items) {
        CHECK(physical.valid() == valid_items.valid());

        auto physical_added = std::vector<i64>{};
        physical.for_each_added([&](const auto &key) { physical_added.push_back(*key); });
        auto physical_removed = std::vector<i64>{};
        physical.for_each_removed([&](const auto &key) { physical_removed.push_back(*key); });

        auto valid_added = std::vector<i64>{};
        valid_items.for_each_added([&](const auto &key) { valid_added.push_back(*key); });
        auto valid_removed = std::vector<i64>{};
        valid_items.for_each_removed([&](const auto &key) { valid_removed.push_back(*key); });
        auto physical_removed_values = std::vector<i64>{};
        auto physical_removed_invalid_keys = std::vector<i64>{};
        physical.for_each_removed_key_value([&](const auto &key, const auto &item) {
            if (item.valid()) {
                physical_removed_values.push_back(*item);
            } else {
                physical_removed_invalid_keys.push_back(*key);
            }
        });
        auto valid_removed_values = std::vector<i64>{};
        valid_items.for_each_removed_key_value(
            [&](const auto &, const auto &item) { valid_removed_values.push_back(*item); });

        if (physical.valid()) {
            CHECK(physical.size() == 3);
            CHECK(physical_added == std::vector<i64>{1, 2, 3});
            CHECK(physical_removed.empty());
            CHECK(physical_removed_values.empty());
            CHECK(physical_removed_invalid_keys.empty());

            if (valid_items.size() == 2) {
                CHECK(valid_added == std::vector<i64>{1, 3});
            } else {
                CHECK(valid_items.size() == 3);
                CHECK(valid_added == std::vector<i64>{1, 2, 3});
            }
            CHECK(valid_removed.empty());
            CHECK(valid_removed_values.empty());
        } else {
            CHECK(physical.size() == 0);
            CHECK(physical_added.empty());
            CHECK(physical_removed == std::vector<i64>{1, 2, 3});
            CHECK(physical_removed_values == std::vector<i64>{10, 30});
            CHECK(physical_removed_invalid_keys == std::vector<i64>{2});

            CHECK(valid_items.size() == 0);
            CHECK(valid_added.empty());
            CHECK(valid_removed == std::vector<i64>{1, 3});
            CHECK(valid_removed_values == std::vector<i64>{10, 30});
        }

        return physical.valid();
    });

    const auto graph = [&](wp<TS<i64>> command) {
        const auto dictionary = update(command);
        return inspect(dictionary, valid_items(dictionary));
    };

    CHECK(hg::run_graph(graph, {0, 1, 2, 3}).equals<bool>({true, false, std::nullopt, true}));
}

TEST_CASE("a nested graph preserves a fixed valid_items input",
          "[evaluation][feature:nested-graph][feature:validity][series:tsd][input-guarantee:valid-items]") {
    using namespace hg::literals;

    const auto count = node([](In<TSD<i64, TS<i64>>, valid_items> input) {
        return static_cast<i64>(input.size());
    });

    const auto inner = graph(
        "name"_n = "valid_items_inner",
        [&](wp<TSD<i64, TS<i64>>, valid_items> input) { return count(input); });

    const auto outer = [&](wp<TSD<i64, TS<i64>>> input, wp<TS<bool>> run) { return nested(inner, run, input); };

    const auto actual = hg::run_graph(
        outer, {{{1, 10}, {2, literal::INVALID}}, {{1, 11}, {2, 20}}}, {true, true});

    CHECK(actual.equals<i64>({1, 2}));
}

TEST_CASE("a nested graph preserves valid_items and scalar fields in a captured TSB",
          "[evaluation][feature:nested-graph][feature:validity][feature:variadic-wiring][series:tsd][series:tsb]"
          "[input-guarantee:valid-items][representation:free]") {
    using namespace hg::literals;

    const auto count = node([](In<TSD<i64, TS<i64>>, valid_items> values, i64 offset) {
        return static_cast<i64>(values.size()) + offset;
    });

    const auto inner = graph([&](wp<TSB<SCHEMA>, "values"_n, var_kwargs> values) {
        return count(values["dictionary"], values["offset"]);
    });

    const auto outer = [&](wp<TSD<i64, TS<i64>>> values, wp<TS<bool>> run) {
        const auto pack = bundle("dictionary"_n = valid_items(values), "offset"_n = i64{40});
        return nested(inner, run, "values"_n = pack);
    };

    const auto actual = hg::run_graph(
        outer, {{{1, 10}, {2, literal::INVALID}}, {{2, 20}}}, {true, true});

    CHECK(actual.equals<i64>({41, 42}));
}

TEST_CASE("materialized free TSB fields use their own valid_items views",
          "[evaluation][feature:validity][feature:variadic-wiring][feature:wiring][series:tsd][series:tsb]"
          "[input-guarantee:valid-items][representation:free][transition:invalidation][transition:revalidation]") {
    using namespace hg::literals;

    const auto inspect = node([](In<TSD<i64, TS<i64>>, "filtered"_n, valid_items> filtered,
                                 In<TSD<i64, TS<i64>>, "ordinary"_n> ordinary) {
        CHECK(ordinary.size() == 2);
        return static_cast<i64>(filtered.size());
    });

    const auto graph = [&](wp<TSD<i64, TS<i64>>> dictionary) {
        const auto fields = std::array{WiringArgument{util::symbol{"filtered"}, valid_items(dictionary)},
                                       WiringArgument{util::symbol{"ordinary"}, dictionary}};
        const auto free_bundle = bundle(std::span<const WiringArgument>{fields});
        auto &wiring = WiringContext::current().wiring();
        const auto materialized = wiring.complete_pending_wiring(free_bundle);
        const auto filtered = details::time_series_bundle_argument(materialized, 0);
        const auto ordinary = details::time_series_bundle_argument(materialized, 1);
        return inspect(filtered, ordinary);
    };

    const auto actual = hg::run_graph(
        graph, {{{1, 10}, {2, literal::INVALID}}, {{1, 11}, {2, 20}}, {{1, literal::INVALID}, {2, 21}}});

    CHECK(actual.equals<i64>({1, 2, 1}));
}

TEST_CASE("a lexical context preserves valid_items on a TSD input",
          "[evaluation][feature:context-time-series][feature:validity][series:tsd][input-guarantee:valid-items]") {
    using namespace hg::literals;

    const auto count = node([](In<TSD<i64, TS<i64>>, "values"_n, context, valid_items> values) {
        return static_cast<i64>(values.size());
    });

    const auto contextual = [&](wp<TSD<i64, TS<i64>>> values) {
        return with_context("values"_n = valid_items(values), [&] { return count(); });
    };

    const auto actual = hg::run_graph(contextual, {{{1, 10}, {2, literal::INVALID}}, {{2, 20}}});

    CHECK(actual.equals<i64>({1, 2}));
}

TEST_CASE("a materialisation option preserves valid_items on a TSD input",
          "[evaluation][feature:wiring][feature:validity][feature:wiring-materialisation][series:tsd]"
          "[input-guarantee:valid-items]") {
    const auto count = node([](In<TSD<i64, TS<i64>>, valid_items> values) {
        return static_cast<i64>(values.size());
    });

    const auto materialized = [&](wp<TSD<i64, TS<i64>>> values) {
        auto deferred = WiringContext::current().wiring().create_wp<TSD<i64, TS<i64>>>(valid_items(values));
        deferred.materialisation_option<TSD<i64, TS<i64>>>(
            [](wp<TSD<i64, TS<i64>>, valid_items> input) { return input; }, 0.0);
        return count(valid_items(deferred));
    };

    const auto actual = hg::run_graph(materialized, {{{1, 10}, {2, literal::INVALID}}, {{2, 20}}});

    CHECK(actual.equals<i64>({1, 2}));
}

TEST_CASE("valid_items survives erased input conversion",
          "[evaluation][tsd][feature:validity][input-guarantee:valid-items][feature:time-series-view]"
          "[feature:node-api]") {
    static_assert(sizeof(TimeSeriesInputData) == 3 * sizeof(void *));

    const auto size_after_as = node([](In<TSD<i64, TS<i64>>, valid_items> input) {
        const auto erased = In<TS_T>{input.input_data()};
        const auto dictionary = erased.as<TSD<i64, TS<i64>>>();
        const auto visible_size = dictionary.size();
        const auto physical_size = dictionary.runtime_type().item_count(dictionary.data());
        const auto flags_survived = erased.modified() && erased.input_data().valid_items() && dictionary.modified() &&
                                    dictionary.input_data().valid_items() && erased.all_valid() &&
                                    erased.all_valid(TSD<i64, TS<i64>>::type());
        return flags_survived ? static_cast<i64>(visible_size * 10 + physical_size) : -1;
    });

    const auto size_after_visit = node([](In<TSD<i64, TS<i64>>, valid_items> input) {
        auto size = i64{-1};
        input.visit(
            [&](const In<TSD<SCALAR, TS_T>> *dictionary) {
                if (dictionary->modified() && dictionary->input_data().valid_items() && dictionary->all_valid()) {
                    size = static_cast<i64>(dictionary->size());
                }
            },
            ddv::noop);
        return size;
    });

    const auto runtime_copy = node(
        [](In<TS_T, passive>, In<TSD<i64, TS<i64>>, valid_items> input, Out<TS_T> output) {
            output.copy(In<TS_T>{input.input_data()});
        });

    const auto size_and_second_key = node([](In<TSD<i64, TS<i64>>> input) {
        return static_cast<i64>(input.size() * 10 + input.contains(2));
    });

    SECTION("as") {
        const auto actual = hg::run_graph(
            [&](wp<TSD<i64, TS<i64>>> input) { return size_after_as(input); },
            {{{1, 10}, {2, literal::INVALID}}});
        CHECK(actual.equals<i64>({12}));
    }

    SECTION("visit") {
        const auto actual = hg::run_graph(
            [&](wp<TSD<i64, TS<i64>>> input) { return size_after_visit(input); },
            {{{1, 10}, {2, literal::INVALID}}});
        CHECK(actual.equals<i64>({1}));
    }

    SECTION("runtime copy") {
        const auto actual = hg::run_graph(
            [&](wp<TSD<i64, TS<i64>>> input) {
                return size_and_second_key(runtime_copy(input, input));
            },
            {{{1, 10}, {2, literal::INVALID}}});
        CHECK(actual.equals<i64>({10}));
    }
}

TEST_CASE("a valid_items dictionary input filters items and classifies validity changes",
          "[evaluation][tsd][feature:validity][series:tsd][transition:addition][transition:update]"
          "[transition:invalidation][input-guarantee:valid-items][binding:direct]") {
    const auto sum = node([](In<TSD<i64, TS<i64>>, valid_items> input) {
        auto result = i64{};
        input.for_each_value([&](const auto &value) { result += *value; });
        return result;
    });

    const auto size = node([](In<TSD<i64, TS<i64>>, valid_items> input) {
        return static_cast<i64>(input.size());
    });

    const auto key_values = node([](In<TSD<i64, TS<i64>>, valid_items> input) {
        auto result = i64{};
        input.for_each_key_value([&](const auto &key, const auto &value) { result += *key * 100 + *value; });
        return result;
    });

    const auto selected = node([](In<TSD<i64, TS<i64>>, valid_items> input) {
        return input.contains(2) ? *input[2] : -1;
    });

    const auto graph = [&](wp<TSD<i64, TS<i64>>> dictionary) {
        return sum(dictionary);
    };

    const auto actual = hg::run_graph(
        graph, {{{1, 10}, {2, literal::INVALID}}, {{1, 11}, {2, 20}}, {{1, literal::INVALID}, {2, 21}}});

    const auto visible_sizes = hg::run_graph(
        [&](wp<TSD<i64, TS<i64>>> input) { return size(input); },
        {{{1, 10}, {2, literal::INVALID}}, {{1, 11}, {2, 20}}, {{1, literal::INVALID}, {2, 21}}});
    const auto visible_key_values = hg::run_graph(
        [&](wp<TSD<i64, TS<i64>>> input) { return key_values(input); },
        {{{1, 10}, {2, literal::INVALID}}, {{1, 11}, {2, 20}}, {{1, literal::INVALID}, {2, 21}}});
    const auto selected_valid_value = hg::run_graph(
        [&](wp<TSD<i64, TS<i64>>> input) { return selected(input); },
        {{{1, 10}, {2, literal::INVALID}}, {{1, 11}, {2, 20}}, {{1, literal::INVALID}, {2, 21}}});

    const auto contains_second =
        node([](In<TSD<i64, TS<i64>>, valid_items> input) { return input.contains(2); });
    const auto second_key_visible = hg::run_graph(
        [&](wp<TSD<i64, TS<i64>>> input) { return contains_second(input); },
        {{{1, 10}, {2, literal::INVALID}}, {{1, 11}, {2, 20}}, {{1, literal::INVALID}, {2, 21}}});

    const auto added = node([](In<TSD<i64, TS<i64>>, valid_items> input) {
        auto result = i64{};
        input.for_each_added([&](const auto &key) { result += *key; });
        return result;
    });

    const auto removed = node([](In<TSD<i64, TS<i64>>, valid_items> input) {
        auto result = i64{};
        input.for_each_removed([&](const auto &key) { result += *key; });
        return result;
    });

    const auto updated = node([](In<TSD<i64, TS<i64>>, valid_items> input) {
        auto result = i64{};
        input.for_each_updated([&](const auto &key) { result += *key; });
        return result;
    });

    const auto added_keys = hg::run_graph(
        [&](wp<TSD<i64, TS<i64>>> input) { return added(input); },
        {{{1, 10}, {2, literal::INVALID}}, {{1, 11}, {2, 20}}, {{1, literal::INVALID}, {2, 21}}});
    const auto removed_keys = hg::run_graph(
        [&](wp<TSD<i64, TS<i64>>> input) { return removed(input); },
        {{{1, 10}, {2, literal::INVALID}}, {{1, 11}, {2, 20}}, {{1, literal::INVALID}, {2, 21}}});
    const auto updated_keys = hg::run_graph(
        [&](wp<TSD<i64, TS<i64>>> input) { return updated(input); },
        {{{1, 10}, {2, literal::INVALID}}, {{1, 11}, {2, 20}}, {{1, literal::INVALID}, {2, 21}}});

    CHECK(actual.equals<i64>({10, 31, 21}));
    CHECK(visible_sizes.equals<i64>({1, 2, 1}));
    CHECK(visible_key_values.equals<i64>({110, 331, 221}));
    CHECK(selected_valid_value.equals<i64>({-1, 20, 21}));
    CHECK(second_key_visible.equals({false, true, true}));
    CHECK(added_keys.equals<i64>({1, 2, 0}));
    CHECK(removed_keys.equals<i64>({0, 0, 1}));
    CHECK(updated_keys.equals<i64>({0, 1, 2}));
}

TEST_CASE("valid_items reports removal of valid keys but hides removed invalid keys",
          "[evaluation][tsd][feature:validity][series:tsd][transition:removal]"
          "[input-guarantee:valid-items][binding:direct]") {
    const auto inspect = node([](In<TSD<i64, TS<i64>>, valid_items> input) {
        auto removed = i64{};
        input.for_each_removed([&](const auto &key) { removed += *key; });
        return removed;
    });

    const auto graph = [&](wp<TSD<i64, TS<i64>>> input) { return inspect(input); };

    const auto actual = hg::run_graph(
        graph, {{{1, 10}, {2, literal::INVALID}}, {{1, literal::REMOVE}, {2, literal::REMOVE}}});

    CHECK(actual.equals<i64>({0, 1}));
}

TEST_CASE("valid_items reports removal of a dereferenced dictionary item",
          "[evaluation][tsd][feature:validity][series:tsd][transition:removal]"
          "[input-guarantee:valid-items][binding:reference-to-value]") {
    const auto make_dictionary = node([](In<TS<i64>> command, In<REF<TS<i64>>> value,
                                         Out<TSD<i64, REF<TS<i64>>>> output) {
        if (*command == 0) {
            output[1].copy(value);
        } else {
            output.erase(1);
        }
    });
    const auto inspect = node([](In<TSD<i64, TS<i64>>, valid_items> input) {
        auto removed = i64{};
        input.for_each_removed([&](const auto &key) { removed += *key; });
        return removed;
    });
    const auto value = node([](Out<TS<i64>> output) { output.set(10); });
    const auto graph = [&](wp<TS<i64>> command) { return inspect(make_dictionary(command, value())); };

    const auto actual = hg::run_graph(graph, {0, 1});

    CHECK(actual.equals<i64>({0, 1}));
}

TEST_CASE("valid_items reports a same-cycle reference invalidation and key removal once",
          "[evaluation][tsd][feature:validity][series:tsd][transition:invalidation][transition:removal]"
          "[input-guarantee:valid-items][binding:reference-to-value]") {
    const auto make_value = node([](In<TS<i64>> command, Out<TS<i64>> output) {
        if (*command == 0) {
            output.set(10);
        } else {
            output.invalidate();
        }
    });
    const auto make_dictionary = node([](In<TS<i64>> command, In<REF<TS<i64>>> value,
                                         Out<TSD<i64, REF<TS<i64>>>> output) {
        if (*command == 0) {
            output[1].copy(value);
        } else {
            output.erase(1);
        }
    });
    const auto inspect = node([](In<TSD<i64, TS<i64>>, valid_items> input) {
        auto removed = i64{};
        input.for_each_removed([&](const auto &key) { removed += *key; });
        return removed;
    });
    const auto graph = [&](wp<TS<i64>> command) {
        return inspect(make_dictionary(command, make_value(command)));
    };

    const auto actual = hg::run_graph(graph, {0, 1});

    CHECK(actual.equals<i64>({0, 1}));
}

TEST_CASE("valid_items does not repeat reference invalidation when its key is erased and re-added",
          "[evaluation][tsd][feature:validity][series:tsd][transition:invalidation][transition:removal]"
          "[transition:addition][input-guarantee:valid-items][binding:reference-to-value]") {
    const auto make_value = node([](In<TS<i64>> command, Out<TS<i64>> output) {
        if (*command == 1) {
            output.invalidate();
        } else if (*command == 0 || *command == 3) {
            output.set(10);
        }
    });
    const auto make_dictionary = node([](In<TS<i64>> command, In<REF<TS<i64>>> value,
                                         Out<TSD<i64, REF<TS<i64>>>> output) {
        if (*command == 0 || *command == 3) {
            output[1].copy(value);
        } else if (*command == 2) {
            output.erase(1);
        }
    });
    const auto inspect = node([](In<TSD<i64, TS<i64>>, valid_items> input) {
        auto added = i64{};
        input.for_each_added([&](const auto &) { ++added; });
        auto removed = i64{};
        input.for_each_removed([&](const auto &) { ++removed; });
        return added * 10 + removed;
    });
    const auto graph = [&](wp<TS<i64>> command) {
        const auto value = make_value(command);
        return inspect(make_dictionary(command, value));
    };

    const auto actual = hg::run_graph(graph, {0, 1, 2, 3});

    CHECK(actual.equals<i64>({10, 1, 0, 10}));
}

TEST_CASE("root invalidation handles current reference removals after an earlier key erase",
          "[evaluation][tsd][feature:validity][series:tsd][transition:invalidation][transition:removal]"
          "[transition:addition][input-guarantee:valid-items][binding:reference-to-value]") {
    const auto value = node([](Out<TS<i64>> output) { output.set(10); });
    const auto make_dictionary = node([](In<TS<i64>> command, In<REF<TS<i64>>> value,
                                         Out<TSD<i64, REF<TS<i64>>>> output) {
        if (*command == 0) {
            output[1].copy(value);
            output[2].copy(value);
            output[3].copy(value);
        } else if (*command == 1) {
            output.erase(2);
            output[1].invalidate();
        } else {
            output.invalidate();
        }
    });
    const auto inspect = node([](In<TSD<i64, TS<i64>>, valid_items, optional> input) {
        auto added = i64{};
        input.for_each_added([&](const auto &) { ++added; });
        auto removed = i64{};
        input.for_each_removed([&](const auto &) { ++removed; });
        return added * 10 + removed;
    });
    const auto graph = [&](wp<TS<i64>> command) {
        return inspect(make_dictionary(command, value()));
    };

    const auto actual = hg::run_graph(graph, {0, 1, 2});

    CHECK(actual.equals<i64>({30, 2, 1}));
}

TEST_CASE("valid_items does not report a second removal when an invalid item is erased",
          "[evaluation][tsd][feature:validity][series:tsd][transition:invalidation][transition:removal]"
          "[input-guarantee:valid-items][binding:direct]") {
    const auto inspect = node([](In<TSD<i64, TS<i64>>, valid_items> input) {
        auto removed = i64{};
        input.for_each_removed([&](const auto &key) { removed += *key; });
        return removed;
    });

    const auto graph = [&](wp<TSD<i64, TS<i64>>> input) { return inspect(input); };

    const auto actual = hg::run_graph(
        graph, {{{1, 10}}, {{1, literal::INVALID}}, {{1, literal::REMOVE}}});

    CHECK(actual.equals<i64>({0, 1, 0}));
}

TEST_CASE("valid_items does not repeat sampled invalidation when an invalid item is later erased",
          "[evaluation][tsd][feature:validity][series:tsd][transition:invalidation][transition:removal]"
          "[input-guarantee:valid-items][binding:reference-to-value]") {
    const auto forward_reference = node([](In<REF<TSD<i64, TS<i64>>>> input,
                                               Out<REF<TSD<i64, TS<i64>>>> output) {
        output.copy(input);
    });

    const auto inspect = node([](In<TSD<i64, TS<i64>>, valid_items> input) {
        auto removed = i64{};
        input.for_each_removed([&](const auto &key) { removed += *key; });
        return removed;
    });

    const auto graph = [&](wp<TSD<i64, TS<i64>>> input) {
        return inspect(forward_reference(input));
    };

    const auto actual = hg::run_graph(
        graph, {{{1, 10}}, {{1, literal::INVALID}}, {{1, literal::REMOVE}}});

    CHECK(actual.equals<i64>({0, 1, 0}));
}

TEST_CASE("valid_items exposes filtered change cursors and key lookups",
          "[evaluation][tsd][feature:validity][series:tsd][transition:addition][transition:update]"
          "[transition:invalidation][input-guarantee:valid-items][binding:direct]") {
    const auto sum_added = node([](In<TSD<i64, TS<i64>>, valid_items> input) {
        auto added = i64{};
        for (auto id = input.next_added_id(0); id != util::occupancy_index::npos;
             id = input.next_added_id(id + 1)) {
            added += *input.key_at(id);
        }
        return added;
    });

    const auto sum_removed = node([](In<TSD<i64, TS<i64>>, valid_items> input) {
        auto removed = i64{};
        for (auto id = input.next_removed_id(0); id != util::occupancy_index::npos;
             id = input.next_removed_id(id + 1)) {
            removed += *input.key_at(id);
        }
        return removed;
    });

    const auto sum_updated = node([](In<TSD<i64, TS<i64>>, valid_items> input) {
        auto updated = i64{};
        for (auto id = input.next_updated_id(0); id != util::occupancy_index::npos;
             id = input.next_updated_id(id + 1)) {
            updated += *input.key_at(id);
        }
        return updated;
    });

    const auto sum_modified = node([](In<TSD<i64, TS<i64>>, valid_items> input) {
        auto modified = i64{};
        input.for_each_modified_key([&](const auto &key) { modified += *key; });
        return modified;
    });

    const auto added_graph = [&](wp<TSD<i64, TS<i64>>> input) { return sum_added(input); };

    const auto removed_graph = [&](wp<TSD<i64, TS<i64>>> input) { return sum_removed(input); };

    const auto updated_graph = [&](wp<TSD<i64, TS<i64>>> input) { return sum_updated(input); };

    const auto modified_graph = [&](wp<TSD<i64, TS<i64>>> input) { return sum_modified(input); };

    const auto added_keys = hg::run_graph(
        added_graph, {{{1, 10}, {2, literal::INVALID}}, {{1, 11}, {2, 20}}, {{1, literal::INVALID}, {2, 21}}});
    const auto removed_keys = hg::run_graph(
        removed_graph, {{{1, 10}, {2, literal::INVALID}}, {{1, 11}, {2, 20}}, {{1, literal::INVALID}, {2, 21}}});
    const auto updated_keys = hg::run_graph(
        updated_graph, {{{1, 10}, {2, literal::INVALID}}, {{1, 11}, {2, 20}}, {{1, literal::INVALID}, {2, 21}}});
    const auto modified_keys = hg::run_graph(
        modified_graph, {{{1, 10}, {2, literal::INVALID}}, {{1, 11}, {2, 20}}, {{1, literal::INVALID}, {2, 21}}});

    CHECK(added_keys.equals<i64>({1, 2, 0}));
    CHECK(removed_keys.equals<i64>({0, 0, 1}));
    CHECK(updated_keys.equals<i64>({0, 1, 2}));
    CHECK(modified_keys.equals<i64>({1, 3, 2}));
}

TEST_CASE("valid_items bulk change iteration matches cursor results for mixed changes",
          "[evaluation][series:tsd][binding:direct][feature:validity][input-guarantee:valid-items]"
          "[transition:update][transition:addition][transition:revalidation][transition:invalidation]"
          "[transition:removal]") {
    const auto inspect = node([](In<TS<i64>> phase, In<TSD<i64, TS<i64>>, valid_items, optional> input) {
        const auto compare = [&](auto for_each, auto next) {
            auto iterated = std::vector<i64>{};
            for_each([&](const auto &key) { iterated.push_back(*key); });

            auto cursor = std::vector<i64>{};
            for (auto id = next(0); id != util::occupancy_index::npos; id = next(id + 1)) {
                cursor.push_back(*input.key_at(id));
            }

            std::ranges::sort(iterated);
            std::ranges::sort(cursor);
            CHECK(iterated == cursor);
            CHECK(std::ranges::adjacent_find(iterated) == iterated.end());
            return iterated;
        };

        const auto added = compare([&](auto function) { input.for_each_added(function); },
                                   [&](item_id_t id) { return input.next_added_id(id); });
        const auto removed = compare([&](auto function) { input.for_each_removed(function); },
                                     [&](item_id_t id) { return input.next_removed_id(id); });
        const auto updated = compare([&](auto function) { input.for_each_updated(function); },
                                     [&](item_id_t id) { return input.next_updated_id(id); });
        const auto modified = compare([&](auto function) { input.for_each_modified(function); },
                                      [&](item_id_t id) { return input.next_modified_id(id); });

        if (*phase == 1) {
            CHECK(added == std::vector<i64>{2, 5});
            CHECK(removed == std::vector<i64>{1, 3});
            CHECK(updated == std::vector<i64>{4});
            CHECK(modified == std::vector<i64>{2, 4, 5});
        } else if (*phase == 2) {
            CHECK(added.empty());
            CHECK(removed == std::vector<i64>{2, 4, 5});
            CHECK(updated.empty());
            CHECK(modified.empty());
        }

        return *phase;
    });

    const auto graph = [&](wp<TS<i64>> phase, wp<TSD<i64, TS<i64>>> input) { return inspect(phase, input); };
    const auto actual = hg::run_graph(graph, {0, 1, 2},
                                      {{{1, 10}, {2, literal::INVALID}, {3, 30}, {4, 40}},
                                       {{1, literal::INVALID}, {2, 20}, {3, literal::REMOVE}, {4, 41}, {5, 50},
                                        {6, literal::INVALID}},
                                       literal::INVALID});

    CHECK(actual.equals<i64>({0, 1, 2}));
}

TEST_CASE("valid_items key lookups classify revalidation, invalidation, and item updates",
          "[evaluation][tsd][feature:validity][series:tsd][transition:addition][transition:update]"
          "[transition:invalidation][input-guarantee:valid-items][binding:direct]") {
    const auto inspect = node([](In<TSD<i64, TS<i64>>, valid_items> input, In<TS<i64>> command) {
        const auto key_one_value = i64{1};
        const auto key_two_value = i64{2};
        const auto key_one = Scalar<i64>::from(key_one_value);
        const auto key_two = Scalar<i64>::from(key_two_value);
        auto cursor_found_key_one = false;
        auto cursor_found_key_two = false;
        for (auto id = input.next_modified_id(0); id != util::occupancy_index::npos;
             id = input.next_modified_id(id + 1)) {
            const auto key = input.key_at(id);
            cursor_found_key_one |= *key == 1;
            cursor_found_key_two |= *key == 2;
        }
        auto updated_cursor_found_key_one = false;
        auto updated_cursor_found_key_two = false;
        for (auto id = input.next_updated_id(0); id != util::occupancy_index::npos;
             id = input.next_updated_id(id + 1)) {
            const auto key = input.key_at(id);
            updated_cursor_found_key_one |= *key == 1;
            updated_cursor_found_key_two |= *key == 2;
        }
        if (*command == 1) {
            return input.find_added_id(key_one) != util::occupancy_index::npos &&
                   input.find_modified_id(key_one) != util::occupancy_index::npos &&
                   input.find_modified_id(key_two) == util::occupancy_index::npos && !input.item_modified(key_two) &&
                   cursor_found_key_one && !cursor_found_key_two &&
                   input.find_updated_id(key_one) == util::occupancy_index::npos && !updated_cursor_found_key_one &&
                   !updated_cursor_found_key_two;
        }
        if (*command == 2) {
            return input.find_added_id(key_two) != util::occupancy_index::npos && input.item_modified(key_one) &&
                   input.find_updated_id(key_one) != util::occupancy_index::npos &&
                   input.find_updated_id(key_two) == util::occupancy_index::npos && input.item_updated(key_one) &&
                   !input.item_updated(key_two) && updated_cursor_found_key_one && !updated_cursor_found_key_two &&
                   input.find_modified_id(key_two) != util::occupancy_index::npos && cursor_found_key_one &&
                   cursor_found_key_two;
        }
        return input.find_removed_id(key_one) != util::occupancy_index::npos &&
               input.find_modified_id(key_one) == util::occupancy_index::npos &&
               input.find_modified_id(key_two) != util::occupancy_index::npos && !input.item_modified(key_one) &&
               cursor_found_key_two && !cursor_found_key_one &&
               input.find_updated_id(key_two) != util::occupancy_index::npos &&
               input.find_updated_id(key_one) == util::occupancy_index::npos && updated_cursor_found_key_two &&
               !updated_cursor_found_key_one;
    });

    const auto graph = [&](wp<TSD<i64, TS<i64>>> input, wp<TS<i64>> command) { return inspect(input, command); };

    const auto actual = hg::run_graph(
        graph, {{{1, 10}, {2, literal::INVALID}}, {{1, 11}, {2, 20}}, {{1, literal::INVALID}, {2, 21}}},
        {1, 2, 3});

    CHECK(actual.equals({true, true, true}));
}

TEST_CASE("valid_items hides invalid items from keyed lookup",
          "[evaluation][tsd][feature:validity][series:tsd][transition:invalidation]"
          "[input-guarantee:valid-items][binding:direct]") {
    const auto inspect = node([](In<TSD<i64, TS<i64>>, valid_items> input) {
        auto keyed_lookup_is_hidden = false;
        try {
            static_cast<void>(input[2]);
        } catch (const std::out_of_range &) {
            keyed_lookup_is_hidden = true;
        }
        return !input.contains(2) && keyed_lookup_is_hidden;
    });

    const auto graph = [&](wp<TSD<i64, TS<i64>>> input) { return inspect(input); };

    const auto actual = hg::run_graph(graph, {{{1, 10}, {2, literal::INVALID}}});

    CHECK(actual.equals({true}));
}

TEST_CASE("valid_items retains removed cursor IDs in a sampled dictionary",
          "[evaluation][tsd][feature:validity][series:tsd][transition:removal]"
          "[input-guarantee:valid-items][binding:reference-to-value]") {
    const auto select = node([](In<TS<bool>> choose_second,
                                    In<REF<TSD<i64, TS<i64>>>> first,
                                    In<REF<TSD<i64, TS<i64>>>> second,
                                    Out<REF<TSD<i64, TS<i64>>>> output) {
        output.copy(*choose_second ? second : first);
    });

    const auto inspect = node([](In<TSD<i64, TS<i64>>, valid_items> input) {
        auto removed_key_and_validity = i64{};
        for (auto id = input.next_removed_id(0); id != util::occupancy_index::npos;
             id = input.next_removed_id(id + 1)) {
            removed_key_and_validity += *input.key_at(id) * 10 + input.item_at(id).valid();
        }
        return removed_key_and_validity;
    });

    const auto graph = [&](wp<TS<bool>> choose_second,
                           wp<TSD<i64, TS<i64>>> first,
                           wp<TSD<i64, TS<i64>>> second) {
        return inspect(select(choose_second, first, second));
    };

    const auto actual = hg::run_graph(
        graph, {false, true}, {{{1, 10}, {2, literal::INVALID}}}, {{{3, 30}}});

    CHECK(actual.equals<i64>({0, 10}));
}

TEST_CASE("valid_items cursors include a sampled removal and invalidation sharing an item ID",
          "[evaluation][tsd][feature:validity][series:tsd][transition:invalidation][transition:removal]"
          "[input-guarantee:valid-items][binding:reference-to-value][shape:multiple]") {
    const auto select = node([](In<TS<bool>> choose_second,
                                    In<REF<TSD<i64, TS<i64>>>> first,
                                    In<REF<TSD<i64, TS<i64>>>> second,
                                    Out<REF<TSD<i64, TS<i64>>>> output) {
        output.copy(*choose_second ? second : first);
    });

    const auto inspect = node([](In<TSD<i64, TS<i64>>, valid_items> input) {
        auto removed_count = i64{};
        auto removed_key_sum = i64{};
        input.for_each_removed([&](const auto &key) {
            ++removed_count;
            removed_key_sum += *key;
        });
        return removed_count * 10 + removed_key_sum;
    });

    const auto graph = [&](wp<TS<bool>> choose_second,
                           wp<TSD<i64, TS<i64>>> first,
                           wp<TSD<i64, TS<i64>>> second) {
        return inspect(select(choose_second, first, second));
    };

    const auto actual = hg::run_graph(graph, {false, true}, {{{1, 10}, {2, 20}}}, {{{2, literal::INVALID}}});

    CHECK(actual.equals<i64>({0, 23}));
}
