#include "higher_order.hpp"

#include "operator_binding.hpp"
#include "python_context.hpp"
#include "python_wiring_error.hpp"
#include "wiring_argument.hpp"

#include <hg/dispatch.hpp>
#include <hg/feedback.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/wiring_error.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/map.hpp>
#include <hg/mesh.hpp>
#include <hg/mesh/details/default_mesh_wiring.hpp>
#include <hg/node/runtime_signature_node_template.hpp>
#include <hg/python/graph_definition.hpp>
#include <hg/python/wiring_point.hpp>
#include <hg/reduce.hpp>
#include <hg/switch.hpp>
#include <hg/time_series/time_series_type.hpp>
#include <hg/try_except.hpp>
#include <hg/type/time_series_dict_type.hpp>
#include <hg/type/time_series_value_type.hpp>
#include <hg/util/named_argument.hpp>

#include <nanobind/stl/optional.h>
#include <nanobind/stl/string.h>

#include <array>
#include <memory_resource>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nb = nanobind;

namespace hg::python::details {
namespace {

class PythonFeedback {
  public:
    PythonFeedback(const TimeSeriesType &output_type, std::string name)
        : lifetime_{PythonWiringScope::current()}, feedback_{output_type, name} {}

    PythonWiringPoint output() const {
        lifetime_->check();
        auto &wiring = WiringContext::current().wiring();
        lifetime_->check(wiring);
        return PythonWiringPoint{static_cast<WiringPoint>(feedback_), lifetime_};
    }

    void bind(const PythonWiringPoint &source) {
        lifetime_->check();
        auto &wiring = WiringContext::current().wiring();
        lifetime_->check(wiring);
        feedback_ = source.get(wiring);
    }

  private:
    std::shared_ptr<PythonWiringLifetime> lifetime_;
    hg::Feedback<TS_T> feedback_;
};

PythonFeedback *make_feedback(nb::handle type, std::string name) {
    const auto native_type = nb::module_::import_("hgraph").attr("_native_type")(type);
    const auto &type_argument = python_type_argument(native_type);
    const auto *output_type = type_cast<TimeSeriesType>(&type_argument);
    if (output_type == nullptr) {
        throw std::invalid_argument{"Feedback requires a time-series type"};
    }
    return new PythonFeedback{*output_type, std::move(name)};
}

nb::object wire_feedback(const PythonWiringPoint &point, std::string name) {
    activate_contexts();
    auto &wiring = WiringContext::current().wiring();
    const auto lifetime = PythonWiringScope::current();
    lifetime->check(wiring);
    const auto result = hg::feedback(point.get(wiring), name);
    return nb::cast(PythonWiringPoint{result, lifetime});
}

class PythonArguments {
  public:
    PythonArguments(GraphWiring &wiring, allocator &memory) noexcept : wiring_{&wiring}, memory_{&memory} {}

    std::vector<MapArgument> map_arguments(nb::sequence positional, nb::sequence named) const {
        auto result = std::vector<MapArgument>{};
        result.reserve(nb::len(positional) + nb::len(named));

        for (const auto entry : positional) {
            const auto item = nb::cast<nb::tuple>(entry);
            result.push_back({argument(item[0]), nb::cast<bool>(item[1])});
        }
        for (const auto entry : named) {
            const auto item = nb::cast<nb::tuple>(entry);
            result.push_back({argument(item[1], name(item[0])), nb::cast<bool>(item[2])});
        }
        return result;
    }

    std::vector<WiringArgument> ordinary_arguments(nb::sequence positional, nb::sequence named) const {
        auto result = std::vector<WiringArgument>{};
        result.reserve(nb::len(positional) + nb::len(named));

        for (const auto value : positional) {
            result.push_back(argument(value));
        }
        for (const auto entry : named) {
            const auto item = nb::cast<nb::tuple>(entry);
            result.push_back(argument(item[1], name(item[0])));
        }
        return result;
    }

    WiringArgument argument(nb::handle value) const {
        return wiring_argument(value, *memory_, *wiring_);
    }

    WiringArgument argument(nb::handle value, util::symbol argument_name) const {
        return WiringArgument{argument_name, wiring_argument(value, *memory_, *wiring_)};
    }

  private:
    static util::symbol name(nb::handle value) {
        const auto text = nb::cast<std::string>(value);
        return util::symbol{std::string_view{text}};
    }

    GraphWiring *wiring_;
    allocator *memory_;
};

class PythonDispatchWiringDefinition final : public WiringDefinition {
  public:
    PythonDispatchWiringDefinition(const Signature &signature,
                                  std::span<const WiringTemplate *const> implementations)
        : signature_{signature}, resolver_{signature} {
        implementations_.reserve(implementations.size());
        for (const auto *implementation : implementations) {
            implementations_.emplace_back(*implementation);
        }
    }

    const Signature &signature() const final { return signature_; }

    std::optional<WiringPoint> wire(const WiringTemplate &, GraphWiring &wiring, ResolvedSignature signature,
                                    const WiringArguments &arguments,
                                    std::span<const WiringArgument> supplied) const final {
        auto implementations = std::vector<const WiringTemplate *>{};
        implementations.reserve(implementations_.size());
        for (const auto &implementation : implementations_) {
            implementations.push_back(&implementation);
        }
        return hg::details::wire_dispatch(wiring, signature_, signature_.has_output(), signature.output, signature_,
                                          supplied, implementations, resolver_, arguments.type_map(), {});
    }

  private:
    Signature signature_;
    std::vector<WiringTemplate> implementations_;
    Operator resolver_;
};

nb::object wiring_result(WiringPoint result) {
    if (!result.has_output()) {
        return nb::none();
    }
    return nb::cast(PythonWiringPoint{result, PythonWiringScope::current()});
}

nb::object wire_map(const PythonGraphDefinition &function, nb::sequence positional, nb::sequence named) {
    activate_contexts();
    auto &wiring = WiringContext::current().wiring();
    auto temporary_memory = std::pmr::unsynchronized_pool_resource{};
    auto memory = allocator{temporary_memory};
    auto arguments = PythonArguments{wiring, memory}.map_arguments(positional, named);

    return wiring_result(static_cast<WiringPoint>(
        hg::map(static_cast<const WiringTemplate &>(function), std::span<const MapArgument>{arguments})));
}

nb::object wire_filter_by(const PythonOperator &operation, nb::handle values,
                          const PythonGraphDefinition &function, nb::sequence positional,
                          nb::sequence named) {
    activate_contexts();
    auto &wiring = WiringContext::current().wiring();
    auto temporary_memory = std::pmr::unsynchronized_pool_resource{};
    auto memory = allocator{temporary_memory};
    auto supplied = PythonArguments{wiring, memory}.map_arguments(positional, named);
    supplied.insert(supplied.begin(), MapArgument{wiring_argument(values, memory, wiring), false});

    auto select_filter_by_overload = [&operation](std::span<const WiringArgument> prepared) {
        auto arguments = std::vector<WiringArgument>{};
        arguments.reserve(prepared.size());
        arguments.push_back(prepared[1]);
        arguments.push_back(prepared[0]);
        for (const auto &argument : prepared.subspan(2)) {
            arguments.emplace_back(argument);
        }
        return operation.invoke(arguments);
    };

    return hg::details::map_operator_implementation::invoke(
        TypeMap{}, select_filter_by_overload, function, std::span<const MapArgument>{supplied});
}

nb::object wire_reduce(nb::handle function, nb::handle values, bool has_default,
                       nb::handle default_value) {
    activate_contexts();
    auto &wiring = WiringContext::current().wiring();
    auto temporary_memory = std::pmr::unsynchronized_pool_resource{};
    auto memory = allocator{temporary_memory};
    auto dictionary = wiring_argument(values, memory, wiring);

    try {
        const auto *dictionary_series = type_cast<TimeSeriesType>(&dictionary.type());
        const auto *dictionary_type = dictionary_series == nullptr
                                          ? nullptr
                                          : type_cast<TimeSeriesDictionaryType>(&dictionary_series->target_type());
        if (dictionary_type == nullptr) {
            throw WiringError{"reduce requires a TSD time-series argument"};
        }
        const auto &item_type = dictionary_type->value_type().target_type();
        const auto &reducer_item_type = item_type.dereferenced_type().with_guarantee_limit(
            TimeSeriesGuarantee::ordinary);

        auto prepared_reducer = std::optional<PythonGraphDefinition>{};
        const WiringTemplate *reducer{};
        if (nb::isinstance<PythonGraphDefinition>(function)) {
            const auto &graph = nb::cast<const PythonGraphDefinition &>(function);
            reducer = &graph;
            const auto &signature = graph.signature();
            if (signature.parameter_count() == 2 &&
                (!signature.parameter(0).type->is_time_series() || !signature.parameter(1).type->is_time_series())) {
                const auto input_types = std::array<const Type *, 2>{&reducer_item_type, &reducer_item_type};
                prepared_reducer.emplace(graph.specialize(input_types));
                reducer = &*prepared_reducer;
            }
        } else {
            if (!PyCallable_Check(function.ptr())) {
                throw std::invalid_argument{"reduce expects a decorated @graph definition or callable"};
            }
            auto parameters = std::vector<Parameter>{
                {util::symbol{"left"}, &reducer_item_type},
                {util::symbol{"right"}, &reducer_item_type},
            };
            auto wiring_parameter_types = std::vector<const Type *>{&reducer_item_type, &reducer_item_type};
            auto signature = Signature{util::symbol{"reduce_callable"}, std::move(parameters), reducer_item_type};
            auto signature_definition =
                std::make_shared<const PythonNodeDefinition::SignatureDefinition>(std::move(wiring_parameter_types),
                                                                                  std::move(signature));
            prepared_reducer.emplace(std::move(signature_definition), function, false);
            reducer = &*prepared_reducer;
        }

        if (!has_default) {
            return wiring_result(static_cast<WiringPoint>(hg::reduce(*reducer, std::move(dictionary))));
        }

        auto default_argument = [&] {
            const auto *value_type = type_cast<TimeSeriesValueType>(&item_type);
            return value_type == nullptr
                       ? wiring_argument(default_value, memory, wiring)
                       : wiring_argument(value_type->value_type(), default_value, memory, wiring);
        }();
        return wiring_result(static_cast<WiringPoint>(
            hg::reduce(*reducer, std::move(dictionary), std::move(default_argument))));
    } catch (const nb::python_error &) {
        throw;
    } catch (const WiringError &error) {
        if (has_python_error(error)) {
            rethrow_python_error(error);
        }
        throw std::invalid_argument{std::string{"cannot wire reduce: "} + error.what()};
    } catch (const std::exception &error) {
        throw std::invalid_argument{std::string{"cannot wire reduce: "} + error.what()};
    }
}

nb::object wire_mesh(const PythonGraphDefinition &function, nb::sequence positional, nb::sequence named,
                     std::optional<std::string> name) {
    activate_contexts();
    auto &wiring = WiringContext::current().wiring();
    auto temporary_memory = std::pmr::unsynchronized_pool_resource{};
    auto memory = allocator{temporary_memory};
    auto arguments = PythonArguments{wiring, memory}.map_arguments(positional, named);

    if (name) {
        auto metadata = hg::details::named_argument<"name", std::string>{std::move(*name)};
        return wiring_result(static_cast<WiringPoint>(hg::mesh(
            std::move(metadata), static_cast<const WiringTemplate &>(function),
            std::span<const MapArgument>{arguments})));
    }
    return wiring_result(static_cast<WiringPoint>(
        hg::mesh(static_cast<const WiringTemplate &>(function), std::span<const MapArgument>{arguments})));
}

nb::object wire_mesh_dependency(nb::handle key, const std::string &name) {
    activate_contexts();
    auto &wiring = WiringContext::current().wiring();
    auto temporary_memory = std::pmr::unsynchronized_pool_resource{};
    auto memory = allocator{temporary_memory};
    auto argument = PythonArguments{wiring, memory}.argument(key);

    return wiring_result(hg::details::mesh_dependency_selection(std::move(argument), name));
}

nb::object wire_switch(const PythonWiringPoint &key, nb::sequence case_values, nb::sequence positional,
                       nb::sequence named) {
    activate_contexts();
    auto &wiring = WiringContext::current().wiring();
    auto temporary_memory = std::pmr::unsynchronized_pool_resource{};
    auto memory = allocator{temporary_memory};
    auto builder = PythonArguments{wiring, memory};

    auto cases = std::vector<SwitchCaseArgument>{};
    cases.reserve(nb::len(case_values));
    for (const auto value : case_values) {
        const auto item = nb::cast<nb::tuple>(value);
        const auto &function = nb::cast<const PythonGraphDefinition &>(item[2]);
        if (nb::cast<bool>(item[0])) {
            cases.emplace_back(DEFAULT, function);
            continue;
        }

        const auto keys = nb::cast<nb::sequence>(item[1]);
        auto arguments = std::vector<WiringArgument>{};
        arguments.reserve(nb::len(keys));
        for (const auto case_key : keys) {
            arguments.push_back(builder.argument(case_key));
        }
        cases.emplace_back(std::span<const WiringArgument>{arguments}, function);
    }

    auto arguments = builder.ordinary_arguments(positional, named);
    return wiring_result(static_cast<WiringPoint>(
        hg::switch_(key.argument(wiring), std::span<const SwitchCaseArgument>{cases},
                    std::span<const WiringArgument>{arguments})));
}

nb::object wire_dispatch(const PythonGraphDefinition &contract, nb::sequence implementations,
                         nb::sequence fixed, nb::sequence positional, nb::dict named) {
    activate_contexts();
    auto &wiring = WiringContext::current().wiring();
    auto temporary_memory = std::pmr::unsynchronized_pool_resource{};
    auto memory = allocator{temporary_memory};
    auto arguments = wiring_arguments(contract.signature(), fixed, positional, named, memory, wiring,
                                      contract.wiring_parameter_types());

    auto implementation_templates = std::vector<const WiringTemplate *>{};
    implementation_templates.reserve(nb::len(implementations));
    const auto scope = PythonWiringScope::current();
    for (const auto implementation : implementations) {
        const auto native = nb::getattr(implementation, "_native_definition");
        if (nb::isinstance<PythonGraphDefinition>(native)) {
            implementation_templates.push_back(&nb::cast<const PythonGraphDefinition &>(native));
            continue;
        }
        if (!nb::isinstance<PythonNodeDefinition>(native)) {
            throw std::invalid_argument{"dispatch implementations must be Python graph or node definitions"};
        }

        const auto &definition = nb::cast<const PythonNodeDefinition &>(native);
        auto *node_template = scope->node_template(definition.identity());
        if (node_template == nullptr) {
            const auto retained = RuntimeSignatureNodeTemplate<PythonNodeDefinition>{definition.retain_function()};
            scope->add_node_template(definition.identity(), retained);
            node_template = scope->node_template(definition.identity());
        }
        implementation_templates.push_back(node_template);
    }

    auto dispatch = WiringTemplate{
        std::make_shared<PythonDispatchWiringDefinition>(contract.signature(), implementation_templates)};
    try {
        const auto *type_map = contract.configured_type_map();
        const auto result = type_map == nullptr
                                ? dispatch(std::span<const WiringArgument>{arguments})
                                : dispatch(*type_map, std::span<const WiringArgument>{arguments});
        return result ? wiring_result(*result) : nb::none();
    } catch (const nb::python_error &) {
        throw;
    } catch (const WiringError &error) {
        if (has_python_error(error)) {
            rethrow_python_error(error);
        }
        throw std::invalid_argument{std::string{"cannot wire dispatch: "} + error.what()};
    } catch (const std::exception &error) {
        throw std::invalid_argument{std::string{"cannot wire dispatch: "} + error.what()};
    }
}

nb::object invoke_try_except(const WiringTemplate &definition, std::vector<WiringArgument> arguments,
                             std::optional<bool> invalidate_output, std::optional<bool> keep_running) {
    arguments.insert(arguments.begin(), WiringArgument{ScalarValue<Opaque<const WiringTemplate *>>{&definition}});
    if (invalidate_output) {
        arguments.emplace_back(util::symbol{"invalidate_output"}, *invalidate_output);
    }
    if (keep_running) {
        arguments.emplace_back(util::symbol{"keep_running"}, *keep_running);
    }

    try {
        const auto result = static_cast<const WiringTemplate &>(hg::try_except)(
            std::span<const WiringArgument>{arguments});
        return result ? wiring_result(*result) : nb::none();
    } catch (const nb::python_error &) {
        throw;
    } catch (const WiringError &error) {
        if (has_python_error(error)) {
            rethrow_python_error(error);
        }
        throw std::invalid_argument{std::string{"cannot wire try_except: "} + error.what()};
    } catch (const std::exception &error) {
        throw std::invalid_argument{std::string{"cannot wire try_except: "} + error.what()};
    }
}

nb::object wire_try_except_node(const PythonNodeDefinition &definition, nb::sequence fixed,
                                nb::sequence positional, nb::dict named,
                                std::optional<bool> invalidate_output) {
    activate_contexts();
    auto &wiring = WiringContext::current().wiring();
    auto temporary_memory = std::pmr::unsynchronized_pool_resource{};
    auto memory = allocator{temporary_memory};
    auto arguments = wiring_arguments(definition.signature(), fixed, positional, named, memory, wiring,
                                      definition.wiring_parameter_types());

    const auto scope = PythonWiringScope::current();
    auto *node_template = scope->node_template(definition.identity());
    if (node_template == nullptr) {
        const auto retained = RuntimeSignatureNodeTemplate<PythonNodeDefinition>{definition.retain_function()};
        scope->add_node_template(definition.identity(), retained);
        node_template = scope->node_template(definition.identity());
    }
    return invoke_try_except(*node_template, std::move(arguments), invalidate_output, std::nullopt);
}

nb::object wire_try_except_graph(const PythonGraphDefinition &definition, nb::sequence fixed,
                                 nb::sequence positional, nb::dict named,
                                 std::optional<bool> invalidate_output, std::optional<bool> keep_running) {
    activate_contexts();
    auto &wiring = WiringContext::current().wiring();
    auto temporary_memory = std::pmr::unsynchronized_pool_resource{};
    auto memory = allocator{temporary_memory};
    auto arguments = wiring_arguments(definition.signature(), fixed, positional, named, memory, wiring,
                                      definition.wiring_parameter_types());

    return invoke_try_except(definition, std::move(arguments), invalidate_output, keep_running);
}

} // namespace

void bind_higher_order(nb::module_ &module) {
    nb::class_<PythonFeedback>(module, "Feedback")
        .def(nb::new_(&make_feedback), nb::arg("output_type"), nb::arg("name") = "")
        .def_prop_ro("output", &PythonFeedback::output)
        .def("bind", &PythonFeedback::bind, nb::arg("value"));
    module.def("feedback", &wire_feedback, nb::arg("value"), nb::arg("name") = "");
    module.def("_map", &wire_map);
    module.def("_filter_by", &wire_filter_by);
    module.def("_reduce", &wire_reduce);
    module.def("_mesh", &wire_mesh);
    module.def("_mesh_dependency", &wire_mesh_dependency);
    module.def("_mesh_selection_exists",
               [](const std::string &name) { return hg::details::mesh_selection_exists(name); });
    module.def("_switch", &wire_switch);
    module.def("_dispatch", &wire_dispatch);
    module.def("_try_except_node", &wire_try_except_node, nb::arg("definition"), nb::arg("fixed"),
               nb::arg("positional"), nb::arg("named"), nb::arg("invalidate_output") = nb::none());
    module.def("_try_except_graph", &wire_try_except_graph, nb::arg("definition"), nb::arg("fixed"),
               nb::arg("positional"), nb::arg("named"), nb::arg("invalidate_output") = nb::none(),
               nb::arg("keep_running") = nb::none());
}

} // namespace hg::python::details
