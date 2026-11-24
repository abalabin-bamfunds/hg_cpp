#pragma once

#include <hg/python/export.hpp>

#include <nanobind/nanobind.h>

namespace hg {
class EnumScalarType;
}

namespace hg::python {

HG_PYTHON_API void export_enum(nanobind::handle python_type, const EnumScalarType &type);

} // namespace hg::python
