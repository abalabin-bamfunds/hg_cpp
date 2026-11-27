#include "join_runtime.hpp"
#include "expression_evaluation.hpp"

#include <hg/graph.hpp>
#include <hg/library/operators.hpp>
#include <hg/operators.hpp>
#include <hg/time_series/tsb/details/wiring.hpp>

#include "registration.hpp"

namespace hg::frame::details {
namespace {

using namespace hg::literals;

template <template <typename, auto...> typename Field>
using MULTI_JOIN_SOURCES = BundleSchemaVariableDeclaration<"FRAME_MULTI_JOIN_SOURCES", Field>;
template <template <typename, auto...> typename Field>
using MULTI_JOIN_SPECIFICATIONS = BundleSchemaVariableDeclaration<"FRAME_MULTI_JOIN_SPECIFICATIONS", Field>;
template <template <typename, auto...> typename Field>
using MULTI_JOIN_RESULT = SchemaVariableDeclaration<"FRAME_MULTI_JOIN_RESULT">;

struct MultiJoinConfiguration {
    ResolvedJoinDefinition definition;
    JoinMatchPlan matching;

    MultiJoinConfiguration(ResolvedJoinDefinition resolved, std::span<const JoinInputMode> modes)
        : definition{std::move(resolved)}, matching{definition, modes} {}
};

template <bool View> struct MultiJoinNode {
    In<TSB<MULTI_JOIN_SOURCES>, all_valid> sources;
    Scalar<Opaque<MultiJoinConfiguration>> configuration;
    State<JoinRuntime *> runtime;
    std::conditional_t<View, Out<TSF<MULTI_JOIN_RESULT>, computed<>>, Out<TSF<MULTI_JOIN_RESULT>>> output;

    static const TimeSeriesRuntimeType &output_runtime_type(const WiringArguments &arguments) requires View {
        const auto scalar = arguments.scalar("configuration");
        const auto configuration = Scalar<Opaque<MultiJoinConfiguration>>::from(*scalar);
        const auto &definition = configuration.value().definition;
        auto names = std::vector<util::symbol>{};
        names.reserve(definition.view->computed_columns.size());
        for (const auto column : definition.view->computed_columns)
            names.push_back(definition.columns[column].name);
        return frame_computed_time_series_runtime_type(*arguments.resolved_output_type(), names);
    }

    void start(EvaluationContext *context) const {
        auto memory = context->runtime_graph().allocation();
        const auto &config = configuration.value();
        *runtime = memory.new_object<JoinRuntime>(config.definition, config.matching, memory);
    }

    void evaluate(EvaluationContext *context) const {
        auto scratch = ScratchResource{context->scratch()};
        auto inputs = std::pmr::vector<TimeSeriesInputData>{&scratch};
        inputs.reserve(sources.size());
        for (auto index = std::size_t{}; index != sources.size(); ++index)
            inputs.push_back(sources.input_data().item(static_cast<item_id_t>(index)));
        (*runtime)->evaluate(inputs, output, scratch);
    }

    void on_invalidation() const {
        (*runtime)->clear();
        output.invalidate();
    }

    void stop(EvaluationContext *context) const noexcept {
        context->runtime_graph().allocation().delete_object(*runtime);
        *runtime = nullptr;
    }
};

const auto multi_join_node = node<MultiJoinNode<false>>();
const auto multi_join_view_node = node<MultiJoinNode<true>>();

} // namespace

void register_multi_join_operators() {
    operators::join.overload(graph<OUT>(
        {"keys", "inputs"}, "name"_n = "frame_multi_join",
        [](const WiringArguments &arguments, Scalar<List<symbol>> keys,
           wp<TSB<MULTI_JOIN_SPECIFICATIONS>, var_kwargs> inputs) -> wp<OUT> {
            auto names = std::vector<util::symbol>{};
            names.reserve(keys.size());
            for (auto index = std::size_t{}; index != keys.size(); ++index)
                names.push_back(keys[index].value());
            auto resolved = resolve_named_join(inputs, names, requested_join_output_schema(arguments.type_map()));

            auto sources = std::vector<WiringArgument>{};
            auto source_fields = std::vector<SchemaField>{};
            auto modes = std::vector<JoinInputMode>{};
            sources.reserve(resolved.inputs.size());
            source_fields.reserve(resolved.inputs.size());
            modes.reserve(resolved.inputs.size());
            for (const auto &input : resolved.inputs) {
                sources.emplace_back(input.name, wp<>{input.source});
                source_fields.push_back({input.name, &input.source.type().dereferenced_type()});
                modes.push_back(input.mode);
            }
            // Request frame values so bundle materialization adapts reference sources.
            const auto &source_type = TimeSeriesBundleType::from_fields(source_fields);
            const auto source_bundle = wp<TSB<MULTI_JOIN_SOURCES>>{
                hg::details::make_free_time_series_bundle(sources, source_type)};
            const auto &result_schema = *resolved.result_schema;
            const auto view_output = resolved.definition.view.has_value();
            auto configuration = ScalarValue<Opaque<MultiJoinConfiguration>>{
                MultiJoinConfiguration{std::move(resolved.definition), modes}};
            if (view_output)
                return wp<OUT>{multi_join_view_node[type<schema_type<MULTI_JOIN_RESULT>> = result_schema](
                    source_bundle, std::move(configuration))};
            return wp<OUT>{multi_join_node[type<schema_type<MULTI_JOIN_RESULT>> = result_schema](
                source_bundle, std::move(configuration))};
        }));
}

} // namespace hg::frame::details
