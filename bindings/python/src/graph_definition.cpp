#include <hg/python/graph_definition.hpp>

#include <hg/operators.hpp>
#include <hg/python/gil.hpp>
#include <hg/python/scalar_conversion.hpp>
#include <hg/python/wiring_point.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/graph/context.hpp>
#include <hg/graph/wiring_parameter.hpp>
#include <hg/util/scope_exit.hpp>
#include <hg/type/type_of.hpp>

#include "python_context.hpp"
#include "python_requirement.hpp"
#include "wiring_argument.hpp"

#include <array>
#include <memory_resource>
#include <span>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace hg::python {
namespace nb = nanobind;

namespace {

thread_local std::shared_ptr<PythonWiringLifetime> active_wiring_lifetime;

class PythonGraphWiringDefinition final : public WiringDefinition {
  public:
    PythonGraphWiringDefinition(std::shared_ptr<const PythonNodeDefinition::SignatureDefinition> signature,
                                nanobind::handle function, bool lift_scalar_output, nanobind::handle requirement,
                                bool allows_output_inference)
        : signature_{std::move(signature)}, function_{function}, lift_scalar_output_{lift_scalar_output},
          allows_output_inference_{allows_output_inference} {
        if (signature_ == nullptr) {
            throw std::invalid_argument{"a Python graph requires a signature"};
        }
        if (!PyCallable_Check(function.ptr())) {
            throw std::invalid_argument{"a Python graph definition requires a callable"};
        }
        if (requirement.ptr() != nullptr && !requirement.is_none() && !PyCallable_Check(requirement.ptr())) {
            throw std::invalid_argument{"a Python wiring requirement must be callable"};
        }
        if (requirement.ptr() != nullptr && !requirement.is_none()) {
            requirement_function_.emplace(requirement);
        }
    }

    const Signature &signature() const final { return signature_->signature; }

    RequirementResult check_requirements(const WiringArguments &arguments) const final {
        if (!requirement_function_) {
            return accept;
        }
        auto gil = GilScope{};
        gil.check_error();
        const auto requirement = requirement_function_->lock();
        return python_requirement(requirement.get(), arguments);
    }

    bool allows_output_inference() const noexcept final { return allows_output_inference_; }

    std::span<const Type *const> wiring_parameter_types() const noexcept {
        return signature_->wiring_parameter_types;
    }

    PythonGraphDefinition specialize(std::span<const Type *const> input_types) const;

    std::optional<WiringPoint> wire(const WiringTemplate &, GraphWiring &, ResolvedSignature,
                                    const WiringArguments &,
                                    std::span<const WiringArgument> arguments) const final;

  private:
    std::shared_ptr<const PythonNodeDefinition::SignatureDefinition> signature_;
    WeakObject function_;
    bool lift_scalar_output_;
    std::optional<WeakObject> requirement_function_;
    bool allows_output_inference_;
};

} // namespace

PythonWiringScope::PythonWiringScope(GraphWiring &wiring) {
    if (active_wiring_lifetime != nullptr && active_wiring_lifetime->is_active_for(wiring)) {
        lifetime_ = active_wiring_lifetime;
        return;
    }

    previous_lifetime_ = active_wiring_lifetime;
    lifetime_ = std::make_shared<PythonWiringLifetime>(wiring);
    active_wiring_lifetime = lifetime_;
    owner_ = true;
}

PythonWiringScope::~PythonWiringScope() {
    if (!owner_) {
        return;
    }

    lifetime_->end();
    active_wiring_lifetime = std::move(previous_lifetime_);
}

std::shared_ptr<PythonWiringLifetime> PythonWiringScope::current() {
    if (active_wiring_lifetime == nullptr) {
        throw std::logic_error{"Python wiring points can only be created during graph construction"};
    }
    return active_wiring_lifetime;
}

void PythonWiringLifetime::enter_graph(nanobind::handle function, const WiringPath *path) {
    auto code = nb::getattr(function, "__code__", nb::none());
    graph_calls_.push_back({Object{code}, path, {}});
}

void PythonWiringLifetime::leave_graph() noexcept { graph_calls_.pop_back(); }

void PythonWiringLifetime::observe() {
    if (graph_calls_.empty()) {
        return;
    }

    auto &graph_call = graph_calls_.back();
    if (!graph_call.frame) {
        if (!graph_call.code || graph_call.code.get().ptr() == Py_None) {
            return;
        }

        auto *current_frame = PyEval_GetFrame();
        if (current_frame == nullptr) {
            return;
        }

        auto frame = nb::borrow<nb::object>(nb::handle{reinterpret_cast<PyObject *>(current_frame)});
        while (frame && frame.ptr() != Py_None) {
            auto code = nb::getattr(frame, "f_code", nb::none());
            if (code.ptr() == graph_call.code.get().ptr()) {
                graph_call.frame = Object{frame};
                break;
            }

            frame = nb::getattr(frame, "f_back", nb::none());
        }
        if (!graph_call.frame) {
            return;
        }
    }

    label_graph();
}

void PythonWiringLifetime::label_graph() {
    auto &graph_call = graph_calls_.back();
    if (!graph_call.frame) {
        return;
    }

    auto locals = nb::steal<nb::object>(PyObject_GetAttrString(graph_call.frame.get().ptr(), "f_locals"));
    if (!locals) {
        nb::raise_python_error();
    }
    auto items = nb::steal<nb::object>(PyMapping_Items(locals.ptr()));
    if (!items) {
        nb::raise_python_error();
    }

    const auto count = PySequence_Size(items.ptr());
    if (count < 0) {
        nb::raise_python_error();
    }
    for (auto index = Py_ssize_t{}; index < count; ++index) {
        auto *item = PySequence_GetItem(items.ptr(), index);
        if (item == nullptr) {
            nb::raise_python_error();
        }
        auto entry = nb::steal<nb::object>(item);
        const auto key = PyTuple_GetItem(entry.ptr(), 0);
        const auto value = PyTuple_GetItem(entry.ptr(), 1);
        if (key == nullptr || value == nullptr || !PyUnicode_Check(key) ||
            !nb::isinstance<PythonWiringPoint>(value)) {
            continue;
        }

        const auto point = nb::cast<const PythonWiringPoint &>(nb::handle{value}).get(*wiring_);
        const auto identity = wiring_->node_call_identity(point);
        if (!identity) {
            continue;
        }

        auto name_size = Py_ssize_t{};
        const auto *name = PyUnicode_AsUTF8AndSize(key, &name_size);
        if (name == nullptr) {
            nb::raise_python_error();
        }
        wiring_->set_default_node_label(
            *identity, graph_call.path, util::symbol{std::string_view{name, static_cast<std::size_t>(name_size)}});
    }
}

PythonGraphDefinition::PythonGraphDefinition(
    std::shared_ptr<const PythonNodeDefinition::SignatureDefinition> signature, nanobind::handle function,
    bool lift_scalar_output, nanobind::handle requirement, bool allows_output_inference)
    : WiringTemplate{std::make_shared<PythonGraphWiringDefinition>(std::move(signature), function,
                                                                   lift_scalar_output, requirement,
                                                                   allows_output_inference)} {}

std::span<const Type *const> PythonGraphDefinition::wiring_parameter_types() const noexcept {
    return static_cast<const PythonGraphWiringDefinition &>(*definition()).wiring_parameter_types();
}

PythonGraphDefinition PythonGraphDefinition::specialize(std::span<const Type *const> input_types) const {
    auto specialized = static_cast<const PythonGraphWiringDefinition &>(*definition()).specialize(input_types);
    if (configured_type_map() != nullptr) {
        specialized.configure_type_map(configured_type_map()->copy());
    }
    return specialized;
}

PythonGraphDefinition PythonGraphWiringDefinition::specialize(std::span<const Type *const> input_types) const {
    auto resolution = signature_->signature.resolve(input_types);
    auto parameters = std::vector<Parameter>{};
    parameters.reserve(signature_->signature.parameter_count());
    auto wiring_parameter_types = std::vector<const Type *>{};
    wiring_parameter_types.reserve(signature_->signature.parameter_count());

    for (auto index = std::size_t{}; index < signature_->signature.parameter_count(); ++index) {
        auto parameter = signature_->signature.parameter(index);
        parameter.type = resolution.parameters[index].type;
        wiring_parameter_types.push_back(parameter.type);
        parameters.push_back(std::move(parameter));
    }

    auto specialized_signature = resolution.output == nullptr
                                     ? Signature{resolution.name, std::move(parameters)}
                                     : Signature{resolution.name, std::move(parameters), *resolution.output};
    auto defaults = std::vector<WiringParameter>{};
    for (auto index = std::size_t{}; index < signature_->signature.parameter_count(); ++index) {
        if (const auto *default_argument = signature_->signature.default_argument(index)) {
            defaults.emplace_back(signature_->signature.parameter(index).name.text(), *default_argument);
        }
    }
    if (!defaults.empty()) {
        specialized_signature = specialized_signature.with_defaults(defaults);
    }
    auto definition = std::make_shared<PythonNodeDefinition::SignatureDefinition>(
        std::move(wiring_parameter_types), std::move(specialized_signature));
    auto function = function_.lock();
    auto requirement = requirement_function_ ? requirement_function_->lock() : Object{};
    return {std::move(definition), function.get(), lift_scalar_output_, requirement.get(), allows_output_inference_};
}

PythonGraphDefinition PythonGraphDefinition::specialize(const TypeMap &type_map) const {
    auto specialized = *this;
    specialized.configure_type_map(type_map.copy());
    return specialized;
}

std::optional<WiringPoint> PythonGraphWiringDefinition::wire(const WiringTemplate &, GraphWiring &wiring,
                                                             ResolvedSignature resolved_signature,
                                                             const WiringArguments &,
                                                             std::span<const WiringArgument> arguments) const {
    if (&WiringContext::current().wiring() != &wiring) {
        throw std::logic_error{"a Python graph must wire in its active graph context"};
    }

    auto gil = nanobind::gil_scoped_acquire{};
    details::activate_contexts();
    auto context_scopes = hg::details::ContextScopes::activate_context_parameters(resolved_signature, arguments);
    auto scope = PythonWiringScope{wiring};
    auto python_arguments = std::vector<nanobind::object>{};
    python_arguments.reserve(arguments.size());
    for (auto index = std::size_t{}; index < arguments.size(); ++index) {
        const auto &argument = arguments[index];
        if (const auto *expected_type = type_cast<TypeScalarType>(resolved_signature.parameters[index].type)) {
            const auto *supplied_type = argument.is_scalar()
                                            ? type_cast<TypeScalarType>(&argument.scalar().type())
                                            : nullptr;
            if (supplied_type != nullptr) {
                const auto scalar = argument.scalar();
                const auto &data = hg::details::scalar_data(scalar);
                const auto *target = static_cast<const Type *>(nullptr);
                data.runtime_type().read_value(data.mode(), data.data_word(), &target);
                python_arguments.push_back(
                    scalar_conversions().python_type_annotation(*target, TypeMap{}));
            } else {
                python_arguments.push_back(
                    scalar_conversions().python_type_annotation(expected_type->type(), TypeMap{}));
            }
            continue;
        }
        if (argument.is_time_series()) {
            const auto optional = argument.requires_optional() ||
                                  resolved_signature.parameters[index].validity == InputValidity::optional;
            const auto valid_items = argument.annotations().valid_items ||
                                     resolved_signature.parameters[index].valid_items;
            python_arguments.push_back(nanobind::cast(
                PythonWiringPoint{argument.time_series(), scope.lifetime(), optional, valid_items}));
            continue;
        }
        if (argument.is_scalar()) {
            if (!argument.present()) {
                python_arguments.emplace_back(nanobind::none());
            } else {
                python_arguments.push_back(scalar_conversions().to_python(argument.scalar()));
            }
            continue;
        }

        throw std::invalid_argument{"Python graph parameters do not support graph arguments yet"};
    }

    auto tuple = nanobind::tuple_builder{python_arguments.size()};
    for (auto &argument : python_arguments) {
        tuple.put(argument);
    }
    auto call_arguments = tuple.commit();
    const auto function = function_.lock();
    scope.lifetime()->enter_graph(function.get(), WiringContext::current().path());
    auto leave_graph = util::scope_exit{[&]() noexcept { scope.lifetime()->leave_graph(); }};
    auto *result = PyObject_CallObject(function.get().ptr(), call_arguments.ptr());
    if (result == nullptr) {
        nanobind::raise_python_error();
    }
    auto returned = nanobind::steal<nanobind::object>(result);
    scope.lifetime()->label_graph();

    const auto *expected_output = resolved_signature.output;
    if (returned.is_none()) {
        if (expected_output != nullptr) {
            throw std::invalid_argument{"a Python graph with an output annotation returned None"};
        }
        return std::nullopt;
    }

    if (nanobind::isinstance<PythonWiringPoint>(returned)) {
        if (expected_output == nullptr && !allows_output_inference_) {
            throw std::invalid_argument{"a Python sink graph must return None"};
        }
        return nanobind::cast<PythonWiringPoint>(returned).get(wiring);
    }

    if (allows_output_inference_) {
        auto temporary_memory = std::pmr::unsynchronized_pool_resource{};
        auto memory = allocator{temporary_memory};
        auto scalar_argument = details::wiring_argument(returned, memory, wiring);
        const auto scalar_arguments = std::array{std::move(scalar_argument)};
        const auto point = static_cast<const WiringTemplate &>(operators::const_)(
            std::span<const WiringArgument>{scalar_arguments});
        if (!point) {
            throw WiringError{"a Python callable returned a scalar that cannot be lifted to a time series"};
        }
        return *point;
    }

    if (expected_output == nullptr) {
        throw std::invalid_argument{"a Python sink graph must return None"};
    }

    if (!lift_scalar_output_) {
        throw std::invalid_argument{"a Python graph with a time-series return annotation must return a wiring point"};
    }

    const auto *output_type = type_cast<TimeSeriesValueType>(expected_output);
    if (output_type == nullptr) {
        throw std::logic_error{"a scalar-returning Python graph requires a time-series value output"};
    }

    auto temporary_memory = std::pmr::unsynchronized_pool_resource{};
    auto memory = allocator{temporary_memory};
    auto scalar_argument = details::wiring_argument(output_type->value_type(), returned, memory, wiring);
    const auto scalar_arguments = std::array{std::move(scalar_argument)};
    const auto point = static_cast<const WiringTemplate &>(operators::const_)(
        std::span<const WiringArgument>{scalar_arguments});
    if (!point) {
        throw WiringError{"a Python graph returned a scalar that cannot be lifted to its declared time series"};
    }

    return *point;
}

} // namespace hg::python
