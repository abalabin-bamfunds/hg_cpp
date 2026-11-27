#include <hg/node/node_template.hpp>

#include <hg/graph/details/wiring_record.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/wiring_arguments.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/graph/wiring_error.hpp>
#include <hg/scalar/scalar.hpp>
#include <hg/type/type_of.hpp>
#include <hg/type/type_variable.hpp>
#include <hg/util/scope_exit.hpp>

#include <algorithm>
#include <functional>
#include <stdexcept>

namespace hg {
namespace {

void combine_hash(std::size_t &result, std::size_t value) noexcept {
    constexpr auto constant = std::size_t{0x9e3779b9};
    result ^= value + constant + (result << 6) + (result >> 2);
}

template <typename T> void combine_pointer(std::size_t &result, const T *value) noexcept {
    combine_hash(result, std::hash<const void *>{}(value));
}

std::optional<std::size_t> node_hash(const NodeTemplate &node_template, const ResolvedSignature &signature,
                                     std::span<const WiredInput> inputs, std::span<const ScalarType *const> state_types,
                                     std::span<const TimeSeriesType *const> dynamic_input_types,
                                     std::span<const WiringArgument> arguments,
                                     std::optional<NodeExceptionCapture> exception_capture) {
    auto result = std::size_t{};
    combine_pointer(result, node_template.definition());
    if (exception_capture) {
        combine_pointer(result, exception_capture->published_type);
        combine_pointer(result, exception_capture->published_runtime_type);
        combine_hash(result, exception_capture->implementation_output_item);
        combine_hash(result, exception_capture->invalidate_output_on_exception);
    }
    combine_pointer(result, signature.output);
    for (const auto &parameter : signature.parameters) {
        combine_pointer(result, parameter.type);
        combine_hash(result, static_cast<std::size_t>(parameter.activity));
    }
    for (const auto input : inputs) {
        combine_hash(result, input.index());
        combine_hash(result, input.is_inherited());
        combine_hash(result, input.dereferences_reference());
    }
    for (const auto *state_type : state_types) {
        combine_pointer(result, state_type);
    }
    for (const auto *input_type : dynamic_input_types) {
        combine_pointer(result, input_type);
    }

    for (const auto &argument : arguments) {
        if (!argument.is_scalar()) {
            continue;
        }

        combine_pointer(result, &argument.type());
        if (!argument.present()) {
            combine_hash(result, 0);
            continue;
        }
        const auto &type = static_cast<const ScalarType &>(argument.type());
        if (!type.supports_equality() || !type.supports_hash()) {
            return std::nullopt;
        }

        combine_hash(result, argument.scalar().hash());
    }

    return result;
}

} // namespace

NodeTemplate::NodeTemplate(const WiringTemplate &wiring_template) : WiringTemplate{wiring_template} {
    if (dynamic_cast<const NodeWiringDefinition *>(definition()) == nullptr) {
        throw std::invalid_argument{"the wiring template does not contain a node definition"};
    }
}

std::optional<WiringPoint> NodeWiringDefinition::wire(const WiringTemplate &caller, GraphWiring &wiring,
                                                      ResolvedSignature signature,
                                                      const WiringArguments &argument_view,
                                                      std::span<const WiringArgument> arguments) const {
    const auto node_template = NodeTemplate{caller};
    const auto &definition_signature = this->signature();
    for (auto index = std::size_t{}; index < definition_signature.parameter_count(); ++index) {
        const auto *variable =
        dynamic_cast<const TypeVariableType<Type> *>(definition_signature.parameter(index).type);
        if (variable == nullptr || variable->alternatives().empty()) {
            continue;
        }

        auto scalar_alternatives = std::size_t{};
        auto time_series_alternatives = std::size_t{};
        for (const auto *alternative : variable->alternatives()) {
            if (type_cast<TimeSeriesType>(alternative) != nullptr) {
                ++time_series_alternatives;
                continue;
            }
            if (type_cast<ScalarType>(alternative) == nullptr) {
                throw WiringError{"a node input Union may contain only scalar and time-series types"};
            }
            ++scalar_alternatives;
        }
        if (time_series_alternatives > 0 && (scalar_alternatives == 0 || time_series_alternatives > 1)) {
            throw WiringError{"a node input Union may contain scalar alternatives and at most one time-series type"};
        }
    }

    if (std::ranges::any_of(arguments, &WiringArgument::is_graph)) {
        throw WiringError{"a graph argument cannot be stored by a node"};
    }

    auto selected_output_runtime_type = static_cast<const TimeSeriesRuntimeType *>(nullptr);
    if (signature.output != nullptr) {
        selected_output_runtime_type = node_template.output_runtime_type(argument_view);
        if (selected_output_runtime_type != nullptr && &selected_output_runtime_type->type() != signature.output) {
            auto context = WiringErrorContext{
                .stage = WiringFailureStage::type_match,
                .path = WiringContext::current().path() == nullptr ? std::string{}
                                                                   : WiringContext::current().path()->text(),
                .operation = signature.name};
            context.expected_type = signature.output->format_name();
            context.actual_type = selected_output_runtime_type->type().format_name();
            throw WiringError{"a selected output runtime type has a different semantic type"}
                .with_context(std::move(context));
        }
    }

    auto output = wiring.defer_node_call(node_template, std::move(signature), argument_view.type_map(), arguments,
                                         selected_output_runtime_type);
    if (!output) {
        return std::nullopt;
    }
    return output;
}

std::optional<WiringPoint> NodeTemplate::bind(GraphWiring &wiring, ResolvedSignature signature,
                                              const TypeMap &type_map,
                                              std::span<const WiringArgument> arguments,
                                              const TimeSeriesRuntimeType *selected_output_runtime_type,
                                              std::optional<NodeExceptionCapture> exception_capture) const {
    auto inputs = std::vector<WiredInput>{};
    for (auto index = std::size_t{}; index < arguments.size(); ++index) {
        const auto &argument = arguments[index];
        if (argument.is_time_series()) {
            if (argument.time_series().is_passive() || argument.annotations().passive) {
                signature.parameters[index].activity = InputActivity::passive;
            }
            const auto &parameter = static_cast<const TimeSeriesType &>(*signature.parameters[index].type);
            inputs.push_back(wiring.wire_input(argument.time_series(), parameter));
        }
    }

    auto state_types = resolve_state_types(type_map);
    auto dynamic_inputs = dynamic_input_types(type_map);
    const auto *implementation_output_type = signature.output;
    const auto has_output = signature.output != nullptr;
    auto resolved_arguments = std::vector<WiringArgument>{};
    auto binding_arguments = arguments;
    if (std::ranges::any_of(arguments, [](const auto &argument) {
            return &argument.type() == &auto_resolve_type();
        })) {
        resolved_arguments.reserve(arguments.size());
        for (auto index = std::size_t{}; index < arguments.size(); ++index) {
            const auto &argument = arguments[index];
            if (&argument.type() == &auto_resolve_type()) {
                const auto &parameter_type = type_cast<TypeScalarType>(*signature.parameters[index].type);
                resolved_arguments.push_back(WiringArgument::type_argument(parameter_type.type()));
            } else {
                resolved_arguments.push_back(WiringArgument::borrow(argument));
            }
        }
        binding_arguments = std::span<const WiringArgument>{resolved_arguments};
    }

    const auto hash = deduplicate_wiring() && has_output
                          ? node_hash(*this, signature, inputs, state_types, dynamic_inputs, binding_arguments,
                                      exception_capture)
                          : std::nullopt;
    if (hash) {
        if (const auto existing =
                wiring.find_wired_node(*hash, *this, signature, inputs, state_types, dynamic_inputs,
                                        binding_arguments, exception_capture)) {
            if (exception_capture && has_output) {
                const auto item = wiring.find_output_item(wiring.output_index(*existing),
                                                          exception_capture->implementation_output_item);
                return item;
            }
            return existing;
        }
    }

    auto scalar_values = std::vector<WiredScalar>{};
    scalar_values.reserve(binding_arguments.size() - inputs.size());
    auto release_scalars = util::scope_exit{[&]() noexcept { wiring.destroy_scalars(scalar_values); }};

    for (const auto &argument : binding_arguments) {
        if (argument.is_time_series()) {
            continue;
        }

        if (!argument.present()) {
            scalar_values.push_back(WiredScalar{argument.scalar_runtime_type(), nullptr});
            continue;
        }

        const auto scalar = argument.scalar();
        const auto &runtime_type = scalar.runtime_type();
        auto scalar_memory = wiring.variable_allocator(runtime_type);
        auto *data = wiring.allocate_fixed(runtime_type.size(), runtime_type.alignment());
        auto release_data = util::scope_exit{
            [&]() noexcept { wiring.deallocate_fixed(data, runtime_type.size(), runtime_type.alignment()); }};

        runtime_type.construct_from_input(data, scalar, scalar_memory);

        auto destroy_data = util::scope_exit{[&]() noexcept { runtime_type.destroy(data, scalar_memory); }};
        scalar_values.push_back(WiredScalar{runtime_type, data});
        destroy_data.release();
        release_data.release();
    }

    auto node = WiredNode{*this,
                          std::move(signature),
                          std::move(inputs),
                          std::move(scalar_values),
                          std::move(state_types),
                          std::move(dynamic_inputs),
                          *WiringContext::current().path(),
                          exception_capture};
    release_scalars.release();

    auto release_node_scalars = util::scope_exit{[&]() noexcept { wiring.destroy_scalars(node.scalar_values()); }};
    const auto node_index = wiring.register_node(std::move(node));
    release_node_scalars.release();

    if (exception_capture) {
        const auto published_output = wiring.register_output(
            {node_index, WiredOutput::npos, 0, exception_capture->published_type,
             exception_capture->published_runtime_type});
        auto output = std::optional<WiringPoint>{};
        if (has_output) {
            output = wiring.register_output(
                {node_index, wiring.output_index(published_output), exception_capture->implementation_output_item,
                 implementation_output_type, selected_output_runtime_type});
        }
        wiring.register_node_output(node_index, published_output, hash);
        return output;
    }

    if (!has_output) {
        return std::nullopt;
    }

    const auto output = wiring.register_output(
        {node_index, WiredOutput::npos, 0, wiring.nodes().back().signature().output, selected_output_runtime_type});
    wiring.register_node_output(node_index, output, hash);
    return output;
}

} // namespace hg
