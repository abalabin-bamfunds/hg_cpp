#pragma once

#include <hg/graph/wiring_template.hpp>
#include <hg/graph/type_mapping.hpp>
#include <hg/python/export.hpp>
#include <hg/python/node_definition.hpp>
#include <hg/time_series/time_series_variable.hpp>

#include <nanobind/nanobind.h>

#include <cstddef>
#include <memory>
#include <span>

namespace hg::python {

class HG_PYTHON_API PythonGraphDefinition final
    : public WiringTemplate, public hg::details::TypeParameterizedWiring<PythonGraphDefinition> {
  public:
    using result_type = wp<TS_T>;

    PythonGraphDefinition(std::shared_ptr<const PythonNodeDefinition::SignatureDefinition> signature,
                          nanobind::handle function, bool lift_scalar_output, nanobind::handle requirement = {},
                          bool allows_output_inference = false);

    std::span<const Type *const> wiring_parameter_types() const noexcept;
    PythonGraphDefinition specialize(std::span<const Type *const> input_types) const;
    PythonGraphDefinition specialize(const TypeMap &type_map) const;
};

} // namespace hg::python
