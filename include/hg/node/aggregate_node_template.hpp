#pragma once

#include <hg/graph/details/wiring_callable.hpp>
#include <hg/graph/type_mapping.hpp>
#include <hg/graph/wiring_arguments.hpp>
#include <hg/graph/wiring_error.hpp>
#include <hg/node/details/aggregate_node_descriptor.hpp>

#include <memory>
#include <stdexcept>

namespace hg {

template <typename Definition>
concept AggregateNodeClass = details::aggregate_node_class<Definition>::value;

namespace details {

template <AggregateNodeClass Definition, typename Label>
class AggregateNodeWiringDefinition final : public AggregateNodeDefinitionBase {
  public:
    AggregateNodeWiringDefinition(const AggregateNodeDescriptor &descriptor, Label label)
        : AggregateNodeDefinitionBase{descriptor}, label_{std::move(label)} {
        if constexpr (!std::same_as<Label, default_wiring_label>) {
            if (signature().parameter_count() != callable<Label>::argument_count) {
                throw std::invalid_argument{"a node label function and its signature have different parameter counts"};
            }
        }
    }

    bool uses_queue() const noexcept override {
        if constexpr (aggregate_node_has_queue_start<Definition>) {
            return true;
        } else if constexpr (requires { Definition::uses_queue; }) {
            return static_cast<bool>(Definition::uses_queue);
        }
        return false;
    }

    QueueMode queue_mode() const noexcept override {
        if constexpr (requires { Definition::queue_mode; }) {
            return Definition::queue_mode;
        }
        return QueueMode::standard;
    }

    const TimeSeriesRuntimeType *output_runtime_type(const WiringArguments &arguments) const override {
        if constexpr (aggregate_node_has_output<Definition>()) {
            if constexpr (requires(const WiringArguments &wiring_arguments) {
                              { Definition::output_runtime_type(wiring_arguments) } ->
                                  std::same_as<const TimeSeriesRuntimeType &>;
                          }) {
                return std::addressof(Definition::output_runtime_type(arguments));
            } else {
                using Output = aggregate_output_declaration_t<Definition>;
                return &output_declaration_traits<Output>::runtime(*arguments.resolved_output_type());
            }
        }
        return nullptr;
    }

    std::optional<util::symbol> label(const ResolvedSignature &signature,
                                      std::span<const WiringArgument> arguments) const override {
        if constexpr (std::same_as<Label, default_wiring_label>) {
            return std::nullopt;
        } else {
            if (!wiring_parameters_match<Label>(this->signature(), signature)) {
                throw WiringError{"a node label function does not match its resolved signature"};
            }
            return wiring_label(invoke_graph_function(label_, signature, arguments));
        }
    }

  private:
    [[no_unique_address]] Label label_;
};

} // namespace details

template <AggregateNodeClass Definition, typename Label = details::default_wiring_label, typename... TypeParameters>
class AggregateNodeTemplate final
    : public NodeTemplate,
      public details::TypeParameterizedWiring<AggregateNodeTemplate<Definition, Label, TypeParameters...>,
                                              TypeParameters...> {
    using TypeMapping = details::TypeParameterizedWiring<
        AggregateNodeTemplate<Definition, Label, TypeParameters...>, TypeParameters...>;

  public:
    using definition_type = Definition;
    using TypeMapping::operator[];

    explicit AggregateNodeTemplate(Label label = {})
        : AggregateNodeTemplate{details::aggregate_node_descriptor<Definition>(), std::move(label)} {}

    AggregateNodeTemplate(const details::AggregateNodeDescriptor &descriptor, Label label = {})
        : NodeTemplate{std::make_shared<details::AggregateNodeWiringDefinition<Definition, Label>>(
              descriptor, std::move(label))} {}

    template <typename... Arguments>
        requires((details::graph_code_argument<Arguments> && ...) && details::aggregate_node_has_output<Definition>())
    [[nodiscard]] auto operator()(Arguments &&...arguments) const & {
        using Output = details::aggregate_output_time_series_t<Definition>;
        return wp<Output>{*NodeTemplate::operator()(std::forward<Arguments>(arguments)...)};
    }

    template <typename... Arguments>
        requires((details::graph_code_argument<Arguments> && ...) && details::aggregate_node_has_output<Definition>())
    [[nodiscard]] auto operator()(const TypeMap &type_map, Arguments &&...arguments) const & {
        using Output = details::aggregate_output_time_series_t<Definition>;
        return wp<Output>{*NodeTemplate::operator()(type_map, std::forward<Arguments>(arguments)...)};
    }

    template <typename... Arguments>
        requires((details::graph_code_argument<Arguments> && ...) && !details::aggregate_node_has_output<Definition>())
    void operator()(Arguments &&...arguments) const & {
        (void)NodeTemplate::operator()(std::forward<Arguments>(arguments)...);
    }

    template <typename... Arguments>
        requires((details::graph_code_argument<Arguments> && ...) && !details::aggregate_node_has_output<Definition>())
    void operator()(const TypeMap &type_map, Arguments &&...arguments) const & {
        (void)NodeTemplate::operator()(type_map, std::forward<Arguments>(arguments)...);
    }

};

} // namespace hg
