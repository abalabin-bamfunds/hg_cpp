#include <hg/graph.hpp>
#include <hg/graph/compiled_graph.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/runtime_graph.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/nested.hpp>
#include <hg/node.hpp>
#include <hg/operators.hpp>
#include <hg/run_graph.hpp>
#include <hg/switch.hpp>
#include <hg/time_series/tsl/tsl.hpp>
#include <hg/time_series/tsl/tsl_type.hpp>
#include <hg/time_series/tsd/tsd_type.hpp>

#include "../../utils/counting_memory_resource.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <limits>
#include <optional>
#include <vector>

using namespace hg;
using namespace literals;

TEST_CASE("a node can select an item from a free fixed time series list",
          "[evaluation][tsl][feature:getitem][series:fixed-tsl][free][representation:free][scalar:integer]"
          "[declaration:concrete][binding:direct]") {
    const auto select = node([](In<TSL<TS<i64>, 2>> input) { return *input[1]; });

    const auto graph = [&](wp<TS<i64>> first, wp<TS<i64>> second) {
        return select(tsl(first, second));
    };
    const auto result = hg::run_graph(graph, {1, 2}, {10, 20});

    CHECK(result.equals({10, 20}));
}

TEST_CASE("a sparse time series list exposes membership changes and retained removed values",
          "[evaluation][tsl][series:sparse-tsl][feature:collection-change][transition:addition]"
          "[transition:update][transition:removal][transition:resurrection]") {
    struct Observation {
        i64 size;
        i64 sum;
        i64 added;
        i64 updated;
        i64 modified;
        i64 removed;
        i64 removed_sum;
        i64 id_value_count;
        i64 added_id_values;
        i64 updated_id_values;
        i64 modified_id_values;
        i64 removed_id_values;
        i64 removed_indexed_sum;
        bool contains_invalid_child;
        bool invalid_child_valid;
        bool missing_child_valid;

        bool operator==(const Observation &) const = default;
    };

    const auto observe = node([](In<TSL<TS<i64>>> input) {
        auto sum = i64{};
        auto added = i64{};
        auto updated = i64{};
        auto modified = i64{};
        auto removed = i64{};
        auto removed_sum = i64{};
        auto id_value_count = i64{};
        auto added_id_values = i64{};
        auto updated_id_values = i64{};
        auto modified_id_values = i64{};
        auto removed_id_values = i64{};
        auto removed_indexed_sum = i64{};
        input.for_each_value([&](const auto &item) {
            if (item.valid()) {
                sum += *item;
            }
        });
        input.for_each_id_value([&](item_id_t, const auto &) { ++id_value_count; });
        input.for_each_added_value([&](const auto &) { ++added; });
        input.for_each_updated_value([&](const auto &) { ++updated; });
        input.for_each_modified_value([&](const auto &) { ++modified; });
        input.for_each_removed_value([&](const auto &item) {
            ++removed;
            if (item.valid()) {
                removed_sum += *item;
            }
        });
        input.for_each_added_id_value([&](item_id_t, const auto &) { ++added_id_values; });
        input.for_each_updated_id_value([&](item_id_t, const auto &) { ++updated_id_values; });
        input.for_each_modified_id_value([&](item_id_t, const auto &) { ++modified_id_values; });
        input.for_each_removed_id_value([&](item_id_t id, const auto &item) {
            ++removed_id_values;
            if (item.valid()) {
                removed_indexed_sum += static_cast<i64>(id) + *item;
            }
        });
        const auto invalid_child = input[1];
        const auto missing_child = input[99];
        return Observation{static_cast<i64>(input.size()), sum, added, updated, modified, removed, removed_sum, id_value_count,
                           added_id_values, updated_id_values, modified_id_values, removed_id_values,
                           removed_indexed_sum, input.contains(1), invalid_child.valid(), missing_child.valid()};
    });
    const auto graph = [&](wp<TSL<TS<i64>>> input) { return observe(input); };

    const auto actual = hg::run_graph(graph,
                                      {{{1, 10}, {5, 50}}, {{1, literal::INVALID}, {2, 20}, {5, literal::REMOVE}},
                                       {{5, 55}}});

    CHECK(actual.equals<Observation>({Observation{2, 60, 2, 0, 2, 0, 0, 2, 2, 0, 2, 0, 0,
                                                  true, true, false},
                                      Observation{2, 20, 1, 1, 2, 1, 50, 2, 1, 1, 2, 1, 55,
                                                  true, false, false},
                                      Observation{3, 75, 1, 0, 1, 0, 0, 3, 1, 0, 1, 0, 0,
                                                  true, false, false}}));
}

TEST_CASE("a sparse list validates only occupied children and rejects reserved IDs",
          "[evaluation][tsl][series:sparse-tsl][feature:validity][transition:addition]"
          "[transition:update][scalar:integer]") {
    struct Observation {
        i64 size;
        bool all_valid;
        bool contains_missing;
        bool missing_valid;

        bool operator==(const Observation &) const = default;
    };

    auto output_rejected_reserved_id = false;
    auto output_rejected_out_of_range_id = false;
    const auto update = node([&](In<TS<i64>> action, Out<TSL<TS<i64>>> output) {
        try {
            (void)output[key_set_item_id];
        } catch (const std::out_of_range &) {
            output_rejected_reserved_id = true;
        }
        try {
            (void)output[std::numeric_limits<std::size_t>::max()];
        } catch (const std::out_of_range &) {
            output_rejected_out_of_range_id = true;
        }

        if (*action == 0) {
            output[100].set(10);
        } else if (*action == 1) {
            output[7].invalidate();
        } else {
            output[7].set(70);
        }
    });
    const auto observe = node([](In<TSL<TS<i64>>> input) {
        const auto missing = input[5];
        return Observation{static_cast<i64>(input.size()), input.all_valid(), input.contains(5), missing.valid()};
    });
    const auto graph = [&](wp<TS<i64>> action) { return observe(update(action)); };

    const auto actual = hg::run_graph(graph, {0, 1, 2});

    CHECK(actual.equals<Observation>({Observation{1, true, false, false}, Observation{2, false, false, false},
                                      Observation{2, true, false, false}}));
    CHECK(output_rejected_reserved_id);
    CHECK(output_rejected_out_of_range_id);
}

TEST_CASE("a generic output visitor can erase a sparse list item",
          "[evaluation][tsl][series:sparse-tsl][feature:collection-change][transition:removal]"
          "[feature:visitor][declaration:generic]") {
    const auto erase = node([](In<TSL<TS<i64>>> input, Out<TSL<TS<i64>>> output) {
        output.copy(input);
        output.visit([](auto *typed_output) {
            if constexpr (requires { typed_output->erase(std::size_t{}); }) {
                (void)typed_output->erase(5);
            }
        });
    });
    const auto observe = node([](In<TSL<TS<i64>>> input) { return input.contains(5); });
    const auto graph = [&](wp<TSL<TS<i64>>> input) { return observe(erase(input)); };

    CHECK(hg::run_graph(graph, {{{5, 50}}}).equals({false}));
}

TEST_CASE("a sparse list item can be erased and readded in one evaluation",
          "[evaluation][tsl][series:sparse-tsl][feature:collection-change][transition:addition][transition:removal]"
          "[transition:resurrection]") {
    struct Observation {
        i64 value;
        i64 added;
        bool updated;

        bool operator==(const Observation &) const = default;
    };

    const auto update = node([](In<TS<i64>> trigger, Out<TSL<TS<i64>>> output) {
        if (*trigger == 0) {
            output[5].set(10);
            (void)output.erase(5);
            output[5].set(15);
            return;
        }
        output[5].set(*trigger);
    });
    const auto observe = node([](In<TSL<TS<i64>>> input) {
        auto added = i64{};
        input.for_each_added([&](item_id_t) { ++added; });
        return Observation{*input[5], added, input.item_updated(5)};
    });
    const auto graph = [&](wp<TS<i64>> trigger) { return observe(update(trigger)); };

    CHECK(hg::run_graph(graph, {0, 20}).equals<Observation>({Observation{15, 1, false}, Observation{20, 0, true}}));
}

TEST_CASE("a sparse list can be valid while empty and revalidate after root invalidation",
          "[evaluation][tsl][series:sparse-tsl][feature:validity][transition:start][transition:invalidation]"
          "[transition:revalidation]") {
    struct Observation {
        bool valid;
        i64 size;
        bool contains_item;
        bool item_valid;

        bool operator==(const Observation &) const = default;
    };

    const auto update = node([](In<TS<i64>> action, Out<TSL<TS<i64>>> output) {
        if (*action == 0) {
            output.clear();
        } else if (*action == 1) {
            output[3].set(10);
        } else if (*action == 2) {
            output.invalidate();
        } else {
            output.clear();
        }
    });
    const auto observe = node([](In<TSL<TS<i64>>, optional> input) {
        return Observation{input.valid(), static_cast<i64>(input.size()), input.contains(3), input[3].valid()};
    });
    const auto graph = [&](wp<TS<i64>> action) { return observe(update(action)); };

    CHECK(hg::run_graph(graph, {0, 1, 2, 3})
              .equals<Observation>({Observation{true, 0, false, false}, Observation{true, 1, true, true},
                                    Observation{false, 0, false, false}, Observation{true, 0, false, false}}));
}

TEST_CASE("nested sparse lists retain independent membership and removals",
          "[evaluation][tsl][series:sparse-tsl][feature:collection-change][shape:nested]"
          "[transition:addition][transition:update][transition:removal]") {
    struct Observation {
        i64 outer_size;
        i64 outer_added;
        i64 outer_updated;
        i64 inner_removed;
        i64 current_sum;
        i64 removed_sum;

        bool operator==(const Observation &) const = default;
    };

    const auto observe = node([](In<TSL<TSL<TS<i64>>>> input) {
        auto outer_added = i64{};
        auto outer_updated = i64{};
        auto inner_removed = i64{};
        auto current_sum = i64{};
        auto removed_sum = i64{};
        input.for_each_added([&](item_id_t) { ++outer_added; });
        input.for_each_updated([&](item_id_t) { ++outer_updated; });
        input.for_each_value([&](const auto &inner) {
            inner.for_each_value([&](const auto &item) {
                if (item.valid()) {
                    current_sum += *item;
                }
            });
            inner.for_each_removed_value([&](const auto &item) {
                ++inner_removed;
                if (item.valid()) {
                    removed_sum += *item;
                }
            });
        });
        return Observation{static_cast<i64>(input.size()), outer_added, outer_updated, inner_removed, current_sum,
                           removed_sum};
    });
    const auto graph = [&](wp<TSL<TSL<TS<i64>>>> input) { return observe(input); };

    const auto actual = hg::run_graph(graph, {{{1, {{5, 50}}}, {7, {{2, 20}}}},
                                              {{1, {{5, 55}}}, {7, {{2, literal::REMOVE}}}, {9, {{3, 30}}}}});

    CHECK(actual.equals<Observation>({Observation{2, 2, 0, 0, 70, 0}, Observation{3, 1, 2, 1, 85, 20}}));
}

TEST_CASE("sparse list full copy preserves membership changes from copy_tick",
          "[evaluation][tsl][series:sparse-tsl][feature:time-series-view][feature:collection-change]"
          "[transition:addition][transition:update][transition:removal]") {
    struct Observation {
        bool same_membership;
        bool same_values;
        bool same_child_identity;
        bool retained_item_updated;
        bool item_two_added;
        bool item_five_removed;

        bool operator==(const Observation &) const = default;
    };

    const auto full_copy = node([](In<TSL<TS<i64>>> input, Out<TSL<TS<i64>>> output) { output.copy(input); });
    const auto tick_copy = node([](In<TSL<TS<i64>>> input, Out<TSL<TS<i64>>> output) { output.copy_tick(input); });
    auto full_item_identity = std::uintptr_t{};
    auto tick_item_identity = std::uintptr_t{};
    const auto observe = node([&](In<TSL<TS<i64>>> full, In<TSL<TS<i64>>> tick) {
        auto sum = [](const auto &input) {
            auto value = i64{};
            input.for_each_value([&](const auto &item) {
                if (item.valid()) {
                    value += *item;
                }
            });
            return value;
        };
        auto full_added_two = false;
        full.for_each_added([&](item_id_t id) { full_added_two = full_added_two || id == 2; });
        auto tick_added_two = false;
        tick.for_each_added([&](item_id_t id) { tick_added_two = tick_added_two || id == 2; });
        auto full_removed_five = false;
        full.for_each_removed([&](item_id_t id) { full_removed_five = full_removed_five || id == 5; });
        auto tick_removed_five = false;
        tick.for_each_removed([&](item_id_t id) { tick_removed_five = tick_removed_five || id == 5; });
        const auto full_item = full.runtime_type().item(full.input_data().last_updated_ref(), full.data(), 1);
        const auto tick_item = tick.runtime_type().item(tick.input_data().last_updated_ref(), tick.data(), 1);
        const auto current_full_identity = reinterpret_cast<std::uintptr_t>(full_item.value);
        const auto current_tick_identity = reinterpret_cast<std::uintptr_t>(tick_item.value);
        const auto same_identity =
            (full_item_identity == 0 || full_item_identity == current_full_identity) &&
            (tick_item_identity == 0 || tick_item_identity == current_tick_identity);
        full_item_identity = current_full_identity;
        tick_item_identity = current_tick_identity;
        return Observation{full.size() == tick.size() && full.contains(1) == tick.contains(1) &&
                               full.contains(2) == tick.contains(2) && full.contains(5) == tick.contains(5),
                           sum(full) == sum(tick),
                           same_identity,
                           full.item_updated(1) && tick.item_updated(1),
                           full_added_two && tick_added_two,
                           full_removed_five && tick_removed_five};
    });
    const auto graph = [&](wp<TSL<TS<i64>>> input) { return observe(full_copy(input), tick_copy(input)); };

    const auto actual = hg::run_graph(graph, {{{1, 10}, {5, 50}}, {{1, 15}, {2, 20}, {5, literal::REMOVE}}});

    CHECK(actual.equals<Observation>({Observation{true, true, true, false, false, false},
                                      Observation{true, true, true, true, true, true}}));
}

TEST_CASE("a generic visitor rejects sparse structural mutation on a fixed list",
          "[evaluation][tsl][series:fixed-tsl][feature:visitor][declaration:generic]") {
    auto rejected = false;
    const auto copy = node([&](In<TSL<TS<i64>, 1>> input, Out<TSL<TS<i64>, 1>> output) {
        output.copy(input);
        output.visit([&](auto *typed_output) {
            if constexpr (requires { typed_output->erase(std::size_t{}); }) {
                try {
                    (void)typed_output->erase(0);
                } catch (const std::logic_error &) {
                    rejected = true;
                }
            }
        });
    });
    const auto graph = [&](wp<TSL<TS<i64>, 1>> input) { return copy(input); };

    (void)hg::run_graph(graph, {{{0, 10}}});

    CHECK(rejected);
}

TEST_CASE("a fixed time series list publishes changed items",
          "[evaluation][tsl][series:fixed-tsl][feature:collection-change][transition:update]"
          "[scalar:integer][representation:native][declaration:concrete][binding:direct]") {
    struct observation {
        i64 first_value;
        i64 third_value;
        bool first_updated;
        bool middle_updated;
        bool third_updated;

        bool operator==(const observation &) const = default;
    };

    auto evaluation_count = 0;

    const auto copy = node([](In<TSL<TS<SCALAR>, 3>> input, Out<TSL<TS<SCALAR>, 3>> output) {
        for (auto item = std::size_t{}; item < 3; ++item) {
            if (input[item].valid()) {
                output[item].set_value(input[item].value_view());
            }
        }
    });

    const auto inspect = node([&](In<TSL<TS<i64>, 3>> input) {
        ++evaluation_count;
        return observation{*input[0], *input[2], input.item_updated(0), input.item_updated(1), input.item_updated(2)};
    });

    const auto wiring = graph("name"_n = "literal_list_input",
                              [&](wp<TSL<TS<i64>, 3>> input) { return inspect(copy(input)); });

    const auto actual = hg::run_graph(wiring, {{{0, 10}, {2, 30}}});

    CHECK(actual.equals<observation>({observation{10, 30, true, false, true}}));
    CHECK(evaluation_count == 1);
}

TEST_CASE("a free fixed time series list coalesces source changes",
          "[evaluation][tsl][series:fixed-tsl][free][representation:free][feature:collection-change]"
          "[transition:update][scalar:integer][declaration:concrete][binding:direct]") {
    struct observation {
        i64 sum;
        bool first_updated;
        bool second_updated;

        bool operator==(const observation &) const = default;
    };

    auto evaluation_count = 0;

    const auto sum = node([&](In<TSL<TS<i64>, 2>> input) {
        ++evaluation_count;
        return observation{*input[0] + *input[1], input.item_updated(0), input.item_updated(1)};
    });

    const auto graph = [&](wp<TS<i64>> first, wp<TS<i64>> second) {
        return sum(tsl(first, second));
    };

    const auto result = hg::run_graph(graph, {1, 2}, {10, literal::SKIP});

    CHECK(result.equals<observation>({observation{11, true, true}, observation{12, true, false}}));
    CHECK(evaluation_count == 2);
}

TEST_CASE("a free fixed list reports item updates and partial invalidity",
          "[feature:collection-change][series:fixed-tsl][representation:free][shape:single-node]"
          "[transition:update][transition:invalidation][transition:revalidation][validity:optional]"
          "[scalar:integer][binding:direct]") {
    struct Observation {
        bool list_valid;
        bool first_valid;
        bool second_valid;
        i64 first;
        i64 second;
        bool first_updated;
        bool second_updated;

        bool operator==(const Observation &) const = default;
    };

    const auto observe = node([](In<TSL<TS<i64>, 2>, optional> input) {
        const auto first = input[0];
        const auto second = input[1];
        return Observation{input.valid(), first.valid(), second.valid(), first.valid() ? *first : -1,
                           second.valid() ? *second : -1, first.modified(), second.modified()};
    });

    const auto graph = [&](wp<TS<i64>> first, wp<TS<i64>> second) { return observe(tsl(first, second)); };

    const auto actual = hg::run_graph(graph,
                                      {10, 20, literal::INVALID, 30},
                                      {1, literal::SKIP, 2, literal::SKIP});

    CHECK(actual.equals<Observation>({Observation{true, true, true, 10, 1, true, true},
                                      Observation{true, true, true, 20, 1, true, false},
                                      Observation{true, false, true, -1, 2, true, true},
                                      Observation{true, true, true, 30, 2, true, false}}));
}

TEST_CASE("a free fixed list can be observed through a reference",
          "[feature:reference][series:fixed-tsl][series:reference][representation:free]"
          "[binding:value-to-reference][transition:update]") {
    const auto observe = node([](In<REF<TSL<TS<i64>, 2>>> input) { return input.valid(); });

    const auto tested = [&](wp<TS<i64>> first, wp<TS<i64>> second) { return observe(tsl(first, second)); };

    const auto actual = hg::run_graph(tested, {1, 2}, {10, 20});

    CHECK(actual.equals({true, std::nullopt}));
}

TEST_CASE("a free fixed time series list follows the receiving item runtime_type",
          "[evaluation][tsl][series:fixed-tsl][free][representation:free][reference]"
          "[feature:collection-change][scalar:integer][declaration:concrete][binding:direct]") {
    const auto reference = node([](In<REF<TS<i64>>> input, Out<REF<TS<i64>>> output) { output.copy(input); });

    const auto sum = node([](In<TSL<TS<i64>, 2>> input) { return *input[0] + *input[1]; });

    const auto graph = [&](wp<TS<i64>> first, wp<TS<i64>> second) {
        return sum(tsl(reference(first), second));
    };
    const auto result = hg::run_graph(graph, {1, 2}, {10, 20});

    CHECK(result.equals({11, 22}));
}

TEST_CASE("a reference can select among free fixed lists and become invalid",
          "[evaluation][tsl][feature:reference][series:fixed-tsl][representation:free]"
          "[transition:invalidation][transition:revalidation]") {
    const auto select_list = node([](In<TS<i64>> index, In<REF<TSL<TS<i64>, 2>>> first,
                                     In<REF<TSL<TS<i64>, 2>>> second,
                                     Out<REF<TSL<TS<i64>, 2>>> output) {
        if (*index == 0) {
            output.copy(first);
        } else if (*index == 1) {
            output.copy(second);
        } else {
            output.invalidate();
        }
    });

    const auto tested = [&](wp<TS<i64>> index) {
        const auto first = tsl(operators::const_(i64{1}), operators::const_(i64{1}));
        const auto second = tsl(operators::const_(i64{2}), operators::const_(i64{2}));
        return select_list(index, first, second);
    };

    const auto actual = hg::run_graph(tested, {0, 2, 1, 2});

    CHECK(actual.equals({{{0, 1}, {1, 1}}, literal::INVALID, {{0, 2}, {1, 2}}, literal::INVALID}));
}

TEST_CASE("a free fixed time series list preserves compound child rebinding deltas",
          "[evaluation][tsl][series:fixed-tsl][series:tsd][series:reference][feature:collection-change]"
          "[transition:update][transition:removal][binding:reference-to-value][representation:free]") {
    const auto select = node([](bool use_second, In<REF<TSD<i64, TS<i64>>>, passive> first,
                                In<REF<TSD<i64, TS<i64>>>, passive> second,
                                Out<REF<TSD<i64, TS<i64>>>> output) {
        output.copy(use_second ? second : first);
    });
    const auto graph = [&](wp<TS<bool>> choose, wp<TSD<i64, TS<i64>>> first,
                           wp<TSD<i64, TS<i64>>> second) {
        return tsl(select(choose, first, second));
    };

    const auto actual = hg::run_graph(graph, {false, true, false}, {{{1, 10}}}, {{{2, 20}}});

    CHECK(actual.equals({{{0, {{1, 10}}}},
                         {{0, {{1, literal::REMOVE}, {2, 20}}}},
                         {{0, {{2, literal::REMOVE}, {1, 10}}}}}));
}

TEST_CASE("a span-backed free TSL retains its items through materialisation and evaluation",
          "[evaluation][tsl][series:fixed-tsl][free][representation:free][feature:wiring-materialisation]"
          "[scalar:integer]") {
    const auto sum = node([](In<TSL<TS<i64>, 2>> input) { return *input[0] + *input[1]; });

    const auto graph = [&](wp<TS<i64>> first, wp<TS<i64>> second) {
        const auto collection = [&] {
            const auto items = std::vector<WiringPoint>{first, second};
            return tsl(std::span<const WiringPoint>{items});
        }();
        return sum(collection);
    };

    const auto result = hg::run_graph(graph, {1, 2}, {10, 20});

    CHECK(result.equals({11, 22}));
}

TEST_CASE("an empty typed TSL publishes valid at graph start",
          "[evaluation][tsl][series:fixed-tsl][feature:wiring-materialisation][representation:free]"
          "[transition:start]") {
    const auto observe = node([](In<TSL<TS<i64>, 0>> input) { return input.valid() && input.size() == 0; });

    const auto graph = [&] { return observe(tsl<TS<i64>>()); };

    CHECK(hg::run_graph(graph).equals({true}));
}

TEST_CASE("a fixed time series list schedules subscribers of changed items",
          "[evaluation][tsl][series:fixed-tsl][scheduling][feature:collection-change]"
          "[transition:update][scalar:integer][representation:native][declaration:concrete]"
          "[binding:direct]") {
    auto first_evaluations = 0;
    auto second_evaluations = 0;

    const auto first_sink = node([&](i64) { ++first_evaluations; });

    const auto second_sink = node([&](i64) { ++second_evaluations; });

    const auto first = node([](In<TSL<TS<i64>, 3>> input, Out<TS<i64>> output) {
        if (input.item_updated(0)) {
            output.set(*input[0]);
        }
    });

    const auto second = node([](In<TSL<TS<i64>, 3>> input, Out<TS<i64>> output) {
        if (input.item_updated(1)) {
            output.set(*input[1]);
        }
    });

    const auto wiring = graph("name"_n = "literal_list_input", [&](wp<TSL<TS<i64>, 3>> list) {
        first_sink(first(list));
        second_sink(second(list));
    });

    (void)hg::run_graph(wiring, {{{0, 10}, {1, 15}}, {{1, 20}}});

    CHECK(first_evaluations == 1);
    CHECK(second_evaluations == 2);
}

TEST_CASE("nested time series lists schedule subscribers of changed items",
          "[evaluation][tsl][series:fixed-tsl][scheduling][feature:collection-change]"
          "[transition:update][scalar:integer][representation:native][declaration:concrete]"
          "[binding:direct]") {
    auto first_evaluations = 0;
    auto second_evaluations = 0;

    const auto first_sink = node([&](i64) { ++first_evaluations; });

    const auto second_sink = node([&](i64) { ++second_evaluations; });

    const auto first = node([](In<TSL<TSL<TS<i64>, 2>, 2>> input, Out<TS<i64>> output) {
        if (input.item_updated(0)) {
            output.set(*input[0][0]);
        }
    });

    const auto second = node([](In<TSL<TSL<TS<i64>, 2>, 2>> input, Out<TS<i64>> output) {
        if (input.item_updated(1)) {
            output.set(*input[1][1]);
        }
    });

    const auto wiring = graph("name"_n = "literal_nested_list_input",
                              [&](wp<TSL<TSL<TS<i64>, 2>, 2>> list) {
                                  first_sink(first(list));
                                  second_sink(second(list));
                              });

    (void)hg::run_graph(wiring, {{{0, {{0, 10}}}}, {{1, {{1, 20}}}}});

    CHECK(first_evaluations == 1);
    CHECK(second_evaluations == 1);
}

TEST_CASE("invalidating a list invalidates its items",
          "[evaluation][tsl][series:fixed-tsl][validity][feature:collection-change]"
          "[transition:invalidation][scalar:integer][representation:native][declaration:concrete]"
          "[binding:direct]") {
    auto item_validity = std::vector<bool>{};
    auto required_evaluations = 0;
    auto updated_item_counts = std::vector<std::size_t>{};

    const auto optional_sink = node([&](In<TS<i64>, optional> input) { item_validity.push_back(input.valid()); });

    const auto required_sink = node([&](i64) { ++required_evaluations; });

    const auto list_sink = node([&](In<TSL<TS<i64>, 3>, optional> input) {
        auto count = std::size_t{};
        input.for_each_updated([&](std::size_t) { ++count; });
        updated_item_counts.push_back(count);
    });

    const auto first = node([](In<TSL<TS<i64>, 3>, optional> input, Out<TS<i64>> output) {
        if (input.valid() && input[0].valid()) {
            output.set(*input[0]);
        } else {
            output.invalidate();
        }
    });

    const auto wiring = graph("name"_n = "literal_list_input", [&](wp<TSL<TS<i64>, 3>> list) {
        const auto item = first(list);
        optional_sink(item);
        required_sink(item);
        list_sink(list);
    });

    (void)hg::run_graph(wiring, {{{0, 10}}, literal::INVALID, {{1, 20}}});

    CHECK(item_validity == std::vector{true, false});
    CHECK(required_evaluations == 1);
    CHECK(updated_item_counts == std::vector<std::size_t>{1, 0, 1});
}

TEST_CASE("a list child input reports its invalidation as modified",
          "[evaluation][tsl][series:fixed-tsl][validity][transition:invalidation]"
          "[transition:revalidation][feature:collection-change]") {
    auto states = std::vector<std::array<bool, 4>>{};

    const auto observe = node([&](In<TSL<TS<i64>, 2>> input, In<TS<i64>>, Out<TS<bool>> output) {
        const auto item = input[0];
        states.push_back({item.valid(), item.became_valid(), item.became_invalid(), item.modified()});
        output.set(item.became_invalid() && item.modified());
    });

    const auto graph = [&](wp<TSL<TS<i64>, 2>> input, wp<TS<i64>> trigger) { return observe(input, trigger); };

    const auto actual = hg::run_graph(
        graph, {{{0, 10}, {1, 1}}, {{0, literal::INVALID}}, {{0, 20}}}, {1, 2, 3});

    CHECK(actual.equals({false, true, false}));
    CHECK(states == std::vector<std::array<bool, 4>>{
        {true, true, false, true},
        {false, false, true, true},
        {true, true, false, true},
    });
}

TEST_CASE("a list remains valid while one item remains valid",
          "[evaluation][tsl][series:fixed-tsl][validity][feature:collection-change][scalar:integer]"
          "[representation:native][declaration:concrete][binding:direct]") {
    auto item_validity = std::vector<bool>{};
    auto updated_item_counts = std::vector<std::size_t>{};

    const auto item_sink = node([&](In<TS<i64>, optional> input) { item_validity.push_back(input.valid()); });

    const auto list_sink = node([&](In<TSL<TS<i64>, 3>, optional> input) {
        auto count = std::size_t{};
        input.for_each_updated([&](std::size_t) { ++count; });
        updated_item_counts.push_back(count);
    });

    const auto first = node([](In<TSL<TS<i64>, 3>> input, Out<TS<i64>> output) {
        if (input[0].valid()) {
            output.set(*input[0]);
        } else {
            output.invalidate();
        }
    });

    const auto wiring = graph("name"_n = "literal_list_input", [&](wp<TSL<TS<i64>, 3>> list) {
        item_sink(first(list));
        list_sink(list);
    });

    (void)hg::run_graph(wiring, {{{0, 10}, {1, 20}}, {{0, literal::INVALID}}});

    CHECK(item_validity == std::vector{true, false});
    CHECK(updated_item_counts == std::vector<std::size_t>{2, 1});
}

TEST_CASE("a list becomes invalid when its last valid item is invalidated and revalidates on addition",
          "[evaluation][tsl][series:fixed-tsl][feature:validity][validity:optional][feature:collection-change]"
          "[transition:invalidation][transition:revalidation][scalar:integer]"
          "[representation:native][declaration:concrete][binding:direct]") {
    const auto valid = node([](In<TSL<TS<i64>, 3>, optional> input) { return input.valid(); });

    const auto actual = hg::run_graph(valid, {{{0, 10}}, {{0, literal::INVALID}}, {{1, 20}}});

    CHECK(actual.equals({true, false, true}));
}

TEST_CASE("required-input invalidation invalidates list items",
          "[evaluation][tsl][series:fixed-tsl][validity][feature:collection-change][validity:required]"
          "[transition:invalidation][scalar:integer][representation:native][declaration:concrete]"
          "[binding:direct]") {
    const auto list = node([](i64 input, Out<TSL<TS<i64>, 3>> output) { output[0].set(input); });

    const auto first = node([](In<TSL<TS<i64>, 3>> input) { return *input[0]; });

    const auto graph = [&](wp<TS<i64>> input) { return first(list(input)); };

    const auto actual = hg::run_graph(graph, {10, literal::INVALID});

    CHECK(actual.equals({10, std::nullopt}));
}

TEST_CASE("nested list invalidation and revalidation propagate through each level",
          "[evaluation][tsl][series:fixed-tsl][validity][feature:collection-change]"
          "[transition:invalidation][transition:revalidation][scalar:integer][representation:native]"
          "[declaration:concrete][binding:direct]") {
    struct observation {
        bool outer_valid;
        bool nested_list_valid;
        bool leaf_valid;

        bool operator==(const observation &) const = default;
    };

    const auto inspect = node([](In<TSL<TSL<TS<i64>, 2>, 2>, optional> input) {
        const auto nested_valid = input.valid() && input[0].valid();
        return observation{input.valid(), nested_valid, nested_valid && input[0][0].valid()};
    });

    const auto wiring = graph("name"_n = "literal_nested_list_input",
                              [&](wp<TSL<TSL<TS<i64>, 2>, 2>> input) { return inspect(input); });

    const auto actual = hg::run_graph(wiring, {{{0, {{0, 10}}}}, literal::INVALID, {{0, {{0, 20}}}}});

    CHECK(actual.equals<observation>({observation{true, true, true}, observation{false, false, false},
                                     observation{true, true, true}}));
}

namespace {

struct sequential_item_access_definition {
    Out<TSL<TS<i64>, 2000>> output;

    void start() const {
        for (auto index = std::size_t{}; index < 2000; ++index) {
            [[maybe_unused]] const auto item = output[index];
        }
    }

    void evaluate() const {}
};

} // namespace

TEST_CASE("sequential item views reuse evaluation scratch storage",
          "[evaluation][tsl][series:fixed-tsl][storage][feature:collection-change][scalar:integer]"
          "[representation:native][declaration:concrete][binding:direct]") {
    const auto source = node<sequential_item_access_definition>();
    auto wiring = GraphWiring{};
    {
        const auto context = WiringContext{wiring};
        static_cast<void>(source());
    }

    wiring.finalize();
    const auto compiled = CompiledGraph{wiring};
    auto memory = counting_memory_resource{};
    auto runtime_global_state = GlobalState{allocator{memory}};
    auto runtime = RuntimeGraph{compiled, allocator{memory}, runtime_global_state};
    memory.fail_after(2);

    CHECK_NOTHROW(runtime.start(MIN_DT + EvaluationTime::duration{1}));

    memory.allow_allocations();
    runtime.stop();
}

namespace {

struct canceled_nested_dictionary_source_definition {
    static constexpr bool uses_timed_scheduling = true;

    Out<TSL<TSD<i64, TS<i64>>, 2>> output;

    void start(EvaluationContext *context) const {
        output[1][0].set(1);
        context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
    }

    void evaluate() const {
        output[0][0].set(10);
        output[0].erase(0);
    }
};

} // namespace

TEST_CASE("inverse nested dictionary mutations publish their containing list",
          "[evaluation][tsl][series:fixed-tsl][tsd][series:tsd][feature:collection-change]"
          "[transition:update][scalar:integer][representation:native][declaration:concrete]"
          "[binding:direct]") {
    const auto source = node<canceled_nested_dictionary_source_definition>();

    const auto marker = node([](In<TSL<TSD<i64, TS<i64>>, 2>>) { return true; });

    const auto graph = [&] { return marker(source()); };

    const auto actual = hg::run_graph(graph);

    CHECK(actual.equals({true, true}));
}

namespace {

struct retained_nested_item_source_definition {
    Out<TSL<TSL<TS<i64>, 2>, 2>> output;

    void start() const {
        auto item = [&] {
            auto parent = output[0];
            return parent[1];
        }();
        item.set(42);
    }

    void evaluate() const {}
};

} // namespace

TEST_CASE("a nested item view retains its containing path",
          "[evaluation][tsl][series:fixed-tsl][storage][feature:collection-change][scalar:integer]"
          "[representation:native][declaration:concrete][binding:direct]") {
    const auto source = node<retained_nested_item_source_definition>();

    const auto item = node([](In<TSL<TSL<TS<i64>, 2>, 2>> input) { return *input[0][1]; });

    const auto graph = [&] { return item(source()); };

    const auto actual = hg::run_graph(graph);

    CHECK(actual.equals({42}));
}

TEST_CASE("a switch routes a free fixed list between its items and a constant list",
          "[feature:switch][feature:reference][series:fixed-tsl][representation:free]"
          "[shape:nested][binding:value-to-reference][binding:reference-to-value][transition:update]") {
    const auto pass_through = graph("name"_n = "pass_free_list",
                                    [](wp<TSL<TS<i64>, 2>> input) { return input; });

    const auto constant = graph("name"_n = "constant_list", [](wp<TSL<TS<i64>, 2>>) {
        return tsl(operators::const_(i64{1}), operators::const_(i64{2}));
    });

    const auto tested = [&](wp<TS<bool>> key, wp<TS<i64>> first, wp<TS<i64>> second) {
        const auto items = tsl(first, second);
        return switch_(key, cases{case_(true, pass_through), case_(false, constant)}, items);
    };

    const auto actual = hg::run_graph(tested,
                                      {false, true, false, true},
                                      {1, literal::SKIP, 3, literal::SKIP},
                                      {-1, literal::SKIP, -3, literal::SKIP});

    CHECK(actual.equals({{{0, 1}, {1, 2}},
                         {{0, 1}, {1, -1}},
                         {{0, 1}, {1, 2}},
                         {{0, 3}, {1, -3}}}));
}

TEST_CASE("a nested graph observes independent updates to a free fixed list",
          "[feature:nested-graph][feature:reference][feature:sampling][series:fixed-tsl]"
          "[representation:free][shape:nested][binding:value-to-reference]"
          "[binding:reference-to-value][transition:update]") {
    const auto sum = node([](In<TSL<TS<i64>, 2>> input) { return *input[0] + *input[1]; });

    const auto inner = graph("name"_n = "sum_free_list_items", [&](wp<TSL<TS<i64>, 2>> input) {
        return sum(input);
    });

    const auto tested = [&](wp<TS<i64>> first, wp<TS<i64>> second, wp<TS<bool>> run) {
        return nested(inner, run, tsl(first, second));
    };

    const auto actual = hg::run_graph(tested, {1, 2, literal::SKIP}, {10, literal::SKIP, 20}, {true, true, true});

    CHECK(actual.equals({11, 12, 22}));
}

TEST_CASE("a nested graph sees partial validity in a free fixed list",
          "[feature:nested-graph][feature:reference][feature:validity][series:fixed-tsl]"
          "[representation:free][shape:nested][validity:optional][transition:invalidation]"
          "[transition:revalidation]") {
    const auto observe = node([](In<TSL<TS<i64>, 2>, optional> input) {
        return input.valid() && input[0].valid();
    });

    const auto inner = graph("name"_n = "observe_free_list_item", [&](wp<TSL<TS<i64>, 2>> input) {
        return observe(input);
    });

    const auto tested = [&](wp<TS<i64>> first, wp<TS<i64>> second, wp<TS<bool>> run) {
        return nested(inner, run, tsl(first, second));
    };

    const auto actual = hg::run_graph(tested, {1, literal::INVALID, 2}, {10, 11, 12}, {true, true, true});

    CHECK(actual.equals({true, false, true}));
}

TEST_CASE("reselecting a rebuilt free list keeps unchanged item references",
          "[feature:switch][feature:reference][feature:sampling][series:fixed-tsl]"
          "[representation:free][shape:nested][binding:reference-to-reference][transition:update]") {
    const auto pass_through = graph("name"_n = "pass_free_list",
                                    [](wp<TSL<TS<i64>, 2>> input) { return input; });

    const auto rebuild = graph("name"_n = "rebuild_free_list", [](wp<TSL<TS<i64>, 2>> input) {
        return tsl(input[0], input[1]);
    });

    const auto first_value = node([](i64 first) { return first; });

    const auto select_first = graph("name"_n = "select_free_list_first", [&](wp<TSL<TS<i64>, 2>> input) {
        return first_value(input[0]);
    });

    const auto tested = [&](wp<TS<bool>> key, wp<TS<i64>> first, wp<TS<i64>> second) {
        const auto items = tsl(first, second);
        return select_first(switch_(key, cases{case_(true, pass_through), case_(false, rebuild)}, items));
    };

    const auto actual = hg::run_graph(tested,
                                      {true, false, true, false},
                                      {10, literal::SKIP, literal::SKIP, 20},
                                      {-1, -2, -3, -4});

    CHECK(actual.equals({10, std::nullopt, std::nullopt, 20}));
}

TEST_CASE("a nested graph passes a free fixed list reference to a value consumer",
          "[feature:nested-graph][feature:reference][feature:sampling][series:fixed-tsl]"
          "[representation:free][shape:nested][binding:value-to-reference]"
          "[binding:reference-to-value][transition:update]") {
    const auto sum = node([](In<TSL<TS<i64>, 2>> input) { return *input[0] + *input[1]; });

    const auto inner = graph("name"_n = "reference_free_list", [](wp<REF<TSL<TS<i64>, 2>>> input) {
        return input;
    });

    const auto tested = [&](wp<TS<i64>> first, wp<TS<i64>> second, wp<TS<bool>> run) {
        return sum(nested(inner, run, tsl(first, second)));
    };

    const auto actual = hg::run_graph(tested, {1, 2, literal::SKIP}, {10, literal::SKIP, 20}, {true, true, true});

    CHECK(actual.equals({11, 12, 22}));
}
