#include <hg/graph.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/library.hpp>
#include <hg/node.hpp>
#include <hg/scalar/cpp_runtime_type.hpp>
#include <hg/scalar/opaque.hpp>
#include <hg/scalar/type.hpp>
#include <hg/time_series/tsd/tsd_type.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/tsl/tsl.hpp>
#include <hg/time_series/tss/tss_type.hpp>
#include <hg/run_graph.hpp>
#include <hg/testing/test_wiring.hpp>
#include <hg/switch.hpp>
#include <hg/type/time_series_value_type.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <map>
#include <optional>
#include <string>
#include <vector>

using namespace hg;
using namespace hg::literals;
using namespace hg::util::literals;

TEST_CASE("valid publishes the input validity",
          "[feature:operator][feature:validity][validity:optional][series:value]") {
    const auto query = [](wp<TS<i64>> value) { return operators::valid(value); };

    CHECK(hg::run_graph(query, {literal::INVALID, 1}).equals<bool>({false, true}));
}

namespace stream_test {
using namespace hg::literals;

struct non_comparable_value {
    i64 value;
};

template <template <typename, auto...> typename Field> struct stream_operator_bundle {
    Field<TS<i64>> left;
    Field<TS<i64>> right;
};

template <template <typename, auto...> typename Field> struct mixed_guarantee_bundle {
    Field<TS<i64>> changing;
    Field<TS<i64, TimeSeriesGuarantee::const_>> constant;
};

template <template <typename, auto...> typename Field> struct nested_dictionary_bundle {
    Field<TSD<i64, TS<i64>>> items;
    Field<TS<i64>> marker;
};

} // namespace stream_test

TEST_CASE("type_ reports scalar type and deduplicates repeated values",
          "[feature:operator][feature:type-system][series:value][scalar:i64]"
          "[transition:update][transition:invalidation][transition:revalidation]") {
    const auto graph = [](wp<TS<i64>> value) { return operators::type_(value); };

    const auto actual = hg::run_graph(graph, {1, 2, literal::INVALID, 3});

    CHECK(actual.equals<const Type *>({
        &cpp_scalar_type<i64>(), std::nullopt, std::nullopt, &cpp_scalar_type<i64>(),
    }));
    CHECK_FALSE(actual.visit_tick(1, [](const TimeSeriesType &, bool, util::buffer_reader &) {}));
    CHECK(actual.visit_tick(2, [](const TimeSeriesType &, bool valid, util::buffer_reader &) { CHECK_FALSE(valid); }));
    CHECK(actual.visit_tick(3, [](const TimeSeriesType &, bool valid, util::buffer_reader &) { CHECK(valid); }));
}

namespace {

struct changing_item_source {
    static constexpr bool uses_timed_scheduling = true;

    State<int> step;
    Out<TS<i64>> output;

    void start(EvaluationContext *context) const {
        output.set(1);
        context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
    }

    void evaluate(EvaluationContext *context) const {
        if ((*step)++ == 0) {
            output.invalidate();
            context->schedule_at(context->evaluation_time() + std::chrono::microseconds{1});
            return;
        }

        output.set(2);
    }
};

struct stable_value_source {
    Out<TS<i64>> output;

    void start() const { output.set(10); }
    void evaluate() const {}
};

} // namespace

TEST_CASE("valid observes target validity through a reference",
          "[feature:operator][feature:validity][series:reference][binding:reference-to-value]"
          "[transition:invalidation][transition:revalidation]") {
    const auto source = node<changing_item_source>();
    const auto reference = node([](In<REF<TS<i64>>> input, Out<REF<TS<i64>>> output) { output.copy(input); });

    const auto graph = [&] { return operators::valid(reference(source())); };

    CHECK(hg::run_graph(graph).equals<bool>({true, false, true}));
}

TEST_CASE("all_valid checks every item in a fixed list",
          "[feature:operator][feature:validity][validity:all-valid][series:fixed-tsl]") {
    const auto query = [](wp<TS<i64>> first, wp<TS<i64>> second) {
        return operators::all_valid(tsl(first, second));
    };

    CHECK(hg::run_graph(query, {1, 2}, {3, 4})
              .equals<bool>({true, std::nullopt}));
}

TEST_CASE("all_valid reports invalid and revalidated collection roots",
          "[feature:operator][feature:validity][validity:all-valid][series:fixed-tsl]"
          "[transition:invalidation][transition:revalidation]") {
    const auto query = [](wp<TSL<TS<i64>, 2>> value) { return operators::all_valid(value); };

    CHECK(hg::run_graph(query, {literal::INVALID, {{0, 1}, {1, 2}}, literal::INVALID, {{0, 3}, {1, 4}}})
              .equals<bool>({false, true, false, true}));
}

TEST_CASE("all_valid tracks immediate item invalidation in a free list",
          "[feature:operator][feature:validity][validity:all-valid][series:fixed-tsl][representation:free]"
          "[transition:invalidation][transition:revalidation]") {
    const auto changing_item = node<changing_item_source>();

    const auto graph = [&](wp<TS<i64>> first) { return operators::all_valid(tsl(first, changing_item())); };

    CHECK(hg::run_graph(graph, {10}).equals<bool>({true, false, true}));
}

TEST_CASE("all_valid treats a valid empty dictionary as valid",
          "[feature:operator][feature:validity][validity:all-valid][series:tsd]") {
    const auto graph = [](wp<TSD<i64, TS<i64>>> value) { return operators::all_valid(value); };

    CHECK(hg::run_graph(graph, {{}}).equals<bool>({true}));
}

TEST_CASE("sample copies the current value on every signal tick",
          "[feature:operator][series:value][shape:chain]") {
    const auto sample = [](wp<TS<i64>> signal, wp<TS<i64>> value) { return operators::sample(signal, value); };

    CHECK(hg::run_graph(sample, {0, 1, 2}, {10, 20, 30})
              .equals<i64>({10, 20, 30}));
}

TEST_CASE("filter preserves the last value while closed and skips an unchanged value on reopening",
          "[feature:operator][series:value][validity:optional]") {
    const auto source = node<stable_value_source>();
    const auto filter = [&](wp<TS<bool>> condition) { return operators::filter_(condition, source()); };

    CHECK(hg::run_graph(filter, {true, false, true, true})
              .equals<i64>({10, std::nullopt, std::nullopt, std::nullopt}));
}

TEST_CASE("filter copies scalar input invalidation while open",
          "[feature:operator][feature:validity][series:value][validity:optional]"
          "[transition:invalidation][transition:revalidation]") {
    const auto source = node<changing_item_source>();
    const auto filter = [&](wp<TS<bool>> condition) {
        return operators::filter_(condition, source());
    };

    CHECK(hg::run_graph(filter, {true}).equals<i64>({1, std::nullopt, 2}));
}

TEST_CASE("filter invalidates its output when an open input becomes invalid",
          "[feature:operator][feature:validity][series:value][validity:optional]"
          "[transition:invalidation][transition:revalidation]") {
    const auto source = node<changing_item_source>();
    const auto observe_validity = node([](In<TS<i64>, optional> value) { return value.valid(); });

    const auto filter = [&](wp<TS<bool>> condition) {
        return observe_validity(operators::filter_(condition, source()));
    };

    CHECK(hg::run_graph(filter, {true}).equals<bool>({true, false, true}));
}

TEST_CASE("filter reconciles a fixed list when it reopens",
          "[feature:operator][series:fixed-tsl][validity:optional][transition:update]") {
    const auto sum = node([](In<TSL<TS<i64>, 2>> input) { return *input[0] + *input[1]; });

    const auto filter = [&](wp<TS<bool>> condition, wp<TS<i64>> value) {
        return sum(operators::filter_(condition, tsl(value, operators::const_(i64{1}))));
    };

    CHECK(hg::run_graph(filter, {true, false, true, true}, {10, 20, 30, 40})
              .equals<i64>({11, std::nullopt, 31, 41}));
}

namespace stream_test {
struct filter_observation {
    i64 value;
    bool constant_item_updated;

    bool operator==(const filter_observation &) const = default;
};
} // namespace stream_test

using stream_test::filter_observation;

TEST_CASE("filter limits contained guarantees by the input root guarantee",
          "[feature:operator][series:tsb][schema:named][guarantee:ordinary]"
          "[validity:optional][transition:update]") {
    const auto observe = node([](In<TSB<SCHEMA>> values) {
        return filter_observation{*values[0].template as<TS<i64>>(), values.item_updated(1)};
    });

    const auto filter = [&](wp<TS<bool>> condition, wp<TS<i64>> ordinary_value) {
        const auto values = bundle<stream_test::mixed_guarantee_bundle>(ordinary_value, operators::const_(i64{1}));
        const auto filtered = operators::filter_(condition, values);
        const auto *type = type_cast<TimeSeriesBundleType>(&filtered.type());
        REQUIRE(type != nullptr);
        CHECK(filtered.type().guarantee().value() == TimeSeriesGuarantee::ordinary);
        CHECK(&type->item_type(0) == &TS<i64>::type());
        CHECK(&type->item_type(1) == &TS<i64>::type());
        return observe(filtered);
    };

    CHECK(hg::run_graph(filter, {true, false, true, true}, {10, 20, 30, 40})
              .equals<filter_observation>({filter_observation{10, true}, std::nullopt,
                                           filter_observation{30, true}, filter_observation{40, false}}));
}

TEST_CASE("filter caps a stronger child at a deduplicated root",
          "[feature:operator][series:tsb][schema:named][guarantee:deduplicated]"
          "[transition:update]") {
    const auto observe = node([](In<TSB<SCHEMA>> values) {
        return filter_observation{*values[0].template as<TS<i64>>(), values.item_updated(1)};
    });

    const auto make_values = node([](In<TS<i64>> step,
                                     Out<TSB<stream_test::mixed_guarantee_bundle,
                                             TimeSeriesGuarantee::deduplicated>> output) {
        if (*step == 0) {
            output->changing.set(10);
            output->constant.set(1);
        } else if (*step == 1) {
            output->changing.set(20);
        }
    });
    const auto filter = [&](wp<TS<bool>> condition, wp<TS<i64>> step) {
        const auto values = make_values(step);
        const auto filtered = operators::filter_(condition, values);
        const auto *type = type_cast<TimeSeriesBundleType>(&filtered.type());
        REQUIRE(type != nullptr);
        CHECK(filtered.type().guarantee().value() == TimeSeriesGuarantee::deduplicated);
        CHECK(&type->item_type(0) == &TS<i64, TimeSeriesGuarantee::deduplicated>::type());
        CHECK(&type->item_type(1) == &TS<i64, TimeSeriesGuarantee::deduplicated>::type());
        return observe(filtered);
    };

    CHECK(hg::run_graph(filter, {true, false, true}, {0, 1, 2})
              .equals<filter_observation>({filter_observation{10, true}, std::nullopt,
                                           filter_observation{20, false}}));
}

TEST_CASE("filter reconciles a TSB when it reopens",
          "[feature:operator][series:tsb][schema:named][validity:optional][transition:update]") {
    const auto sum = node([](In<TSB<stream_test::stream_operator_bundle>> input) {
        return *input->left + *input->right;
    });

    const auto filter = [&](wp<TS<bool>> condition, wp<TS<i64>> value) {
        return sum(operators::filter_(
            condition, bundle<stream_test::stream_operator_bundle>(value, operators::const_(i64{1}))));
    };

    CHECK(hg::run_graph(filter, {true, false, true, true}, {10, 20, 30, 40})
              .equals<i64>({11, std::nullopt, 31, 41}));
}

TEST_CASE("filter reflects TSS membership changes made while closed",
          "[feature:operator][series:tss][validity:optional][transition:removal][transition:addition]") {
    auto snapshots = std::vector<std::vector<i64>>{};
    const auto inspect = node([&](In<TSS<i64>> input) {
        auto snapshot = std::vector<i64>{};
        input.for_each([&](const auto &key) { snapshot.push_back(scalar_cast<i64>(key).value()); });
        std::ranges::sort(snapshot);
        snapshots.push_back(std::move(snapshot));
        return static_cast<i64>(snapshots.size());
    });
    const auto filter = [&](wp<TS<bool>> condition, wp<TSS<i64>> input) {
        return inspect(operators::filter_(condition, input));
    };

    CHECK(hg::run_graph(filter, {true, false, false, true, true},
                              {{1, 2}, {literal::REMOVED(2)}, {3}, literal::SKIP, {literal::REMOVED(1), 4}})
              .equals<i64>({1, std::nullopt, std::nullopt, 2, 3}));
    CHECK(snapshots == std::vector<std::vector<i64>>{{1, 2}, {1, 3}, {3, 4}});
}

TEST_CASE("filter reflects TSD key changes made while closed and forwards open changes",
          "[feature:operator][series:tsd][validity:optional][transition:removal]"
          "[transition:addition][transition:update]") {
    auto snapshots = std::vector<std::map<i64, std::optional<i64>>>{};
    const auto inspect = node([&](In<TSD<i64, TS<i64>>> input) {
        auto snapshot = std::map<i64, std::optional<i64>>{};
        input.for_each_key_value([&](const auto &key, const auto &value) {
            const auto integer_key = scalar_cast<i64>(key).value();
            if (value.valid()) {
                snapshot.emplace(integer_key, static_cast<i64>(*value));
            } else {
                snapshot.emplace(integer_key, std::nullopt);
            }
        });
        snapshots.push_back(std::move(snapshot));
        return static_cast<i64>(snapshots.size());
    });
    const auto filter = [&](wp<TS<bool>> condition, wp<TSD<i64, TS<i64>>> input) {
        return inspect(operators::filter_(condition, input));
    };

    CHECK(hg::run_graph(
              filter, {true, false, false, true, true, true},
              {{{1, 10}, {2, 20}}, {{1, literal::INVALID}, {2, literal::REMOVE}}, {{3, 30}}, literal::SKIP,
               {{1, 11}, {4, 40}}, {{2, 22}}})
              .equals<i64>({1, std::nullopt, std::nullopt, 2, 3, 4}));
    CHECK(snapshots == std::vector<std::map<i64, std::optional<i64>>>{{{1, 10}, {2, 20}},
                                                                      {{1, std::nullopt}, {3, 30}},
                                                                      {{1, 11}, {3, 30}, {4, 40}},
                                                                      {{1, 11}, {2, 22}, {3, 30}, {4, 40}}});
}

TEST_CASE("filter reopens with a recreated final TSD item",
          "[feature:operator][series:tsd][guarantee:final][validity:optional]"
          "[transition:removal][transition:revalidation]") {
    const auto make_values = node([](In<TS<i64>> step,
                                     Out<TSD<i64, TS<i64, TimeSeriesGuarantee::final>>> output) {
        if (*step == 0) {
            output[1].set(10);
        } else if (*step == 1) {
            output.erase(1);
        } else if (*step == 2) {
            output[1].set(20);
        }
    });
    const auto inspect = node([](In<TSD<i64, TS<i64>>> input, Out<TS<i64>> output) {
        if (input.contains(1)) {
            output.set(*input[1]);
        }
    });
    const auto filter = [&](wp<TS<bool>> condition, wp<TS<i64>> step) {
        const auto input = make_values(step);
        const auto filtered = operators::filter_(condition, input);
        CHECK(&filtered.type() == &TSD<i64, TS<i64>>::type());
        return inspect(filtered);
    };

    CHECK(hg::run_graph(filter, {true, false, false, true}, {0, 1, 2, 3})
              .equals<i64>({10, std::nullopt, std::nullopt, 20}));
}

TEST_CASE("filter restores TSS after a reference switches through an invalid target",
          "[feature:operator][series:tss][series:reference][validity:optional]"
          "[transition:invalidation][transition:update][rebind]") {
    const auto select = node([](In<TS<i64>> cycle, In<REF<TSS<i64>>, passive> populated,
                                In<REF<TSS<i64>>, passive> invalid, Out<REF<TSS<i64>>> output) {
        output.copy(*cycle == 1 ? invalid : populated);
    });
    const auto inspect = node([](In<TSS<i64>, optional> input) {
        return input.valid() ? static_cast<i64>(input.size()) : -1;
    });

    const auto graph = [&](wp<TS<i64>> cycle, wp<TSS<i64>> populated, wp<TSS<i64>> invalid) {
        const auto selected = select(cycle, populated, invalid);
        return inspect(operators::filter_(operators::const_(true), selected));
    };

    CHECK(hg::run_graph(graph, {0, 1, 2}, {{1}, literal::SKIP, literal::SKIP}, {})
              .equals<i64>({1, 0, 1}));
}

TEST_CASE("filter restores TSD after a reference switches through an invalid target",
          "[feature:operator][series:tsd][series:reference][validity:optional]"
          "[transition:invalidation][transition:update][rebind]") {
    const auto select = node([](In<TS<i64>> cycle, In<REF<TSD<i64, TS<i64>>>, passive> populated,
                                In<REF<TSD<i64, TS<i64>>>, passive> invalid,
                                Out<REF<TSD<i64, TS<i64>>>> output) {
        output.copy(*cycle == 1 ? invalid : populated);
    });
    const auto inspect = node([](In<TSD<i64, TS<i64>>, optional> input) { return static_cast<i64>(input.size()); });

    const auto graph = [&](wp<TS<i64>> cycle, wp<TSD<i64, TS<i64>>> populated,
                           wp<TSD<i64, TS<i64>>> invalid) {
        const auto selected = select(cycle, populated, invalid);
        return inspect(operators::filter_(operators::const_(true), selected));
    };

    CHECK(hg::run_graph(graph, {0, 1, 2}, {{{1, 10}}, literal::SKIP, literal::SKIP}, {})
              .equals<i64>({1, 0, 1}));
}

TEST_CASE("filter copies an invalid TSS target when it reopens",
          "[feature:operator][series:tss][series:reference][validity:optional]"
          "[transition:invalidation][transition:update][rebind]") {
    const auto select = node([](In<TS<i64>> cycle, In<REF<TSS<i64>>, passive> populated,
                                In<REF<TSS<i64>>, passive> invalid, Out<REF<TSS<i64>>> output) {
        output.copy(*cycle == 0 ? populated : invalid);
    });
    const auto inspect = node([](In<TSS<i64>, optional> input) {
        return input.valid() ? static_cast<i64>(input.size()) : -1;
    });

    const auto graph = [&](wp<TS<bool>> condition, wp<TS<i64>> cycle, wp<TSS<i64>> populated,
                           wp<TSS<i64>> invalid) {
        const auto selected = select(cycle, populated, invalid);
        return inspect(operators::filter_(condition, selected));
    };

    CHECK(hg::run_graph(graph, {true, false, true}, {0, 1, 2}, {{1}, literal::SKIP, literal::SKIP}, {})
              .equals<i64>({1, std::nullopt, 0}));
}

TEST_CASE("filter copies an invalid TSD target when it reopens",
          "[feature:operator][series:tsd][series:reference][validity:optional]"
          "[transition:invalidation][transition:update][rebind]") {
    const auto select = node([](In<TS<i64>> cycle, In<REF<TSD<i64, TS<i64>>>, passive> populated,
                                In<REF<TSD<i64, TS<i64>>>, passive> invalid,
                                Out<REF<TSD<i64, TS<i64>>>> output) {
        output.copy(*cycle == 0 ? populated : invalid);
    });
    const auto inspect = node([](In<TSD<i64, TS<i64>>, optional> input) { return static_cast<i64>(input.size()); });

    const auto graph = [&](wp<TS<bool>> condition, wp<TS<i64>> cycle,
                           wp<TSD<i64, TS<i64>>> populated, wp<TSD<i64, TS<i64>>> invalid) {
        const auto selected = select(cycle, populated, invalid);
        return inspect(operators::filter_(condition, selected));
    };

    CHECK(hg::run_graph(graph, {true, false, true}, {0, 1, 2}, {{{1, 10}}, literal::SKIP, literal::SKIP}, {})
              .equals<i64>({1, std::nullopt, 0}));
}

TEST_CASE("filter caps const guarantees recursively at final",
          "[feature:operator][series:value][guarantee:const][guarantee:final]") {
    const auto sum = node([](In<TSL<TS<i64, TimeSeriesGuarantee::final>, 2>> value) {
        return *value[0] + *value[1];
    });
    const auto const_values = node([](Out<TSL<TS<i64, TimeSeriesGuarantee::const_>, 2,
                                               TimeSeriesGuarantee::const_>> output) {
        output[0].set(10);
        output[1].set(20);
    });

    const auto graph = [&](wp<TS<bool>> condition) {
        const auto values = const_values();
        const auto result = operators::filter_(condition, values);
        CHECK(&result.type() ==
              &TSL<TS<i64, TimeSeriesGuarantee::final>, 2, TimeSeriesGuarantee::final>::type());
        return sum(result);
    };

    CHECK(hg::run_graph(graph, {false, true}).equals<i64>({std::nullopt, 30}));

    const auto final_values = node([](Out<TSL<TS<i64, TimeSeriesGuarantee::final>, 2,
                                                 TimeSeriesGuarantee::final>> output) {
        output[0].set(10);
        output[1].set(20);
    });
    const auto final_graph = [&](wp<TS<bool>> condition) {
        const auto values = final_values();
        const auto result = operators::filter_(condition, values);
        CHECK(&result.type() ==
              &TSL<TS<i64, TimeSeriesGuarantee::final>, 2, TimeSeriesGuarantee::final>::type());
        return sum(result);
    };
    CHECK(hg::run_graph(final_graph, {false, true}).equals<i64>({std::nullopt, 30}));
}

TEST_CASE("if_then_else switches references and ignores repeated selections",
          "[feature:operator][series:reference][guarantee:deduplicated]") {
    const auto copy = node([](In<TS<i64>> input, Out<TS<i64>> output) { output.copy(input); });
    const auto select = [&](wp<TS<bool>> condition) {
        return copy(operators::if_then_else(condition, operators::const_(i64{10}), operators::const_(i64{20})));
    };

    CHECK(hg::run_graph(select, {true, true, false, false, true})
              .equals<i64>({10, std::nullopt, 20, std::nullopt, 10}));
}

TEST_CASE("if_then_else follows the selected value and ignores unselected value changes",
          "[feature:operator][series:reference]") {
    const auto copy = node([](In<TS<i64>> input, Out<TS<i64>> output) { output.copy(input); });
    const auto select = [&](wp<TS<bool>> condition, wp<TS<i64>> true_value, wp<TS<i64>> false_value) {
        return copy(operators::if_then_else(condition, true_value, false_value));
    };

    CHECK(hg::run_graph(select, {true, true, true}, {10, 20, 30},
                              {1, 2, 3})
              .equals<i64>({10, 20, 30}));
}

TEST_CASE("if_then_else ignores unselected target updates while the selected target is unchanged",
          "[feature:operator][series:reference][transition:update]") {
    const auto selected = node<stable_value_source>();
    const auto copy = node([](In<TS<i64>> input, Out<TS<i64>> output) { output.copy(input); });
    const auto select = [&](wp<TS<i64>> unselected_value) {
        return copy(operators::if_then_else(operators::const_(true), selected(), unselected_value));
    };

    CHECK(hg::run_graph(select, {1, 2, 3}).equals<i64>({10, std::nullopt, std::nullopt}));
}

TEST_CASE("if_then_else ignores retargeting of the unselected reference",
          "[feature:operator][series:reference][binding:reference-to-reference]") {
    const auto select_reference = node([](In<TS<bool>> condition, In<REF<TS<i64>>> true_value,
                                          In<REF<TS<i64>>> false_value, Out<REF<TS<i64>>> output) {
        output.copy(*condition ? true_value : false_value);
    });
    const auto copy = node([](In<TS<i64>> input, Out<TS<i64>> output) { output.copy(input); });
    const auto select = [&](wp<TS<bool>> condition, wp<TS<bool>> route) {
        const auto unused = select_reference(route, operators::const_(i64{20}), operators::const_(i64{30}));
        return copy(operators::if_then_else(condition, operators::const_(i64{10}), unused));
    };

    CHECK(hg::run_graph(select, {true, true, true}, {false, true, false})
              .equals<i64>({10, std::nullopt, std::nullopt}));
}

TEST_CASE("if_then_else follows retargeting of the selected reference",
          "[feature:operator][series:reference][binding:reference-to-reference]") {
    const auto select_reference = node([](In<TS<bool>> condition, In<REF<TS<i64>>> true_value,
                                          In<REF<TS<i64>>> false_value, Out<REF<TS<i64>>> output) {
        output.copy(*condition ? true_value : false_value);
    });
    const auto copy = node([](In<TS<i64>> input, Out<TS<i64>> output) { output.copy(input); });
    const auto select = [&](wp<TS<bool>> route) {
        const auto selected = select_reference(route, operators::const_(i64{10}), operators::const_(i64{20}));
        return copy(operators::if_then_else(operators::const_(true), selected, operators::const_(i64{30})));
    };

    CHECK(hg::run_graph(select, {true, false, true}).equals<i64>({10, 20, 10}));
}

TEST_CASE("if_ routes its value into one reference field",
          "[feature:operator][series:reference][series:tsb][transition:invalidation]") {
    const auto true_field = [](wp<TS<bool>> condition, wp<TS<i64>> value) {
        return operators::getattr(operators::if_(condition, value), "true_value"_sym).as<TS<i64>>();
    };
    const auto false_field = [](wp<TS<bool>> condition, wp<TS<i64>> value) {
        return operators::getattr(operators::if_(condition, value), "false_value"_sym).as<TS<i64>>();
    };

    CHECK(hg::run_graph(true_field, {true, false, true}, {10, 20, 30}).equals<i64>({10, std::nullopt, 30}));
    CHECK(hg::run_graph(false_field, {true, false, true}, {10, 20, 30}).equals<i64>({std::nullopt, 20, std::nullopt}));
    CHECK(hg::run_graph(true_field, {true, literal::INVALID}, {10, 20}).equals<i64>({10, std::nullopt}));
}

TEST_CASE("if_ uses the native IfResult schema identity",
          "[feature:operator][series:tsb][schema:named][series:reference]") {
    const auto graph = [](wp<TS<bool>> condition, wp<TS<i64>> value) {
        const auto result = operators::if_(condition, value);
        const auto *actual = type_cast<TimeSeriesBundleType>(&result.type());
        REQUIRE(actual != nullptr);

        const auto &native = type_cast<TimeSeriesBundleType>(TSB<operators::if_result>::type());
        CHECK(actual->schema().identity() == native.schema().identity());
        CHECK(actual->item_name(0).text() == "true_value");
        CHECK(actual->item_name(1).text() == "false_value");

        return operators::getattr(result, "true_value"_sym).as<TS<i64>>();
    };

    CHECK(hg::run_graph(graph, {true, false}, {10, 20}).equals<i64>({10, std::nullopt}));
}

TEST_CASE("if_ invalidates a deselected reference and both fields for an invalid condition",
          "[feature:operator][series:reference][feature:validity][transition:invalidation]") {
    const auto observe_true = [](wp<TS<bool>> condition, wp<TS<i64>> value) {
        const auto result = operators::if_(condition, value);
        return operators::valid(operators::getattr(result, "true_value"_sym));
    };
    const auto observe_false = [](wp<TS<bool>> condition, wp<TS<i64>> value) {
        const auto result = operators::if_(condition, value);
        return operators::valid(operators::getattr(result, "false_value"_sym));
    };

    CHECK(hg::run_graph(observe_true, {true, false, true}, {10, 20, 30}).equals<bool>({true, false, true}));
    CHECK(hg::run_graph(observe_false, {true, false, true}, {10, 20, 30}).equals<bool>({false, true, false}));
    CHECK(hg::run_graph(observe_true, {true, literal::INVALID}, {10, 20}).equals<bool>({true, false}));
}

TEST_CASE("if_ follows a retargeted input reference and selects a whole list",
          "[feature:operator][series:reference][series:fixed-tsl][binding:reference-to-reference]") {
    const auto select_reference = node([](In<TS<bool>> condition, In<REF<TS<i64>>> first,
                                          In<REF<TS<i64>>> second, Out<REF<TS<i64>>> output) {
        output.copy(*condition ? first : second);
    });
    const auto copy = node([](In<TS<i64>> input, Out<TS<i64>> output) { output.copy(input); });
    const auto retargeted = [&](wp<TS<bool>> route) {
        const auto selected = select_reference(route, operators::const_(i64{10}), operators::const_(i64{20}));
        const auto result = operators::if_(operators::const_(true), selected);
        return copy(operators::getattr(result, "true_value"_sym));
    };
    CHECK(hg::run_graph(retargeted, {false, true, false}).equals<i64>({20, 10, 20}));

    const auto sum = node([](In<TSL<TS<i64>, 2>> values) { return *values[0] + *values[1]; });
    const auto collection = [&](wp<TS<bool>> condition, wp<TS<i64>> value) {
        const auto result = operators::if_(condition, tsl(value, operators::const_(i64{1})));
        return sum(operators::getattr(result, "true_value"_sym).as<TSL<TS<i64>, 2>>());
    };
    CHECK(hg::run_graph(collection, {true, false, true}, {10, 20, 30}).equals<i64>({11, std::nullopt, 31}));
}

TEST_CASE("switching REF-forwarding branches that target the same scalar preserves value ticks",
          "[feature:switch][feature:reference][series:value][binding:reference-to-value]"
          "[transition:update]") {
    const auto forward = node([](In<REF<TS<i64>>> input, Out<REF<TS<i64>>> output) { output.copy(input); });

    const auto tested = [&](wp<TS<i64>> branch, wp<TS<i64>> value) {
        const auto selected = switch_(branch,
                                      cases{case_(i64{0}, [&](auto input) { return forward(input); }),
                                            case_(i64{1}, [&](auto input) { return forward(input); })},
                                      value);
        return selected + i64{10};
    };

    CHECK(hg::run_graph(tested,
                        {0, 1, 0, literal::SKIP, literal::SKIP, 1, literal::SKIP},
                        {1, literal::SKIP, literal::SKIP, 2, 3, literal::SKIP, 4})
              .equals<i64>({11, std::nullopt, std::nullopt, 12, 13, std::nullopt, 14}));
}

TEST_CASE("switching REF-forwarding branches that target the same TSS preserves membership ticks",
          "[feature:switch][feature:reference][series:tss][binding:reference-to-value]"
          "[transition:addition][transition:removal]") {
    const auto forward = node([](In<REF<TSS<i64>>> input, Out<REF<TSS<i64>>> output) { output.copy(input); });

    const auto tested = [&](wp<TS<i64>> branch, wp<TSS<i64>> values) {
        const auto selected = switch_(branch,
                                      cases{case_(i64{0}, [&](auto input) { return forward(input); }),
                                            case_(i64{1}, [&](auto input) { return forward(input); })},
                                      values);
        return operators::len_(selected);
    };

    CHECK(hg::run_graph(tested,
                        {0, 1, 0, literal::SKIP, literal::SKIP, 1, literal::SKIP, literal::SKIP},
                        {{1}, literal::SKIP, literal::SKIP, {2}, {3}, literal::SKIP,
                         {literal::REMOVED(2)}, {4}})
              .equals<i64>({1, std::nullopt, std::nullopt, 2, 3, std::nullopt, 2, 3}));
}

TEST_CASE("switching REF-forwarding branches that target the same TSD preserves item ticks",
          "[feature:switch][feature:reference][series:tsd][binding:reference-to-value]"
          "[transition:update][transition:addition][transition:removal]") {
    const auto forward = node([](In<REF<TSD<i64, TS<i64>>>> input, Out<REF<TSD<i64, TS<i64>>>> output) {
        output.copy(input);
    });

    const auto tested = [&](wp<TS<i64>> branch, wp<TSD<i64, TS<i64>>> values) {
        const auto selected = switch_(branch,
                                      cases{case_(i64{0}, [&](auto input) { return forward(input); }),
                                            case_(i64{1}, [&](auto input) { return forward(input); })},
                                      values);
        return operators::sum_("values"_n = opt(selected));
    };

    CHECK(hg::run_graph(tested,
                        {0, 1, 0, literal::SKIP, literal::SKIP, 1, literal::SKIP},
                        {{{1, 10}, {2, 20}}, literal::SKIP, literal::SKIP, {{1, 11}},
                         {{2, literal::REMOVE}}, literal::SKIP, {{2, 20}}})
              .equals<i64>({30, std::nullopt, std::nullopt, 31, 11, std::nullopt, 31}));
}

TEST_CASE("switching REF-forwarding branches that target the same fixed TSL preserves item ticks",
          "[feature:switch][feature:reference][series:fixed-tsl][binding:reference-to-value]"
          "[transition:update]") {
    const auto forward = node([](In<REF<TSL<TS<i64>, 2>>> input, Out<REF<TSL<TS<i64>, 2>>> output) {
        output.copy(input);
    });

    const auto sum = node([](In<TSL<TS<i64>, 2>> values) { return *values[0] + *values[1]; });

    const auto tested = [&](wp<TS<i64>> branch, wp<TSL<TS<i64>, 2>> values) {
        return sum(switch_(branch,
                           cases{case_(i64{0}, [&](auto input) { return forward(input); }),
                                 case_(i64{1}, [&](auto input) { return forward(input); })},
                           values));
    };

    CHECK(hg::run_graph(tested, {0, 1, 0, literal::SKIP, literal::SKIP, 1, literal::SKIP},
                        {{{0, 1}, {1, 10}}, literal::SKIP, literal::SKIP, {{0, 2}}, {{1, 20}},
                         literal::SKIP, {{0, 3}}})
              .equals<i64>({11, std::nullopt, std::nullopt, 12, 22, std::nullopt, 23}));
}

TEST_CASE("switching REF-forwarding branches that target the same TSB preserves field ticks",
          "[feature:switch][feature:reference][series:tsb][schema:named][binding:reference-to-value]"
          "[transition:update]") {
    const auto forward =
        node([](In<REF<TSB<stream_test::stream_operator_bundle>>> input,
                Out<REF<TSB<stream_test::stream_operator_bundle>>> output) { output.copy(input); });

    const auto tested = [&](wp<TS<i64>> branch, wp<TSB<stream_test::stream_operator_bundle>> values) {
        const auto selected = switch_(branch,
                                      cases{case_(i64{0}, [&](auto input) { return forward(input); }),
                                            case_(i64{1}, [&](auto input) { return forward(input); })},
                                      values);
        return operators::getattr(selected, "left"_sym) + operators::getattr(selected, "right"_sym);
    };

    CHECK(hg::run_graph(tested,
                        {0, 1, 0, literal::SKIP, literal::SKIP, 1, literal::SKIP},
                        {{{"left", 1}, {"right", 10}}, literal::SKIP, literal::SKIP, {{"left", 2}},
                         {{"right", 20}}, literal::SKIP, {{"left", 3}}})
              .equals<i64>({11, std::nullopt, std::nullopt, 12, 22, std::nullopt, 23}));
}

TEST_CASE("if_true emits ordinary true ticks and supports one-shot activity",
          "[feature:operator][series:value][guarantee:ordinary]") {
    const auto graph = [](wp<TS<bool>> condition) { return operators::if_true(condition); };
    const auto once = [](wp<TS<bool>> condition) { return operators::if_true(condition, true); };

    CHECK(hg::run_graph(graph, {false, true, true, false, true}).equals<bool>(
        {std::nullopt, true, true, std::nullopt, true}));
    CHECK(hg::run_graph(once, {false, true, true, false, true}).equals<bool>(
        {std::nullopt, true, std::nullopt, std::nullopt, std::nullopt}));
    CHECK(hg::run_graph(once, {true, literal::INVALID, false}).equals<bool>({true, std::nullopt, std::nullopt}));
}

TEST_CASE("if_true emits each alternating true tick from a deduplicated input",
          "[feature:operator][series:value][guarantee:deduplicated][transition:update]") {
    const auto graph = [](wp<TS<bool>> condition) {
        return operators::if_true(operators::dedup(condition));
    };

    CHECK(hg::run_graph(graph, {true, true, false, false, true, true})
              .equals<bool>({true, std::nullopt, std::nullopt, std::nullopt, true, std::nullopt}));
}

TEST_CASE("race keeps the earliest continuously valid candidate and fails over",
          "[feature:operator][series:reference][validity:optional][transition:invalidation][transition:update]") {
    const auto graph = [](wp<TS<i64>> first, wp<TS<i64>> second, wp<TS<i64>> third) {
        return operators::race(first, second, third).as<TS<i64>>();
    };

    CHECK(hg::run_graph(graph, {literal::SKIP, literal::SKIP, 10, literal::SKIP},
                        {20, literal::SKIP, literal::SKIP, literal::INVALID},
                        {literal::SKIP, 30, literal::SKIP, literal::SKIP})
              .equals<i64>({20, std::nullopt, std::nullopt, 30}));
}

TEST_CASE("race uses leftmost input for equal validity start times",
          "[feature:operator][series:reference][transition:invalidation]") {
    const auto graph = [](wp<TS<i64>> first, wp<TS<i64>> second) {
        return operators::race(first, second).as<TS<i64>>();
    };

    CHECK(hg::run_graph(graph, {10, literal::INVALID, literal::SKIP}, {20, literal::SKIP, 30})
              .equals<i64>({10, 20, 30}));
}

TEST_CASE("race does not tick when a later candidate starts or updates",
          "[feature:operator][series:reference][transition:revalidation][transition:update]") {
    const auto graph = [](wp<TS<i64>> first, wp<TS<i64>> second) {
        return operators::race(first, second).as<TS<i64>>();
    };

    CHECK(hg::run_graph(graph, {10, literal::SKIP, literal::SKIP},
                              {literal::SKIP, 20, 21})
              .equals<i64>({10, std::nullopt, std::nullopt}));
}

TEST_CASE("race on one fixed list selects its children",
          "[feature:operator][series:fixed-tsl][series:reference][transition:invalidation]") {
    const auto graph = [](wp<TS<i64>> first, wp<TS<i64>> second) {
        return operators::race(tsl(first, second)).as<TS<i64>>();
    };

    CHECK(hg::run_graph(graph, {10, literal::INVALID, literal::SKIP},
                              {literal::INVALID, 20, 21})
              .equals<i64>({10, 20, 21}));
}

TEST_CASE("race on an empty fixed list produces no valid result",
          "[feature:operator][series:fixed-tsl][series:reference][validity:optional]") {
    const auto graph = [] { return operators::race(tsl<TS<i64>>()); };

    CHECK(hg::run_graph(graph).equals({literal::SKIP}));
}

TEST_CASE("race on sparse values ignores losing updates and tracks validity periods",
          "[feature:operator][series:sparse-tsl][series:reference][transition:addition]"
          "[transition:update][transition:invalidation][transition:revalidation]") {
    const auto graph = [](wp<TSD<i64, TS<i64>>> dictionary) {
        return operators::race(operators::values(dictionary));
    };

    CHECK(hg::run_graph(graph, input<TSD<i64, TS<i64>>>({{{10, 10}}, {{20, 20}}, {{20, 21}},
                                                         {{10, literal::INVALID}},
                                                         {{20, literal::INVALID}}, {{10, 30}}}))
              .equals({10, literal::SKIP, literal::SKIP, 21, literal::INVALID, 30}));
}

TEST_CASE("race on sparse values breaks equal-age ties by occupied slot after reuse",
          "[feature:operator][series:sparse-tsl][series:reference][transition:removal]"
          "[transition:revalidation]") {
    const auto graph = [](wp<TSD<i64, TS<i64>>> dictionary) {
        return operators::race(operators::values(dictionary));
    };

    CHECK(hg::run_graph(graph, input<TSD<i64, TS<i64>>>({{{200, 20}, {100, 10}},
                                                         {{200, literal::REMOVE}, {100, literal::INVALID}},
                                                         {{300, 30}, {100, 40}}}))
              .equals({20, literal::INVALID, 30}));
}

TEST_CASE("race ignores empty and invalid sparse values",
          "[feature:operator][series:sparse-tsl][series:reference][validity:optional]"
          "[transition:addition][transition:invalidation]") {
    const auto graph = [](wp<TSD<i64, TS<i64>>> dictionary) {
        return operators::race(operators::values(dictionary));
    };

    CHECK(hg::run_graph(graph, input<TSD<i64, TS<i64>>>({{}, {{1, literal::INVALID}}, {{1, literal::REMOVE}}}))
              .equals({literal::SKIP, literal::SKIP, literal::SKIP}));
}

TEST_CASE("race keeps the oldest valid sparse value when a removed slot is reused",
          "[feature:operator][series:sparse-tsl][series:reference][transition:addition]"
          "[transition:removal]") {
    const auto graph = [](wp<TSD<i64, TS<i64>>> dictionary) {
        return operators::race(operators::values(dictionary));
    };

    CHECK(hg::run_graph(graph, input<TSD<i64, TS<i64>>>({{}, {{100, 10}, {200, literal::INVALID}},
                                                         {{200, 20}}, {{100, literal::REMOVE}},
                                                         {{300, 30}}, {{300, literal::REMOVE}}}))
              .equals({literal::SKIP, 10, literal::SKIP, 20, literal::SKIP, literal::SKIP}));
}

TEST_CASE("race preserves candidate age when a sparse item reference retargets",
          "[feature:operator][series:sparse-tsl][series:reference][binding:reference-to-reference]"
          "[transition:update][transition:invalidation][transition:revalidation]") {
    const auto make_candidates = node([](In<TS<bool>> select_second, In<REF<TS<i64>>> first,
                                         In<REF<TS<i64>>> second, In<REF<TS<i64>>> fallback,
                                         Out<TSD<i64, REF<TS<i64>>>> output) {
        output[100].copy(*select_second ? second : first);
        output[200].copy(fallback);
    });
    const auto graph = [&](wp<TS<bool>> select_second, wp<TS<i64>> first, wp<TS<i64>> second,
                           wp<TS<i64>> fallback) {
        return operators::race(operators::values(make_candidates(select_second, first, second, fallback)));
    };

    CHECK(hg::run_graph(graph, input<TS<bool>>({false, false, true, true, true}),
                        input<TS<i64>>({10, literal::SKIP, literal::SKIP, literal::SKIP, literal::SKIP}),
                        input<TS<i64>>({literal::SKIP, literal::SKIP, 30, literal::INVALID, 40}),
                        input<TS<i64>>({literal::INVALID, 20, 21, 22, 23}))
              .equals({10, literal::SKIP, 30, 22, 23}));
}

TEST_CASE("race preserves candidate age across a valid sparse list reference switch",
          "[feature:operator][series:sparse-tsl][series:reference][binding:reference-to-reference]"
          "[transition:invalidation][transition:revalidation]") {
    const auto graph = [&](wp<TS<bool>> route, wp<TSD<i64, TS<i64>>> first,
                           wp<TSD<i64, TS<i64>>> second) {
        const auto dictionary = operators::if_then_else(route, second, first);
        return operators::race("values"_n = operators::values(dictionary));
    };

    CHECK(hg::run_graph(graph, input<TS<bool>>({false, false, true, true, true}),
                        input<TSD<i64, TS<i64>>>({{{100, literal::INVALID}, {200, 20}}, {{100, 10}}}),
                        input<TSD<i64, TS<i64>>>({{{300, 30}, {400, 40}}, literal::SKIP, literal::SKIP,
                                                  literal::INVALID, {{300, 30}, {400, 40}}}))
              .equals({20, literal::SKIP, 40, literal::INVALID, 30}));
}

TEST_CASE("race recovers after all candidates are invalid",
          "[feature:operator][series:reference][validity:optional][transition:invalidation][transition:revalidation]") {
    const auto graph = [](wp<TS<i64>> first, wp<TS<i64>> second) {
        return operators::race(first, second).as<TS<i64>>();
    };

    CHECK(hg::run_graph(graph, {literal::INVALID, 10, literal::INVALID, 30},
                              {literal::INVALID, 20, 25, 40})
              .equals<i64>({std::nullopt, 10, 25, 40}));
}

TEST_CASE("race preserves candidate age when its valid reference retargets",
          "[feature:operator][series:reference][binding:reference-to-reference][transition:update]") {
    const auto changing_value = node([](In<TS<i64>> step, Out<TS<i64>> output) {
        if (*step == 1) {
            output.set(10);
        }
    });
    const auto select_reference = node([](In<TS<bool>> condition, In<REF<TS<i64>>> first,
                                          In<REF<TS<i64>>> second, Out<REF<TS<i64>>> output) {
        output.copy(*condition ? first : second);
    });
    const auto copy = node([](In<TS<i64>> input, Out<TS<i64>> output) { output.copy(input); });
    const auto graph = [&](wp<TS<i64>> step, wp<TS<bool>> route) {
        const auto changing = changing_value(step);
        const auto retargeted = select_reference(route, operators::const_(i64{20}), operators::const_(i64{30}));
        return copy(operators::race(changing, retargeted));
    };

    CHECK(hg::run_graph(graph, {0, 1, 2}, {false, false, true}).equals<i64>({30, std::nullopt, 20}));
}

TEST_CASE("race selects a whole fixed list",
          "[feature:operator][series:reference][series:fixed-tsl][transition:invalidation]") {
    const auto sum = node([](In<TSL<TS<i64>, 2>> values) { return *values[0] + *values[1]; });
    const auto graph = [&](wp<TSL<TS<i64>, 2>> first, wp<TSL<TS<i64>, 2>> second) {
        return sum(operators::race(first, second).as<TSL<TS<i64>, 2>>());
    };

    CHECK(hg::run_graph(graph, hg::input<TSL<TS<i64>, 2>>({{{0, 1}, {1, 2}}, literal::INVALID}),
                              hg::input<TSL<TS<i64>, 2>>({{{0, 10}, {1, 20}}, {{0, 30}, {1, 40}}}))
              .equals<i64>({3, 70}));
}

TEST_CASE("race accepts a prebuilt TSL and preserves single-input identity",
          "[feature:operator][series:reference][shape:single-node]") {
    const auto prebuilt = [](wp<TS<i64>> first, wp<TS<i64>> second) {
        return operators::race("values"_n = tsl(first, second)).as<TS<i64>>();
    };
    const auto single = [](wp<TS<i64>> value) { return operators::race(value).as<TS<i64>>(); };

    CHECK(hg::run_graph(prebuilt, {10, literal::INVALID}, {20, 30}).equals<i64>({10, 30}));
    CHECK(hg::run_graph(single, {10, literal::INVALID, 20}).equals<i64>({10, std::nullopt, 20}));
    CHECK_THROWS_AS(testing::test_wiring([] { (void)operators::race(); }), WiringError);
}

TEST_CASE("route_by_index updates one slot and leaves all slots invalid for an invalid index",
          "[feature:operator][series:fixed-tsl][series:reference][transition:invalidation]") {
    const auto graph = [](wp<TS<i64>> index, wp<TS<i64>> value) {
        const auto routed = operators::route_by_index[type<TSL<TS<i64>, 3>>](index, value);
        return operators::getitem(routed, i64{1});
    };

    CHECK(hg::run_graph(graph, {1, 8, 1, literal::INVALID, 2}, {10, 20, 30, 40, 50})
              .equals<i64>({10, std::nullopt, 30, std::nullopt, std::nullopt}));

    const auto observe_validity = [](wp<TS<i64>> index, wp<TS<i64>> value) {
        const auto routed = operators::route_by_index[type<TSL<TS<i64>, 3>>](index, value);
        return operators::valid(operators::getitem(routed, i64{1}));
    };
    CHECK(hg::run_graph(observe_validity, {1, -1, 1, literal::INVALID, 2}, {10, 20, 30, 40, 50})
              .equals<bool>({true, false, true, false, std::nullopt}));
}

TEST_CASE("route_by_index requires an explicit fixed list result",
          "[feature:operator][series:fixed-tsl][operator-resolution]") {
    const auto index = node([](Out<TS<i64>>) {});
    const auto value = node([](Out<TS<i64>>) {});

    CHECK_THROWS_AS(testing::test_wiring([&] { (void)operators::route_by_index(index(), value()); }), WiringError);
    CHECK_THROWS_AS(testing::test_wiring([&] {
        (void)operators::route_by_index[type<TS<i64>>](index(), value());
    }), WiringError);
}

TEST_CASE("route_by_index follows a retargeted input reference",
          "[feature:operator][series:reference][binding:reference-to-reference]") {
    const auto select_reference = node([](In<TS<bool>> condition, In<REF<TS<i64>>> first,
                                          In<REF<TS<i64>>> second, Out<REF<TS<i64>>> output) {
        output.copy(*condition ? first : second);
    });
    const auto graph = [&](wp<TS<bool>> route) {
        const auto selected = select_reference(route, operators::const_(i64{10}), operators::const_(i64{20}));
        const auto routed = operators::route_by_index[type<TSL<TS<i64>, 1>>](operators::const_(i64{0}), selected);
        return operators::getitem(routed, i64{0}).as<TS<i64>>();
    };

    CHECK(hg::run_graph(graph, {false, true, false}).equals<i64>({20, 10, 20}));
}

TEST_CASE("if_then_else invalidates for an invalid condition and an invalid selected branch",
          "[feature:operator][series:reference][validity:optional]"
          "[transition:invalidation][transition:revalidation]") {
    const auto copy = node([](In<TS<i64>, optional> input, Out<TS<i64>> output) { output.copy(input); });
    const auto condition_source = node([](In<TS<i64>> cycle, Out<TS<bool>> output) {
        if (*cycle == 1) {
            output.invalidate();
        } else {
            output.set(true);
        }
    });
    const auto invalid_source = node([](Out<TS<i64>>) {});
    const auto invalid_condition = [&](wp<TS<i64>> cycle) {
        return copy(operators::if_then_else(condition_source(cycle), operators::const_(i64{10}),
                                            operators::const_(i64{20})));
    };
    const auto invalid_branch = [&](wp<TS<bool>> condition) {
        return copy(operators::if_then_else(condition, operators::const_(i64{10}), invalid_source()));
    };

    CHECK(hg::run_graph(invalid_condition, {0, 1, 2})
              .equals<i64>({10, std::nullopt, 10}));
    CHECK(hg::run_graph(invalid_branch, {true, false, true})
              .equals<i64>({10, std::nullopt, 10}));
}

TEST_CASE("if_then_else observes selection changes between equal-valued targets",
          "[feature:operator][series:reference][binding:reference-to-reference]") {
    const auto first = node([](Out<TS<i64>> output) { output.set(10); });

    const auto second = node([](Out<TS<i64>> output) { output.set(10); });

    auto previous = Reference{};

    const auto observe_selection = node([&](In<REF<TS<i64>>> selected, Out<TS<bool>> output) {
        output.set(selected.value() != previous);
        previous = selected.value();
    });
    const auto select = [&](wp<TS<bool>> condition) {
        return observe_selection(operators::if_then_else(condition, first(), second()));
    };

    CHECK(hg::run_graph(select, {true, false, true}).equals<bool>({true, true, true}));
}

TEST_CASE("if_then_else selects TSS values",
          "[feature:operator][series:tss][series:reference][transition:update]") {
    const auto sum = node([](In<TSS<i64>> input) {
        auto result = i64{};
        input.for_each([&](const auto &key) { result += scalar_cast<i64>(key).value(); });
        return result;
    });

    const auto select = [&](wp<TS<bool>> condition, wp<TSS<i64>> left, wp<TSS<i64>> right) {
        return sum(operators::if_then_else(condition, left, right));
    };

    CHECK(hg::run_graph(select, {true, false, true}, {{1}, {literal::REMOVED(1), 2},
                                                            {literal::REMOVED(2), 3}},
                              {{10}, {literal::REMOVED(10), 20}, {literal::REMOVED(20), 30}})
              .equals<i64>({1, 20, 3}));
}

TEST_CASE("if_then_else follows sparse TSD updates on the selected branch",
          "[feature:operator][series:tsd][series:reference][transition:update]") {
    const auto read = node([](In<TSD<i64, TS<i64>>> input) { return *input[1]; });

    const auto select = [&](wp<TS<bool>> condition, wp<TSD<i64, TS<i64>>> left,
                            wp<TSD<i64, TS<i64>>> right) {
        return read(operators::if_then_else(condition, left, right));
    };

    CHECK(hg::run_graph(select, {true, literal::SKIP, false, literal::SKIP},
                              {{{1, 10}}, literal::SKIP, {{1, 30}}, literal::SKIP},
                              {{{1, 20}}, {{1, 21}}, {{1, 22}}, {{1, 23}}})
              .equals<i64>({10, std::nullopt, 22, 23}));
}

TEST_CASE("if_then_else selects a whole fixed list",
          "[feature:operator][series:fixed-tsl][series:reference][transition:update]") {
    const auto sum = node([](In<TSL<TS<i64>, 2>> input) { return *input[0] + *input[1]; });

    const auto select = [&](wp<TS<bool>> condition, wp<TS<i64>> left, wp<TS<i64>> right) {
        return sum(operators::if_then_else(condition, tsl(left, operators::const_(i64{100})),
                                           tsl(operators::const_(i64{200}), right)));
    };

    CHECK(hg::run_graph(select, {true, false, true}, {1, 2, 3},
                              {10, 20, 30})
              .equals<i64>({101, 220, 103}));
}

TEST_CASE("if_then_else selects a whole TSB",
          "[feature:operator][series:tsb][series:reference][schema:named][transition:update]") {
    const auto sum = node([](In<TSB<stream_test::stream_operator_bundle>> input) {
        return *input->left + *input->right;
    });

    const auto select = [&](wp<TS<bool>> condition, wp<TS<i64>> left, wp<TS<i64>> right) {
        return sum(operators::if_then_else(
            condition, bundle<stream_test::stream_operator_bundle>(left, operators::const_(i64{100})),
            bundle<stream_test::stream_operator_bundle>(operators::const_(i64{200}), right)));
    };

    CHECK(hg::run_graph(select, {true, false, true}, {1, 2, 3},
                              {10, 20, 30})
              .equals<i64>({101, 220, 103}));
}

TEST_CASE("if_then_else preserves free bundle references across pass-through switch reselection",
          "[feature:operator][feature:switch][series:tsb][series:reference][representation:free]"
          "[binding:reference-to-reference][transition:update]") {
    using namespace hg::literals;

    const auto pass_through = graph("name"_n = "pass_free_bundle",
                                    [](wp<TSB<stream_test::stream_operator_bundle>> input) { return input; });

    const auto read_left = node([](i64 left) { return left; });
    const auto select_left = graph(
        "name"_n = "select_free_bundle_left", [&](wp<TSB<stream_test::stream_operator_bundle>> input) {
            return read_left(input->left);
        });

    const auto tested = [&](wp<TS<bool>> branch, wp<TS<bool>> select, wp<TS<i64>> left,
                            wp<TS<i64>> right) {
        const auto fields = bundle("left"_n = left, "right"_n = right);
        const auto pass_through_output = switch_(branch, cases{case_(true, pass_through)}, fields);
        return select_left(operators::if_then_else(select, pass_through_output, fields));
    };

    const auto actual = hg::run_graph(tested,
                                      {true, true, true, true},
                                      {true, false, true, false},
                                      {10, literal::SKIP, literal::SKIP, 20},
                                      {1, literal::SKIP, literal::SKIP, 1});

    CHECK(actual.equals<i64>({10, std::nullopt, std::nullopt, 20}));
}

TEST_CASE("if_then_else preserves free fixed list references across pass-through switch reselection",
          "[feature:operator][feature:switch][series:fixed-tsl][series:reference]"
          "[representation:free][binding:reference-to-reference][transition:update]") {
    using namespace hg::literals;

    const auto pass_through = graph("name"_n = "pass_free_list",
                                    [](wp<TSL<TS<i64>, 2>> input) { return input; });

    const auto read_first = node([](i64 first) { return first; });
    const auto select_first = graph("name"_n = "select_free_list_first", [&](wp<TSL<TS<i64>, 2>> input) {
        return read_first(input[0]);
    });

    const auto tested = [&](wp<TS<bool>> branch, wp<TS<bool>> select, wp<TS<i64>> first,
                            wp<TS<i64>> second) {
        const auto items = tsl(first, second);
        const auto pass_through_output = switch_(branch, cases{case_(true, pass_through)}, items);
        return select_first(operators::if_then_else(select, pass_through_output, items));
    };

    const auto actual = hg::run_graph(tested,
                                      {true, true, true, true},
                                      {true, false, true, false},
                                      {10, literal::SKIP, literal::SKIP, 20},
                                      {1, literal::SKIP, literal::SKIP, 1});

    CHECK(actual.equals<i64>({10, std::nullopt, std::nullopt, 20}));
}

TEST_CASE("sample uses the latest passive value and preserves output on invalidation",
          "[feature:operator][feature:validity][series:value][activity:passive]"
          "[transition:invalidation][transition:revalidation]") {
    const auto invalidate_on_negative = node([](In<TS<i64>> input, Out<TS<i64>> output) {
        if (*input < 0) {
            output.invalidate();
            return;
        }
        output.set(*input);
    });
    const auto sample = [&](wp<TS<i64>> signal, wp<TS<i64>> value) {
        return operators::sample(signal, invalidate_on_negative(value));
    };

    CHECK(hg::run_graph(sample, {0, 1, 2, 3}, {10, -1, 20, 30})
              .equals<i64>({10, std::nullopt, 20, 30}));

    const auto retain_passive_value = [](wp<TS<i64>> signal, wp<TS<i64>> value) {
        return operators::sample(signal, value);
    };
    CHECK(hg::run_graph(retain_passive_value,
                              {0, literal::SKIP, 2, literal::SKIP, 4},
                              {10, 20, literal::SKIP, 30, literal::SKIP})
              .equals<i64>({10, std::nullopt, 20, std::nullopt, 30}));
}

TEST_CASE("sample observes a reference target only on signal ticks",
          "[feature:operator][feature:sampling][series:reference][activity:passive]"
          "[binding:reference-to-value][transition:invalidation][transition:revalidation]") {
    const auto source = node<changing_item_source>();
    const auto reference = node([](In<REF<TS<i64>>> input, Out<REF<TS<i64>>> output) { output.copy(input); });
    const auto sample = [&](wp<TS<i64>> signal) {
        return operators::sample(signal, reference(source()));
    };

    CHECK(hg::run_graph(sample, {0, 1, 2}).equals<i64>({1, std::nullopt, 2}));
}

TEST_CASE("sample limits stronger input guarantees to ordinary",
          "[feature:operator][feature:type-system][series:value][guarantee:const]") {
    const auto graph = [](wp<TS<i64>> signal) {
        const auto result = operators::sample(signal, operators::const_(i64{42}));
        CHECK(&result.type() == &TS<i64, TimeSeriesGuarantee::ordinary>::type());
        return result;
    };

    CHECK(hg::run_graph(graph, {0, 1}).equals<i64>({42, 42}));
}

TEST_CASE("sample republishes const list items on every signal tick",
          "[feature:operator][series:fixed-tsl][guarantee:const][transition:update]") {
    const auto sum = node([](In<TSL<TS<i64>, 2>, all_valid> values) {
        return *values[0] + *values[1];
    });

    const auto graph = [&](wp<TS<i64>> signal) {
        const auto values = tsl(operators::const_(i64{10}), operators::const_(i64{20}));
        return sum(operators::sample(signal, values));
    };

    CHECK(hg::run_graph(graph, {0, 1}).equals<i64>({30, 30}));
}

TEST_CASE("sample copies set removals and does not publish unchanged membership",
          "[feature:operator][feature:collection-change][series:tss][activity:passive]"
          "[transition:removal]") {
    const auto inspect = node([](In<TSS<i64>> input) {
        return static_cast<i64>(input.size() * 10 + input.contains(2));
    });

    const auto graph = [&](wp<TS<i64>> signal, wp<TSS<i64>> set) {
        return inspect(operators::sample(signal, set));
    };

    CHECK(hg::run_graph(graph, {0, 1, 2, 3}, {{}, {1, 2}, {literal::REMOVED(2)}, literal::SKIP})
              .equals<i64>({0, 21, 10, std::nullopt}));
}

TEST_CASE("dedup suppresses consecutive equal values",
          "[feature:operator][feature:type-system][series:value][guarantee:deduplicated]") {
    const auto deduplicate = [](wp<TS<i64>> value) { return operators::dedup(value); };

    CHECK(hg::run_graph(deduplicate, {1, 1, 2, 2})
              .equals<i64>({1, std::nullopt, 2, std::nullopt}));
}

TEST_CASE("dedup publishes an initially empty dictionary before its first item",
          "[feature:operator][series:tsd][guarantee:deduplicated][transition:first-tick]"
          "[transition:addition][transition:removal][transition:resurrection]") {
    const auto graph = [](wp<TSD<i64, TS<i64>>> values) {
        return operators::len_(operators::dedup(values));
    };

    CHECK(hg::run_graph(graph, {{}, {{1, 10}}, {{1, literal::REMOVE}}, {{1, 10}}})
              .equals<i64>({0, 1, 0, 1}));
}

TEST_CASE("dedup publishes an empty dictionary child in a bundle",
          "[feature:operator][series:tsb][series:tsd][schema:named][guarantee:deduplicated]"
          "[transition:first-tick][transition:addition][transition:removal]") {
    const auto graph = [](wp<TSD<i64, TS<i64>>> items) {
        const auto values = bundle<stream_test::nested_dictionary_bundle>(items, operators::const_(i64{1}));
        return operators::len_(operators::getattr(operators::dedup(values), "items"_sym));
    };

    CHECK(hg::run_graph(graph, {{}, {{1, 10}}, {{1, literal::REMOVE}}})
              .equals<i64>({0, 1, 0}));
}

TEST_CASE("dedup publishes the same value after invalidation",
          "[feature:operator][feature:validity][series:value][guarantee:deduplicated]"
          "[transition:invalidation][transition:revalidation]") {
    const auto invalidate = node([](In<TS<i64>> value, Out<TS<i64>> output) {
        if (*value < 0) {
            output.invalidate();
            return;
        }
        output.copy(value);
    });

    const auto graph = [&](wp<TS<i64>> value) { return operators::dedup(invalidate(value)); };

    CHECK(hg::run_graph(graph, {1, -1, 1}).equals<i64>({1, std::nullopt, 1}));
}

TEST_CASE("dedup leaves an already deduplicated input as the same graph node",
          "[feature:operator][feature:type-system][series:value][guarantee:deduplicated]"
          "[shape:chain]") {
    const auto source = node([](Out<TS<i64, TimeSeriesGuarantee::deduplicated>> output) { output.set(1); });

    const auto copy = node([](In<TS<i64>> input, Out<TS<i64>> output) { output.copy(input); });

    const auto graph = [&] { return copy(operators::dedup(source())); };
    auto wiring = GraphWiring{};
    {
        auto context = WiringContext{wiring};
        graph();
    }
    wiring.finalize();
    const auto compiled = CompiledGraph{wiring};

    CHECK(compiled.node_count() == 2);
    CHECK(hg::run_graph(graph).equals<i64>({1}));
}

TEST_CASE("dedup on a reference observes retargeted values",
          "[feature:operator][feature:reference][feature:type-system][series:reference]"
          "[guarantee:deduplicated][binding:reference-to-value][transition:update]") {
    const auto first = node([](Out<TS<i64, TimeSeriesGuarantee::deduplicated>> output) { output.set(1); });
    const auto second = node([](Out<TS<i64, TimeSeriesGuarantee::deduplicated>> output) { output.set(2); });
    const auto select = node([](In<TS<i64>> command, In<REF<TS<i64, TimeSeriesGuarantee::deduplicated>>, passive> first,
                                In<REF<TS<i64, TimeSeriesGuarantee::deduplicated>>, passive> second,
                                Out<REF<TS<i64, TimeSeriesGuarantee::deduplicated>>> output) {
        output.copy(*command == 0 ? first : second);
    });
    const auto copy = node([](In<TS<i64>> input, Out<TS<i64>> output) { output.copy(input); });

    const auto graph = [&](wp<TS<i64>> command) { return copy(operators::dedup(select(command, first(), second()))); };

    CHECK(hg::run_graph(graph, {0, 0, 1, 1})
              .equals<i64>({1, std::nullopt, 2, std::nullopt}));
}

TEST_CASE("dedup rejects scalar types without equality",
          "[feature:operator][feature:type-system][series:value][scalar:opaque]") {
    using OPAQUE_SERIES = TimeSeriesVariable<"OPAQUE_SERIES">;
    using VALUE = Opaque<stream_test::non_comparable_value>;
    (void)cpp_scalar_runtime_type<VALUE>();
    const auto source = node(
        eval = [](Out<OPAQUE_SERIES>) {},
        resolve<OPAQUE_SERIES> = []() -> const TimeSeriesType & {
            return time_series_value_type(cpp_scalar_type<VALUE>(), TimeSeriesGuarantee::ordinary);
        });
    auto wiring = GraphWiring{};

    try {
        auto context = WiringContext{wiring};
        static_cast<void>(operators::dedup(source()));
        FAIL("expected dedup to reject a scalar type without equality");
    } catch (const WiringError &error) {
        REQUIRE(error.diagnostic());
        CHECK(std::ranges::any_of(error.diagnostic()->candidates, [](const auto &candidate) {
            return candidate.message.find("requires a scalar type that supports equality") != std::string::npos;
        }));
    }
}

TEST_CASE("dedup returns final and const opaque inputs without an equality node",
          "[feature:operator][feature:type-system][series:value][scalar:opaque]"
          "[guarantee:final][guarantee:const][shape:single-node]") {
    using OPAQUE_SERIES = TimeSeriesVariable<"OPAQUE_SERIES">;
    using VALUE = Opaque<stream_test::non_comparable_value>;
    (void)cpp_scalar_runtime_type<VALUE>();

    const auto make_source = [](TimeSeriesGuarantee guarantee) {
        return node(
            eval = [](Out<OPAQUE_SERIES>) {},
            resolve<OPAQUE_SERIES> = [guarantee]() -> const TimeSeriesType & {
                return time_series_value_type(cpp_scalar_type<VALUE>(), guarantee);
            });
    };
    const auto check_unchanged = [&](TimeSeriesGuarantee guarantee) {
        const auto source = make_source(guarantee);
        auto wiring = GraphWiring{};
        const TimeSeriesType *result_type;
        {
            auto context = WiringContext{wiring};
            result_type = &operators::dedup(source()).type();
        }
        wiring.finalize();

        CHECK(result_type == &time_series_value_type(cpp_scalar_type<VALUE>(), guarantee));
        CHECK(wiring.nodes().size() == 1);
    };

    check_unchanged(TimeSeriesGuarantee::final);
    check_unchanged(TimeSeriesGuarantee::const_);
}
