#pragma once

#include <nanobind/nanobind.h>

namespace hg::python::details {

void register_delta_types(nanobind::handle set_delta_type, nanobind::handle removed_type,
                          nanobind::handle remove_sentinel, nanobind::handle invalid_sentinel,
                          nanobind::handle clear_type, nanobind::handle clear_sentinel);
bool is_remove(nanobind::handle value);
bool is_invalid(nanobind::handle value);
bool is_clear(nanobind::handle value);
bool clear_has_value(nanobind::handle value);
nanobind::object clear_value(nanobind::handle value);
bool is_set_delta(nanobind::handle value);
bool is_removed(nanobind::handle value);
nanobind::handle remove_sentinel();
nanobind::handle invalid_sentinel();
nanobind::object make_set_delta(nanobind::handle added, nanobind::handle removed);

} // namespace hg::python::details
