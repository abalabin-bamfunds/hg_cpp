#include <hg/details/try_except_wiring.hpp>

#include <hg/graph.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/node/node_error.hpp>
#include <hg/node/node_template.hpp>
#include <hg/operators.hpp>
#include <hg/scalar/value.hpp>
#include <hg/time_series/cpp_runtime_type.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/tsb/tsb_runtime_type.hpp>
#include <hg/time_series/tsb/tsb_type.hpp>
#include <hg/type/time_series_bundle_type.hpp>
#include <hg/type/time_series_reference_type.hpp>
#include <hg/type/time_series_variable.hpp>
#include <hg/type/type_map.hpp>
#include <hg/try_except.hpp>

#include <array>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace hg {

operator_<auto(Opaque<const NodeTemplate *>, TSB<details::TRY_EXCEPT_POSITIONAL>,
              TSB<details::TRY_EXCEPT_NAMED>) -> TS_T,
          details::try_except_operator_implementation>
    try_except{"try_except", {"__try_except_node_template", "args", "kwargs"}};

namespace {

const auto register_try_except_graph = [] {
    auto implementation = graph(
        {WiringParameter{"__try_except_node_template"}, WiringParameter{"args"}, WiringParameter{"kwargs"}},
        [](Scalar<Opaque<const NodeTemplate *>> node_template,
           wp<TSB<details::TRY_EXCEPT_POSITIONAL>, var_args, optional> positional,
           wp<TSB<details::TRY_EXCEPT_NAMED>, var_kwargs, optional> named) -> wp<TS_T> {
            auto supplied = std::vector<WiringArgument>{};
            details::append_wiring_arguments(supplied, args(positional));
            details::append_wiring_arguments(supplied, kwargs(named));
            return details::wire_try_except(*node_template.value(), supplied);
        });
    try_except.overload(std::move(implementation));
    return true;
}();

} // namespace

namespace details {

WiringPoint wire_try_except(const NodeTemplate &node_template, std::span<const WiringArgument> supplied) {
    using namespace hg::literals;

    const auto option_name = util::symbol{"invalidate_output"};
    auto invalidate_output = false;
    auto option_seen = false;
    auto node_arguments = std::vector<WiringArgument>{};
    node_arguments.reserve(supplied.size());
    for (const auto &argument : supplied) {
        if (argument.name() == option_name) {
            if (option_seen) {
                throw WiringError{"try_except received invalidate_output more than once"};
            }
            option_seen = true;
            if (&argument.type() != &cpp_scalar_type<bool>()) {
                throw WiringError{"try_except invalidate_output must be a bool"};
            }
            if (argument.present()) {
                invalidate_output = scalar_cast<bool>(argument.scalar()).value();
            }
            continue;
        }
        node_arguments.push_back(WiringArgument::borrow(argument));
    }

    auto &wiring = WiringContext::current().wiring();
    const auto &error_type = TS<NodeError>::type();
    const auto &error_runtime_type = cpp_time_series_runtime_type<TS<NodeError>>();
    const auto capture_builder = [&](const ResolvedSignature &signature,
                                      const TimeSeriesRuntimeType *output_runtime_type)
        -> std::optional<NodeExceptionCapture> {
        const auto has_runtime_evaluation = node_template.evaluation_function(signature) != nullptr &&
                                           !node_template.constant_output(signature) &&
                                           !node_template.default_output(signature) &&
                                           !node_template.produces_nothing(signature);

        if (signature.output != nullptr && type_cast<TimeSeriesReferenceType>(signature.output) != nullptr) {
            throw WiringError{"try_except does not support root reference outputs"};
        }
        if (signature.output == nullptr && invalidate_output) {
            throw WiringError{"try_except cannot invalidate the output of a sink"};
        }
        if (signature.output != nullptr && invalidate_output &&
            (&signature.output->with_guarantee_limit(TimeSeriesGuarantee::deduplicated) != signature.output ||
             !signature.output->supports_invalidation())) {
            throw WiringError{"try_except cannot invalidate an output whose guarantee prohibits invalidation"};
        }
        if (!has_runtime_evaluation) {
            return std::nullopt;
        }
        if (signature.output == nullptr) {
            return NodeExceptionCapture{&error_type, &error_runtime_type, 0, false};
        }

        auto type_map = TypeMap{};
        type_map.set(TimeSeriesVariableInstance<TS_T>::get(), &signature.output->target_type());
        const auto &published_type = type_cast<TimeSeriesBundleType>(
            TSB<details::TryCatchBundle>::type().resolve(type_map));
        const auto &implementation_runtime_type = output_runtime_type != nullptr
                                                      ? *output_runtime_type
                                                      : resolve_time_series_runtime_type(*signature.output);
        const auto item_runtime_types = std::array{&implementation_runtime_type, &error_runtime_type};
        const auto &published_runtime_type =
            details::time_series_bundle_runtime_type(published_type, item_runtime_types);
        return NodeExceptionCapture{&published_type, &published_runtime_type, 0, invalidate_output};
    };

    const auto call = wiring.invoke_node(node_template, node_arguments, capture_builder);
    if (call.published_output) {
        return *call.published_output;
    }

    const auto diagnostic = operators::nothing[type<TS<NodeError>>]();
    if (!call.output) {
        return diagnostic;
    }
    return bundle("out"_n = *call.output, "exception"_n = diagnostic);
}

} // namespace details
} // namespace hg
