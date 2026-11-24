#include <hg/graph.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/node.hpp>
#include <hg/operator.hpp>
#include <hg/scalar/bundle/value.hpp>
#include <hg/scalar/type.hpp>
#include <hg/testing/test_wiring.hpp>
#include <hg/time_series/tsd/tsd_type.hpp>
#include <hg/time_series/tsb/tsb_type.hpp>

#include <catch2/catch_test_macros.hpp>

#include <functional>
#include <utility>

namespace {

using namespace hg;
using namespace hg::literals;

using RESULT = TimeSeriesVariable<"RESULT">;
using KEY = ScalarVariable<"KEY", Hashable>;
using VALUE = ScalarVariable<"VALUE">;
inline constexpr auto MAPPED_GUARANTEE = guarantee_variable<"MAPPED_GUARANTEE">;
inline constexpr auto MINIMUM_GUARANTEE = guarantee_variable<"MINIMUM_GUARANTEE", TimeSeriesGuarantee::deduplicated>;

struct generic_source_definition {
    Out<RESULT> output;

    void evaluate() const {}
};

template <auto Guarantee> struct generic_guaranteed_source_definition {
    Out<TS<VALUE, Guarantee>> output;

    void evaluate() const {}
};

template <auto Guarantee> struct generic_guaranteed_identity_definition {
    In<TS<VALUE, Guarantee>> input;
    Out<TS<VALUE, Guarantee>> output;

    void evaluate() const { output.copy(input); }
};

struct generic_dictionary_source_definition {
    Out<TSD<KEY, TS<VALUE>>> output;

    void evaluate() const {}
};

struct generic_source_graph_definition {
    wp<RESULT> wire() const {
        const auto source = node([](Out<TS<i64>>) {});
        return wp<RESULT>{source()};
    }
};

template <template <typename, auto...> typename Field> struct concrete_bundle_schema {
    Field<TS<i64>> value;
};

template <template <typename, auto...> typename Field> struct reference_bundle_schema {
    Field<REF<TS<i64>>> selected;
};

template <template <typename, auto...> typename Field> struct other_bundle_schema {
    Field<TS<i64>> other;
};

struct generic_bundle_source_definition {
    Out<TSB<SCHEMA>> output;

    void evaluate() const {}
};

template <template <typename, auto...> typename Field> struct concrete_scalar_bundle_schema {
    Field<i64> value;
};

template <template <typename, auto...> typename Field> struct BaseScalarBundle {
    Field<i64> value;
};

template <template <typename, auto...> typename Field>
struct DerivedScalarBundle : schema_extends<BaseScalarBundle, Field> {
    Field<double> extra;
};

struct generic_bundle_scalar_source_definition {
    Scalar<Bundle<SCHEMA>> value;
    Out<TS<Bundle<SCHEMA>>> output;

    void evaluate() const { output.set(value); }
};

struct cached_generic_sink_definition {
    In<RESULT> input;

    inline static auto requirement_calls = 0;

    static RequirementResult require(const WiringArguments &) {
        ++requirement_calls;
        return accept;
    }

    void evaluate() const {}
};

TEST_CASE("scalar wiring arguments preserve declared types and actual runtime types",
          "[feature:wiring][scalar:hierarchical][binding:covariant]") {
    auto memory = allocator{};
    const auto derived = bundle<DerivedScalarBundle>(memory, i64{42}, 2.5);
    const auto base = ScalarValue<Bundle<BaseScalarBundle>>{derived.view()};
    const auto argument = WiringArgument{base};

    const auto check_argument = [&](const WiringArgument &value) {
        CHECK(&value.type() == &cpp_scalar_type<Bundle<BaseScalarBundle>>());
        CHECK(&value.scalar_runtime_type() == &derived.runtime_type());
        CHECK(&value.scalar().type() == &derived.type());
    };

    check_argument(argument);
    check_argument(WiringArgument{argument});

    check_argument(argument.clone(memory));
}

struct recording_operator_invocation {
    inline static bool called{};

    template <typename SelectOverload, typename... Arguments>
    static decltype(auto) invoke(const TypeMap &, SelectOverload &&select_overload, Arguments &&...arguments) {
        called = true;
        return std::invoke(std::forward<SelectOverload>(select_overload),
                           std::forward<Arguments>(arguments)...);
    }
};

struct callable_operator_invocation {
    inline static bool received_type_map{};

    template <typename SelectOverload, typename Function>
    static decltype(auto) invoke(const TypeMap &type_map, SelectOverload &&select_overload, Function &&) {
        received_type_map = type_map.find(details::TimeSeriesVariableInstance<RESULT>::get()) != nullptr;
        return std::invoke(std::forward<SelectOverload>(select_overload));
    }
};

TEST_CASE("a positional type argument resolves a callable node output",
          "[feature:wiring][feature:type-system][definition:function][declaration:generic]") {
    const auto source = node<RESULT>([](Out<RESULT>) {});

    testing::test_wiring([&] {
        const auto output = source[type<TS<i64>>]();
        CHECK(&output.type() == &TS<i64>::type());
    });
}

TEST_CASE("ordered type arguments resolve an aggregate node output",
          "[feature:wiring][feature:type-system][definition:aggregate][declaration:generic][series:tsd]") {
    const auto source = node<KEY, VALUE, generic_dictionary_source_definition>();

    testing::test_wiring([&] {
        const auto output = source[type<i64>, type<float>]();
        CHECK(&output.type() == &TSD<i64, TS<float>>::type());
    });
}

TEST_CASE("a named type mapping does not require positional type parameters",
          "[feature:wiring][feature:type-system][definition:function][declaration:generic]") {
    const auto source = node([](Out<RESULT>) {});

    testing::test_wiring([&] {
        const auto output = source[type<RESULT> = type<TS<i64>>]();
        CHECK(&output.type() == &TS<i64>::type());
    });
}

TEST_CASE("a runtime type descriptor resolves a named time series parameter",
          "[feature:wiring][feature:type-system][definition:function][declaration:generic]") {
    const auto &dictionary_type = time_series_dictionary_type(cpp_scalar_type<i64>(), TS<float>::type(),
                                                               TimeSeriesGuarantee::ordinary);
    const auto source = node<RESULT>([](Out<RESULT>) {});

    testing::test_wiring([&] {
        const auto output = source[type<RESULT> = dictionary_type]();
        CHECK(&output.type() == &dictionary_type);
    });
}

TEST_CASE("a runtime scalar type descriptor resolves a named scalar parameter",
          "[feature:wiring][feature:type-system][definition:aggregate][declaration:generic][series:tsd]") {
    const auto source = node<KEY, VALUE, generic_dictionary_source_definition>();

    testing::test_wiring([&] {
        const auto output = source[type<KEY> = cpp_scalar_type<i64>(), type<VALUE> = cpp_scalar_type<float>()]();
        CHECK(&output.type() == &TSD<i64, TS<float>>::type());
    });
}

TEST_CASE("a runtime guarantee and type descriptor resolve together",
          "[feature:wiring][feature:type-system][definition:aggregate][declaration:generic][guarantee:ordinary]") {
    const auto source = node<VALUE, generic_guaranteed_source_definition<MAPPED_GUARANTEE>>();
    const auto *value_type = &cpp_scalar_type<i64>();

    testing::test_wiring([&] {
        const auto output = source[MAPPED_GUARANTEE = TimeSeriesGuarantee::ordinary,
                                   type<VALUE> = *value_type]();
        CHECK(&output.type() == &TS<i64>::type());
    });
}

TEST_CASE("runtime guarantees validate minimum and duplicate mappings",
          "[feature:wiring][feature:type-system][declaration:generic][guarantee:deduplicated]") {
    const auto source = node<VALUE, generic_guaranteed_source_definition<MINIMUM_GUARANTEE>>();
    const auto *value_type = &cpp_scalar_type<i64>();

    testing::test_wiring([&] {
        CHECK_THROWS_AS((source[MINIMUM_GUARANTEE = TimeSeriesGuarantee::ordinary,
                                type<VALUE> = *value_type]()), TypeResolutionError);
        CHECK_NOTHROW((source[MINIMUM_GUARANTEE = TimeSeriesGuarantee::deduplicated,
                             MINIMUM_GUARANTEE = TimeSeriesGuarantee::deduplicated,
                             type<VALUE> = *value_type]()));
        CHECK_THROWS_AS((source[MINIMUM_GUARANTEE = TimeSeriesGuarantee::deduplicated,
                                MINIMUM_GUARANTEE = TimeSeriesGuarantee::final,
                                type<VALUE> = *value_type]()), TypeResolutionError);

        auto mapped_source = source[MINIMUM_GUARANTEE = TimeSeriesGuarantee::deduplicated];
        CHECK_THROWS_AS((mapped_source[MINIMUM_GUARANTEE = TimeSeriesGuarantee::final,
                                       type<VALUE> = *value_type]()), TypeResolutionError);
    });
}

TEST_CASE("a partially explicit guarantee remains fixed while its type variable is inferred",
          "[feature:wiring][feature:type-system][definition:aggregate][declaration:partially-generic]"
          "[guarantee:ordinary][guarantee:final]") {
    const auto identity = node<VALUE, generic_guaranteed_identity_definition<MAPPED_GUARANTEE>>();
    const auto final_source = node([](Out<TS<i64, TimeSeriesGuarantee::final>>) {});
    const auto ordinary_source = node([](Out<TS<i64>>) {});

    testing::test_wiring([&] {
        const auto output = identity[MAPPED_GUARANTEE = TimeSeriesGuarantee::ordinary](final_source());
        CHECK(&output.type() == &TS<i64>::type());
        CHECK_THROWS_AS((identity[MAPPED_GUARANTEE = TimeSeriesGuarantee::final](ordinary_source())),
                        TypeResolutionError);
    });
}

TEST_CASE("an explicit bundle schema retains reference fields",
          "[feature:wiring][feature:type-system][definition:function][declaration:generic]"
          "[series:tsb][schema:named][binding:reference-to-value][binding:reference-to-reference]") {
    const auto identity = node<schema_type<SCHEMA>>(
        [](In<TSB<SCHEMA, TimeSeriesGuarantee::ordinary>> input,
           Out<TSB<SCHEMA, TimeSeriesGuarantee::ordinary>> output) { output.copy(input); });
    const auto source = node([](Out<TSB<reference_bundle_schema>>) {});
    const auto &reference_type = TSB<reference_bundle_schema>::type();
    const auto &free_type = type_cast<TimeSeriesBundleType>(reference_type.reference_free_type());

    testing::test_wiring([&] {
        const auto value_output = identity[type<schema_type<SCHEMA>> = free_type.schema_type()](source());
        CHECK(&value_output.type() == &free_type);
        const auto &value_bundle_type = type_cast<TimeSeriesBundleType>(value_output.type());
        CHECK(&value_bundle_type.item_type(0) == &TS<i64>::type());

        const auto output = identity[type<schema_type<SCHEMA>> = reference_type.schema_type()](source());
        CHECK(&output.type() == &TSB<reference_bundle_schema>::type());
        const auto &bundle_type = type_cast<TimeSeriesBundleType>(output.type());
        CHECK(&bundle_type.item_type(0) == &REF<TS<i64>>::type());
    });
}

TEST_CASE("inferred repeated bundle schemas must match",
          "[feature:wiring][feature:type-system][definition:function][declaration:generic]"
          "[series:tsb][schema:generic]") {
    const auto accept_same = node([](In<TSB<SCHEMA>>, In<TSB<SCHEMA>>) {});
    const auto first = node([](Out<TSB<reference_bundle_schema>>) {});
    const auto second = node([](Out<TSB<other_bundle_schema>>) {});
    const auto generic_source = node<schema_type<SCHEMA>>([](Out<TSB<SCHEMA>>) {});
    const auto &reference_type = TSB<reference_bundle_schema>::type();
    const auto &free_type = type_cast<TimeSeriesBundleType>(reference_type.reference_free_type());

    testing::test_wiring([&] {
        CHECK_THROWS_AS(accept_same(first(), second()), TypeResolutionError);
        const auto free_source = generic_source[type<schema_type<SCHEMA>> = free_type.schema_type()]();
        CHECK_THROWS_AS(accept_same(first(), free_source), TypeResolutionError);
    });
}

TEST_CASE("runtime type mappings reject unresolved, mismatched, and conflicting descriptors",
          "[feature:wiring][feature:type-system][definition:function][declaration:generic]") {
    const auto source = node<RESULT>([](Out<RESULT>) {});
    const auto &unresolved_type = TS<VALUE>::type();
    const auto &dictionary_type = time_series_dictionary_type(cpp_scalar_type<i64>(), TS<float>::type(),
                                                              TimeSeriesGuarantee::ordinary);

    CHECK_FALSE(unresolved_type.is_resolved());
    CHECK_THROWS_AS((source[type<RESULT> = unresolved_type]), TypeResolutionError);
    CHECK_THROWS_AS((source[type<RESULT> = cpp_scalar_type<i64>()]), TypeResolutionError);
    CHECK_THROWS_AS((source[type<RESULT> = type<TS<i64>>, type<RESULT> = dictionary_type]), TypeResolutionError);
}

TEST_CASE("an explicit type argument must agree with a supplied argument",
          "[feature:wiring][feature:type-system][definition:function][declaration:generic]") {
    const auto identity = node<RESULT>([](In<RESULT>, Out<RESULT>) {});

    const auto source = node([](Out<TS<i64>>) {});

    testing::test_wiring([&] {
        CHECK_NOTHROW(identity[type<TS<i64>>](source()));
        CHECK_THROWS_AS(identity[type<TS<float>>](source()), TypeResolutionError);
    });
}

TEST_CASE("conflicting explicit type arguments are rejected",
          "[feature:wiring][feature:type-system][definition:function][declaration:generic]") {
    const auto source = node<RESULT>([](Out<RESULT>) {});

    CHECK_THROWS_AS((source[type<TS<i64>>, type<RESULT> = type<TS<float>>]), TypeResolutionError);
}

TEST_CASE("an explicit schema argument resolves a bundle schema variable",
          "[feature:wiring][feature:type-system][definition:aggregate][declaration:generic]"
          "[series:tsb][schema:generic]") {
    const auto source = node<schema_type<SCHEMA>, generic_bundle_source_definition>();

    testing::test_wiring([&] {
        const auto output = source[type<schema_type<concrete_bundle_schema>>]();
        CHECK(&output.type() == &TSB<concrete_bundle_schema>::type());
    });
}

TEST_CASE("a scalar bundle argument resolves a generic bundle node output",
          "[feature:wiring][feature:type-system][definition:aggregate][series:value]"
          "[schema:named][declaration:generic]") {
    auto allocator = hg::allocator{};
    const auto value = hg::bundle<concrete_scalar_bundle_schema>(allocator, i64{42});

    const auto source = node<schema_type<SCHEMA>, generic_bundle_scalar_source_definition>();

    testing::test_wiring([&] {
        const auto output = source(value);
        CHECK(&output.type() == &TS<Bundle<concrete_scalar_bundle_schema>>::type());
    });
}

TEST_CASE("a positional type argument resolves a callable graph output",
          "[feature:wiring][feature:type-system][definition:function][declaration:generic]") {
    const auto source = node([](Out<TS<i64>>) {});

    const auto function = graph<RESULT>(
        "name"_n = "generic_source", [&]() -> wp<RESULT> { return wp<RESULT>{source()}; });

    testing::test_wiring([&] {
        const auto output = function[type<TS<i64>>]();
        CHECK(&output.type() == &TS<i64>::type());
    });
}

TEST_CASE("a positional type argument resolves an aggregate graph output",
          "[feature:wiring][feature:type-system][definition:aggregate][declaration:generic]") {
    const auto function = graph<RESULT, generic_source_graph_definition>();

    testing::test_wiring([&] {
        const auto output = function[type<TS<i64>>]();
        CHECK(&output.type() == &TS<i64>::type());
    });
}

TEST_CASE("a shared guarantee variable resolves from a TSS and a time series input",
          "[feature:wiring][feature:type-system][series:tss][guarantee:ordinary][guarantee:final]"
          "[declaration:generic]") {
    const auto sink = node([](In<TSS<i64, guarantee_variable<"G">>>,
                              In<TS<i64, guarantee_variable<"G">>>) {});

    const auto final_set = node([](Out<TSS<i64, TimeSeriesGuarantee::final>>) {});

    const auto ordinary_key = node([](Out<TS<i64>>) {});

    testing::test_wiring([&] { sink(final_set(), ordinary_key()); });
}

TEST_CASE("a positional type argument participates in operator overload resolution",
          "[feature:wiring][feature:type-system][feature:operator][definition:function]"
          "[declaration:generic]") {
    auto operation = operator_<RESULT, auto(TS<i64>) -> RESULT>{"convert", {"value"}};
    operation.overload(graph<RESULT>(
        "name"_n = "convert_int", [](wp<TS<i64>> value) -> wp<RESULT> { return wp<RESULT>{value}; }));

    const auto source = node([](Out<TS<i64>>) {});

    testing::test_wiring([&] {
        const auto output = operation[type<TS<i64>>](source());
        CHECK(&output.type() == &TS<i64>::type());
    });
}

TEST_CASE("a mapped operator call retains its call preparation",
          "[feature:wiring][feature:type-system][feature:operator][definition:function]"
          "[declaration:generic]") {
    auto operation = operator_<RESULT, auto(TS<i64>) -> RESULT, recording_operator_invocation>{
        "convert", {"value"}};
    operation.overload(graph<RESULT>(
        "name"_n = "convert_int", [](wp<TS<i64>> value) -> wp<RESULT> { return wp<RESULT>{value}; }));

    const auto source = node([](Out<TS<i64>>) {});
    recording_operator_invocation::called = false;

    testing::test_wiring([&] { (void)operation[type<TS<i64>>](source()); });

    CHECK(recording_operator_invocation::called);
}

TEST_CASE("operator preparation receives explicit type mappings before validating prepared arguments",
          "[feature:wiring][feature:type-system][feature:operator][definition:function]"
          "[declaration:generic]") {
    auto operation = operator_<RESULT, auto() -> RESULT, callable_operator_invocation>{"make"};
    operation.overload(node<RESULT>([](Out<RESULT>) {}));
    callable_operator_invocation::received_type_map = false;

    testing::test_wiring([&] {
        const auto output = operation[type<TS<i64>>]([] {});
        CHECK(&output.type() == &TS<i64>::type());
    });

    CHECK(callable_operator_invocation::received_type_map);
}

TEST_CASE("a named type mapping resolves an outputless operator overload",
          "[feature:wiring][feature:type-system][feature:operator][definition:function]"
          "[declaration:generic][shape:sink]") {
    auto operation = operator_<auto(RESULT) -> void>{"consume", {"value"}};
    operation.overload(node([](In<TS<i64>>) {}));

    const auto source = node([](Out<TS<i64>>) {});

    testing::test_wiring([&] {
        operation[type<RESULT> = type<TS<i64>>](source());
    });
}

TEST_CASE("operator resolution caches explicit type mappings",
          "[feature:wiring][feature:type-system][feature:operator][definition:aggregate]"
          "[declaration:generic][shape:sink]") {
    cached_generic_sink_definition::requirement_calls = 0;
    auto operation = operator_<RESULT, auto(RESULT) -> void>{"consume", {"value"}};
    operation.overload(node<cached_generic_sink_definition>());

    const auto source = node([](Out<TS<i64>>) {});

    testing::test_wiring([&] {
        operation[type<TS<i64>>](source());
        operation[type<TS<i64>>](source());
    });

    CHECK(cached_generic_sink_definition::requirement_calls == 1);
}

TEST_CASE("a mapped wiring proxy can be reused",
          "[feature:wiring][feature:type-system][definition:function][declaration:generic]"
          "[shape:multiple]") {
    const auto source = node<RESULT>([](Out<RESULT>) {});
    const auto integer_source = source[type<TS<i64>>];
    auto wiring = GraphWiring{};
    const auto context = WiringContext{wiring};

    const auto first = integer_source();
    const auto second = integer_source();

    CHECK(&first.type() == &TS<i64>::type());
    CHECK(&second.type() == &TS<i64>::type());
}

TEST_CASE("a mapped temporary callable node transfers ownership to graph wiring",
          "[feature:wiring][feature:type-system][definition:function][declaration:generic][lifetime]") {
    testing::test_wiring([] {
        const auto output =
            node<RESULT>([](Out<RESULT>) {})[type<TS<i64>>][type<RESULT> = type<TS<i64>>]();
        REQUIRE(output);
        CHECK(&output->type() == &TS<i64>::type());
    });
}

TEST_CASE("a mapped temporary callable graph is valid for its wiring call",
          "[feature:wiring][feature:type-system][definition:function][declaration:generic][lifetime]") {
    testing::test_wiring([] {
        const auto output = graph<RESULT>("name"_n = "temporary", []() -> wp<RESULT> {
                                return wp<RESULT>{*node([](Out<TS<i64>>) {})()};
                            })[type<TS<i64>>]();
        CHECK(&output.type() == &TS<i64>::type());
    });
}

TEST_CASE("an incompatible explicit type argument is rejected",
          "[feature:wiring][feature:type-system][definition:function][declaration:generic]") {
    const auto source = node<RESULT>([](Out<RESULT>) {});

    CHECK_THROWS_AS((source[type<int>]), TypeResolutionError);
}

} // namespace
