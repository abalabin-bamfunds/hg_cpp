#include "wiring_argument.hpp"

#include <nanobind/stl/string.h>

#include <hg/graph/details/variadic_wiring_record.hpp>
#include <hg/graph/graph_argument.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/graph/wiring_template.hpp>
#include <hg/operators.hpp>
#include <hg/node/runtime_signature_node_template.hpp>
#include <hg/python/graph_definition.hpp>
#include <hg/python/node_definition.hpp>
#include <hg/python/scalar_conversion.hpp>
#include <hg/python/wiring_point.hpp>
#include <hg/type/time_series_bundle_type.hpp>
#include <hg/type/signature.hpp>
#include <hg/type/type_of.hpp>
#include <hg/type/type.hpp>
#include <hg/type/type_variable.hpp>

#include <hg/python/type_descriptor.hpp>

#include <array>
#include <stdexcept>
#include <string>
#include <vector>

namespace nb = nanobind;

namespace {

bool is_builtin_python_collection(nb::handle value) noexcept {
    auto *type = Py_TYPE(value.ptr());
    return type == &PyTuple_Type || type == &PyList_Type || type == &PySet_Type || type == &PyFrozenSet_Type ||
           type == &PyDict_Type;
}

} // namespace

namespace hg::python::details {

namespace {

bool is_auto_resolve(nb::handle value) {
    const auto hgraph = nb::module_::import_("hgraph");
    return nb::cast<bool>(hgraph.attr("_is_auto_resolve")(value));
}

bool is_type_argument_value(nb::handle value) {
    const auto hgraph = nb::module_::import_("hgraph");
    return nb::cast<bool>(hgraph.attr("_is_type_argument_value")(value));
}

} // namespace

WiringArgument wiring_type_argument(nb::handle value, const Type *expected) {
    const auto hgraph = nb::module_::import_("hgraph");
    if (is_auto_resolve(value)) {
        return WiringArgument{AUTO_RESOLVE};
    }

    const auto expected_type = expected == nullptr ? nb::none() : nb::cast(TypeDescriptor{*expected});
    const auto descriptor = nb::cast<TypeDescriptor>(hgraph.attr("_native_type_argument")(value, expected_type));
    return WiringArgument::type_argument(descriptor.type());
}

WiringArgument wiring_argument(const Type &expected, nb::handle value, allocator &memory, GraphWiring &wiring) {
    if (nb::isinstance<PythonWiringPoint>(value)) {
        return nb::cast<PythonWiringPoint>(value).argument(wiring);
    }

    if (value.is_none()) {
        return WiringArgument{std::nullopt};
    }

    if (const auto *type_scalar = type_cast<TypeScalarType>(&expected)) {
        return wiring_type_argument(value, &type_scalar->type());
    }
    if (is_builtin_python_collection(value)) {
        auto *expected_scalar = type_cast<ScalarType>(&expected);
        if (const auto *expected_series = type_cast<TimeSeriesValueType>(&expected); expected_series != nullptr) {
            expected_scalar = &expected_series->value_type();
        }
        if (expected_scalar == nullptr || !expected_scalar->is_resolved()) {
            return wiring_argument(value, memory, wiring);
        }
    }
    if (dynamic_cast<const TypeVariableType<Type> *>(&expected) != nullptr) {
        return wiring_argument(value, memory, wiring);
    }

    const auto *scalar_type = type_cast<ScalarType>(&expected);
    const auto *time_series_type = type_cast<TimeSeriesValueType>(&expected);
    if (scalar_type == nullptr && time_series_type == nullptr) {
        throw std::invalid_argument{"Python node and graph arguments require scalar or TS[T] types"};
    }

    const auto expects_scalar = scalar_type != nullptr;
    if (time_series_type != nullptr) {
        scalar_type = &time_series_type->value_type();
    }

    auto scalar = [&] {
        try {
            return scalar_conversions().from_python(*scalar_type, value, memory);
        } catch (nb::python_error &) {
            throw;
        } catch (const std::exception &error) {
            auto message = std::string{"cannot convert Python value to scalar type "};
            message += scalar_type->format_name();
            message += ": ";
            message += error.what();
            throw std::invalid_argument{std::move(message)};
        }
    }();
    if (expects_scalar) {
        return WiringArgument{std::move(scalar)};
    }

    auto arguments = std::array{WiringArgument{std::move(scalar)}};
    const auto point =
        static_cast<const WiringTemplate &>(operators::const_)(std::span<const WiringArgument>{arguments});
    if (!point) {
        throw std::logic_error{"the const operator did not produce a time series"};
    }
    return WiringArgument{*point};
}

WiringArgument wiring_argument(nb::handle value, allocator &memory, GraphWiring &wiring) {
    if (nb::isinstance<PythonWiringPoint>(value)) {
        return nb::cast<PythonWiringPoint>(value).argument(wiring);
    }
    if (value.is_none()) {
        return WiringArgument{std::nullopt};
    }
    if (is_auto_resolve(value)) {
        return WiringArgument{AUTO_RESOLVE};
    }
    if (is_type_argument_value(value)) {
        return wiring_type_argument(value, nullptr);
    }
    if (!PyCallable_Check(value.ptr())) {
        auto result = WiringArgument{scalar_conversions().from_python(value, memory)};
        if (is_builtin_python_collection(value) && !scalar_conversions().has_explicit_python_type(value.type())) {
            result.set_concrete_type(scalar_conversions().concrete_source_type(value));
        }
        return result;
    }

    const auto hgraph = nb::module_::import_("hgraph");
    auto definition = nb::borrow<nb::object>(value);
    const auto is_node = nb::isinstance(value, hgraph.attr("NodeDefinition"));
    if (!is_node && !nb::isinstance(value, hgraph.attr("GraphDefinition"))) {
        const auto inspect = hgraph.attr("inspect");
        if (scalar_conversions().has_explicit_python_type(value.type()) ||
            (!nb::cast<bool>(inspect.attr("isfunction")(value)) &&
             !nb::cast<bool>(inspect.attr("ismethod")(value)))) {
            return WiringArgument{scalar_conversions().from_python(value, memory)};
        }
        definition = hgraph.attr("_callable_graph")(value);
    }

    wiring.retain_wiring_owner(Object{definition}.share_owner());
    const auto native = definition.attr("_native_definition");
    if (!is_node) {
        return WiringArgument{GraphArgument{nb::cast<const PythonGraphDefinition &>(native)}};
    }

    const auto &node = nb::cast<const PythonNodeDefinition &>(native);
    auto function = RuntimeSignatureNodeTemplate<PythonNodeDefinition>{node.retain_function()};
    const auto type_arguments = nb::cast<nb::tuple>(definition.attr("_type_arguments"));
    if (!type_arguments.empty()) {
        const auto type_parameters = nb::cast<nb::tuple>(definition.attr("_type_parameters"));
        auto type_map = TypeMap{};
        for (auto index = std::size_t{}; index < type_arguments.size(); ++index) {
            const auto parameter = nb::cast<TypeDescriptor>(hgraph.attr("_native_type")(type_parameters[index]));
            const auto argument = nb::cast<TypeDescriptor>(type_arguments[index]);
            if (!type_of(parameter.type()).match(type_of(argument.type()), type_map)) {
                throw std::invalid_argument{"type argument does not satisfy its declared type parameter"};
            }
        }
        function.configure_type_map(std::move(type_map));
    }
    return WiringArgument{GraphArgument{function}};
}

std::vector<WiringArgument> wiring_arguments(const Signature &signature, nb::sequence fixed_values,
                                             nb::sequence positional_values, nb::dict named_values, allocator &memory,
                                             GraphWiring &wiring, std::span<const Type *const> parameter_types) {
    const auto fixed_parameter_count = signature.first_variadic_parameter().value_or(signature.parameter_count());
    auto fixed_parameters = std::vector<std::size_t>{};
    fixed_parameters.reserve(fixed_parameter_count);
    for (auto index = std::size_t{}; index < fixed_parameter_count; ++index) {
        if (!signature.parameter(index).context) {
            fixed_parameters.push_back(index);
        }
    }
    if (nb::len(fixed_values) != fixed_parameters.size()) {
        throw std::invalid_argument{"the Python definition received the wrong number of fixed arguments"};
    }

    auto arguments = std::vector<WiringArgument>{};
    arguments.reserve(fixed_parameters.size() + nb::len(positional_values) + nb::len(named_values));
    for (auto index = std::size_t{}; index < fixed_parameters.size(); ++index) {
        const auto parameter_index = fixed_parameters[index];
        const auto &expected = parameter_types.empty() ? *signature.parameter(parameter_index).type
                                                       : *parameter_types[parameter_index];
        arguments.push_back(wiring_argument(expected, fixed_values[index], memory, wiring));
    }

    for (auto index = std::size_t{}; index < nb::len(positional_values); ++index) {
        auto argument = wiring_argument(positional_values[index], memory, wiring);
        argument.set_variadic_name(util::symbol{std::to_string(index)}, hg::details::VariadicMode::positional);
        arguments.push_back(std::move(argument));
    }

    const auto positional_parameter = signature.variadic_parameter(hg::details::VariadicMode::positional);
    const auto named_parameter = signature.variadic_parameter(hg::details::VariadicMode::named);
    for (const auto [name, value] : named_values) {
        auto argument = wiring_argument(value, memory, wiring);
        const auto argument_name = util::symbol{nb::cast<std::string>(name)};
        const auto fixed_parameter = [&] {
            for (auto index = std::size_t{}; index < fixed_parameter_count; ++index) {
                if (signature.parameter(index).name == argument_name) {
                    return true;
                }
            }
            return false;
        }();
        if (fixed_parameter) {
            argument.set_variadic_name(argument_name, hg::details::VariadicMode::none);
            argument.match_fixed_parameter_by_name();
            arguments.push_back(std::move(argument));
            continue;
        }
        const auto exact_parameter =
            (positional_parameter && signature.parameter(*positional_parameter).name == argument_name) ||
            (named_parameter && signature.parameter(*named_parameter).name == argument_name);
        if (exact_parameter && argument.is_time_series() &&
            hg::details::variadic_wiring_record(argument.time_series()) != nullptr) {
            argument.clear_name();
        } else {
            argument.set_variadic_name(argument_name, exact_parameter ? hg::details::VariadicMode::none
                                                                      : hg::details::VariadicMode::named);
        }
        arguments.push_back(std::move(argument));
    }
    return arguments;
}

} // namespace hg::python::details

namespace hg::python {

WiringArgument PythonWiringPoint::argument(const GraphWiring &wiring) const {
    const auto point = get(wiring);
    if (!point.has_output()) {
        throw std::invalid_argument{"a Python wiring point must have an output"};
    }

    auto result = WiringArgument{point};
    if (result.is_scalar() && result.present()) {
        auto &conversions = scalar_conversions();
        if (conversions.python_object_class(result.scalar().type())) {
            auto value = conversions.to_python(result.scalar());
            if (is_builtin_python_collection(value) && !conversions.has_explicit_python_type(value.type())) {
                const auto &source_type = conversions.concrete_source_type(value);
                result.set_concrete_type(source_type);
            }
        }
    }
    if (requires_optional_) {
        result.require_optional();
    }
    if (requires_valid_items_) {
        result.require_valid_items();
    }
    return result;
}

nb::object PythonWiringPoint::copy_with(nb::kwargs replacements) const {
    auto &wiring = WiringContext::current().wiring();
    const auto point = get(wiring);
    const auto *bundle = type_cast<TimeSeriesBundleType>(&point.type().target_type());
    if (bundle == nullptr) {
        throw nb::type_error("copy_with requires a TSB wiring point");
    }

    for (const auto &[key, value] : replacements) {
        const auto field_name = nb::cast<std::string>(key);
        if (!bundle->find_item_index(util::symbol{field_name})) {
            throw nb::type_error(("copy_with received unknown TSB field " + field_name).c_str());
        }
    }

    auto fields = nb::dict{};
    for (auto index = std::size_t{}; index < bundle->item_count(); ++index) {
        const auto field_name = bundle->item_name(index).text();
        const auto python_name = nb::str{field_name.data(), field_name.size()};
        const auto contains = PyDict_Contains(replacements.ptr(), python_name.ptr());
        if (contains < 0) {
            nb::raise_python_error();
        }
        if (contains != 0) {
            fields[python_name] = replacements[python_name];
            continue;
        }

        const auto field = static_cast<WiringPoint>(operators::getattr(point, util::symbol{field_name}));
        fields[python_name] = nb::cast(PythonWiringPoint{field, lifetime_});
    }

    const auto &output_type = type_cast<TimeSeriesBundleType>(
        bundle->with_guarantee_limit(TimeSeriesGuarantee::ordinary));
    const auto combine = nb::module_::import_("hgraph").attr("operators").attr("combine");
    auto specialized = combine[nb::cast(TypeDescriptor{output_type})];
    return specialized(**fields);
}

PythonWiringPoint PythonWiringPoint::as_optional() const {
    lifetime_->check();
    if (!point_.has_output()) {
        throw std::invalid_argument{"opt requires a Python wiring point with an output"};
    }

    return {point_, lifetime_, true, requires_valid_items_};
}

PythonWiringPoint PythonWiringPoint::as_valid_items() const {
    lifetime_->check();
    if (!point_.has_output()) {
        throw std::invalid_argument{"valid_items requires a Python wiring point with an output"};
    }

    return {point_, lifetime_, requires_optional_, true};
}

} // namespace hg::python
