#include <hg/reduce.hpp>

#include <hg/graph/details/variadic_wiring_operations.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/graph/wiring_template.hpp>
#include <hg/node/node_template.hpp>
#include <hg/node/node_invocation.hpp>
#include <hg/node/runtime_signature_node_template.hpp>
#include <hg/operators.hpp>
#include <hg/reduce/details/default_reduce_wiring.hpp>
#include <hg/reduce/details/reduce_node.hpp>
#include "time_series/ref/ref_node.hpp"
#include <hg/time_series/details/valid_item_keys.hpp>
#include <hg/time_series/time_series_type.hpp>
#include <hg/time_series/ts/ts_input.hpp>
#include <hg/time_series/ts/ts_output.hpp>
#include <hg/time_series/tss/tss_input.hpp>
#include <hg/time_series/tsb/details/wiring.hpp>
#include <hg/time_series/tsd/tsd_input.hpp>
#include <hg/type/time_series_dict_type.hpp>
#include <hg/type/time_series_reference_type.hpp>
#include <hg/type/time_series_set_type.hpp>
#include <hg/type/time_series_value_type.hpp>
#include <hg/type/scalar_variable.hpp>
#include <hg/time_series/time_series_variable.hpp>

#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

namespace hg {
WiringPoint project_reduce_keys(WiringPoint dictionary, const TimeSeriesDictionaryType &dictionary_type);
WiringPoint forward_reduce_reference(WiringPoint reference);
} // namespace hg

namespace hg::details {

namespace {

const TimeSeriesType &dictionary_type(const WiringArgument &argument) {
    if (!argument.is_time_series()) {
        throw WiringError{"reduce requires a TSD time-series argument"};
    }
    return static_cast<const TimeSeriesType &>(argument.type()).target_type();
}

} // namespace

GraphArgument build_reduce_graph_argument(const WiringTemplate &function, const WiringArgument &dictionary,
                                          const std::optional<WiringArgument> &default_value,
                                          const TypeMap &type_map) {
    const auto *dictionary_type_value = type_cast<TimeSeriesDictionaryType>(&dictionary_type(dictionary));
    if (dictionary_type_value == nullptr) {
        throw WiringError{"reduce requires a TSD time-series argument"};
    }

    const auto &item_type = dictionary_type_value->value_type().target_type();
    const auto &reducer_item_type = item_type.with_guarantee_limit(TimeSeriesGuarantee::ordinary);
    const auto item_runtime_type_is_fixed =
        type_cast<TimeSeriesReferenceType>(&dictionary.type()) == nullptr &&
        !dictionary_type_value->value_type().contains_reference();
    auto built = build_reduce_graph_argument_wiring(
        function, reducer_item_type, type_map, item_runtime_type_is_fixed);
    const auto *output_value_type = type_cast<TimeSeriesValueType>(&item_type);

    auto parameters = std::vector<ResolvedParameter>{};
    auto outer_arguments = std::vector<WiringArgument>{};
    const auto &value_dictionary_type = time_series_dictionary_type(
        dictionary_type_value->key_type(), item_type, *dictionary_type_value->guarantee().value());
    const auto dictionary_parameter = std::uint32_t{};
    auto items_parameter = std::optional<std::uint32_t>{};
    auto default_parameter = std::optional<std::uint32_t>{};

    if (built.graph.compact_graph) {
        parameters.push_back({util::symbol{"dictionary"}, &value_dictionary_type, active, optional});
        outer_arguments.push_back(dictionary);
        outer_arguments.back().clear_name();
        if (default_value) {
            if (output_value_type == nullptr || !default_value->is_scalar() ||
                !output_value_type->value_type().accepts(default_value->type())) {
                throw WiringError{"reduce default must be a scalar value matching the TSD item type"};
            }
            default_parameter = static_cast<std::uint32_t>(parameters.size());
            parameters.push_back({util::symbol{"default"}, &output_value_type->value_type(), active, optional, true});
            outer_arguments.push_back(*default_value);
            outer_arguments.back().clear_name();
        }
    } else {
        const auto &keys_type = time_series_set_type(dictionary_type_value->key_type(), TimeSeriesGuarantee::ordinary);
        parameters.push_back({util::symbol{"keys"}, &keys_type, active, optional});
        outer_arguments.push_back(dictionary);
        outer_arguments.back().clear_name();

        const auto &item_reference_type =
            time_series_reference_type(reducer_item_type, TimeSeriesGuarantee::ordinary);
        const auto &items_type = time_series_dictionary_type(
            dictionary_type_value->key_type(), item_reference_type, *dictionary_type_value->guarantee().value());
        items_parameter = static_cast<std::uint32_t>(parameters.size());
        parameters.push_back({util::symbol{"items"}, &items_type, active, optional});
        outer_arguments.push_back(dictionary);
        outer_arguments.back().clear_name();

        if (default_value) {
            const auto &default_reference_type =
                time_series_reference_type(reducer_item_type, TimeSeriesGuarantee::ordinary);
            if (output_value_type != nullptr) {
                if (!default_value->is_scalar() || !output_value_type->value_type().accepts(default_value->type())) {
                    throw WiringError{"reduce default must be a scalar value matching the TSD item type"};
                }
                default_parameter = static_cast<std::uint32_t>(parameters.size());
                parameters.push_back({util::symbol{"default"}, &default_reference_type, active, optional});
                outer_arguments.emplace_back(*default_value);
            } else {
                if (!default_value->is_time_series()) {
                    throw WiringError{"reduce default must be a time series matching the TSD item type"};
                }
                const auto &provided_type = static_cast<const TimeSeriesType &>(default_value->type()).target_type();
                const auto &ordinary_default_type = provided_type.with_guarantee_limit(TimeSeriesGuarantee::ordinary);
                if (!reducer_item_type.accepts(ordinary_default_type) ||
                    !ordinary_default_type.accepts(reducer_item_type)) {
                    throw WiringError{"reduce default must have the TSD item time-series type"};
                }
                default_parameter = static_cast<std::uint32_t>(parameters.size());
                parameters.push_back({util::symbol{"default"}, &default_reference_type, active, optional});
                outer_arguments.push_back(*default_value);
                outer_arguments.back().clear_name();
            }
        }
    }

    for (const auto &requirement : built.graph.nested.wiring->inherited_requirements()) {
        parameters.push_back({requirement.name, &requirement.boundary_input_type(), passive, optional});
        outer_arguments.emplace_back(requirement.provider);
    }

    const auto &output_type = output_value_type != nullptr
                                  ? static_cast<const TimeSeriesType &>(time_series_value_type(
                                        output_value_type->value_type(), TimeSeriesGuarantee::ordinary))
                                  : static_cast<const TimeSeriesType &>(time_series_reference_type(
                                        reducer_item_type, TimeSeriesGuarantee::ordinary));
    const auto &nested_output_type = time_series_reference_type(reducer_item_type, TimeSeriesGuarantee::ordinary);
    auto outer_signature = ResolvedSignature{util::symbol{"reduce"}, parameters, &output_type};
    auto nested_signature = ResolvedSignature{util::symbol{"reduce"}, std::move(parameters), &nested_output_type};
    auto structure = built.structure;
    auto payload = std::make_shared<DefaultReduceWiring>(DefaultReduceWiring{
        .graph = std::move(built.graph),
        .outer_signature = std::move(outer_signature),
        .nested_signature = std::move(nested_signature),
        .outer_arguments = std::move(outer_arguments),
        .dictionary_parameter = dictionary_parameter,
        .items_parameter = items_parameter,
        .default_parameter = default_parameter,
    });
    return GraphArgument{std::move(structure), std::move(payload)};
}

const DefaultReduceWiring &DefaultReduceWiring::from(const GraphArgument &argument) {
    const auto wiring = argument.payload<DefaultReduceWiring>();
    if (wiring == nullptr) {
        throw WiringError{"the default reduce overload requires a reduce graph argument"};
    }
    return *wiring;
}

std::optional<WiringPoint> DefaultReduceWiring::wire() const {
    auto node_template = graph.compact_graph
                             ? make_compact_reduce_node(*graph.compact_graph, outer_signature, dictionary_parameter,
                                                        default_parameter)
                             : make_nested_reduce_node(graph.nested, nested_signature, dictionary_parameter,
                                                       *items_parameter, default_parameter);
    auto &outer = WiringContext::current().wiring();
    auto arguments = std::vector<WiringArgument>{};
    arguments.reserve(outer_arguments.size());
    if (graph.compact_graph) {
        for (auto index = std::size_t{}; index < outer_arguments.size(); ++index) {
            const auto &argument = outer_arguments[index];
            if (index != dictionary_parameter) {
                arguments.push_back(argument);
                continue;
            }

            const auto &source_type = static_cast<const TimeSeriesDictionaryType &>(dictionary_type(argument));
            const auto &reference_type = time_series_reference_type(source_type, TimeSeriesGuarantee::const_);
            arguments.emplace_back(materialize_reference(argument.time_series(), reference_type));
        }
    } else {
        const auto &source = outer_arguments[dictionary_parameter];
        const auto &source_type = static_cast<const TimeSeriesDictionaryType &>(dictionary_type(source));
        const auto &item_type = source_type.value_type().target_type();
        const auto &value_dictionary_type = time_series_dictionary_type(
            source_type.key_type(), item_type, *source_type.guarantee().value());
        const auto keys = project_reduce_keys(source.time_series(), value_dictionary_type);
        for (auto index = std::size_t{}; index < outer_arguments.size(); ++index) {
            const auto &argument = outer_arguments[index];
            if (index == dictionary_parameter) {
                arguments.emplace_back(keys);
                continue;
            }
            if (index == items_parameter) {
                arguments.push_back(source);
                continue;
            }
            if (index == default_parameter) {
                const auto &reference_type =
                    static_cast<const TimeSeriesReferenceType &>(*nested_signature.parameters[index].type);
                if (argument.is_scalar()) {
                    arguments.emplace_back(materialize_reference(operators::const_(argument.scalar()), reference_type));
                } else {
                    arguments.emplace_back(materialize_reference(argument.time_series(), reference_type));
                }
                continue;
            }
            arguments.push_back(argument);
        }
    }

    const auto &owned = outer.own_node_template(std::move(node_template));
    const auto invocation = outer.invoke_node(owned, std::span<const WiringArgument>{arguments});
    outer.register_nested_service_consumers(*graph.nested.wiring, invocation.identity);
    if (!invocation.output || graph.compact_graph ||
        type_cast<TimeSeriesValueType>(&outer_signature.output->target_type()) == nullptr) {
        return invocation.output;
    }
    return forward_reduce_reference(*invocation.output);
}

} // namespace hg::details

namespace hg {
namespace {

using REDUCE_KEY = ScalarVariable<"REDUCE_KEY", Hashable>;
using REDUCE_ITEM = TimeSeriesVariable<"REDUCE_ITEM">;
using REDUCE_VALUE = ScalarVariable<"REDUCE_VALUE">;

class ReduceKeyProjectionNode {
  public:
    explicit ReduceKeyProjectionNode(const TimeSeriesDictionaryType &dictionary_type)
        : signature_{
            util::symbol{"reduce_key_projection"},
            {Parameter{.name = util::symbol{"dictionary"},
                       .type = &dictionary_type,
                       .activity = active,
                       .validity = optional,
                       .valid_items = true}},
            time_series_set_type(dictionary_type.key_type(), TimeSeriesGuarantee::ordinary)} {}

    const Signature &signature() const { return signature_; }

    static void evaluate(NodeInvocation<> invocation) {
        const auto dictionary = invocation.input<In<TSD<REDUCE_KEY, REDUCE_ITEM>, optional, valid_items>>(0);
        auto output = invocation.output<TSS<REDUCE_KEY>>();

        if (!dictionary.valid()) {
            output.invalidate();
            return;
        }

        hg::details::update_valid_item_keys(dictionary, output);
    }

  private:
    Signature signature_;
};

class ReduceReferenceCopyNode {
  public:
    const Signature &signature() const {
        static const auto signature = Signature{
            util::symbol{"reduce_reference_copy"},
            {Parameter{.name = util::symbol{"value"},
                       .type = &TS<REDUCE_VALUE>::type(),
                       .activity = active,
                       .validity = optional}},
            TS<REDUCE_VALUE>::type()};
        return signature;
    }

    static void evaluate(NodeInvocation<> invocation) {
        const auto input = invocation.input<In<TS<REDUCE_VALUE>, optional>>(0);
        auto output = invocation.output<TS<REDUCE_VALUE>>();
        output.copy_tick(input);
    }
};

using ReduceKeyProjectionTemplate = RuntimeSignatureNodeTemplate<ReduceKeyProjectionNode>;
using ReduceReferenceCopyTemplate = RuntimeSignatureNodeTemplate<ReduceReferenceCopyNode>;

} // namespace

WiringPoint project_reduce_keys(WiringPoint dictionary, const TimeSeriesDictionaryType &dictionary_type) {
    auto &wiring = WiringContext::current().wiring();
    const auto &node_template = wiring.own_node_template(
        std::make_unique<ReduceKeyProjectionTemplate>(ReduceKeyProjectionNode{dictionary_type}));
    const auto output = node_template(dictionary);
    if (!output) {
        throw WiringError{"reduce key projection produced no output"};
    }
    return *output;
}

WiringPoint forward_reduce_reference(WiringPoint reference) {
    auto &wiring = WiringContext::current().wiring();
    const auto &node_template =
        wiring.own_node_template(std::make_unique<ReduceReferenceCopyTemplate>(ReduceReferenceCopyNode{}));
    const auto output = node_template(reference);
    if (!output) {
        throw WiringError{"reduce reference forwarding produced no output"};
    }
    return *output;
}

namespace {

Signature default_reduce_signature() {
    auto parameters = std::vector<Parameter>{
        {util::symbol{"function"}, &GraphArgument::type()},
        {util::symbol{"args"}, &TSB<details::REDUCE_POSITIONAL>::type(), active, optional, false,
         details::VariadicMode::positional, details::variadic_wiring_operations<TSB<details::REDUCE_POSITIONAL>>()},
        {util::symbol{"kwargs"}, &TSB<details::REDUCE_NAMED>::type(), active, optional, false,
         details::VariadicMode::named, details::variadic_wiring_operations<TSB<details::REDUCE_NAMED>>()},
    };

    const auto &result = details::TimeSeriesVariableInstance<TS_T>::get();
    auto resolvers = std::vector<VariableResolver>{VariableResolver{
        &result, [](const TypeMap &, const WiringArguments &arguments) -> TypeMapValue {
            const auto *function = arguments.graph(0);
            if (function == nullptr) {
                return static_cast<const Type *>(nullptr);
            }
            return static_cast<const Type *>(details::DefaultReduceWiring::from(*function).outer_signature.output);
        }}};
    return {util::symbol{"default_reduce"}, std::move(parameters), result, std::move(resolvers)};
}

class DefaultReduceTemplate final : public WiringTemplate {
  public:
    DefaultReduceTemplate() : signature_{default_reduce_signature()} {}

    const Signature &default_signature() const noexcept final { return signature_; }

    RequirementResult requirement(const WiringArguments &arguments) const final {
        const auto *function = arguments.graph(0);
        if (function == nullptr) {
            return reject("a reduce call requires a reducer graph");
        }
        return function->payload<details::DefaultReduceWiring>() != nullptr
                   ? accept
                   : reject("the graph was not prepared for reduce");
    }

  private:
    std::optional<WiringPoint> wire(GraphWiring &, ResolvedSignature, const WiringArguments &,
                                    std::span<const WiringArgument> arguments) const final {
        return details::DefaultReduceWiring::from(arguments.front().graph()).wire();
    }

    Signature signature_;
};

} // namespace

operator_<auto(GRAPH_T, TSB<details::REDUCE_POSITIONAL>, TSB<details::REDUCE_NAMED>) -> TS_T,
          details::reduce_operator_implementation>
    reduce{"reduce", {"graph", "args", "kwargs"}};

namespace {

const auto register_default_reduce = [] {
    reduce.overload(DefaultReduceTemplate{});
    return true;
}();

} // namespace
} // namespace hg
