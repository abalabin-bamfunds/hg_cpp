#pragma once

#include <hg/allocator.hpp>
#include <hg/scalar/buffer_operations.hpp>
#include <hg/scalar/value.hpp>

namespace hg::details {

void write_portable_scalar(Scalar<> value, const ScalarType &type, WireTickWriteContext &writer);
ScalarValue<> read_portable_scalar(WireTickReadContext &reader, const ScalarType &type);

} // namespace hg::details
