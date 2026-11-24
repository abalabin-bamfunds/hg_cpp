#pragma once

#include <hg/graph/wiring_template.hpp>
#include <hg/graph/wiring_arguments.hpp>
#include <hg/python/export.hpp>
#include <hg/python/node_definition.hpp>
#include <hg/type/type_map.hpp>

#include <nanobind/nanobind.h>

#include <cstddef>
#include <memory>
#include <span>

namespace hg::python {

class HG_PYTHON_API PythonGraphDefinition final : public WiringTemplate {
  public:
    PythonGraphDefinition(std::shared_ptr<const PythonNodeDefinition::SignatureDefinition> signature,
                          nanobind::handle function, bool lift_scalar_output,
                          std::shared_ptr<const TypeMap> seed_type_map = {}, nanobind::handle requirement = {},
                          bool allows_output_inference = false);

    const Signature &default_signature() const override { return signature_->signature; }
    bool allows_output_inference() const noexcept override { return allows_output_inference_; }
    std::span<const Type *const> wiring_parameter_types() const noexcept {
        return signature_->wiring_parameter_types;
    }
    const TypeMap *seed_type_map() const noexcept { return seed_type_map_.get(); }
    RequirementResult requirement(const WiringArguments &arguments) const override;
    PythonGraphDefinition specialize(std::span<const Type *const> input_types) const;
    PythonGraphDefinition specialize(const TypeMap &type_map) const;

  private:
    std::optional<WiringPoint> invoke(GraphWiring &, std::span<const WiringArgument>,
                                      const TypeMap *seed_type_map) const override;
    std::optional<WiringPoint> wire(GraphWiring &, ResolvedSignature, const WiringArguments &,
                                    std::span<const WiringArgument> arguments) const override;

    std::shared_ptr<const PythonNodeDefinition::SignatureDefinition> signature_;
    WeakObject function_;
    std::optional<WeakObject> requirement_function_;
    bool lift_scalar_output_;
    bool allows_output_inference_;
    std::shared_ptr<const TypeMap> seed_type_map_;
};

} // namespace hg::python
