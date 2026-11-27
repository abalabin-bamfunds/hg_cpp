#include <hg/graph.hpp>
#include <hg/graph/details/wiring_argument_descriptor.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/node.hpp>
#include <hg/operator.hpp>
#include <hg/run_graph.hpp>
#include <hg/scalar/bundle/value.hpp>
#include <hg/scalar/type.hpp>
#include <hg/testing/test_wiring.hpp>
#include <hg/time_series/tsd/tsd_type.hpp>
#include <hg/time_series/tsb/tsb_type.hpp>
#include <hg/type/type_of.hpp>
#include <hg/type/type_variable.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>

namespace {

using namespace hg;
using namespace hg::literals;

using RESULT = TimeSeriesVariable<"RESULT">;
using PARTIAL_OUTPUT = TimeSeriesVariable<"PARTIAL_OUTPUT">;
using PARTIAL_ELEMENT = ScalarVariable<"PARTIAL_ELEMENT">;
using PARTIAL_BOUNDED_ELEMENT = ScalarVariable<"PARTIAL_BOUNDED_ELEMENT", i64>;
using KEY = ScalarVariable<"KEY", Hashable>;
using VALUE = ScalarVariable<"VALUE">;
using CANDIDATE_CONFIGURATION = TimeSeriesVariable<"CANDIDATE_CONFIGURATION">;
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

class ConfiguredCandidateDefinition final : public WiringDefinition {
  public:
    inline static bool resolved_configuration{};

    ConfiguredCandidateDefinition()
        : signature_{util::symbol{"configured_candidate"}, {{util::symbol{"value"}, &TS<i64>::type()}},
                     TS<i64>::type()} {}

    const Signature &signature() const final { return signature_; }
    void resolve_additional_types(const TypeMap &type_map) const final {
        resolved_configuration =
            type_map.find(details::TimeSeriesVariableInstance<CANDIDATE_CONFIGURATION>::get()) != nullptr;
    }
    std::optional<WiringPoint> wire(const WiringTemplate &, GraphWiring &, ResolvedSignature,
                                    const WiringArguments &, std::span<const WiringArgument> arguments) const final {
        return arguments.front().time_series();
    }

  private:
    Signature signature_;
};

struct type_argument_node_definition {
    TypeOf<SCALAR> type;
    Out<TS<string>> output;

    static constexpr bool schedule_on_start = true;

    void evaluate() const {
        const auto name = std::string{type.type().format_name()};
        output.set(name);
    }
};

struct defaulted_type_argument_node_definition {
    In<TS<SCALAR>> input;
    TypeOf<SCALAR> type;
    Out<TS<string>> output;

    struct defaults {
        AutoResolve type;
    };

    void evaluate() const {
        const auto name = std::string{type.type().format_name()};
        output.set(name);
    }
};

struct type_argument_graph_definition {
    wp<TS<SCALAR>> input;
    TypeOf<SCALAR> type;

    struct defaults {
        AutoResolve type;
    };

    wp<TS<string>> wire() const {
        static const auto describe = node<defaulted_type_argument_node_definition>();
        return describe(input, type);
    }
};

TEST_CASE("native callable nodes infer a defaulted type argument from their input",
          "[feature:wiring][feature:type-system]") {
    const auto describe = node({"input"_n, "type"_n = AUTO_RESOLVE}, [](In<TS<SCALAR>>, TypeOf<SCALAR> type) {
        const auto name = std::string{type.type().format_name()};
        return name;
    });

    CHECK(run_graph([&] {
              const auto input = operators::const_(2.5F);
              return describe(input);
          }).equals<string>({"float"}));
}

TEST_CASE("native AUTO_RESOLVE defaults resolve from an output-only specialization",
          "[feature:wiring][feature:type-system]") {
    const auto describe = node<SCALAR>({"type"_n = AUTO_RESOLVE}, [](TypeOf<SCALAR> type) {
        const auto name = std::string{type.type().format_name()};
        return name;
    });

    CHECK(run_graph([&] { return describe[type<float>](); }).equals<string>({"float"}));
}

TEST_CASE("native AUTO_RESOLVE infers nested reference types from a TSD of bundles",
          "[feature:wiring][feature:type-system]") {
    const auto &expected_type = TSD<i64, REF<TSB<concrete_bundle_schema>>>::type();
    const auto describe_node = node(
        {"input"_n, "type"_n = AUTO_RESOLVE},
        [&](In<TSD<KEY, TSB<SCHEMA>>>, TypeOf<TSD<KEY, REF<TSB<SCHEMA>>>> type) {
            CHECK(&type.type() == &expected_type);
            return i64{1};
        });

    const auto describe_graph = graph(
        {"input"_n, "type"_n = AUTO_RESOLVE},
        [&](wp<TSD<KEY, TSB<SCHEMA>>> input, TypeOf<TSD<KEY, REF<TSB<SCHEMA>>>> type) {
            CHECK(&type.type() == &expected_type);
            return describe_node(input, type);
        });

    const auto node_result = run_graph(
        [&](wp<TSD<i64, TSB<concrete_bundle_schema>>> input) { return describe_node(input); },
        {{{1, {{"value", 10}}}}});
    CHECK(node_result.equals<i64>({1}));

    const auto graph_result = run_graph(
        [&](wp<TSD<i64, TSB<concrete_bundle_schema>>> input) { return describe_graph(input); },
        {{{1, {{"value", 10}}}}});
    CHECK(graph_result.equals<i64>({1}));
}

TEST_CASE("native aggregate nodes receive their declared type argument", "[feature:wiring][feature:type-system]") {
    const auto aggregate = node<type_argument_node_definition>();
    CHECK(run_graph([&] {
              return aggregate(TypeOf<SCALAR>{cpp_scalar_type<float>()});
          }).equals<string>({"float"}));
    CHECK(run_graph([&] {
              return aggregate(TypeOf<SCALAR>{cpp_scalar_type<i64>()});
          }).equals<string>({"i64"}));
}

TEST_CASE("native type values have value equality and hashing", "[feature:wiring][feature:type-system]") {
    const auto &float_type = cpp_scalar_type<float>();
    const auto &i64_type = cpp_scalar_type<i64>();
    const auto first = WiringArgument{TypeOf<SCALAR>{float_type}};
    const auto same = WiringArgument{TypeOf<SCALAR>{float_type}};
    const auto different = WiringArgument{TypeOf<SCALAR>{i64_type}};

    CHECK(type_of(float_type).supports_equality());
    CHECK(type_of(float_type).supports_hash());
    CHECK(first.scalar().equals(same.scalar()));
    CHECK(first.scalar().hash() == same.scalar().hash());
    CHECK_FALSE(first.scalar().equals(different.scalar()));
}

TEST_CASE("native type values deduplicate nodes only when their descriptors match",
          "[feature:wiring][feature:type-system]") {
    const auto describe = node([](TypeOf<SCALAR> type) {
        const auto name = std::string{type.type().format_name()};
        return name;
    });
    auto wiring = GraphWiring{};

    {
        WiringContext context{wiring};
        static_cast<void>(describe(TypeOf<SCALAR>{cpp_scalar_type<float>()}));
        static_cast<void>(describe(TypeOf<SCALAR>{cpp_scalar_type<float>()}));
        static_cast<void>(describe(TypeOf<SCALAR>{cpp_scalar_type<i64>()}));
    }

    CHECK(wiring.complete_pending_wiring());
    CHECK(wiring.nodes().size() == 2);
}

TEST_CASE("native graph bodies receive explicit and inferred scalar and series types",
          "[feature:wiring][feature:type-system]") {
    const auto describe_scalar = node([](TypeOf<SCALAR> type) {
        const auto name = std::string{type.type().format_name()};
        return name;
    });
    const auto describe_series = node([](TypeOf<TS<SCALAR>> type) {
        const auto name = std::string{type.type().format_name()};
        return name;
    });

    const auto explicit_scalar_graph = graph([&](TypeOf<SCALAR> type) { return describe_scalar(type); });

    const auto explicit_series_graph = graph([&](TypeOf<TS<SCALAR>> type) { return describe_series(type); });
    CHECK(run_graph([&] {
              return explicit_scalar_graph(TypeOf<SCALAR>{cpp_scalar_type<float>()});
          }).equals<string>({"float"}));
    CHECK(run_graph([&] {
              return explicit_series_graph(TypeOf<TS<SCALAR>>{TS<float, TimeSeriesGuarantee::final>::type()});
          }).equals<string>({"TS<float, final>"}));

    const auto infer_scalar_graph = graph([&](wp<TS<SCALAR>> input, TypeOf<SCALAR> type) {
        (void)input;
        return describe_scalar(type);
    });

    const auto infer_series_graph = graph([&](wp<TS<SCALAR>> input, TypeOf<TS<SCALAR>> type) {
        (void)input;
        return describe_series(type);
    });

    const auto infer_type_first_graph = graph([&](TypeOf<SCALAR> type, wp<TS<SCALAR>> input) {
        (void)input;
        return describe_scalar(type);
    });
    const auto infer_defaulted_scalar_graph = graph(
        {"input"_n, "type"_n = AUTO_RESOLVE},
        [&](wp<TS<SCALAR>> input, TypeOf<SCALAR> type) {
            (void)input;
            return describe_scalar(type);
        });
    CHECK(run_graph([&] {
              const auto input = operators::const_(2.5F);
              return infer_scalar_graph(input, AUTO_RESOLVE);
          }).equals<string>({"float"}));
    CHECK(run_graph([&] {
              const auto input = operators::const_(2.5F);
              return infer_series_graph(input, AUTO_RESOLVE);
          }).equals<string>({"TS<float>"}));
    CHECK(run_graph([&] {
              const auto input = operators::const_(2.5F);
              return infer_type_first_graph(AUTO_RESOLVE, input);
          }).equals<string>({"float"}));
    CHECK(run_graph([&] {
              const auto input = operators::const_(2.5F);
              return infer_defaulted_scalar_graph(input);
          }).equals<string>({"float"}));
}

TEST_CASE("native aggregate graphs receive explicit and inferred type arguments",
          "[feature:wiring][feature:type-system]") {
    const auto describe = graph<type_argument_graph_definition>();

    CHECK(run_graph([&] {
              const auto input = operators::const_(2.5F);
              return describe(input, TypeOf<SCALAR>{cpp_scalar_type<float>()});
          }).equals<string>({"float"}));
    CHECK(run_graph([&] {
              const auto input = operators::const_(2.5F);
              return describe(input, AUTO_RESOLVE);
          }).equals<string>({"float"}));
    CHECK(run_graph([&] {
              const auto input = operators::const_(2.5F);
              return describe(input);
          }).equals<string>({"float"}));
}

TEST_CASE("native AUTO_RESOLVE supports defaults and named arguments", "[feature:wiring][feature:type-system]") {
    const auto describe = node<defaulted_type_argument_node_definition>();

    const auto inferred = graph([&] {
        const auto input = operators::const_(2.5F);
        return describe(input);
    });

    const auto named_inferred = graph([&] {
        const auto input = operators::const_(2.5F);
        return describe("type"_n = AUTO_RESOLVE, input);
    });

    const auto explicit_type = graph([&] {
        const auto input = operators::const_(2.5F);
        return describe(input, "type"_n = TypeOf<SCALAR>{cpp_scalar_type<float>()});
    });

    CHECK(run_graph(inferred).equals<string>({"float"}));
    CHECK(run_graph(named_inferred).equals<string>({"float"}));
    CHECK(run_graph(explicit_type).equals<string>({"float"}));
}

TEST_CASE("untyped absence leaves a generic scalar type to another argument",
          "[feature:wiring][feature:type-system][scalar:generic][validity:optional][declaration:generic]") {
    const auto signature = Signature{
        util::symbol{"optional_value"},
        {Parameter{.name = util::symbol{"optional"}, .type = &VALUE::type(), .accepts_absent_scalar = true},
         Parameter{.name = util::symbol{"value"}, .type = &VALUE::type()}},
    };
    const auto arguments = std::array{WiringArgument{std::nullopt}, WiringArgument{i64{7}}};
    const auto matches = signature.match_wiring_arguments(arguments);
    REQUIRE(matches.size() == 1);
    auto type_map = matches.front().type_map.copy();
    const auto resolved = signature.complete_resolution(type_map);
    const auto descriptors = std::array{details::WiringArgumentDescriptor{arguments[0]},
                                        details::WiringArgumentDescriptor{arguments[1]}};
    const auto context = WiringArguments{signature, type_map, descriptors};

    CHECK_FALSE(context.present("optional"));
    CHECK(&context.original_type("optional") == &cpp_scalar_type<i64>());
    CHECK(&resolved.parameters[0].type->resolve(type_map) == &cpp_scalar_type<i64>());
}

TEST_CASE("native optional absence preserves requiredness and typed optional inference",
          "[feature:wiring][feature:type-system][scalar:generic][validity:optional]") {
    const auto optional_signature = Signature{
        util::symbol{"optional_value"},
        {Parameter{.name = util::symbol{"value"}, .type = &VALUE::type(), .accepts_absent_scalar = true}},
    };
    const auto untyped_absence = std::array{WiringArgument{std::nullopt}};
    const auto untyped_matches = optional_signature.match_wiring_arguments(untyped_absence);
    REQUIRE(untyped_matches.size() == 1);
    auto unresolved_type_map = untyped_matches.front().type_map.copy();
    CHECK_THROWS_AS(optional_signature.complete_resolution(unresolved_type_map), TypeResolutionError);

    const auto typed_absence = std::array{WiringArgument{std::optional<i64>{}}};
    const auto typed_matches = optional_signature.match_wiring_arguments(typed_absence);
    REQUIRE(typed_matches.size() == 1);
    auto inferred_type_map = typed_matches.front().type_map.copy();
    const auto resolved = optional_signature.complete_resolution(inferred_type_map);
    CHECK(resolved.parameters[0].type == &cpp_scalar_type<i64>());

    const auto required_signature = Signature{
        util::symbol{"required_value"},
        {Parameter{.name = util::symbol{"value"}, .type = &cpp_scalar_type<i64>()}},
    };
    const auto untyped_types = std::array<const Type *, 1>{&untyped_absence[0].type()};
    CHECK_THROWS_AS(required_signature.match_arguments(untyped_types), TypeResolutionError);
}

TEST_CASE("untyped absence selects the scalar arm of a promoted input",
          "[feature:wiring][feature:type-system][scalar:generic][validity:optional]") {
    const auto promoted = TypeVariableType<Type>{util::symbol{"value"},
                                                {&cpp_scalar_type<i64>(), &TS<i64>::type()}};
    const auto signature = Signature{
        util::symbol{"optional_promoted_value"},
        {Parameter{.name = util::symbol{"value"}, .type = &promoted, .accepts_absent_scalar = true}},
    };
    const auto arguments = std::array{WiringArgument{std::nullopt}};
    const auto matches = signature.match_wiring_arguments(arguments);

    REQUIRE(matches.size() == 1);
    auto type_map = matches.front().type_map.copy();
    const auto resolved = signature.complete_resolution(type_map);
    CHECK(resolved.parameters[0].type == &cpp_scalar_type<i64>());

    const auto constrained_signature = Signature{
        util::symbol{"optional_promoted_value"},
        {Parameter{.name = util::symbol{"optional"}, .type = &promoted, .accepts_absent_scalar = true},
         Parameter{.name = util::symbol{"value"}, .type = &promoted}},
    };
    const auto constrained_arguments = std::array{WiringArgument{std::nullopt}, WiringArgument{i64{7}}};
    const auto constrained_matches = constrained_signature.match_wiring_arguments(constrained_arguments);

    REQUIRE(constrained_matches.size() == 1);
    auto constrained_type_map = constrained_matches.front().type_map.copy();
    const auto constrained = constrained_signature.complete_resolution(constrained_type_map);
    CHECK(constrained.parameters[0].type == &cpp_scalar_type<i64>());
    CHECK(constrained.parameters[1].type == &cpp_scalar_type<i64>());
}

TEST_CASE("native type arguments preserve explicit descriptors", "[feature:wiring][feature:type-system]") {
    const auto &float_type = cpp_scalar_type<float>();
    const auto named_value = TypeOf<SCALAR>{float_type};

    const auto check_argument = [&](const WiringArgument &argument) {
        REQUIRE(argument.is_scalar());
        REQUIRE(argument.present());
        const auto *type = type_cast<TypeScalarType>(&argument.type());
        REQUIRE(type != nullptr);
        CHECK(&type->type() == &float_type);
        CHECK(&argument.scalar().type() == &argument.type());
    };

    check_argument(WiringArgument{named_value});
    const auto argument = WiringArgument{TypeOf<SCALAR>{float_type}};
    check_argument(argument);

    const auto type_view = scalar_cast<TypeOf<SCALAR>>(argument.scalar());
    CHECK(&type_view.value().type() == &float_type);

    const auto type_copy = ScalarValue<TypeOf<SCALAR>>{type_view};
    CHECK(&type_copy.view().value().type() == &float_type);

    const auto series_type = &TS<float, TimeSeriesGuarantee::final>::type();
    const auto series_argument = WiringArgument{TypeOf<TS<SCALAR>>{*series_type}};
    const auto series_value = scalar_cast<TypeOf<TS<SCALAR>>>(series_argument.scalar());
    CHECK(&series_value.value().type() == series_type);
}

TEST_CASE("native type scalar values retain descriptors under one declaration",
          "[feature:wiring][feature:type-system][scalar:generic][storage:inline][declaration:concrete]") {
    using Base = Bundle<BaseScalarBundle>;
    using Derived = Bundle<DerivedScalarBundle>;

    const auto &base_type = cpp_scalar_type<Base>();
    const auto &derived_type = cpp_scalar_type<Derived>();
    const auto &declared_type = type_of(base_type);
    const auto &runtime_type = resolve_default_scalar_runtime_type(declared_type);

    const auto make_value = [&](const Type &target) {
        const auto &source_type = type_of(target);
        const auto &source_runtime_type = resolve_default_scalar_runtime_type(source_type);
        const auto source_data = ScalarData{source_runtime_type, reinterpret_cast<std::uintptr_t>(&target),
                                            ScalarDataMode::inline_value};
        const auto source = Scalar<>::from(source_data);
        const auto construct = [](void *context, const ScalarRuntimeType &destination_runtime_type,
                                  void *destination, allocator &memory) {
            const auto &value = *static_cast<const Scalar<> *>(context);
            destination_runtime_type.construct_from_input(destination, details::scalar_data(value), memory);
        };
        auto context = source;
        return ScalarValue<>::from_construction(runtime_type, {&context, construct});
    };

    const auto base_value = make_value(base_type);
    const auto derived_value = make_value(derived_type);
    CHECK(&base_value.type() == &declared_type);
    CHECK(&derived_value.type() == &declared_type);
    CHECK(&scalar_cast<TypeOf<Base>>(base_value.view()).value().type() == &base_type);
    CHECK(&scalar_cast<TypeOf<Base>>(derived_value.view()).value().type() == &derived_type);
    CHECK(&WiringArgument{base_value.view()}.type() == &type_of(base_type));
    CHECK(&WiringArgument{derived_value.view()}.type() == &type_of(derived_type));
    CHECK_FALSE(base_value.equals(derived_value.view()));

    const auto copy = ScalarValue<>{derived_value.view()};
    CHECK(&copy.type() == &declared_type);
    CHECK(&scalar_cast<TypeOf<Base>>(copy.view()).value().type() == &derived_type);
    CHECK(copy.equals(derived_value.view()));
    CHECK(copy.hash() == derived_value.hash());
}

TEST_CASE("native type descriptors flow through typed time-series nodes",
          "[feature:wiring][feature:type-system][series:value][shape:single-node][transition:update]") {
    using Base = Bundle<BaseScalarBundle>;
    using Derived = Bundle<DerivedScalarBundle>;

    const auto &base_type = cpp_scalar_type<Base>();
    const auto &derived_type = cpp_scalar_type<Derived>();
    const auto identity = node([](In<TS<TypeOf<Base>>> input) { return *input; });

    const auto values = run_graph(identity, {TypeOf<Base>{base_type}, TypeOf<Base>{derived_type},
                                             TypeOf<Base>{base_type}});
    CHECK(values.equals<TypeOf<Base>>(
        {TypeOf<Base>{base_type}, TypeOf<Base>{derived_type}, TypeOf<Base>{base_type}}));
}

TEST_CASE("native AUTO_RESOLVE is a scalar wiring argument", "[feature:wiring][feature:type-system]") {
    const auto argument = WiringArgument{AUTO_RESOLVE};

    CHECK(argument.is_scalar());
    CHECK(argument.present());
    CHECK(&argument.type() == &auto_resolve_type());
    CHECK(&argument.scalar().type() == &argument.type());
}

TEST_CASE("native AUTO_RESOLVE forwards a type inferred from a time-series input",
          "[feature:wiring][feature:type-system]") {
    const auto describe = node([](In<TS<SCALAR>>, TypeOf<SCALAR> type) {
        const auto name = std::string{type.type().format_name()};
        return name;
    });

    CHECK(run_graph([&] {
              const auto input = operators::const_(2.5F);
              return describe(input, AUTO_RESOLVE);
          }).equals<string>({"float"}));
}

TEST_CASE("native AUTO_RESOLVE defaults deduplicate with equivalent explicit type values",
          "[feature:wiring][feature:type-system]") {
    const auto source = node([](Out<TS<float>>) {});

    const auto describe = node({"input"_n, "type"_n = AUTO_RESOLVE},
                               [](In<TS<SCALAR>>, TypeOf<SCALAR> type) {
                                   const auto name = std::string{type.type().format_name()};
                                   return name;
                               });
    auto wiring = GraphWiring{};

    {
        WiringContext context{wiring};
        const auto input = source();
        static_cast<void>(describe(input));
        static_cast<void>(describe(input, AUTO_RESOLVE));
        static_cast<void>(describe(input, TypeOf<SCALAR>{cpp_scalar_type<float>()}));
    }

    REQUIRE(wiring.complete_pending_wiring());
    CHECK(wiring.nodes().size() == 2);
}

TEST_CASE("owning type values reject unresolved and incompatible sources", "[feature:wiring][feature:type-system]") {
    CHECK_THROWS_AS((ScalarValue<TypeOf<SCALAR>>{TypeOf<SCALAR>{}}), std::invalid_argument);
    CHECK_THROWS_AS((ScalarValue<TypeOf<i64>>{TypeOf<i64>{cpp_scalar_type<float>()}}), std::invalid_argument);
}

TEST_CASE("type argument sources reject unresolved and incompatible declarations",
          "[feature:wiring][feature:type-system]") {
    CHECK_THROWS_AS(WiringArgument{TypeOf<SCALAR>{}}, TypeResolutionError);
    CHECK_THROWS_AS(WiringArgument{TypeOf<i64>{cpp_scalar_type<float>()}}, TypeResolutionError);
}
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
    testing::test_wiring([&] {
        CHECK_THROWS_AS((source[type<RESULT> = unresolved_type]()), TypeResolutionError);
    });
    CHECK_THROWS_AS((source[type<RESULT> = cpp_scalar_type<i64>()]), TypeResolutionError);
    CHECK_THROWS_AS((source[type<RESULT> = type<TS<i64>>, type<RESULT> = dictionary_type]), TypeResolutionError);
}

TEST_CASE("an explicit partial node type binds nested variables from each source",
          "[feature:wiring][feature:type-system][declaration:partially-generic]") {
    const auto identity = node<PARTIAL_OUTPUT>([](In<PARTIAL_OUTPUT>, Out<PARTIAL_OUTPUT>) {});
    const auto partial = identity[type<PARTIAL_OUTPUT> = TS<PARTIAL_ELEMENT>::type()];
    const auto integer_source = node([](Out<TS<i64>>) {});
    const auto float_source = node([](Out<TS<float>>) {});

    testing::test_wiring([&] {
        CHECK(&partial(integer_source()).type() == &TS<i64>::type());
        CHECK(&partial(float_source()).type() == &TS<float>::type());
    });
}

TEST_CASE("an explicit partial graph type infers its output from the source",
          "[feature:wiring][feature:type-system][definition:function][declaration:partially-generic]") {
    const auto identity = graph<PARTIAL_OUTPUT>([](wp<PARTIAL_OUTPUT> input) { return input; });
    const auto source = node([](Out<TS<i64>>) {});

    testing::test_wiring([&] {
        const auto output = identity[type<PARTIAL_OUTPUT> = TS<PARTIAL_ELEMENT>::type()](source());
        CHECK(&output.type() == &TS<i64>::type());
    });
}

TEST_CASE("an explicit partial graph type infers an output-only variable from the body result",
          "[feature:wiring][feature:type-system][definition:function][declaration:partially-generic]") {
    const auto source = node([](Out<TS<i64>>) {});
    const auto inferred = graph<PARTIAL_OUTPUT>("name"_n = "partial_output_only",
                                                [=]() -> wp<PARTIAL_OUTPUT> { return wp<PARTIAL_OUTPUT>{source()}; });

    testing::test_wiring([&] {
        const auto output = inferred[type<PARTIAL_OUTPUT> = TS<PARTIAL_ELEMENT>::type()]();
        CHECK(&output.type() == &TS<i64>::type());
    });
}

TEST_CASE("an explicit partial operator type resolves through its selected overload",
          "[feature:wiring][feature:type-system][feature:operator][declaration:partially-generic]") {
    auto operation = operator_<PARTIAL_OUTPUT, auto(PARTIAL_OUTPUT) -> PARTIAL_OUTPUT>{"partial_identity",
                                                                                     {"value"}};
    operation.overload(graph<PARTIAL_OUTPUT>("name"_n = "partial_identity_graph",
                                             [](wp<PARTIAL_OUTPUT> value) { return value; }));
    const auto source = node([](Out<TS<i64>>) {});
    const auto float_source = node([](Out<TS<float>>) {});
    const auto partial = operation[type<PARTIAL_OUTPUT> = TS<PARTIAL_ELEMENT>::type()];

    testing::test_wiring([&] {
        const auto integer_output = partial(source());
        const auto floating_output = partial(float_source());
        const auto cached_integer_output = partial(source());
        CHECK(&integer_output.type() == &TS<i64>::type());
        CHECK(&floating_output.type() == &TS<float>::type());
        CHECK(&cached_integer_output.type() == &TS<i64>::type());
    });
}

TEST_CASE("partial type patterns retain fixed components and nested bounds",
          "[feature:wiring][feature:type-system][declaration:partially-generic]") {
    const auto identity = node<PARTIAL_OUTPUT>([](In<PARTIAL_OUTPUT>, Out<PARTIAL_OUTPUT>) {});
    const auto partial = identity[type<PARTIAL_OUTPUT> = TSD<i64, TS<PARTIAL_BOUNDED_ELEMENT>>::type()];
    const auto matching_source = node([](Out<TSD<i64, TS<i64>>>) {});
    const auto wrong_key_source = node([](Out<TSD<symbol, TS<i64>>>) {});
    const auto wrong_element_source = node([](Out<TSD<i64, TS<float>>>) {});

    testing::test_wiring([&] {
        CHECK(&partial(matching_source()).type() == &TSD<i64, TS<i64>>::type());
        CHECK_THROWS_AS(partial(wrong_key_source()), TypeResolutionError);
        CHECK_THROWS_AS(partial(wrong_element_source()), TypeResolutionError);
    });
}

TEST_CASE("a partial REF nested in a TSL resolves from its graph input",
          "[feature:wiring][feature:type-system][feature:reference][declaration:partially-generic]") {
    const auto identity = graph<PARTIAL_OUTPUT>("name"_n = "partial_reference_identity",
                                                [](wp<PARTIAL_OUTPUT> value) { return value; });
    const auto partial = identity[type<PARTIAL_OUTPUT> =
                                      TSL<REF<TS<PARTIAL_ELEMENT>>, 1>::type()];
    const auto source = node([](Out<TSL<REF<TS<i64>>, 1>>) {});

    testing::test_wiring([&] {
        const auto input = source();
        const auto output = partial(input);
        CHECK(&output.type() == &input.type());
    });
}

TEST_CASE("a repeated variable in a partial type pattern resolves consistently",
          "[feature:wiring][feature:type-system][declaration:partially-generic]") {
    const auto identity = node<PARTIAL_OUTPUT>([](In<PARTIAL_OUTPUT>, Out<PARTIAL_OUTPUT>) {});
    const auto partial = identity[type<PARTIAL_OUTPUT> = TS<Tuple<PARTIAL_ELEMENT, PARTIAL_ELEMENT>>::type()];
    const auto matching_source = node([](Out<TS<Tuple<i64, i64>>>) {});
    const auto conflicting_source = node([](Out<TS<Tuple<i64, float>>>) {});

    testing::test_wiring([&] {
        CHECK(&partial(matching_source()).type() == &TS<Tuple<i64, i64>>::type());
        CHECK_THROWS_AS(partial(conflicting_source()), TypeResolutionError);
    });
}

TEST_CASE("unbound variables in a partial explicit output remain an error",
          "[feature:wiring][feature:type-system][declaration:partially-generic]") {
    const auto source = node<PARTIAL_OUTPUT>([](Out<PARTIAL_OUTPUT>) {});

    testing::test_wiring([&] {
        CHECK_THROWS_AS((source[type<PARTIAL_OUTPUT> = TS<PARTIAL_ELEMENT>::type()]()), TypeResolutionError);
    });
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

TEST_CASE("operator overloads resolve configured types outside their signatures",
          "[feature:wiring][feature:type-system][feature:operator][declaration:generic]") {
    ConfiguredCandidateDefinition::resolved_configuration = false;
    auto implementation = WiringTemplate{std::make_shared<ConfiguredCandidateDefinition>()};
    implementation.configure_type_map(details::make_type_map<CANDIDATE_CONFIGURATION>(
        type<CANDIDATE_CONFIGURATION> = type<TS<i64>>));

    auto operation = operator_<auto(TS<i64>) -> TS<i64>>{"configured_candidate", {"value"}};
    operation.overload(implementation);

    const auto source = node([](Out<TS<i64>>) {});
    testing::test_wiring([&] {
        const auto output = operation(source());
        CHECK(&output.type() == &TS<i64>::type());
    });

    CHECK(ConfiguredCandidateDefinition::resolved_configuration);
}

TEST_CASE("configured operator handles share overload registrations and cached selections",
          "[feature:wiring][feature:type-system][feature:operator][declaration:generic][cache]") {
    auto selected = std::string{};
    auto operation = operator_<TS_T, auto(TS_T) -> TS_T>{"configured_identity", {"value"}};
    auto configured = operation[type<TS<i64>>];
    const auto source = node([](Out<TS<i64>>) {});

    operation.overload(graph("name"_n = "generic_identity", [&](wp<TS<SCALAR>> value) {
                                 selected = "generic";
                                 return value;
                             }));

    auto wiring = GraphWiring{};
    const auto context = WiringContext{wiring};
    (void)configured(source());
    CHECK(selected == "generic");

    configured.overload(graph("name"_n = "integer_identity", [&](wp<TS<i64>> value) {
                                selected = "integer";
                                return value;
                            }));

    selected.clear();
    (void)operation(source());
    CHECK(selected == "integer");

    selected.clear();
    (void)configured(source());
    CHECK(selected == "integer");
}

TEST_CASE("a configured wiring template can be reused",
          "[feature:wiring][feature:type-system][definition:function][declaration:generic]"
          "[shape:multiple]") {
    const auto source = node<RESULT>([](Out<RESULT>) {});
    static_assert(std::same_as<std::remove_cvref_t<decltype(source[type<TS<i64>>])>,
                               std::remove_cvref_t<decltype(source)>>);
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
        CHECK(&output.type() == &TS<i64>::type());
    });
}

TEST_CASE("a mapped temporary callable graph is valid for its wiring call",
          "[feature:wiring][feature:type-system][definition:function][declaration:generic][lifetime]") {
    testing::test_wiring([] {
        const auto output = graph<RESULT>("name"_n = "temporary", []() -> wp<RESULT> {
                                return wp<RESULT>{node([](Out<TS<i64>>) {})()};
                            })[type<TS<i64>>]();
        CHECK(&output.type() == &TS<i64>::type());
    });
}

TEST_CASE("a configured graph retains its move-only callback after the original handle is destroyed",
          "[feature:wiring][feature:type-system][definition:function][declaration:generic][lifetime]") {
    const auto configured = [] {
        const auto add = node([](i64 value, i64 amount) { return value + amount; });
        auto original = graph<RESULT>(
            "name"_n = "move_only_configured_graph",
            [add, amount = std::make_unique<i64>(5)](wp<TS<i64>> value) -> wp<RESULT> {
                return wp<RESULT>{add(value, *amount)};
            });
        return original[type<TS<i64>>];
    }();

    const auto tested = [&](wp<TS<i64>> value) { return configured(value); };
    CHECK(hg::run_graph(tested, {1, 2, 3}).equals<i64>({6, 7, 8}));
}

TEST_CASE("an incompatible explicit type argument is rejected",
          "[feature:wiring][feature:type-system][definition:function][declaration:generic]") {
    const auto source = node<RESULT>([](Out<RESULT>) {});

    CHECK_THROWS_AS((source[type<int>]), TypeResolutionError);
}

} // namespace
