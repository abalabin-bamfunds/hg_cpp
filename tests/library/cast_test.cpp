#include <hg/graph.hpp>
#include <hg/library.hpp>
#include <hg/node.hpp>
#include <hg/run_graph.hpp>
#include <hg/scalar/bundle/value.hpp>
#include <hg/testing/test_wiring.hpp>
#include <hg/time_series/tsb/tsb.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <type_traits>

using namespace hg;
using namespace hg::literals;

namespace {

template <template <typename, auto...> typename Field> struct CastBaseBundle {
    Field<TS<i64>> value;
};

template <template <typename, auto...> typename Field>
struct CastDerivedBundle : schema_extends<CastBaseBundle, Field> {
    Field<TS<i64>> extra;
};

template <template <typename, auto...> typename Field>
struct CastFinalBundle : schema_extends<CastBaseBundle, Field> {
    Field<TS<i64, TimeSeriesGuarantee::final>> value;
};

template <template <typename, auto...> typename Field> struct CastDowncastBase {
    Field<symbol> name;
};

template <template <typename, auto...> typename Field>
struct CastDowncastDerived : schema_extends<CastDowncastBase, Field> {
    Field<i64> value;
};

template <template <typename, auto...> typename Field>
struct CastDowncastOther : schema_extends<CastDowncastBase, Field> {
    Field<double> value;
};

} // namespace

TEST_CASE("cast exposes its requested type to merge",
          "[feature:operator][feature:merge][feature:wiring][series:tsb][schema:named][binding:covariant]") {
    const auto left = node([](In<TS<i64>> step, Out<TSB<CastDerivedBundle>> output) {
        if (*step == 0) {
            output->value.set(10);
        } else if (*step == 2) {
            output->value.set(30);
        }
    });
    const auto right = node([](In<TS<i64>> step, Out<TSB<CastBaseBundle>> output) {
        if (*step == 1) {
            output->value.set(20);
        }
    });
    const auto graph = [&](wp<TS<i64>> step) {
        const auto input = left(step);
        const auto view = input.as<TSB<CastBaseBundle>>();
        CHECK(&view.type() == &input.type());
        const auto node_count = WiringContext::current().wiring().nodes().size();
        const auto casted = operators::cast[type<TSB<CastBaseBundle>>](input);
        CHECK(WiringContext::current().wiring().nodes().size() == node_count);
        CHECK(&casted.type() != &view.type());
        return operators::merge(casted, right(step)).as<TSB<CastBaseBundle>>()->value;
    };

    CHECK(run_graph(graph, std::array<i64, 3>{0, 1, 2}).equals<i64>({10, 20, 30}));
}

TEST_CASE("cast changes downstream overload selection while sharing the source node",
          "[feature:operator][feature:wiring][series:tsb][schema:named][binding:covariant]") {
    auto source_evaluations = 0;
    const auto source = node([&](In<TS<i64>> step, Out<TSB<CastDerivedBundle>> output) {
        ++source_evaluations;
        output->value.set(*step);
        output->extra.set(*step);
    });
    auto select = operator_<auto(TS_T) -> TS<i64>>{"select_bundle", {"value"}};
    select.overload(node([](In<TSB<CastBaseBundle>>) { return i64{1}; }));
    select.overload(node([](In<TSB<CastDerivedBundle>>) { return i64{2}; }));
    const auto graph = [&](wp<TS<i64>> step) {
        const auto input = source(step);
        const auto source_view = select(input.as<TSB<CastBaseBundle>>());
        const auto cast_view = select(operators::cast[type<TSB<CastBaseBundle>>](input));
        return source_view * 10 + cast_view;
    };

    CHECK(run_graph(graph, std::array<i64, 3>{1, 2, 3}).equals<i64>({21, 21, 21}));
    CHECK(source_evaluations == 3);
}

TEST_CASE("cast retains stronger guarantees in bundle fields",
          "[feature:operator][feature:type-system][series:tsb][schema:named][guarantee:final]") {
    const auto source = node([](Out<TSB<CastFinalBundle>>) {});
    auto wiring = GraphWiring{};
    const auto context = WiringContext{wiring};

    const auto casted = operators::cast[type<TSB<CastBaseBundle>>](source());
    const auto &bundle = type_cast<TimeSeriesBundleType>(casted.type());

    CHECK(bundle.item_type(0).guarantee().value() == TimeSeriesGuarantee::final);

    const auto scalar_source = node([](Out<TS<i64, TimeSeriesGuarantee::const_>>) {});
    const auto scalar_cast = operators::cast[type<TS<i64>>](scalar_source());
    CHECK(scalar_cast.type().guarantee().value() == TimeSeriesGuarantee::const_);
}

TEST_CASE("cast guarantees respect inherited reference limits",
          "[feature:operator][feature:type-system][series:reference][guarantee:const]") {
    const auto &constant = time_series_value_type(int64_type(), TimeSeriesGuarantee::const_);
    const auto &ordinary = time_series_value_type(int64_type(), TimeSeriesGuarantee::ordinary);
    const auto &source_list = time_series_list_type(constant, 1, TimeSeriesGuarantee::ordinary);
    const auto &source_reference = time_series_reference_type(source_list, TimeSeriesGuarantee::ordinary);

    const auto &reference_item = time_series_reference_type(ordinary, TimeSeriesGuarantee::ordinary);
    const auto &reference_list = time_series_list_type(reference_item, 1, TimeSeriesGuarantee::ordinary);
    const auto &cast_reference_list =
        type_cast<TimeSeriesListType>(reference_list.with_guarantees_from(source_reference));
    const auto &cast_item_reference = type_cast<TimeSeriesReferenceType>(cast_reference_list.item_type());
    CHECK(cast_item_reference.guarantee().value() == TimeSeriesGuarantee::ordinary);
    CHECK(cast_item_reference.target_type().guarantee().value() == TimeSeriesGuarantee::const_);

    const auto &source_reference_item = time_series_reference_type(constant, TimeSeriesGuarantee::const_);
    const auto &nested_source_list = time_series_list_type(source_reference_item, 1, TimeSeriesGuarantee::ordinary);
    const auto &nested_source_reference =
        time_series_reference_type(nested_source_list, TimeSeriesGuarantee::ordinary);
    const auto &value_list = time_series_list_type(ordinary, 1, TimeSeriesGuarantee::ordinary);
    const auto &cast_value_list =
        type_cast<TimeSeriesListType>(value_list.with_guarantees_from(nested_source_reference));
    CHECK(cast_value_list.item_type().guarantee().value() == TimeSeriesGuarantee::ordinary);
}

TEST_CASE("same-type casts preserve the source wiring point",
          "[feature:operator][feature:wiring][series:value][binding:direct]") {
    const auto source = node([](Out<TS<i64>>) {});
    auto wiring = GraphWiring{};
    const auto context = WiringContext{wiring};

    const auto input = source();
    const auto casted = operators::cast[type<TS<i64>>](input);

    CHECK(static_cast<WiringPoint>(casted).record() == static_cast<WiringPoint>(input).record());
}

TEST_CASE("cast rejects a narrowed derived bundle type",
          "[feature:operator][feature:wiring][series:tsb][schema:named][binding:covariant]") {
    const auto source = node([](Out<TS<i64>>) {});
    const auto base = node([](Out<TSB<CastBaseBundle>>) {});
    auto wiring = GraphWiring{};
    const auto context = WiringContext{wiring};

    CHECK_THROWS_AS(operators::cast[type<TSB<CastDerivedBundle>>](base()), WiringError);
    CHECK_THROWS_AS(operators::cast[type<TS<double>>](source()), WiringError);
}

TEST_CASE("cast rejects an unresolved partial target type",
          "[feature:operator][feature:wiring][feature:type-system][declaration:partially-generic]") {
    using SCALAR = ScalarVariable<"CAST_TARGET_SCALAR">;

    const auto source = node([](Out<TS<i64>>) {});
    auto wiring = GraphWiring{};
    const auto context = WiringContext{wiring};

    CHECK_THROWS_AS((operators::cast[type<TS<SCALAR>>](source())), WiringError);
}

TEST_CASE("cast keeps a scalar-backed source in the time-series argument form",
          "[feature:operator][feature:wiring][series:value][scalar:i64][binding:direct]") {
    auto wiring = GraphWiring{};
    const auto context = WiringContext{wiring};

    const auto casted = operators::cast[type<TS<i64>>](i64{7});
    const auto argument = WiringArgument{static_cast<WiringPoint>(casted)};

    CHECK(argument.is_time_series());
    CHECK_FALSE(argument.is_scalar());
}

TEST_CASE("cast fixes scalar-origin interpretation after a graph parameter",
          "[feature:operator][feature:wiring][feature:graph-argument][series:value][scalar:integer]") {
    using INPUT = Union<"SCALAR_OR_SERIES", i64, TS<i64>>;

    auto select = operator_<auto(INPUT) -> TS<i64>>{"scalar_origin_cast", {"value"}};
    select.overload(graph("name"_n = "scalar", [](Scalar<i64>) { return operators::const_(i64{1}); }));
    select.overload(graph("name"_n = "series", [](wp<TS<i64>>) { return operators::const_(i64{2}); }));

    const auto boundary = graph([&](wp<TS<i64>> value) {
        const auto scalar_form = select(value);
        const auto series_form = select(operators::cast[type<TS<i64>>](value));
        return scalar_form * 10 + series_form;
    });
    const auto tested = [&] { return boundary(i64{7}); };

    CHECK(run_graph(tested).equals<i64>({12}));
}

TEST_CASE("cast preserves optional and valid-items annotations",
          "[feature:operator][feature:wiring][series:tsd][validity:optional][input-guarantee:valid-items]") {
    const auto source = node([](Out<TSD<i64, TS<i64>>>) {});
    auto wiring = GraphWiring{};
    const auto context = WiringContext{wiring};

    const auto input = opt(valid_items(source()));
    const auto casted = operators::cast[type<TSD<i64, TS<i64>>>](input);

    STATIC_CHECK(std::remove_cvref_t<decltype(casted)>::validity == optional);
    STATIC_CHECK(std::remove_cvref_t<decltype(casted)>::valid_items);
}

TEST_CASE("cast adapts a fixed TSL value item to a reference",
          "[feature:operator][feature:wiring][series:fixed-tsl][series:reference]"
          "[binding:value-to-reference]") {
    const auto source = node([](In<TS<i64>> step, Out<TSL<TS<i64>, 1>> output) {
        output[0].set(*step);
    });
    const auto observe = node([](In<TS<i64>> value, Out<TS<i64>> output) { output.set(*value); });
    const auto graph = [&](wp<TS<i64>> step) {
        const auto casted = operators::cast[type<TSL<REF<TS<i64>>, 1>>](source(step));
        const auto &list_type = type_cast<TimeSeriesListType>(casted.type());
        CHECK(type_cast<TimeSeriesReferenceType>(&list_type.item_type(0)) != nullptr);
        return observe(casted[0]);
    };

    CHECK(run_graph(graph, std::array<i64, 3>{10, 20, 30}).equals<i64>({10, 20, 30}));
}

TEST_CASE("cast materializes fixed TSL value and reference consumers independently",
          "[feature:operator][feature:wiring][series:fixed-tsl][series:reference]"
          "[binding:value-to-reference]") {
    const auto source = node([](In<TS<i64>> step, Out<TSL<TS<i64>, 1>> output) {
        output[0].set(*step);
    });
    const auto observe_values = node([](In<TSL<TS<i64>, 1>> input) { return *input[0]; });
    const auto forward_reference = node([](In<TSL<REF<TS<i64>>, 1>> input, Out<REF<TS<i64>>> output) {
        output.copy(input[0]);
    });
    const auto observe_reference = node([](In<TS<i64>> input) { return *input; });

    const auto value_first = [&](wp<TS<i64>> step) {
        const auto casted = operators::cast[type<TSL<REF<TS<i64>>, 1>>](source(step));
        const auto &list_type = type_cast<TimeSeriesListType>(casted.type());
        CHECK(type_cast<TimeSeriesReferenceType>(&list_type.item_type(0)) != nullptr);
        const auto value = observe_values(casted);
        const auto reference = observe_reference(forward_reference(casted));
        return value + reference;
    };
    const auto reference_first = [&](wp<TS<i64>> step) {
        const auto casted = operators::cast[type<TSL<REF<TS<i64>>, 1>>](source(step));
        const auto &list_type = type_cast<TimeSeriesListType>(casted.type());
        CHECK(type_cast<TimeSeriesReferenceType>(&list_type.item_type(0)) != nullptr);
        const auto reference = observe_reference(forward_reference(casted));
        const auto value = observe_values(casted);
        return value + reference;
    };

    const auto ticks = std::array<i64, 3>{10, 20, 30};
    CHECK(run_graph(value_first, ticks).equals<i64>({20, 40, 60}));
    CHECK(run_graph(reference_first, ticks).equals<i64>({20, 40, 60}));
}

TEST_CASE("cast follows reference retargeting and invalidation",
          "[feature:operator][feature:reference][series:reference][binding:reference-to-reference]"
          "[transition:update][transition:invalidation][transition:revalidation]") {
    struct SelectReference {
        In<TS<i64>> step;
        In<REF<TSB<CastDerivedBundle>>, passive, optional> left;
        In<REF<TSB<CastDerivedBundle>>, passive, optional> right;
        Out<REF<TSB<CastDerivedBundle>>> output;

        void evaluate() const {
            if (*step == 0 || *step == 3) {
                output.copy(left);
            } else if (*step == 1) {
                output.copy(right);
            } else {
                output.invalidate();
            }
        }
    };

    const auto left = node([](In<TS<i64>> step, Out<TSB<CastDerivedBundle>> output) {
        if (*step == 0 || *step == 3) {
            output->value.set(*step == 0 ? 10 : 30);
        }
    });
    const auto right = node([](In<TS<i64>> step, Out<TSB<CastDerivedBundle>> output) {
        if (*step == 1) {
            output->value.set(20);
        }
    });
    const auto select = node<SelectReference>();
    const auto observe = node([](In<TSB<CastBaseBundle>, optional> value, Out<TS<i64>> output) {
        if (value.valid()) {
            output.set(*value->value);
        } else {
            output.invalidate();
        }
    });
    const auto graph = [&](wp<TS<i64>> step) {
        const auto selected = select(step, left(step).as<REF<TSB<CastDerivedBundle>>>(),
                                     right(step).as<REF<TSB<CastDerivedBundle>>>());
        const auto casted = operators::cast[type<REF<TSB<CastBaseBundle>>>](selected);
        CHECK(type_cast<TimeSeriesReferenceType>(&casted.type()) != nullptr);
        return observe(casted);
    };

    CHECK(run_graph(graph, std::array<i64, 4>{0, 1, 2, 3}).equals<i64>({10, 20, std::nullopt, 30}));
}

TEST_CASE("downcast checks concrete scalar types and revalidates",
          "[feature:operator][feature:wiring][feature:downcast][transition:invalidation][transition:revalidation]") {
    auto memory = allocator{};
    const auto first = bundle<CastDowncastDerived>(memory, symbol{"FIRST"}, i64{10});
    const auto second = bundle<CastDowncastDerived>(memory, symbol{"SECOND"}, i64{30});
    const auto other = bundle<CastDowncastOther>(memory, symbol{"OTHER"}, 2.5);
    const auto publish = node([](In<TS<i64>> step, Scalar<Bundle<CastDowncastDerived>> derived,
                                 Scalar<Bundle<CastDowncastDerived>> latest,
                                 Scalar<Bundle<CastDowncastOther>> other,
                                 Out<TS<Bundle<CastDowncastBase>>> output) {
        if (*step == 0 || *step == 2) {
            output.set(other);
        } else if (*step == 1) {
            output.set(derived);
        } else {
            output.set(latest);
        }
    });
    const auto observe = node([](In<TS<Bundle<CastDowncastDerived>>, optional> value, Out<TS<i64>> output) {
        if (!value.valid()) {
            output.invalidate();
            return;
        }
        output.set(scalar_cast<i64>(value.value()[1]).value());
    });
    const auto graph = [&](wp<TS<i64>> step) {
        return observe(
            operators::downcast[type<TS<Bundle<CastDowncastDerived>>>](publish(step, first, second, other)));
    };

    CHECK(run_graph(graph, std::array<i64, 4>{0, 1, 2, 3}).equals<i64>({std::nullopt, 10, std::nullopt, 30}));

    auto select = operator_<auto(TS_T) -> TS<i64>>{"downcast_select", {"value"}};
    select.overload(node([](In<TS<Bundle<CastDowncastBase>>>) { return i64{1}; }));
    select.overload(node([](In<TS<Bundle<CastDowncastDerived>>>) { return i64{2}; }));
    const auto unchecked_graph = [&](wp<TS<i64>> step) {
        const auto value = publish(step, first, second, other);
        return select(operators::downcast[type<TS<Bundle<CastDowncastDerived>>>](
            "unchecked"_n = true, "value"_n = value));
    };
    CHECK(run_graph(unchecked_graph, std::array<i64, 1>{1}).equals<i64>({2}));
}

TEST_CASE("downcast follows reference retargeting and target updates",
          "[feature:operator][feature:reference][feature:downcast][transition:update]"
          "[transition:invalidation][transition:revalidation]") {
    auto memory = allocator{};
    const auto left_value = bundle<CastDowncastDerived>(memory, symbol{"LEFT"}, i64{10});
    const auto right_value = bundle<CastDowncastDerived>(memory, symbol{"RIGHT"}, i64{20});

    const auto left = node([&](In<TS<i64>> step, Out<TS<Bundle<CastDowncastBase>>> output) {
        if (*step == 0 || *step == 3) {
            output.set(left_value);
        }
    });
    const auto right = node([&](In<TS<i64>> step, Out<TS<Bundle<CastDowncastBase>>> output) {
        if (*step == 1 || *step == 2) {
            output.set(right_value);
        }
    });
    struct SelectReference {
        In<TS<i64>> step;
        In<REF<TS<Bundle<CastDowncastBase>>>, passive, optional> left;
        In<REF<TS<Bundle<CastDowncastBase>>>, passive, optional> right;
        Out<REF<TS<Bundle<CastDowncastBase>>>> output;

        void evaluate() const {
            if (*step == 0 || *step == 3) {
                output.copy(left);
            } else {
                output.copy(right);
            }
        }
    };
    const auto select = node<SelectReference>();
    const auto observe = node([](In<TS<Bundle<CastDowncastDerived>>, optional> value, Out<TS<i64>> output) {
        if (!value.valid()) {
            output.invalidate();
            return;
        }
        output.set(scalar_cast<i64>(value.value()[1]).value());
    });
    auto reference_validities = std::vector<bool>{};
    auto target_validities = std::vector<bool>{};
    const auto observe_reference = node([&](In<TS<i64>>,
                                             In<REF<TS<Bundle<CastDowncastDerived>>>, passive, optional> reference,
                                             In<TS<Bundle<CastDowncastDerived>>, passive, optional> target) {
        reference_validities.push_back(reference.valid());
        target_validities.push_back(target.valid());
    });
    const auto graph = [&](wp<TS<i64>> step) {
        const auto reference = select(step, left(step).as<REF<TS<Bundle<CastDowncastBase>>>>(),
                                      right(step).as<REF<TS<Bundle<CastDowncastBase>>>>());
        const auto narrowed = operators::downcast[type<TS<Bundle<CastDowncastDerived>>>](reference);
        (void)observe_reference(step, narrowed.as<REF<TS<Bundle<CastDowncastDerived>>>>(), narrowed);
        return observe(narrowed);
    };

    CHECK(run_graph(graph, std::array<i64, 4>{0, 1, 2, 3}).equals<i64>({10, 20, 20, 10}));
    CHECK(reference_validities == std::vector<bool>{true, true, true, true});
    CHECK(target_validities == std::vector<bool>{true, true, true, true});
}

TEST_CASE("downcast caps const outputs and leaves sibling values invalid",
          "[feature:operator][feature:downcast][series:value][guarantee:const][guarantee:final]"
          "[transition:invalidation]") {
    auto memory = allocator{};
    const auto other = bundle<CastDowncastOther>(memory, symbol{"OTHER"}, 2.5);
    const auto publish_final = node([](In<TS<i64>> step, Scalar<Bundle<CastDowncastOther>> other,
                                       Out<TS<Bundle<CastDowncastBase>, TimeSeriesGuarantee::final>> output) {
        (void)step;
        output.set(other);
    });
    const auto observe_final = node([](In<TS<i64>>, In<TS<Bundle<CastDowncastDerived>, TimeSeriesGuarantee::final>,
                                                 optional> value,
                                       Out<TS<bool>> output) { output.set(value.valid()); });
    const auto final_graph = [&](wp<TS<i64>> step) {
        return observe_final(step, operators::downcast[
            type<TS<Bundle<CastDowncastDerived>, TimeSeriesGuarantee::final>>](publish_final(step, other)));
    };
    CHECK(run_graph(final_graph, std::array<i64, 1>{0}).equals<bool>({false}));

    const auto publish_const = node([](In<TS<i64>> step, Scalar<Bundle<CastDowncastOther>> other,
                                       Out<TS<Bundle<CastDowncastBase>, TimeSeriesGuarantee::const_>> output) {
        (void)step;
        output.set(other);
    });
    const auto const_source_graph = [&](wp<TS<i64>> step) {
        return observe_final(
            step, operators::downcast[type<TS<Bundle<CastDowncastDerived>, TimeSeriesGuarantee::final>>](
                      publish_const(step, other)));
    };
    CHECK(run_graph(const_source_graph, std::array<i64, 1>{0}).equals<bool>({false}));

    const auto derived = bundle<CastDowncastDerived>(memory, symbol{"DERIVED"}, i64{10});
    const auto publish_const_derived = node([&](In<TS<i64>>, Out<TS<Bundle<CastDowncastBase>,
                                                                      TimeSeriesGuarantee::const_>> output) {
        output.set(derived);
    });
    const auto matching_const_source_graph = [&](wp<TS<i64>> step) {
        return observe_final(
            step, operators::downcast[type<TS<Bundle<CastDowncastDerived>, TimeSeriesGuarantee::final>>](
                      publish_const_derived(step)));
    };
    CHECK(run_graph(matching_const_source_graph, std::array<i64, 1>{0}).equals<bool>({true}));
}

TEST_CASE("downcast rechecks a fixed reference when its target changes type or validity",
          "[feature:operator][feature:reference][feature:downcast][transition:update]"
          "[transition:invalidation][transition:revalidation]") {
    auto memory = allocator{};
    const auto first = bundle<CastDowncastDerived>(memory, symbol{"FIRST"}, i64{10});
    const auto latest = bundle<CastDowncastDerived>(memory, symbol{"LATEST"}, i64{40});
    const auto other = bundle<CastDowncastOther>(memory, symbol{"OTHER"}, 2.5);
    const auto source = node([](In<TS<i64>> step, Scalar<Bundle<CastDowncastDerived>> first,
                                Scalar<Bundle<CastDowncastDerived>> latest,
                                Scalar<Bundle<CastDowncastOther>> other,
                                Out<TS<Bundle<CastDowncastBase>>> output) {
        if (*step == 0) {
            output.set(first);
        } else if (*step == 1) {
            output.set(other);
        } else if (*step == 2 || *step == 4) {
            output.set(latest);
        } else {
            output.invalidate();
        }
    });
    auto reference_validities = std::vector<bool>{};
    auto target_validities = std::vector<bool>{};
    const auto observe_reference = node([&](In<TS<i64>>,
                                             In<REF<TS<Bundle<CastDowncastDerived>>>, passive, optional> reference,
                                             In<TS<Bundle<CastDowncastDerived>>, passive, optional> target) {
        reference_validities.push_back(reference.valid());
        target_validities.push_back(target.valid());
    });
    const auto observe_value = node([](In<TS<Bundle<CastDowncastDerived>>, optional> value, Out<TS<i64>> output) {
        if (!value.valid()) {
            output.invalidate();
            return;
        }
        output.set(scalar_cast<i64>(value.value()[1]).value());
    });
    const auto graph = [&](wp<TS<i64>> step) {
        const auto source_reference =
            source(step, first, latest, other).as<REF<TS<Bundle<CastDowncastBase>>, TimeSeriesGuarantee::const_>>();
        const auto narrowed = operators::downcast[type<TS<Bundle<CastDowncastDerived>>>](source_reference);
        (void)observe_reference(step, narrowed.as<REF<TS<Bundle<CastDowncastDerived>>>>(), narrowed);
        return observe_value(narrowed);
    };

    CHECK(run_graph(graph, std::array<i64, 5>{0, 1, 2, 3, 4}).equals<i64>(
        {10, std::nullopt, 40, std::nullopt, 40}));
    CHECK(reference_validities == std::vector<bool>{true, true, true, true, true});
    CHECK(target_validities == std::vector<bool>{true, false, true, false, true});
}

TEST_CASE("downcast preserves guarantees and handles wiring modes",
          "[feature:operator][feature:wiring][feature:downcast][guarantee:const]") {
    const auto source = node([](Out<TS<Bundle<CastDowncastDerived>, TimeSeriesGuarantee::const_>>) {});
    auto wiring = GraphWiring{};
    const auto context = WiringContext{wiring};

    const auto input = source();
    (void)wiring.complete_pending_wiring(input);
    const auto node_count = wiring.nodes().size();
    const auto safe = operators::downcast[type<TS<Bundle<CastDowncastBase>>>](input);
    (void)wiring.complete_pending_wiring(safe);
    CHECK(wiring.nodes().size() == node_count);
    CHECK(safe.type().guarantee().value() == TimeSeriesGuarantee::const_);

    const auto base_source = node([](Out<TS<Bundle<CastDowncastBase>>>) {});
    const auto base_input = base_source();
    (void)wiring.complete_pending_wiring(base_input);
    const auto base_node_count = wiring.nodes().size();
    const auto unchecked = operators::downcast[type<TS<Bundle<CastDowncastDerived>>>](
        "unchecked"_n = true, "value"_n = base_input);
    (void)wiring.complete_pending_wiring(unchecked);
    CHECK(wiring.nodes().size() == base_node_count);
    CHECK(unchecked.type().guarantee().value() == TimeSeriesGuarantee::ordinary);

    const auto final_value_source = node([](Out<TS<Bundle<CastDowncastBase>, TimeSeriesGuarantee::final>>) {});
    const auto final_value_input = final_value_source();
    (void)wiring.complete_pending_wiring(final_value_input);
    const auto node_count_before_unchecked_value_to_reference = wiring.nodes().size();
    const auto unchecked_value_to_reference = operators::downcast[
        type<REF<TS<Bundle<CastDowncastDerived>, TimeSeriesGuarantee::final>, TimeSeriesGuarantee::const_>>](
        "unchecked"_n = true, "value"_n = final_value_input);
    (void)wiring.complete_pending_wiring(unchecked_value_to_reference);
    CHECK(&unchecked_value_to_reference.type() ==
          &REF<TS<Bundle<CastDowncastDerived>, TimeSeriesGuarantee::final>, TimeSeriesGuarantee::const_>::type());
    CHECK(wiring.nodes().size() > node_count_before_unchecked_value_to_reference);

    const auto const_base_source =
        node([](Out<TS<Bundle<CastDowncastBase>, TimeSeriesGuarantee::const_>>) {});
    const auto const_base_input = const_base_source();
    (void)wiring.complete_pending_wiring(const_base_input);
    CHECK_THROWS_AS((operators::downcast[
                        type<TS<Bundle<CastDowncastDerived>, TimeSeriesGuarantee::const_>>](const_base_input)),
                    WiringError);
    const auto checked_const = operators::downcast[
        type<TS<Bundle<CastDowncastDerived>, TimeSeriesGuarantee::final>>](const_base_input);
    (void)wiring.complete_pending_wiring(checked_const);
    CHECK(checked_const.type().guarantee().value() == TimeSeriesGuarantee::final);
    const auto unchecked_const = operators::downcast[
        type<TS<Bundle<CastDowncastDerived>, TimeSeriesGuarantee::const_>>](
        "unchecked"_n = true, "value"_n = const_base_input);
    (void)wiring.complete_pending_wiring(unchecked_const);
    CHECK(unchecked_const.type().guarantee().value() == TimeSeriesGuarantee::const_);

    const auto node_count_before_checked = wiring.nodes().size();
    const auto checked = operators::downcast[type<TS<Bundle<CastDowncastDerived>>>](base_input);
    (void)wiring.complete_pending_wiring(checked);
    CHECK(wiring.nodes().size() == node_count_before_checked + 1);
    CHECK(checked.type().guarantee().value() == TimeSeriesGuarantee::ordinary);
    CHECK_THROWS_AS((operators::downcast[type<TS<Bundle<CastDowncastDerived>, TimeSeriesGuarantee::final>>](
                        base_input)),
                    WiringError);
    CHECK_THROWS_AS((operators::downcast[type<TS<Bundle<CastDowncastDerived>, TimeSeriesGuarantee::const_>>](
                        base_input)),
                    WiringError);

    const auto final_reference_source = node([](Out<REF<TS<Bundle<CastDowncastBase>, TimeSeriesGuarantee::final>,
                                                         TimeSeriesGuarantee::ordinary>>) {});
    const auto final_reference_input = final_reference_source();
    (void)wiring.complete_pending_wiring(final_reference_input);
    const auto node_count_before_unchecked_reference = wiring.nodes().size();
    const auto unchecked_reference = operators::downcast[
        type<REF<TS<Bundle<CastDowncastDerived>, TimeSeriesGuarantee::final>, TimeSeriesGuarantee::ordinary>>](
        "unchecked"_n = true, "value"_n = final_reference_input);
    (void)wiring.complete_pending_wiring(unchecked_reference);
    CHECK(&unchecked_reference.type() ==
          &REF<TS<Bundle<CastDowncastDerived>, TimeSeriesGuarantee::final>, TimeSeriesGuarantee::ordinary>::type());
    CHECK(wiring.nodes().size() == node_count_before_unchecked_reference);

    const auto unchecked_reference_to_value = operators::downcast[type<TS<Bundle<CastDowncastDerived>>>](
        "unchecked"_n = true, "value"_n = final_reference_input);
    CHECK(unchecked_reference_to_value.type().guarantee().value() == TimeSeriesGuarantee::ordinary);
    CHECK_THROWS_AS((operators::downcast[
                        type<TS<Bundle<CastDowncastDerived>, TimeSeriesGuarantee::final>>](
                        "unchecked"_n = true, "value"_n = final_reference_input)),
                    WiringError);

    const auto base_bundle = node([](Out<TSB<CastBaseBundle>>) {});
    CHECK_THROWS_AS(operators::downcast[type<TSB<CastDerivedBundle>>](base_bundle()), WiringError);

    const auto changing_target_reference =
        node([](Out<REF<TS<Bundle<CastDowncastBase>>, TimeSeriesGuarantee::const_>>) {});
    const auto reference = changing_target_reference();
    CHECK_THROWS_AS(operators::downcast[type<REF<TS<Bundle<CastDowncastDerived>>>>](reference), WiringError);
    const auto checked_value = operators::downcast[type<TS<Bundle<CastDowncastDerived>>>](reference);
    const auto reference_to_checked_value = checked_value.as<REF<TS<Bundle<CastDowncastDerived>>>>();
    CHECK(type_cast<TimeSeriesReferenceType>(reference_to_checked_value.type()).guarantee().value() ==
          TimeSeriesGuarantee::const_);

    const auto optional_result = operators::downcast[type<TS<Bundle<CastDowncastDerived>>>](
        "unchecked"_n = false, "value"_n = opt(base_source()));
    STATIC_CHECK(std::remove_cvref_t<decltype(optional_result)>::validity == optional);

    const auto dictionary_source = node([](Out<TSD<i64, TS<i64>>>) {});
    const auto valid_items_result =
        operators::downcast[type<TSD<i64, TS<i64>>>](valid_items(dictionary_source()));
    STATIC_CHECK(std::remove_cvref_t<decltype(valid_items_result)>::valid_items);
}
