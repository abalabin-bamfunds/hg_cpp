#include <hg/graph.hpp>
#include <hg/literal/value.hpp>
#include <hg/node/details/resolver.hpp>
#include <hg/node.hpp>
#include <hg/run_graph.hpp>
#include <hg/testing/test_wiring.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/tsb/tsb_type.hpp>
#include <hg/type/type_resolution_error.hpp>

#include <catch2/catch_test_macros.hpp>

#include <optional>
#include <string>

using namespace hg;
using namespace hg::literals;

namespace {

template <template <typename, auto...> typename Field> struct InferredBundle {
    Field<TS<i64>> integer;
    Field<TS<double>> ratio;
};

template <template <typename, auto...> typename Field> struct InferredScalarField {
    Field<TS<i64>> value;
};

template <template <typename, auto...> typename Field> struct InferredConstScalarField {
    Field<TS<i64, TimeSeriesGuarantee::const_>> value;
};

struct InferredAggregateGraph {
    wp<TSB<SCHEMA>, var_kwargs> values;

    static const SchemaType &infer(schema_type<SCHEMA>, const WiringArguments &) {
        return TSB<InferredBundle>::type().schema_type();
    }

    auto wire() const { return values; }
};

struct InferredAggregateNode {
    In<TSB<SCHEMA>, var_kwargs> values;
    Out<TS<i64>> output;

    static const SchemaType &infer(schema_type<SCHEMA>, const WiringArguments &) {
        return TSB<InferredBundle>::type().schema_type();
    }

    void evaluate() const { output.set(i64{1}); }
};

const SchemaType &inferred_bundle_schema(const WiringArguments &) {
    return TSB<InferredBundle>::type().schema_type();
}

const SchemaType &inferred_scalar_field_schema(const WiringArguments &) {
    return TSB<InferredScalarField>::type().schema_type();
}

const SchemaType &inferred_const_scalar_field_schema(const WiringArguments &) {
    return TSB<InferredConstScalarField>::type().schema_type();
}

using FALLBACK_RESOLVED = ScalarVariable<"FALLBACK_RESOLVED">;
using MATERIALISED_INPUT = ScalarVariable<"MATERIALISED_INPUT">;
using MATERIALISED_OUTPUT = ScalarVariable<"MATERIALISED_OUTPUT">;
using OVERRIDDEN_INPUT = ScalarVariable<"OVERRIDDEN_INPUT", i64, double>;
using ORDERED_FIRST = ScalarVariable<"ORDERED_FIRST">;
using ORDERED_SECOND = ScalarVariable<"ORDERED_SECOND">;

TEST_CASE("callable graph inference overrides an automatically inferred variadic schema",
          "[feature:wiring][feature:type-system][definition:function][declaration:generic][series:tsb]") {
    auto infer_calls = 0;
    const auto passthrough = graph(
        infer<schema_type<SCHEMA>> = [&](const WiringArguments &arguments) -> const SchemaType & {
            ++infer_calls;
            REQUIRE(arguments.size() == 2);
            CHECK(arguments.argument_name(0).text() == "integer");
            CHECK(arguments.argument_name(1).text() == "ratio");
            return TSB<InferredBundle>::type().schema_type();
        },
        [](wp<TSB<SCHEMA>, var_kwargs> values) { return values; });

    testing::test_wiring([&] {
        const auto output = passthrough("integer"_n = i64{7}, "ratio"_n = 0.5);
        CHECK(&output.type() == &TSB<InferredBundle>::type());
    });
    CHECK(infer_calls == 1);
}

TEST_CASE("callable graph inference orders named TSB fields by destination schema",
          "[feature:wiring][feature:type-system][definition:function][series:tsb]") {
    const auto passthrough = graph(
        infer<schema_type<SCHEMA>> = inferred_bundle_schema,
        [](wp<TSB<SCHEMA>, var_kwargs> values) { return values; });
    const auto inspect = node([](In<TSB<InferredBundle>> values) { return *values->integer + *values->ratio; });

    CHECK(run_graph([&] { return inspect(passthrough("ratio"_n = 0.5, "integer"_n = i64{2})); })
              .equals<double>({2.5}));
}

TEST_CASE("optional inferred TSB fields can be forwarded through an optional variadic parameter",
          "[feature:wiring][feature:variadic-wiring][feature:type-system][validity:optional][series:tsb]") {
    const auto forward = graph(
        infer<schema_type<SCHEMA>> = inferred_scalar_field_schema,
        [](wp<TSB<SCHEMA>, var_kwargs, optional> values) { return values; });
    const auto receive = node([](In<TSB<InferredScalarField>, optional>) {});
    const auto capture = node(
        eval = [](In<TSB<SCHEMA>, var_kwargs, optional>) {},
        infer<schema_type<SCHEMA>> = inferred_scalar_field_schema);
    const auto source = node([](Out<TS<i64>>) {});

    testing::test_wiring([&] {
        const auto field = opt(source());
        receive(forward("value"_n = field));
        capture("value"_n = field);
    });
}

TEST_CASE("contextual TSB capture validates inferred guarantees for scalar fields",
          "[feature:wiring][feature:type-system][feature:variadic-wiring][series:tsb][guarantee:const]") {
    const auto capture = graph(
        infer<schema_type<SCHEMA>> = inferred_const_scalar_field_schema,
        [](wp<TSB<SCHEMA>, var_kwargs> values) { return values; });

    testing::test_wiring([&] {
        CHECK(&capture("value"_n = i64{7}).type() == &TSB<InferredConstScalarField>::type());
        CHECK_THROWS_AS(capture("value"_n = std::optional<i64>{}), WiringError);
    });
}

TEST_CASE("contextual TSB inference rejects missing, extra and incompatible fields",
          "[feature:wiring][feature:type-system][definition:function][series:tsb]") {
    const auto passthrough = graph(
        infer<schema_type<SCHEMA>> = inferred_bundle_schema,
        [](wp<TSB<SCHEMA>, var_kwargs> values) { return values; });
    const auto wrong_type = node([](Out<TS<double>>) {});

    CHECK_THROWS_AS(testing::test_wiring([&] { (void)passthrough(); }), WiringError);
    CHECK_THROWS_AS(testing::test_wiring([&] {
                        (void)passthrough("integer"_n = i64{1}, "ratio"_n = 0.5, "extra"_n = true);
                    }),
                    WiringError);
    CHECK_THROWS_AS(testing::test_wiring([&] {
                        (void)passthrough("integer"_n = std::string{"wrong"}, "ratio"_n = 0.5);
                    }),
                    WiringError);
    CHECK_THROWS_AS(testing::test_wiring([&] {
                        (void)passthrough("integer"_n = Literal{std::string{"wrong"}}, "ratio"_n = 0.5);
                    }),
                    WiringError);
    CHECK_THROWS_AS(testing::test_wiring([&] {
                        (void)passthrough("integer"_n = wrong_type(), "ratio"_n = 0.5);
                    }),
                    WiringError);
}

TEST_CASE("forwarding a scalar through an inferred TSB preserves its scalar origin",
          "[feature:wiring][feature:variadic-wiring][definition:function][series:tsb]") {
    auto requirement_saw_scalar = false;
    const auto receiver = graph([](wp<TSB<SCHEMA>, var_kwargs> values) {
        REQUIRE(values.size() == 1);
        CHECK(values[0].is_scalar());
        CHECK(scalar_cast<i64>(values[0].scalar()).value() == 7);
    });
    const auto forward = graph(
        infer<schema_type<SCHEMA>> = [](const WiringArguments &) -> const SchemaType & {
            return TSB<InferredScalarField>::type().schema_type();
        },
        require = [&](const WiringArguments &arguments) {
            const auto value = arguments.scalar("value");
            requirement_saw_scalar = value && scalar_cast<i64>(*value).value() == 7;
            return accept;
        },
        [receiver](wp<TSB<SCHEMA>, var_kwargs> values) { receiver(kwargs(values)); });

    testing::test_wiring([&] { forward("value"_n = i64{7}); });
    CHECK(requirement_saw_scalar);
}

TEST_CASE("aggregate graph inference overrides an automatically inferred variadic schema",
          "[feature:wiring][feature:type-system][definition:aggregate][declaration:generic][series:tsb]") {
    const auto passthrough = graph<InferredAggregateGraph>();

    testing::test_wiring([&] {
        const auto output = passthrough("integer"_n = i64{7}, "ratio"_n = 0.5);
        CHECK(&output.type() == &TSB<InferredBundle>::type());
    });
}

TEST_CASE("callable node inference supplies a contextual variadic TSB type",
          "[feature:wiring][feature:type-system][definition:function][declaration:generic][series:tsb]") {
    const auto consume = node(
        eval = [](In<TSB<SCHEMA>, var_kwargs>, Out<TS<i64>> output) { output.set(i64{1}); },
        infer<schema_type<SCHEMA>> = inferred_bundle_schema);

    testing::test_wiring([&] {
        const auto output = consume("integer"_n = i64{7}, "ratio"_n = 0.5);
        CHECK(&output.type() == &TS<i64>::type());
    });
}

TEST_CASE("inference callbacks run in registration order",
          "[feature:wiring][feature:type-system][definition:function][declaration:generic]") {
    const auto inferred = node(
        eval = [](Out<TS<ORDERED_SECOND>>) {},
        infer<ORDERED_FIRST> = []() -> const ScalarType & { return int64_type(); },
        infer<ORDERED_SECOND> = [](const WiringArguments &arguments) -> const ScalarType & {
            const auto *mapping = arguments.type_map().find(ORDERED_FIRST::type());
            REQUIRE(mapping != nullptr);
            const auto *type = std::get_if<const Type *>(mapping);
            REQUIRE(type != nullptr);
            return type_cast<ScalarType>(**type);
        });

    testing::test_wiring([&] {
        const auto output = inferred();
        CHECK(&output.type() == &TS<i64>::type());
    });
}

TEST_CASE("inference overrides an automatic input mapping and keeps its viable materialisation branch",
          "[feature:wiring][feature:wiring-materialisation][feature:type-system][definition:function]") {
    const auto prefer_double = graph(
        infer<OVERRIDDEN_INPUT> = []() -> const ScalarType & { return double_type(); },
        [](wp<TS<OVERRIDDEN_INPUT>> value) { return value; });
    const auto integer_source = node([](Out<TS<i64>>) {});
    const auto double_source = node([](Out<TS<double>>) {});

    testing::test_wiring([&] {
        const auto integer = integer_source();
        const auto floating = double_source();
        auto input = WiringContext::current().wiring().create_wp<TS<i64>>(integer);
        input.materialisation_option<TS<i64>>([integer] { return integer; }, 0.0);
        input.materialisation_option<TS<double>>([floating] { return floating; }, 1.0);

        CHECK(&prefer_double(input).type() == &TS<double>::type());
    });
}

TEST_CASE("aggregate node inference supplies a contextual variadic TSB type",
          "[feature:wiring][feature:type-system][definition:aggregate][declaration:generic][series:tsb]") {
    const auto consume = node<InferredAggregateNode>();

    testing::test_wiring([&] {
        const auto output = consume("integer"_n = i64{7}, "ratio"_n = 0.5);
        CHECK(&output.type() == &TS<i64>::type());
    });
}

TEST_CASE("operator inference selects the lowest-cost materialisation and rejects equal-cost outputs",
          "[feature:wiring][feature:wiring-materialisation][feature:type-system][definition:function]") {
    const auto infer_output = [](const WiringArguments &arguments) -> const ScalarType & {
        const auto *mapping = arguments.type_map().find(MATERIALISED_INPUT::type());
        REQUIRE(mapping != nullptr);
        const auto *input = std::get_if<const Type *>(mapping);
        REQUIRE(input != nullptr);
        return *input == &int64_type() ? bool_type() : string_type();
    };
    const auto infer_from_input = node(
        eval = [](In<TS<MATERIALISED_INPUT>>, Out<TS<MATERIALISED_OUTPUT>>) {},
        infer<MATERIALISED_OUTPUT> = infer_output);
    auto operation = operator_<auto(TS<MATERIALISED_INPUT>) -> TS<MATERIALISED_OUTPUT>>{"materialised_inference",
                                                                                      {"value"}};
    operation.overload(infer_from_input);
    auto equal_cost_operation =
        operator_<auto(TS<MATERIALISED_INPUT>) -> TS<MATERIALISED_OUTPUT>>{"equal_cost_inference", {"value"}};
    equal_cost_operation.overload(infer_from_input);

    testing::test_wiring([&] {
        const auto integer_source = node([](Out<TS<i64>>) {})();
        const auto double_source = node([](Out<TS<double>>) {})();
        auto input = WiringContext::current().wiring().create_wp<TS<i64>>(integer_source);
        input.materialisation_option<TS<i64>>([integer_source] { return integer_source; }, 0.0);
        input.materialisation_option<TS<double>>([double_source] { return double_source; }, 1.0);

        const auto output = operation(input);
        CHECK(&output.type() == &TS<bool>::type());

        auto equal_cost_input = WiringContext::current().wiring().create_wp<TS<i64>>(integer_source);
        equal_cost_input.materialisation_option<TS<i64>>([integer_source] { return integer_source; }, 0.0);
        equal_cost_input.materialisation_option<TS<double>>([double_source] { return double_source; }, 0.0);
        CHECK_THROWS_AS(equal_cost_operation(equal_cost_input), WiringError);
    });
}

TEST_CASE("an inference error for one materialisation form keeps other forms viable",
          "[feature:wiring][feature:wiring-materialisation][feature:type-system][definition:function]") {
    const auto infer_output = [](const WiringArguments &arguments) -> const ScalarType & {
        const auto *mapping = arguments.type_map().find(MATERIALISED_INPUT::type());
        REQUIRE(mapping != nullptr);
        const auto *input = std::get_if<const Type *>(mapping);
        REQUIRE(input != nullptr);
        if (*input == &int64_type()) {
            throw TypeResolutionError{TypeResolutionErrorCode::mismatch, util::symbol{"value"},
                                      "this materialisation form is not supported"};
        }
        return string_type();
    };
    const auto infer_from_input = node(
        eval = [](In<TS<MATERIALISED_INPUT>>, Out<TS<MATERIALISED_OUTPUT>>) {},
        infer<MATERIALISED_OUTPUT> = infer_output);
    auto operation = operator_<auto(TS<MATERIALISED_INPUT>) -> TS<MATERIALISED_OUTPUT>>{
        "inference_materialisation_rejection", {"value"}};
    operation.overload(infer_from_input);

    testing::test_wiring([&] {
        const auto integer_source = node([](Out<TS<i64>>) {})();
        const auto double_source = node([](Out<TS<double>>) {})();
        auto input = WiringContext::current().wiring().create_wp<TS<i64>>(integer_source);
        input.materialisation_option<TS<i64>>([integer_source] { return integer_source; }, 0.0);
        input.materialisation_option<TS<double>>([double_source] { return double_source; }, 1.0);

        CHECK(&operation(input).type() == &TS<string>::type());
    });
}

TEST_CASE("a completion error for one inferred materialisation form keeps other forms viable",
          "[feature:wiring][feature:wiring-materialisation][feature:type-system][definition:function]") {
    const auto infer_output = [](const WiringArguments &arguments) -> const ScalarType & {
        const auto *mapping = arguments.type_map().find(MATERIALISED_INPUT::type());
        REQUIRE(mapping != nullptr);
        const auto *input = std::get_if<const Type *>(mapping);
        REQUIRE(input != nullptr);
        return *input == &int64_type() ? bool_type() : string_type();
    };
    const auto require_supported_input = [](const WiringArguments &arguments) -> RequirementResult {
        const auto *mapping = arguments.type_map().find(MATERIALISED_INPUT::type());
        REQUIRE(mapping != nullptr);
        const auto *input = std::get_if<const Type *>(mapping);
        REQUIRE(input != nullptr);
        if (*input == &int64_type()) {
            throw WiringError{"this materialisation form cannot complete"};
        }
        return accept;
    };
    const auto infer_from_input = node(
        eval = [](In<TS<MATERIALISED_INPUT>>, Out<TS<MATERIALISED_OUTPUT>>) {},
        require = require_supported_input,
        infer<MATERIALISED_OUTPUT> = infer_output);
    auto operation = operator_<auto(TS<MATERIALISED_INPUT>) -> TS<MATERIALISED_OUTPUT>>{
        "completion_error_materialisation", {"value"}};
    operation.overload(infer_from_input);

    testing::test_wiring([&] {
        const auto integer_source = node([](Out<TS<i64>>) {})();
        const auto double_source = node([](Out<TS<double>>) {})();
        auto input = WiringContext::current().wiring().create_wp<TS<i64>>(integer_source);
        input.materialisation_option<TS<i64>>([integer_source] { return integer_source; }, 0.0);
        input.materialisation_option<TS<double>>([double_source] { return double_source; }, 1.0);

        CHECK(&operation(input).type() == &TS<string>::type());
    });
}

TEST_CASE("a no-argument resolver remains available without a wiring argument view",
          "[feature:wiring][feature:type-system][definition:function]") {
    const auto signature = Signature{
        util::symbol{"fallback"}, std::vector<Parameter>{}, TS<FALLBACK_RESOLVED>::type(),
        std::vector<VariableResolver>{details::variable_resolver<FALLBACK_RESOLVED>(
            []() -> const ScalarType & { return int64_type(); })}};

    const auto resolved = signature.resolve_with_type_map(std::span<const Type *const>{});
    CHECK(resolved.signature.output == &TS<i64>::type());
}

} // namespace
