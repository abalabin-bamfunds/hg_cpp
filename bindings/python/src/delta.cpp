#include "delta.hpp"

#include <hg/python/object.hpp>

#include <stdexcept>

namespace nb = nanobind;

namespace hg::python::details {
namespace {

struct DeltaTypes {
    Object set_delta_type;
    Object removed_type;
    Object remove_sentinel;
    Object invalid_sentinel;
    Object clear_type;
    Object clear_sentinel;
};

DeltaTypes &delta_types() {
    static auto value = DeltaTypes{};
    return value;
}

} // namespace

void register_delta_types(nb::handle set_delta_type, nb::handle removed_type, nb::handle remove_sentinel,
                          nb::handle invalid_sentinel, nb::handle clear_type, nb::handle clear_sentinel) {
    if (!PyType_Check(set_delta_type.ptr()) || !PyType_Check(removed_type.ptr()) || !PyType_Check(clear_type.ptr())) {
        throw std::invalid_argument{"delta registration requires Python types"};
    }
    if (remove_sentinel.is_none() || invalid_sentinel.is_none() || clear_sentinel.is_none()) {
        throw std::invalid_argument{"delta registration requires marker objects"};
    }

    auto &types = delta_types();
    types.set_delta_type = Object{set_delta_type};
    types.removed_type = Object{removed_type};
    types.remove_sentinel = Object{remove_sentinel};
    types.invalid_sentinel = Object{invalid_sentinel};
    types.clear_type = Object{clear_type};
    types.clear_sentinel = Object{clear_sentinel};
}

bool is_remove(nb::handle value) {
    const auto &sentinel = delta_types().remove_sentinel;
    return sentinel && value.ptr() == sentinel.get().ptr();
}

bool is_invalid(nb::handle value) {
    const auto &sentinel = delta_types().invalid_sentinel;
    return sentinel && value.ptr() == sentinel.get().ptr();
}

bool is_clear(nb::handle value) {
    const auto &types = delta_types();
    if (!types.clear_type || !types.clear_sentinel) {
        return false;
    }
    return value.ptr() == types.clear_sentinel.get().ptr() ||
           PyObject_IsInstance(value.ptr(), types.clear_type.get().ptr()) == 1;
}

bool clear_has_value(nb::handle value) {
    if (!is_clear(value)) {
        throw std::invalid_argument{"expected CLEAR or CLEAR(value)"};
    }
    const auto &sentinel = delta_types().clear_sentinel;
    return value.ptr() != sentinel.get().ptr() && nb::cast<bool>(nb::getattr(value, "has_value"));
}

nb::object clear_value(nb::handle value) {
    if (!is_clear(value) || !clear_has_value(value)) {
        throw std::invalid_argument{"CLEAR does not contain an appended value"};
    }
    return nb::borrow<nb::object>(nb::getattr(value, "value"));
}

bool is_set_delta(nb::handle value) {
    const auto &type = delta_types().set_delta_type;
    return type && PyObject_IsInstance(value.ptr(), type.get().ptr()) == 1;
}

bool is_removed(nb::handle value) {
    const auto &type = delta_types().removed_type;
    return type && PyObject_IsInstance(value.ptr(), type.get().ptr()) == 1;
}

nb::handle remove_sentinel() {
    const auto &sentinel = delta_types().remove_sentinel;
    if (!sentinel) {
        throw std::logic_error{"Python delta types have not been registered"};
    }
    return sentinel.get();
}

nb::handle invalid_sentinel() {
    const auto &sentinel = delta_types().invalid_sentinel;
    if (!sentinel) {
        throw std::logic_error{"Python delta types have not been registered"};
    }
    return sentinel.get();
}

nb::object make_set_delta(nb::handle added, nb::handle removed) {
    const auto &type = delta_types().set_delta_type;
    if (!type) {
        throw std::logic_error{"Python delta types have not been registered"};
    }
    return type.get()(added, removed);
}

} // namespace hg::python::details
