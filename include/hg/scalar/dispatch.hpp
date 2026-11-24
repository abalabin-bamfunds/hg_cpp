#pragma once

#include <hg/scalar/runtime_type.hpp>
#include <hg/type/dispatch.hpp>
#include <hg/type/scalar_type.hpp>

namespace hg {

template <typename Operations>
class ScalarDispatch : public TypeDispatch<ScalarType, ScalarRuntimeType, Operations> {
  public:
    using TypeDispatch<ScalarType, ScalarRuntimeType, Operations>::TypeDispatch;

    // Defined only for operation registries whose owning library exports a shared anchor.
    static ScalarDispatch &instance() noexcept;
};

} // namespace hg
