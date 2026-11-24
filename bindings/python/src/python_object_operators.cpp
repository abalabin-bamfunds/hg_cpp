#include "operator_binding.hpp"
#include <hg/python/type_descriptor.hpp>

#include <hg/graph.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/requirement.hpp>
#include <hg/graph/runtime_graph.hpp>
#include <hg/library/operators.hpp>
#include <hg/node.hpp>
#include <hg/node/runtime_signature_node_template.hpp>
#include <hg/overload.hpp>
#include <hg/operators.hpp>
#include <hg/python/gil.hpp>
#include <hg/python/node_definition.hpp>
#include <hg/python/node.hpp>
#include <hg/python/object.hpp>
#include <hg/python/scalar_conversion.hpp>
#include <hg/scalar/builtins.hpp>
#include <hg/scalar/value.hpp>
#include <hg/time_series/schema_variable.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/tsb/details/wiring.hpp>
#include <hg/time_series/ts/ts_output.hpp>
#include <hg/time_series/time_series_runtime_type.hpp>
#include <hg/type/schema.hpp>
#include <hg/type/time_series_bundle_type.hpp>
#include <hg/type/time_series_value_type.hpp>

#include <nanobind/nanobind.h>

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nb = nanobind;

namespace hg::python::details {
namespace {

using PYOBJECT = ScalarVariable<"PYOBJECT", PythonObject>;
using KEY = ScalarVariable<"KEY">;
using ATTRIBUTE = ScalarVariable<"ATTRIBUTE", string, symbol>;
using VALUE = operators::VALUE;
using CONVERT_RESULT = operators::CONVERT_RESULT;
using OUT = hg::OUT;

template <template <typename, auto...> typename Field>
using CONSTRUCTION_POSITIONAL = BundleSchemaVariableDeclaration<"PYTHON_CONSTRUCTION_POSITIONAL", Field>;

template <template <typename, auto...> typename Field>
using CONSTRUCTION_NAMED = BundleSchemaVariableDeclaration<"PYTHON_CONSTRUCTION_NAMED", Field>;

template <template <typename, auto...> typename Field>
using CONVERSION_SOURCE = BundleSchemaVariableDeclaration<"PYTHON_CONVERSION_SOURCE", Field>;

nb::object optional_attribute(nb::handle object, const char *name) {
    auto *value = PyObject_GetAttrString(object.ptr(), name);
    if (value != nullptr) {
        return nb::steal<nb::object>(value);
    }
    if (PyErr_ExceptionMatches(PyExc_AttributeError)) {
        PyErr_Clear();
        return {};
    }
    nb::raise_python_error();
}

nb::object type_hints(nb::handle object) {
    auto get_type_hints = nb::module_::import_("typing").attr("get_type_hints");
    return get_type_hints(object);
}

nb::object annotation(nb::handle annotations, nb::handle name) {
    auto *value = PyObject_GetItem(annotations.ptr(), name.ptr());
    if (value != nullptr) {
        return nb::steal<nb::object>(value);
    }
    if (PyErr_ExceptionMatches(PyExc_KeyError)) {
        PyErr_Clear();
        return {};
    }
    nb::raise_python_error();
}

nb::object return_annotation(nb::handle callable) {
    if (!optional_attribute(callable, "__annotations__")) {
        return {};
    }
    auto hints = type_hints(callable);
    return annotation(hints, nb::str{"return"});
}

nb::object field_annotation(nb::handle python_class, std::string_view field_name) {
    const auto dataclasses = nb::module_::import_("dataclasses");
    const auto typing = nb::module_::import_("typing");
    const auto dataclass_origin = typing.attr("get_origin")(python_class);
    const auto dataclass_type = dataclass_origin.is_none() ? nb::borrow<nb::object>(python_class)
                                                           : nb::borrow<nb::object>(dataclass_origin);
    auto hints = nb::object{};
    if (nb::cast<bool>(dataclasses.attr("is_dataclass")(dataclass_type))) {
        auto parameters = optional_attribute(dataclass_type, "__parameters__");
        const auto is_generic_origin = parameters && nb::len(parameters) != 0;
        if (!dataclass_origin.is_none() || !is_generic_origin) {
            auto schema = nb::module_::import_("hgraph.reflection").attr("_dataclass_schema")(python_class);
            auto fields = schema.attr("fields");
            const auto name = nb::str{field_name.data(), field_name.size()};
            auto *field_type = PyObject_GetItem(fields.ptr(), name.ptr());
            if (field_type != nullptr) {
                return nb::steal<nb::object>(field_type);
            }
            if (PyErr_ExceptionMatches(PyExc_KeyError)) {
                PyErr_Clear();
            } else {
                nb::raise_python_error();
            }
        }
        hints = type_hints(dataclass_type);
    } else {
        hints = type_hints(python_class);
    }

    const auto name = nb::str{field_name.data(), field_name.size()};
    auto field_type = annotation(hints, name);
    if (field_type) {
        return field_type;
    }

    auto field = optional_attribute(dataclass_type, std::string{field_name}.c_str());
    if (!field) {
        return {};
    }

    auto property_type = nb::module_::import_("builtins").attr("property");
    const auto is_property = PyObject_IsInstance(field.ptr(), property_type.ptr());
    if (is_property < 0) {
        nb::raise_python_error();
    }
    if (is_property == 0) {
        return {};
    }

    auto getter = optional_attribute(field, "fget");
    return getter ? return_annotation(getter) : nb::object{};
}

const TimeSeriesValueType *python_object_input_type(const WiringArguments &arguments, std::string_view name) {
    const auto *time_series = type_cast<TimeSeriesType>(&arguments.resolved_type(name));
    if (time_series == nullptr) {
        return nullptr;
    }
    return type_cast<TimeSeriesValueType>(&time_series->reference_free_type());
}

nb::object python_object_input_class(const WiringArguments &arguments, std::string_view name) {
    const auto *input = python_object_input_type(arguments, name);
    if (input == nullptr) {
        return {};
    }
    return scalar_conversions().python_type_annotation(input->value_type(), arguments.type_map());
}

const ScalarType *scalar_type_from_annotation(nb::handle annotation) {
    if (!annotation) {
        return nullptr;
    }
    const auto typing = nb::module_::import_("typing");
    const auto is_type_variable = PyObject_IsInstance(annotation.ptr(), typing.attr("TypeVar").ptr());
    if (is_type_variable < 0) {
        nb::raise_python_error();
    }
    if (!PyType_Check(annotation.ptr()) && is_type_variable == 0 &&
        typing.attr("get_origin")(annotation).is_none()) {
        return nullptr;
    }
    const auto native_type = nb::cast<TypeDescriptor>(nb::module_::import_("hgraph").attr("_native_type")(annotation));
    return type_cast<ScalarType>(&native_type.type());
}

const ScalarType *resolve_getitem_type(const WiringArguments &arguments) {
    auto python_class = python_object_input_class(arguments, "collection");
    if (!python_class) {
        return nullptr;
    }

    auto method = optional_attribute(python_class, "__getitem__");
    if (!method) {
        return nullptr;
    }
    return scalar_type_from_annotation(return_annotation(method));
}

std::optional<std::string> scalar_attribute_name(const WiringArguments &arguments) {
    const auto value = arguments.scalar("name");
    if (!value) {
        return std::nullopt;
    }

    if (&value->type() == &symbol_type()) {
        const auto name = scalar_cast<symbol>(*value).value();
        if (!name.has_value()) {
            return std::nullopt;
        }
        return std::string{name.text()};
    }
    if (&value->type() == &string_type()) {
        return std::string{scalar_cast<string>(*value).value()};
    }
    return std::nullopt;
}

const ScalarType *resolve_getattr_type(const WiringArguments &arguments) {
    const auto name = scalar_attribute_name(arguments);
    if (!name) {
        return nullptr;
    }

    const auto *input = python_object_input_type(arguments, "bundle");
    if (input == nullptr) {
        return nullptr;
    }
    if (const auto *schema = scalar_conversions().python_dataclass_schema(input->value_type(), arguments.type_map())) {
        if (const auto *field = schema->find(util::symbol{*name})) {
            return type_cast<ScalarType>(field->type);
        }
    }

    auto python_class = python_object_input_class(arguments, "bundle");
    if (!python_class) {
        return nullptr;
    }
    return scalar_type_from_annotation(field_annotation(python_class, *name));
}

RequirementResult python_object_output_requirement(const WiringArguments &arguments) {
    const auto &output = static_cast<const TimeSeriesValueType &>(*arguments.resolved_output_type());
    if (!scalar_conversions().can_from_python(output.value_type())) {
        return reject("the output scalar type has no Python conversion");
    }
    return accept;
}

nb::object python_dataclass_output_class(const TimeSeriesType &output_type, const TypeMap &type_map) {
    const auto *value_type = type_cast<TimeSeriesValueType>(&output_type.target_type());
    if (value_type == nullptr) {
        return {};
    }
    return scalar_conversions().python_type_annotation(value_type->value_type(), type_map);
}

nb::object validate_dataclass_conversion(nb::handle python_class, const std::vector<std::string> &field_names) {
    auto names = nb::list{};
    for (const auto &name : field_names) {
        names.append(nb::str{name.c_str()});
    }
    return nb::module_::import_("hgraph.reflection").attr("_conversion_binding_error")(python_class, names);
}

RequirementResult require_python_dataclass_output(const WiringArguments &arguments) {
    const auto gil = GilScope{};
    gil.check_error();

    const auto *output = arguments.resolved_output_type();
    const auto *value_type = output == nullptr ? nullptr : type_cast<TimeSeriesValueType>(&output->target_type());
    if (value_type == nullptr || !scalar_conversions().python_object_class(value_type->value_type()) ||
        !scalar_conversions().can_from_python(value_type->value_type())) {
        return reject("dataclass construction requires an explicit Python scalar result type");
    }

    const auto python_class = python_dataclass_output_class(*output, arguments.type_map());
    if (!python_class) {
        return reject("dataclass construction requires a registered dataclass scalar result type");
    }
    const auto dataclass_origin = nb::module_::import_("typing").attr("get_origin")(python_class);
    const auto dataclass_type = dataclass_origin.is_none() ? python_class : dataclass_origin;
    if (!nb::cast<bool>(nb::module_::import_("dataclasses").attr("is_dataclass")(dataclass_type))) {
        return reject("dataclass construction requires a registered dataclass scalar result type");
    }
    return accept;
}

const ScalarType &python_scalar_annotation(nb::handle annotation, const ScalarType *fallback,
                                           bool &accepts_absent_scalar) {
    if (annotation.is_none()) {
        if (fallback == nullptr) {
            throw WiringError{"an absent dataclass argument requires a scalar constructor annotation"};
        }
        return *fallback;
    }

    const auto native_type = nb::cast<TypeDescriptor>(nb::module_::import_("hgraph").attr("_native_type")(annotation));
    const auto *scalar_type = type_cast<ScalarType>(&native_type.type());
    if (scalar_type == nullptr) {
        throw WiringError{"dataclass constructor parameters require scalar annotations"};
    }
    accepts_absent_scalar = native_type.accepts_absent_scalar();
    return *scalar_type;
}

const ScalarType *wiring_argument_scalar_type(const WiringArgument &argument) {
    if (argument.is_scalar()) {
        if (!argument.is_untyped_absent_scalar()) {
            return type_cast<ScalarType>(&argument.type());
        }
    } else if (argument.is_time_series()) {
        const auto *time_series = type_cast<TimeSeriesType>(&argument.type());
        if (time_series != nullptr) {
            const auto *value_type = type_cast<TimeSeriesValueType>(&time_series->reference_free_type());
            if (value_type != nullptr) {
                return &value_type->value_type();
            }
        }
    }
    if (!argument.is_untyped_absent_scalar()) {
        throw WiringError{"dataclass construction requires scalar or scalar-valued time-series arguments"};
    }
    return nullptr;
}

WiringPoint wire_python_dataclass_constructor(GraphWiring &wiring, const TypeMap &type_map,
                                               const TimeSeriesType &output_type, nb::handle python_class,
                                               std::size_t positional_count,
                                               const std::vector<std::string> &keyword_names,
                                               std::vector<WiringArgument> arguments) {
    auto names = nb::list{};
    for (const auto &name : keyword_names) {
        names.append(nb::str{name.c_str()});
    }

    auto binding = nb::module_::import_("hgraph.reflection").attr("_constructor_arguments")(
        python_class, positional_count, names);
    const auto binding_error = binding[0];
    if (!binding_error.is_none()) {
        throw WiringError{"dataclass constructor cannot bind supplied arguments: " +
                          nb::cast<std::string>(binding_error)};
    }

    const auto annotations = nb::cast<nb::list>(binding[1]);
    if (nb::len(annotations) != arguments.size()) {
        throw WiringError{"dataclass constructor annotation count does not match supplied arguments"};
    }

    auto parameters = std::vector<Parameter>{};
    auto wiring_parameter_types = std::vector<const Type *>{};
    auto callback_arguments = PythonNodeDefinition::CallbackArguments{};
    parameters.reserve(arguments.size());
    wiring_parameter_types.reserve(arguments.size());
    callback_arguments.reserve(arguments.size());

    for (auto index = std::size_t{}; index < arguments.size(); ++index) {
        auto &argument = arguments[index];
        const auto *actual_scalar_type = wiring_argument_scalar_type(argument);
        auto accepts_absent_scalar = false;
        const auto &expected_scalar_type =
            python_scalar_annotation(annotations[index], actual_scalar_type, accepts_absent_scalar);
        const Type *input_type = &expected_scalar_type;
        if (argument.is_time_series()) {
            input_type = &time_series_value_type(expected_scalar_type, TimeSeriesGuarantee::ordinary);
        }
        auto parameter = Parameter{util::symbol{"constructor_argument_" + std::to_string(index)}, input_type};
        if (argument.is_time_series()) {
            parameter.validity = InputValidity::all_valid;
        }
        parameter.accepts_absent_scalar = accepts_absent_scalar;
        parameters.push_back(parameter);
        wiring_parameter_types.push_back(input_type);
        callback_arguments.push_back(
            {PythonNodeDefinition::CallbackParameter::input, static_cast<std::uint32_t>(index)});
        argument.clear_name();
        argument.clear_variadic_capture_mode();
    }

    auto constructor = nb::module_::import_("hgraph.reflection").attr("_make_dataclass_constructor")(
        python_class, positional_count, names);
    auto evaluation = PythonNodeDefinition::CallbackDefinition{constructor, std::move(callback_arguments)};
    auto definition = PythonNodeDefinition{
        std::make_shared<const PythonNodeDefinition::SignatureDefinition>(
            std::move(wiring_parameter_types),
            Signature{util::symbol{"dataclass_constructor"}, std::move(parameters), output_type}),
        true, true, std::move(evaluation), {}, {}, {}, nb::none(), true, false, QueueMode::standard};
    const auto node_template = RuntimeSignatureNodeTemplate<PythonNodeDefinition>{definition.retain_function()};
    const auto result = wiring.invoke(node_template, arguments, &type_map);
    if (!result) {
        throw WiringError{"dataclass constructor node has no time-series output"};
    }
    return *result;
}

std::vector<std::string> bundle_field_names(const TimeSeriesBundleType &type) {
    auto result = std::vector<std::string>{};
    result.reserve(type.item_count());
    for (auto index = std::size_t{}; index < type.item_count(); ++index) {
        result.emplace_back(type.item_name(index).text());
    }
    return result;
}

RequirementResult require_python_dataclass_conversion(const WiringArguments &arguments) {
    const auto gil = GilScope{};
    gil.check_error();

    const auto output_result = require_python_dataclass_output(arguments);
    if (!output_result.accepted()) {
        return output_result;
    }

    const auto &source_type = type_cast<TimeSeriesType>(arguments.resolved_type("value"));
    const auto *source_bundle = type_cast<TimeSeriesBundleType>(&source_type.target_type());
    if (source_bundle == nullptr) {
        return reject("dataclass conversion requires a TSB source");
    }
    const auto python_class = python_dataclass_output_class(*arguments.resolved_output_type(), arguments.type_map());
    const auto binding_error = validate_dataclass_conversion(python_class, bundle_field_names(*source_bundle));
    if (!binding_error.is_none()) {
        return reject(nb::cast<std::string>(binding_error));
    }
    return accept;
}

void publish_python_result(const Out<TS<VALUE>> &output, nb::handle value, EvaluationContext *context) {
    const auto &runtime_type = static_cast<const TimeSeriesValueRuntimeType &>(output.runtime_type());
    auto &memory = context->runtime_graph().allocation();
    auto result = scalar_conversions().from_python(runtime_type.scalar_runtime_type().type(), value, memory);
    output.set_value(std::move(result));
}

struct python_object_getitem_scalar_key {
    In<TS<PYOBJECT>> collection;
    Scalar<KEY> key;
    Out<TS<VALUE>> output;

    static const ScalarType *resolve(VALUE, const WiringArguments &arguments) {
        const auto gil = GilScope{};
        gil.check_error();
        return resolve_getitem_type(arguments);
    }

    static RequirementResult require(const WiringArguments &arguments) {
        const auto gil = GilScope{};
        gil.check_error();
        return python_object_output_requirement(arguments);
    }

    void evaluate(EvaluationContext *context) const {
        const auto collection_value = collection.value_view();
        const auto object = scalar_conversions().to_python(Scalar<>::from(collection_value));
        const auto index = scalar_conversions().to_python(Scalar<>::from(key));
        auto result = nb::steal<nb::object>(PyObject_GetItem(object.ptr(), index.ptr()));
        if (!result) {
            nb::raise_python_error();
        }
        publish_python_result(output, result, context);
    }
};

struct python_object_getitem_time_series_key {
    In<TS<PYOBJECT>> collection;
    In<TS<KEY>> key;
    Out<TS<VALUE>> output;

    static const ScalarType *resolve(VALUE, const WiringArguments &arguments) {
        const auto gil = GilScope{};
        gil.check_error();
        return resolve_getitem_type(arguments);
    }

    static RequirementResult require(const WiringArguments &arguments) {
        const auto gil = GilScope{};
        gil.check_error();
        return python_object_output_requirement(arguments);
    }

    void evaluate(EvaluationContext *context) const {
        const auto collection_value = collection.value_view();
        const auto key_value = key.value_view();
        const auto object = scalar_conversions().to_python(Scalar<>::from(collection_value));
        const auto index = scalar_conversions().to_python(Scalar<>::from(key_value));
        auto result = nb::steal<nb::object>(PyObject_GetItem(object.ptr(), index.ptr()));
        if (!result) {
            nb::raise_python_error();
        }
        publish_python_result(output, result, context);
    }
};

struct python_object_getattr {
    In<TS<PYOBJECT>> bundle;
    Scalar<ATTRIBUTE> name;
    State<PyObject *> python_name;
    Out<TS<VALUE>> output;

    static const ScalarType *resolve(VALUE, const WiringArguments &arguments) {
        const auto gil = GilScope{};
        gil.check_error();
        return resolve_getattr_type(arguments);
    }

    static RequirementResult require(const WiringArguments &arguments) {
        const auto gil = GilScope{};
        gil.check_error();
        if (!scalar_attribute_name(arguments)) {
            return reject("the attribute name must not be null");
        }
        if (const auto *input = python_object_input_type(arguments, "bundle")) {
            scalar_conversions().python_dataclass_schema(input->value_type(), arguments.type_map());
        }
        return python_object_output_requirement(arguments);
    }

    void start() const {
        const auto name_value = scalar_conversions().to_python(Scalar<>::from(name));
        auto python_name_value = nb::steal<nb::object>(PyUnicode_FromObject(name_value.ptr()));
        if (!python_name_value) {
            nb::raise_python_error();
        }

        *python_name = python_name_value.release().ptr();
    }

    void stop() const noexcept {
        if (auto *value = std::exchange(*python_name, nullptr); value != nullptr) {
            hg::python::Object::release_reference(value);
        }
    }

    void evaluate(EvaluationContext *context) const {
        const auto bundle_value = bundle.value_view();
        const auto object = scalar_conversions().to_python(Scalar<>::from(bundle_value));
        auto result = nb::steal<nb::object>(PyObject_GetAttr(object.ptr(), *python_name));
        if (!result) {
            nb::raise_python_error();
        }
        if (result.is_none()) {
            const auto field_name = nb::cast<std::string>(nb::handle{*python_name});
            const auto *schema = scalar_conversions().cached_python_dataclass_schema(bundle_value.type());
            const auto *field = schema == nullptr ? nullptr : schema->find(util::symbol{field_name});
            if (field != nullptr && field->optional) {
                output.invalidate();
                return;
            }
        }
        publish_python_result(output, result, context);
    }
};

} // namespace

void register_python_object_operators() {
    operators::getitem.overload(hg::python::node<python_object_getitem_scalar_key>());
    operators::getitem.overload(hg::python::node<python_object_getitem_time_series_key>());
    operators::getattr.overload(hg::python::node<python_object_getattr>());

    using namespace hg::literals;
    static const auto combine_dataclass = overload<operators::combine>{graph<OUT>(
        require = require_python_dataclass_output,
        [](const WiringArguments &arguments, wp<TSB<CONSTRUCTION_POSITIONAL>, var_args> positional,
           wp<TSB<CONSTRUCTION_NAMED>, var_kwargs> named) -> wp<OUT> {
            const auto gil = GilScope{};
            gil.check_error();

            auto positional_arguments = std::vector<WiringArgument>{};
            hg::details::append_wiring_arguments(positional_arguments, args(positional));
            auto named_arguments = std::vector<WiringArgument>{};
            hg::details::append_wiring_arguments(named_arguments, kwargs(named));

            auto keyword_names = std::vector<std::string>{};
            keyword_names.reserve(named_arguments.size());
            for (const auto &argument : named_arguments) {
                const auto name = argument.name();
                if (!name) {
                    throw WiringError{"a named dataclass constructor argument has no name"};
                }
                keyword_names.emplace_back(name->text());
            }
            const auto positional_count = positional_arguments.size();
            auto inputs = std::move(positional_arguments);
            inputs.reserve(inputs.size() + named_arguments.size());
            for (auto &argument : named_arguments) {
                inputs.push_back(std::move(argument));
            }

            const auto *output = arguments.resolved_output_type();
            if (output == nullptr) {
                throw WiringError{"dataclass construction requires an explicit time-series result type"};
            }
            const auto python_class = python_dataclass_output_class(*output, arguments.type_map());
            const auto result = wire_python_dataclass_constructor(
                WiringContext::current().wiring(), arguments.type_map(), *output, python_class, positional_count,
                keyword_names, std::move(inputs));
            return wp<OUT>{result};
        })};

    static const auto convert_dataclass = overload<operators::convert>{graph<CONVERT_RESULT>(
        require = require_python_dataclass_conversion,
        [](const WiringArguments &arguments, wp<TSB<CONVERSION_SOURCE>, "value"_n> value)
            -> wp<CONVERT_RESULT> {
            const auto gil = GilScope{};
            gil.check_error();

            const auto &source_series = type_cast<TimeSeriesType>(arguments.resolved_type("value"));
            const auto &source_type = type_cast<TimeSeriesBundleType>(source_series.target_type());
            auto inputs = std::vector<WiringArgument>{};
            auto keyword_names = bundle_field_names(source_type);
            inputs.reserve(source_type.item_count());
            for (auto index = std::size_t{}; index < source_type.item_count(); ++index) {
                const auto field = time_series_bundle_field(value, source_type.item_name(index));
                inputs.emplace_back(field);
                const auto &item_type = source_type.item_type(index);
                if (type_cast<TimeSeriesValueType>(&item_type.reference_free_type()) == nullptr) {
                    throw WiringError{"dataclass conversion requires scalar-valued TSB fields"};
                }
            }

            const auto *output = arguments.resolved_output_type();
            if (output == nullptr) {
                throw WiringError{"dataclass conversion requires an explicit time-series result type"};
            }
            const auto python_class = python_dataclass_output_class(*output, arguments.type_map());
            const auto result = wire_python_dataclass_constructor(
                WiringContext::current().wiring(), arguments.type_map(), *output, python_class, 0, keyword_names,
                std::move(inputs));
            return wp<CONVERT_RESULT>{result};
        })};
}

} // namespace hg::python::details
