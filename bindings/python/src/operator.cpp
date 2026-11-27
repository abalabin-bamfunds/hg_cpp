#include <hg/python/operator.hpp>

#include "operator_binding.hpp"
#include "python_context.hpp"
#include "wiring_argument.hpp"

#include <hg/graph/details/variadic_wiring_record.hpp>
#include <hg/graph/operator.hpp>
#include <hg/graph/wiring_context.hpp>
#include <hg/library/operators.hpp>
#include <hg/operators.hpp>
#include <hg/python/enum.hpp>
#include <hg/python/scalar_conversion.hpp>
#include <hg/python/wiring_point.hpp>
#include <hg/python/graph_definition.hpp>
#include <hg/python/node_definition.hpp>
#include <hg/node/runtime_signature_node_template.hpp>
#include <hg/scalar/enum/scalar_type.hpp>
#include <hg/util/scope_exit.hpp>

#include <nanobind/stl/string.h>

#include <algorithm>
#include <array>
#include <memory_resource>
#include <span>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace nb = nanobind;

namespace hg::python {
namespace details {
namespace {

struct RegisteredWiringMethod {
    Operator *operation;
    std::vector<const Type *> receiver_types;
};

auto &registered_wiring_methods() {
    static auto methods = std::unordered_map<std::string, RegisteredWiringMethod>{};
    return methods;
}

} // namespace

PythonOperator::PythonOperator(Operator &operation, std::span<const Type *const> type_parameters)
    : operation_{&operation}, type_parameters_{type_parameters.begin(), type_parameters.end()} {}

PythonOperator::PythonOperator(std::shared_ptr<Operator> operation,
                               std::span<const Type *const> type_parameters)
    : operation_{operation.get()}, owned_operation_{std::move(operation)},
      type_parameters_{type_parameters.begin(), type_parameters.end()} {
    if (operation_ == nullptr) {
        throw std::invalid_argument{"a Python operator requires a native operator"};
    }
}

PythonOperator::PythonOperator(const PythonOperator &other)
    : operation_{other.operation_}, owned_operation_{other.owned_operation_},
      overload_owners_{other.overload_owners_},
      type_parameters_{other.type_parameters_}, type_map_{other.type_map_.copy()}, owner_{other.owner_} {}

nb::object PythonOperator::call(nb::args positional, nb::kwargs named) const {
    return call(std::span<const nb::handle>{}, positional, named);
}

nb::object PythonOperator::call_with_receiver(nb::handle receiver, nb::args positional, nb::kwargs named) const {
    const auto leading_arguments = std::array{receiver};
    return call(std::span<const nb::handle>{leading_arguments}, positional, named);
}

nb::object PythonOperator::call(std::span<const nb::handle> leading_arguments, nb::args positional,
                                nb::kwargs named) const {
    auto &wiring = WiringContext::current().wiring();
    auto temporary_memory = std::pmr::unsynchronized_pool_resource{};
    auto memory = allocator{temporary_memory};
    auto arguments = std::vector<WiringArgument>{};
    arguments.reserve(leading_arguments.size() + positional.size() + named.size());

    for (const auto value : leading_arguments) {
        arguments.push_back(wiring_argument(value, memory, wiring));
    }

    for (const auto value : positional) {
        arguments.push_back(wiring_argument(value, memory, wiring));
    }

    auto position = Py_ssize_t{};
    PyObject *name{};
    PyObject *value{};
    while (PyDict_Next(named.ptr(), &position, &name, &value)) {
        auto name_size = Py_ssize_t{};
        const auto *name_text = PyUnicode_AsUTF8AndSize(name, &name_size);
        if (name_text == nullptr) {
            nb::raise_python_error();
        }

        arguments.emplace_back(util::symbol{std::string_view{name_text, static_cast<std::size_t>(name_size)}},
                               wiring_argument(nb::handle{value}, memory, wiring));
    }

    return invoke(arguments);
}

nb::object PythonOperator::call(nb::handle lhs, nb::handle rhs) const {
    auto &wiring = WiringContext::current().wiring();
    auto temporary_memory = std::pmr::unsynchronized_pool_resource{};
    auto memory = allocator{temporary_memory};
    const auto arguments = std::array{wiring_argument(lhs, memory, wiring), wiring_argument(rhs, memory, wiring)};
    return invoke(arguments);
}

nb::object PythonOperator::call(nb::handle value) const {
    auto &wiring = WiringContext::current().wiring();
    auto temporary_memory = std::pmr::unsynchronized_pool_resource{};
    auto memory = allocator{temporary_memory};
    const auto arguments = std::array{wiring_argument(value, memory, wiring)};
    return invoke(arguments);
}

nb::object PythonOperator::invoke(std::span<const WiringArgument> arguments) const {
    activate_contexts();
    try {
        if (owner_) {
            WiringContext::current().wiring().retain_wiring_owner(owner_->lock().share_owner());
        }
        if (overload_owners_ != nullptr) {
            WiringContext::current().wiring().retain_wiring_owner(overload_owners_);
        }
        const auto result = static_cast<const WiringTemplate &>(*operation_)(type_map_, arguments);
        if (!result) {
            return nb::none();
        }
        const auto annotations = operation_->result_annotations(arguments);
        return nb::cast(PythonWiringPoint{*result, PythonWiringScope::current(), annotations.optional,
                                          annotations.valid_items});
    } catch (const nb::python_error &) {
        throw;
    } catch (const std::exception &error) {
        throw std::invalid_argument{"cannot wire operator '" + name() + "': " + error.what()};
    }
}

PythonOperator PythonOperator::map_type_arguments(nb::handle arguments) const {
    const auto tuple = PyTuple_Check(arguments.ptr());
    const auto size = tuple ? PyTuple_Size(arguments.ptr()) : Py_ssize_t{1};
    if (static_cast<std::size_t>(size) > type_parameters_.size()) {
        throw std::invalid_argument{"too many positional type arguments for this operator"};
    }
    if (size == 0) {
        throw std::invalid_argument{"an operator type argument list cannot be empty"};
    }

    auto type_map = type_map_.copy();
    for (auto index = Py_ssize_t{}; index < size; ++index) {
        const auto value = tuple ? nb::handle{PyTuple_GetItem(arguments.ptr(), index)} : arguments;
        const auto parameter_index = static_cast<std::size_t>(index);
        const auto &type = python_type_argument(value, *type_parameters_[parameter_index]);
        if (!type_map.bind_type_argument(*type_parameters_[parameter_index], type)) {
            const auto parameter_name = type_parameters_[parameter_index]->format_name();
            throw std::invalid_argument{"type argument does not match operator parameter '" +
                                        std::string{parameter_name} + "'"};
        }
    }

    auto result = *this;
    result.type_map_ = std::move(type_map);
    return result;
}

void PythonOperator::set_owner(nb::handle owner) { owner_ = WeakObject{owner}; }

void PythonOperator::register_overload(nb::handle owner) {
    if (!nb::hasattr(owner, "_native_definition")) {
        throw std::invalid_argument{"operator overloads must be decorated Python node or graph definitions"};
    }
    const auto native = nb::getattr(owner, "_native_definition");
    const auto is_node = nb::isinstance<PythonNodeDefinition>(native);
    const auto is_graph = nb::isinstance<PythonGraphDefinition>(native);
    if (!is_node && !is_graph) {
        throw std::invalid_argument{"operator overloads must be decorated Python node or graph definitions"};
    }

    const auto retain_owner = owned_operation_ == nullptr;
    if (retain_owner) {
        if (overload_owners_ == nullptr) {
            overload_owners_ = std::make_shared<std::vector<Object>>();
        }
        overload_owners_->emplace_back(owner);
    }

    auto rollback_owner = util::scope_exit{[&]() noexcept {
        if (retain_owner) {
            overload_owners_->pop_back();
        }
    }};
    if (is_node) {
        const auto &node = nb::cast<const PythonNodeDefinition &>(native);
        operation_->overload(RuntimeSignatureNodeTemplate<PythonNodeDefinition>{node});
    } else {
        operation_->overload(nb::cast<const PythonGraphDefinition &>(native));
    }
    rollback_owner.release();
}

void PythonOperator::release_overload_owners() noexcept {
    if (overload_owners_ != nullptr) {
        overload_owners_->clear();
    }
}

std::string PythonOperator::name() const { return std::string{operation_->signature().name().text()}; }

Operator *find_wiring_method(std::string_view name, const Type &receiver_type) {
    const auto &methods = registered_wiring_methods();
    const auto method = methods.find(std::string{name});
    if (method == methods.end()) {
        return nullptr;
    }

    for (const auto *receiver_constraint : method->second.receiver_types) {
        auto type_map = TypeMap{};
        if (receiver_constraint->match(receiver_type, type_map)) {
            return method->second.operation;
        }
    }
    return nullptr;
}

} // namespace details

void export_operator(nb::module_ &module, std::string_view python_name, Operator &operation) {
    const auto name = std::string{python_name};
    module.attr(name.c_str()) = nb::cast(details::PythonOperator{operation});
}

void export_operator(nb::module_ &module, std::string_view python_name, Operator &operation,
                     std::span<const Type *const> type_parameters) {
    const auto name = std::string{python_name};
    module.attr(name.c_str()) = nb::cast(details::PythonOperator{operation, type_parameters});
}

void register_wiring_method(const Type &receiver_type, std::string_view name, Operator &operation) {
    if (name.empty()) {
        throw std::invalid_argument{"a WiringPoint method name cannot be empty"};
    }

    auto &methods = details::registered_wiring_methods();
    const auto [method, inserted] =
        methods.try_emplace(std::string{name}, details::RegisteredWiringMethod{&operation, {}});
    if (!inserted && method->second.operation != &operation) {
        throw std::logic_error{"WiringPoint method '" + std::string{name} +
                               "' cannot refer to different operators"};
    }

    auto &receiver_types = method->second.receiver_types;
    if (std::find(receiver_types.begin(), receiver_types.end(), &receiver_type) == receiver_types.end()) {
        receiver_types.push_back(&receiver_type);
    }
}

namespace details {

void bind_operators(nb::module_ &module) {
    nb::class_<PythonOperator>(module, "_Operator")
        .def("__call__", static_cast<nb::object (PythonOperator::*)(nb::args, nb::kwargs) const>(
                             &PythonOperator::call))
        .def("__getitem__", &PythonOperator::map_type_arguments)
        .def("_set_owner", &PythonOperator::set_owner)
        .def("_register_overload", &PythonOperator::register_overload)
        .def("_release_overload_owners", &PythonOperator::release_overload_owners)
        .def_prop_ro("name", &PythonOperator::name)
        .def("__repr__", [](const PythonOperator &operation) { return "operator_(" + operation.name() + ")"; });

    auto operators_module = module.def_submodule("operators", "Graph operators");
    auto divide_by_zero = nb::enum_<operators::DivideByZero>(operators_module, "DivideByZero");
    divide_by_zero.value("ERROR", operators::DivideByZero::error)
        .value("NAN", operators::DivideByZero::nan)
        .value("INF", operators::DivideByZero::inf)
        .value("NONE", operators::DivideByZero::none)
        .value("ZERO", operators::DivideByZero::zero)
        .value("ONE", operators::DivideByZero::one);
    ::hg::python::export_enum(operators_module.attr("DivideByZero"),
                              ::hg::details::enum_scalar_type<operators::DivideByZero>());
    export_operator(operators_module, "add", operators::add);
    export_operator(operators_module, "sub", operators::sub);
    export_operator(operators_module, "mul", operators::mul);
    export_operator(operators_module, "substr", operators::substr);
    export_operator(operators_module, "lower", operators::lower);
    export_operator(operators_module, "upper", operators::upper);
    export_operator(operators_module, "casefold", operators::casefold);
    export_operator(operators_module, "str_", operators::str_);
    export_operator(operators_module, "format_", operators::format_);
    export_operator(operators_module, "print_", operators::print_);
    export_operator(operators_module, "log_", operators::log_);
    export_operator(operators_module, "matches", operators::matches);
    export_operator(operators_module, "replace", operators::replace);
    export_operator(operators_module, "match_", operators::match_);
    const auto split_type_parameters = operators::split.explicit_type_parameters();
    export_operator(operators_module, "split", operators::split, split_type_parameters);
    export_operator(operators_module, "join", operators::join);
    export_operator(operators_module, "div", operators::div);
    export_operator(operators_module, "divmod", operators::divmod);
    export_operator(operators_module, "floordiv", operators::floordiv);
    export_operator(operators_module, "mod", operators::mod);
    export_operator(operators_module, "pow", operators::pow);
    export_operator(operators_module, "lshift", operators::lshift);
    export_operator(operators_module, "rshift", operators::rshift);
    export_operator(operators_module, "ln", operators::ln);
    export_operator(operators_module, "sign", operators::sign);
    export_operator(operators_module, "round", operators::round);
    export_operator(operators_module, "convert", operators::convert);
    export_operator(operators_module, "cast", operators::cast);
    export_operator(operators_module, "downcast", operators::downcast);
    export_operator(operators_module, "serialise", operators::serialise);
    export_operator(operators_module, "deserialise", operators::deserialise);
    export_operator(operators_module, "combine", operators::combine);
    export_operator(operators_module, "copy_with", operators::copy_with);
    export_operator(operators_module, "collect", operators::collect);
    export_operator(operators_module, "emit", operators::emit);
    export_operator(operators_module, "pos", operators::pos);
    export_operator(operators_module, "neg", operators::neg);
    export_operator(operators_module, "abs", operators::abs);
    export_operator(operators_module, "invert", operators::invert);
    export_operator(operators_module, "eq", operators::eq);
    export_operator(operators_module, "ne", operators::ne);
    export_operator(operators_module, "lt", operators::lt);
    export_operator(operators_module, "le", operators::le);
    export_operator(operators_module, "gt", operators::gt);
    export_operator(operators_module, "ge", operators::ge);
    export_operator(operators_module, "and_", operators::and_);
    export_operator(operators_module, "or_", operators::or_);
    export_operator(operators_module, "not_", operators::not_);
    export_operator(operators_module, "valid", operators::valid);
    export_operator(operators_module, "all_valid", operators::all_valid);
    export_operator(operators_module, "assert_", operators::assert_);
    export_operator(operators_module, "null_sink", operators::null_sink);
    export_operator(operators_module, "stop_engine", operators::stop_engine);
    export_operator(operators_module, "count", operators::count);
    export_operator(operators_module, "sample", operators::sample);
    export_operator(operators_module, "dedup", operators::dedup);
    export_operator(operators_module, "if_", operators::if_);
    export_operator(operators_module, "filter_", operators::filter_);
    export_operator(operators_module, "until_true", operators::until_true);
    export_operator(operators_module, "freeze", operators::freeze);
    export_operator(operators_module, "gate", operators::gate);
    export_operator(operators_module, "batch", operators::batch);
    export_operator(operators_module, "union", operators::union_);
    export_operator(operators_module, "intersection", operators::intersection);
    export_operator(operators_module, "difference", operators::difference);
    export_operator(operators_module, "symmetric_difference", operators::symmetric_difference);
    export_operator(operators_module, "merge", operators::merge);
    export_operator(operators_module, "race", operators::race);
    export_operator(operators_module, "route_by_index", operators::route_by_index);
    export_operator(operators_module, "if_true", operators::if_true);
    export_operator(operators_module, "take", operators::take);
    export_operator(operators_module, "drop", operators::drop);
    export_operator(operators_module, "step", operators::step);
    export_operator(operators_module, "slice_", operators::slice_);
    export_operator(operators_module, "if_then_else", operators::if_then_else);
    export_operator(operators_module, "if_cmp", operators::if_cmp);
    export_operator(operators_module, "lag", operators::lag);
    export_operator(operators_module, "cmp_", operators::cmp_);
    export_operator(operators_module, "last_modified_time", operators::last_modified_time);
    export_operator(operators_module, "modified", operators::modified);
    export_operator(operators_module, "last_modified_wall_clock_time", operators::last_modified_wall_clock_time);
    export_operator(operators_module, "in_range", operators::in_range);
    export_operator(operators_module, "elapsed", operators::elapsed);
    export_operator(operators_module, "diff", operators::diff);
    export_operator(operators_module, "clip", operators::clip);
    export_operator(operators_module, "ewma", operators::ewma);
    export_operator(operators_module, "random", operators::random);
    export_operator(operators_module, "delay", operators::delay);
    export_operator(operators_module, "schedule", operators::schedule);
    export_operator(operators_module, "throttle", operators::throttle);
    export_operator(operators_module, "debounce", operators::debounce);
    export_operator(operators_module, "timeout", operators::timeout);
    export_operator(operators_module, "resample", operators::resample);
    export_operator(operators_module, "to_window", operators::to_window);
    export_operator(operators_module, "sums", operators::sums);
    export_operator(operators_module, "mins", operators::mins);
    export_operator(operators_module, "maxs", operators::maxs);
    export_operator(operators_module, "means", operators::means);
    export_operator(operators_module, "len_", operators::len_);
    export_operator(operators_module, "sum_", operators::sum_);
    export_operator(operators_module, "min_", operators::min_);
    export_operator(operators_module, "max_", operators::max_);
    export_operator(operators_module, "mean", operators::mean);
    export_operator(operators_module, "all_", operators::all_);
    export_operator(operators_module, "any_", operators::any_);
    export_operator(operators_module, "filter_by", operators::filter_by);
    export_operator(operators_module, "contains_", operators::contains_);
    export_operator(operators_module, "is_empty", operators::is_empty);
    export_operator(operators_module, "keys_", operators::keys_);
    export_operator(operators_module, "values", operators::values);
    export_operator(operators_module, "index_of", operators::index_of);
    export_operator(operators_module, "keys_where_true", operators::keys_where_true);
    export_operator(operators_module, "bit_or", operators::bit_or);
    export_operator(operators_module, "bit_and", operators::bit_and);
    export_operator(operators_module, "bit_xor", operators::bit_xor);
    export_operator(operators_module, "rekey", operators::rekey);
    export_operator(operators_module, "partition", operators::partition);
    export_operator(operators_module, "unpartition", operators::unpartition);
    export_operator(operators_module, "flip", operators::flip);
    export_operator(operators_module, "flip_keys", operators::flip_keys);
    export_operator(operators_module, "collapse_keys", operators::collapse_keys);
    export_operator(operators_module, "uncollapse_keys", operators::uncollapse_keys);
    export_operator(operators_module, "const_", operators::const_);
    export_operator(operators_module, "default_", operators::default_);
    const auto nothing_type_parameters = operators::nothing.explicit_type_parameters();
    export_operator(operators_module, "nothing", operators::nothing, nothing_type_parameters);
    const auto getitem_type_parameters = operators::getitem.explicit_type_parameters();
    const auto getattr_type_parameters = operators::getattr.explicit_type_parameters();
    export_operator(operators_module, "getitem", operators::getitem, getitem_type_parameters);
    export_operator(operators_module, "getattr", operators::getattr, getattr_type_parameters);
}

nb::object getitem(const PythonWiringPoint &collection, nb::handle key) {
    auto &wiring = WiringContext::current().wiring();
    const auto point = collection.get(wiring);
    if (const auto *record = hg::details::variadic_wiring_record(point)) {
        const auto index = [&]() -> std::size_t {
            if (PyLong_Check(key.ptr())) {
                return nb::cast<std::size_t>(key);
            }

            const auto name = [&] {
                if (PyUnicode_Check(key.ptr())) {
                    const auto &type = scalar_conversions().type_from_python(key.type());
                    if (&type == &symbol_type() && nb::cast<bool>(key.attr("_is_null"))) {
                        return util::symbol{};
                    }
                }
                return util::symbol{nb::cast<std::string>(key)};
            }();
            for (auto candidate = std::size_t{}; candidate < record->size(); ++candidate) {
                if (record->item_name(candidate) == name) {
                    return candidate;
                }
            }
            throw nb::key_error();
        }();
        if (index >= record->size()) {
            throw nb::index_error();
        }

        const auto argument = record->argument(index);
        if (argument.is_time_series()) {
            return nb::cast(PythonWiringPoint{argument.time_series(), PythonWiringScope::current(),
                                              argument.requires_optional()});
        }
        if (!argument.present()) {
            return nb::none();
        }
        return scalar_conversions().to_python(argument.scalar());
    }

    auto temporary_memory = std::pmr::unsynchronized_pool_resource{};
    auto memory = allocator{temporary_memory};
    auto arguments = std::vector<WiringArgument>{};
    arguments.reserve(2);
    arguments.emplace_back(collection.argument(wiring));
    arguments.push_back(wiring_argument(key, memory, wiring));

    return PythonOperator{operators::getitem}.invoke(arguments);
}

} // namespace details
} // namespace hg::python
