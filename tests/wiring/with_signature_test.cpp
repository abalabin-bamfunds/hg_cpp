#include <hg/graph.hpp>
#include <hg/node.hpp>
#include <hg/run_graph.hpp>
#include <hg/time_series/time_series_variable.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/with_signature.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <type_traits>
#include <utility>

namespace {

using namespace hg;
using namespace hg::literals;

using RESULT = TimeSeriesVariable<"WITH_SIGNATURE_RESULT">;

template <template <typename, auto...> typename Field>
using VALUES = BundleSchemaVariableDeclaration<"WITH_SIGNATURE_VALUES", Field>;

template <template <typename, auto...> typename Field>
using POSITIONAL = BundleSchemaVariableDeclaration<"WITH_SIGNATURE_POSITIONAL", Field>;

using ADDITIONAL_TYPE = ScalarVariable<"WITH_SIGNATURE_ADDITIONAL_TYPE">;

class AdditionalTypeWiringDefinition final : public WiringDefinition {
  public:
    explicit AdditionalTypeWiringDefinition(bool &resolved_before_requirement)
        : signature_{util::symbol{"additional_type_target"},
                     {{util::symbol{"value"}, &TS<i64>::type()}}, TS<i64>::type()},
          resolved_before_requirement_{resolved_before_requirement} {}

    const Signature &signature() const final { return signature_; }

    void resolve_additional_types(const TypeMap &type_map) const final {
        const auto *mapping = type_map.find(details::scalar_variable_instance<ADDITIONAL_TYPE>());
        const auto *resolved = mapping == nullptr ? nullptr : std::get_if<const Type *>(mapping);
        resolved_before_requirement_ = resolved != nullptr && *resolved == &int64_type();
    }

    RequirementResult check_requirements(const WiringArguments &) const final {
        return resolved_before_requirement_ ? accept : reject("additional type was not resolved");
    }

    std::optional<WiringPoint> wire(const WiringTemplate &, GraphWiring &, ResolvedSignature,
                                    const WiringArguments &,
                                    std::span<const WiringArgument> arguments) const final {
        return arguments.front().time_series();
    }

  private:
    Signature signature_;
    bool &resolved_before_requirement_;
};

} // namespace

TEST_CASE("with_signature gives a positional variadic graph a fixed call signature",
          "[feature:wiring][feature:variadic-wiring][definition:function][series:value]") {
    const auto add = node([](i64 left, i64 right) { return left + right; });

    const auto variadic = graph("name"_n = "variadic_add", [=](wp<TSB<VALUES>, var_args> values) -> wp<TS<i64>> {
        return add(values[0].time_series(), values[1].time_series());
    });
    const auto signature = Signature{util::symbol{"add"},
                                     {{util::symbol{"left"}, &TS<i64>::type()},
                                      {util::symbol{"right"}, &TS<i64>::type()}},
                                     TS<i64>::type()};
    const auto callable = with_signature(variadic, signature);

    static_assert(std::same_as<std::remove_cvref_t<decltype(callable)>, std::remove_cvref_t<decltype(variadic)>>);
    static_assert(std::same_as<decltype(callable(std::declval<wp<TS<i64>>>(), std::declval<wp<TS<i64>>>())),
                               wp<TS<i64>>>);
    CHECK(callable.signature().parameter_count() == 2);
    CHECK(callable.signature().parameter(0).name.text() == "left");
    CHECK(callable.signature().parameter(1).name.text() == "right");

    const auto actual = hg::run_graph(callable, {1, 2}, {10, 20});
    CHECK(actual.equals<i64>({11, 22}));
}

TEST_CASE("with_signature forwards fixed parameter names to a named variadic graph",
          "[feature:wiring][feature:variadic-wiring][definition:function][schema:named]") {
    const auto add = node([](i64 left, i64 right) { return left + right; });

    const auto variadic = graph("name"_n = "named_add",
                                [=](wp<TSB<POSITIONAL>, var_args> positional,
                                    wp<TSB<VALUES>, var_kwargs> values) -> wp<TS<i64>> {
                                    CHECK(positional.size() == 0);
                                    return add(values["0"].time_series(), values["right"].time_series());
                                });
    const auto signature = Signature{util::symbol{"add"},
                                     {{util::symbol{"0"}, &TS<i64>::type()},
                                      {util::symbol{"right"}, &TS<i64>::type()}},
                                     TS<i64>::type()};
    const auto callable = with_signature(variadic, signature);

    const auto actual = hg::run_graph(callable, {1, 2}, {10, 20});
    CHECK(actual.equals<i64>({11, 22}));
}

TEST_CASE("with_signature gives a variadic node a fixed call signature",
          "[feature:wiring][feature:variadic-wiring][definition:function][series:tsb]") {
    const auto count = node([](In<TSB<VALUES>, var_args> values, Out<TS<i64>> output) {
        output.set(static_cast<i64>(values.size()));
    });
    const auto signature = Signature{util::symbol{"count"},
                                     {{util::symbol{"first"}, &TS<i64>::type()},
                                      {util::symbol{"second"}, &TS<i64>::type()}},
                                     TS<i64>::type()};
    const auto callable = with_signature(count, signature);

    const auto actual = hg::run_graph(callable, {1, 2}, {10, 20});
    CHECK(actual.equals<i64>({2, 2}));
}

TEST_CASE("with_signature forwards positional-only parameters as positional arguments",
          "[feature:wiring][feature:wiring-defaults][definition:function][series:value]") {
    const auto target = graph({{"value"_n, positional_only}}, [](wp<TS<i64>> value) { return value; });
    const auto callable = with_signature(target, target.signature());

    CHECK(run_graph(callable, {1, 2, 3}).equals<i64>({1, 2, 3}));
}

TEST_CASE("with_signature checks its declared output type",
          "[feature:wiring][feature:variadic-wiring][definition:function][series:value]") {
    const auto source = node([](Out<TS<i64>> output) { output.set(1); });

    const auto variadic = graph("name"_n = "wrong_output", [=](wp<TSB<VALUES>, var_args>) { return source(); });
    const auto signature = Signature{util::symbol{"wrong_output"},
                                     {{util::symbol{"input"}, &TS<i64>::type()}}, TS<float>::type()};
    const auto callable = with_signature(variadic, signature);

    auto wiring = GraphWiring{};
    const auto context = WiringContext{wiring};
    CHECK_THROWS_AS(callable(source()), WiringError);
}

TEST_CASE("with_signature and type configuration preserve bindings in either order",
          "[feature:wiring][feature:type-system][definition:function]") {
    const auto identity = graph<RESULT>("name"_n = "generic_identity",
                                        [](wp<RESULT> value) -> wp<RESULT> { return value; });

    const auto signed_identity = with_signature(identity, identity.signature());
    const auto signed_then_configured = signed_identity[type<RESULT> = type<TS<i64>>];

    const auto configured_identity = identity[type<RESULT> = type<TS<i64>>];
    const auto configured_then_signed = with_signature(configured_identity, configured_identity.signature());

    const auto nested_signature = with_signature(signed_identity, signed_identity.signature());
    const auto nested_then_configured = nested_signature[type<RESULT> = type<TS<i64>>];

    const auto verify = [](const auto &callable) {
        REQUIRE(callable.signature().parameter_count() == 1);
        CHECK(callable.signature().parameter(0).type == &TS<i64>::type());
        REQUIRE(callable.signature().output() != nullptr);
        CHECK(callable.signature().output() == &TS<i64>::type());
        CHECK(hg::run_graph(callable, {1, 2, 3}).template equals<i64>({1, 2, 3}));
    };

    verify(signed_then_configured);
    verify(configured_then_signed);
    verify(nested_then_configured);
}

TEST_CASE("with_signature preserves target input points during form selection",
          "[feature:wiring][feature:wiring-materialisation][definition:function]") {
    const auto source = node([](Out<TS<i64>>) {});
    const auto float_source = node([](Out<TS<float>>) {});
    using INPUT = Union<"WITH_SIGNATURE_INPUT", TS<i64>, TS<float>>;
    const auto target = graph("name"_n = "preserving_target",
                              [](wp<INPUT> value) -> wp<TS<i64>> { return value.as<TS<i64>>(); });

    {
        auto wiring = GraphWiring{};
        const auto context = WiringContext{wiring};
        auto deferred = wiring.create_wp<TS<i64>>(source());
        deferred.materialisation_option<TS<float>>(
            [float_source](wp<TS<i64>>) { return float_source(); }, 0.0);

        const auto direct_result = target(deferred);
        REQUIRE(direct_result.has_output());
        CHECK_FALSE(wiring.materialisation_required(deferred, TS<float>::type()));
    }

    {
        auto wiring = GraphWiring{};
        const auto context = WiringContext{wiring};
        auto deferred = wiring.create_wp<TS<i64>>(source());
        deferred.materialisation_option<TS<float>>(
            [float_source](wp<TS<i64>>) { return float_source(); }, 0.0);
        const auto public_signature =
            Signature{util::symbol{"public_float"}, {{util::symbol{"value"}, &TS<float>::type()}},
                      TS<i64>::type()};
        const auto callable = with_signature(target, public_signature);

        const auto forwarded_result = callable(deferred);
        REQUIRE(forwarded_result.has_output());
        CHECK_FALSE(wiring.materialisation_required(deferred, TS<float>::type()));
    }
}

TEST_CASE("with_signature maps public argument names to target context parameter names",
          "[feature:wiring][feature:context-time-series]") {
    const auto target_node = node([](In<TS<float>, "target_context"_n, context>, In<TS<float>, "input"_n>,
                                     Out<TS<bool>>) {});
    auto parameters = std::vector<Parameter>{
        {util::symbol{"ambient"}, &TS<float>::type()},
        {util::symbol{"value"}, &TS<float>::type()},
    };
    const auto signature = Signature{util::symbol{"public_signature"}, std::move(parameters), TS<bool>::type()};
    const auto callable = with_signature(target_node, signature);
    const auto provider = node([](i64, Out<TS<float>>) {});
    auto wiring = GraphWiring{};
    const auto context = WiringContext{wiring};
    const auto explicit_context = provider(1);
    const auto input = provider(2);
    const auto arguments = std::array{
        WiringArgument{util::symbol{"ambient"}, explicit_context},
        WiringArgument{input},
    };

    const auto result = static_cast<const WiringTemplate &>(callable)(std::span<const WiringArgument>{arguments});

    REQUIRE(result);
    wiring.finalize();
    const auto &wired_target = wiring.nodes().back();
    REQUIRE(wired_target.inputs().size() == 2);
    CHECK(wiring.input_consumes(wired_target.inputs()[0], explicit_context));
    CHECK(wiring.input_consumes(wired_target.inputs()[1], input));
}

TEST_CASE("with_signature lets target requirements reject an overload before fallback selection",
          "[feature:wiring][feature:operator]") {
    using namespace hg::literals;

    const auto source = node([](Out<TS<float>>) {});
    auto selected = std::string_view{};
    const auto integer_source = node([](Out<TS<i64>>) {});
    const auto rejecting = graph(
        "name"_n = "rejecting_target",
        require = [](const WiringArguments &) { return reject("target rejected this value"); },
        [&](wp<TS<i64>>) { selected = "rejected"; return source(); });
    const auto fallback = graph("name"_n = "fallback_target", [&](wp<TS_T>) {
        selected = "fallback";
        return source();
    });
    auto operation = operator_<auto(TS_T) -> TS<float>>{"forwarded_requirement", {"value"}};
    operation.overload(with_signature(rejecting, rejecting.signature()));
    operation.overload(fallback);

    auto wiring = GraphWiring{};
    const auto context = WiringContext{wiring};
    const auto result = operation(integer_source());

    REQUIRE(result.has_output());
    CHECK(selected == "fallback");
}

TEST_CASE("with_signature preserves the public path name and evaluates the target label once",
          "[feature:wiring][feature:operator]") {
    const auto identity = node([](i64 value) { return value; });
    const auto source = node([](Out<TS<i64>>) {});
    auto label_calls = 0;
    const auto target = graph(
        "name"_n = "target_graph", "label"_n = [&](wp<TS<i64>>) {
            ++label_calls;
            return std::string{"target-label"};
        },
        [=](wp<TS<i64>> value) -> wp<TS<i64>> { return identity(value); });
    const auto public_signature = target.signature().with_name(util::symbol{"public_wrapper"});
    const auto callable = with_signature(target, public_signature);

    auto direct_wiring = GraphWiring{};
    {
        const auto context = WiringContext{direct_wiring};
        (void)callable(source());
    }
    direct_wiring.finalize();
    REQUIRE(label_calls == 1);
    REQUIRE(direct_wiring.nodes().size() == 2);
    const auto &direct_path = direct_wiring.nodes().back().path();
    REQUIRE(direct_path.parent != nullptr);
    CHECK(direct_path.parent->name.text() == "public_wrapper");
    CHECK(direct_path.parent->label.text() == "target-label");

    auto operation = operator_<auto(TS<i64>) -> TS<i64>>{"outer_operator", {"value"}};
    operation.overload(with_signature(target, target.signature().with_name(util::symbol{"inner_wrapper"})));
    auto operator_wiring = GraphWiring{};
    {
        const auto context = WiringContext{operator_wiring};
        (void)operation(source());
    }
    operator_wiring.finalize();
    CHECK(label_calls == 2);
    REQUIRE(operator_wiring.nodes().size() == 2);
    const auto &operator_path = operator_wiring.nodes().back().path();
    REQUIRE(operator_path.parent != nullptr);
    CHECK(operator_path.parent->name.text() == "outer_operator");
    CHECK(operator_path.parent->label.text() == "target-label");

    const auto wrapped_operation =
        with_signature(operation, operation.signature().with_name(util::symbol{"public_operator"}));
    auto wrapped_operation_wiring = GraphWiring{};
    {
        const auto context = WiringContext{wrapped_operation_wiring};
        (void)wrapped_operation(source());
    }
    wrapped_operation_wiring.finalize();
    CHECK(label_calls == 3);
    REQUIRE(wrapped_operation_wiring.nodes().size() == 2);
    const auto &wrapped_operator_path = wrapped_operation_wiring.nodes().back().path();
    REQUIRE(wrapped_operator_path.parent != nullptr);
    CHECK(wrapped_operator_path.parent->name.text() == "public_operator");
    CHECK(wrapped_operator_path.parent->label.text() == "target-label");
}

TEST_CASE("forwarded scalar requirements reject before operator fallback and do not reuse a cached selection",
          "[feature:wiring][feature:operator]") {
    const auto source = node([](Out<TS<i64>>) {});
    auto selected = std::string_view{};
    const auto guarded = graph(
        "name"_n = "guarded_scalar",
        require = [](const WiringArguments &arguments) {
            const auto value = scalar_cast<i64>(*arguments.scalar(0)).value();
            return value % 2 == 0 ? accept : reject("odd values are rejected");
        },
        [&](i64) {
            selected = "forwarded";
            return source();
        });
    const auto forwarded = with_signature(guarded, guarded.signature().with_name(util::symbol{"public_guarded"}));
    const auto fallback = graph("name"_n = "scalar_fallback", [&](std::optional<i64>) {
        selected = "fallback";
        return source();
    });
    auto operation = operator_<auto(i64) -> TS<i64>>{"scalar_forwarding", {"value"}};
    operation.overload(forwarded);
    operation.overload(fallback);

    auto wiring = GraphWiring{};
    const auto context = WiringContext{wiring};
    REQUIRE(operation(1).has_output());
    CHECK(selected == "fallback");
    REQUIRE(operation(2).has_output());
    CHECK(selected == "forwarded");
}

TEST_CASE("a forwarded overload with invalid target arity allows operator fallback",
          "[feature:wiring][feature:operator]") {
    const auto source = node([](Out<TS<i64>>) {});
    const auto one_argument = graph("name"_n = "one_argument", [=](wp<TS<i64>>) { return source(); });
    auto public_signature = Signature{
        util::symbol{"two_argument_wrapper"},
        {{util::symbol{"first"}, &TS<i64>::type()}, {util::symbol{"second"}, &TS<i64>::type()}},
        TS<i64>::type()};
    const auto invalid_forward = with_signature(one_argument, public_signature);
    auto selected = false;
    const auto fallback = graph("name"_n = "two_argument_fallback",
                                [&](wp<TS<i64>>, wp<TS<i64>>) {
                                    selected = true;
                                    return source();
                                });
    auto operation = operator_<auto(TS<i64>, TS<i64>) -> TS<i64>>{"arity_fallback", {"first", "second"}};
    operation.overload(invalid_forward);
    operation.overload(fallback);

    auto wiring = GraphWiring{};
    const auto context = WiringContext{wiring};
    const auto result = operation(source(), source());
    REQUIRE(result.has_output());
    CHECK(selected);
}

TEST_CASE("a forwarded target requirement exception remains a callback failure",
          "[feature:wiring][feature:operator]") {
    const auto source = node([](Out<TS<i64>>) {});
    auto fallback_calls = 0;
    const auto throwing = graph(
        "name"_n = "throwing_requirement",
        require = [](const WiringArguments &) -> RequirementResult {
            throw TypeResolutionError{TypeResolutionErrorCode::mismatch, util::symbol{"value"},
                                      "requirement resolution failed"};
        },
        [=](wp<TS<i64>>) { return source(); });
    const auto forwarded = with_signature(throwing, throwing.signature());
    const auto fallback = graph("name"_n = "callback_fallback", [&](wp<TS<i64>>) {
        ++fallback_calls;
        return source();
    });
    auto operation = operator_<auto(TS<i64>) -> TS<i64>>{"callback_failure", {"value"}};
    operation.overload(forwarded);
    operation.overload(fallback);

    auto wiring = GraphWiring{};
    const auto context = WiringContext{wiring};
    try {
        (void)operation(source());
        FAIL("expected the forwarded requirement callback to fail");
    } catch (const WiringError &error) {
        CHECK(std::string{error.what()}.contains("requirement resolution failed"));
        REQUIRE(error.diagnostic());
        REQUIRE_FALSE(error.diagnostic()->candidates.empty());
        CHECK(error.diagnostic()->candidates.back().stage == WiringFailureStage::callback);
    }
    CHECK(fallback_calls == 0);
}

TEST_CASE("forwarded target additional type resolution runs before requirements",
          "[feature:wiring][feature:type-system]") {
    auto resolved_before_requirement = false;
    auto target = WiringTemplate{std::make_shared<AdditionalTypeWiringDefinition>(resolved_before_requirement)};
    auto type_map = TypeMap{};
    type_map.set(details::scalar_variable_instance<ADDITIONAL_TYPE>(), static_cast<const Type *>(&int64_type()));
    target.configure_type_map(std::move(type_map));
    const auto public_signature =
        Signature{util::symbol{"public_additional_type"}, {{util::symbol{"input"}, &TS<i64>::type()}},
                  TS<i64>::type()};
    const auto callable = with_signature(target, public_signature);
    const auto source = node([](Out<TS<i64>>) {});

    auto wiring = GraphWiring{};
    const auto context = WiringContext{wiring};
    REQUIRE(callable(source()).has_value());
    CHECK(resolved_before_requirement);
}

TEST_CASE("a forwarded non-preserving generic target resolves against its selected public form",
          "[feature:wiring][feature:wiring-materialisation][feature:type-system]") {
    using VALUE = ScalarVariable<"WITH_SIGNATURE_SELECTED_VALUE">;
    const auto source = node([](Out<TS<i64>>) {});
    const auto float_source = node([](Out<TS<float>>) {});
    auto materialisation_calls = 0;
    const auto target = node([](In<TS<VALUE>> input, Out<TS<VALUE>> output) { output.copy(input); });
    const auto public_signature =
        Signature{util::symbol{"public_float_identity"}, {{util::symbol{"value"}, &TS<float>::type()}},
                  TS<float>::type()};
    const auto callable = with_signature(target, public_signature);
    auto wiring = GraphWiring{};
    {
        const auto context = WiringContext{wiring};
        const auto deferred = wiring.create_wp<TS<i64>>(source());
        deferred.materialisation_option<TS<float>>(
            [&](wp<TS<i64>>) {
                ++materialisation_calls;
                return float_source();
            },
            0.0);
        (void)callable(deferred);
    }

    wiring.finalize();
    const auto wired_target = std::ranges::find_if(wiring.nodes(), [&](const auto &candidate) {
        return candidate.node_template().definition() == target.definition();
    });
    REQUIRE(wired_target != wiring.nodes().end());
    CHECK(wired_target->signature().parameters[0].type == &TS<float>::type());
    CHECK(materialisation_calls == 1);
}

TEST_CASE("forwarded reference adaptation is charged once across the public and target signatures",
          "[feature:wiring][feature:wiring-materialisation][feature:reference][feature:operator]") {
    const auto source = node([](Out<TS<i64>>) {});
    const auto target = node([](In<REF<TS<i64>>>, Out<TS<i64>> output) { output.set(1); });
    const auto forwarded = with_signature(target, target.signature().with_name(util::symbol{"public_ref"}));
    auto operation = operator_<auto(REF<TS<i64>>) -> TS<i64>>{"forwarded_ref_cost", {"value"}};
    operation.overload(forwarded);
    operation.overload(target);

    auto wiring = GraphWiring{};
    const auto context = WiringContext{wiring};
    const auto deferred = wiring.create_wp<TS<i64>>(source());
    deferred.materialisation_option<TS<i64>>([](wp<TS<i64>> value) { return value; }, 0.0);

    CHECK_THROWS_WITH(operation(deferred), Catch::Matchers::ContainsSubstring("Ambiguous operator"));
}

TEST_CASE("operator resolution preserves distinct nested forwarded bindings",
          "[feature:wiring][feature:wiring-materialisation][feature:operator]") {
    using INPUT = Union<"WITH_SIGNATURE_FORWARDING_OPERATOR_INPUT", TS<i64>, TS<float>>;
    const auto source = node([](Out<TS<i64>>) {});
    const auto float_source = node([](Out<TS<float>>) {});
    const auto target = graph(
        "name"_n = "preserving_nested_target",
        [=](const WiringArguments &, wp<INPUT>) -> wp<TS<i64>> { return source(); });
    const auto public_signature =
        Signature{util::symbol{"public_identity"}, {{util::symbol{"value"}, &TS<i64>::type()}}, TS<i64>::type()};
    const auto forwarded = with_signature(target, public_signature);

    {
        auto wiring = GraphWiring{};
        const auto context = WiringContext{wiring};
        const auto deferred = wiring.create_wp<TS<i64>>(source());
        deferred.materialisation_option<TS<i64>>([](wp<TS<i64>> value) { return value; }, 0.0);
        deferred.materialisation_option<TS<float>>([&](wp<TS<i64>>) { return float_source(); }, 0.0);

        CHECK_THROWS_WITH(forwarded(deferred), Catch::Matchers::ContainsSubstring("equal-cost"));
    }

    {
        auto wiring = GraphWiring{};
        const auto context = WiringContext{wiring};
        const auto deferred = wiring.create_wp<TS<i64>>(source());
        deferred.materialisation_option<TS<i64>>([](wp<TS<i64>> value) { return value; }, 0.0);
        deferred.materialisation_option<TS<float>>([&](wp<TS<i64>>) { return float_source(); }, 0.0);
        auto operation = operator_<auto(TS<i64>) -> TS<i64>>{"forwarded_nested_binding", {"value"}};
        operation.overload(forwarded);

        CHECK_THROWS_WITH(operation(deferred), Catch::Matchers::ContainsSubstring("Ambiguous operator"));
    }
}

TEST_CASE("a forwarded preserved input does not pay for an unused advertised form",
          "[feature:wiring][feature:wiring-materialisation][feature:operator]") {
    using INPUT = Union<"WITH_SIGNATURE_COST_INPUT", TS<i64>, TS<float>>;
    const auto source = node([](Out<TS<i64>>) {});
    const auto float_source = node([](Out<TS<float>>) {});
    auto selected = std::string_view{};
    auto materialisation_calls = 0;
    const auto preserving = graph("name"_n = "preserving_cost_target", [&](wp<INPUT>) {
        selected = "preserving";
        return source();
    });
    const auto fallback = node([](float) { return i64{0}; });
    const auto public_signature =
        Signature{util::symbol{"public_float"}, {{util::symbol{"value"}, &TS<float>::type()}}, TS<i64>::type()};
    auto operation = operator_<auto(TS<float>) -> TS<i64>>{"preservation_cost", {"value"}};
    operation.overload(with_signature(preserving, public_signature));
    operation.overload(fallback);

    auto wiring = GraphWiring{};
    const auto context = WiringContext{wiring};
    const auto deferred = wiring.create_wp<TS<i64>>(source());
    deferred.materialisation_option<TS<float>>(
        [&](wp<TS<i64>>) {
            ++materialisation_calls;
            return float_source();
        },
        100.0);

    REQUIRE(operation(deferred).has_output());
    CHECK(selected == "preserving");
    CHECK(materialisation_calls == 0);
    CHECK_FALSE(wiring.materialisation_required(deferred, TS<float>::type()));
}
