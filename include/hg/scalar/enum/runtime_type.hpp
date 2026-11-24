#pragma once

#include <hg/scalar/runtime_type.hpp>
#include <hg/scalar/enum/scalar_type.hpp>
#include <hg/scalar/data.hpp>

#include <cstdint>

namespace hg {

class EnumScalarRuntimeType : public ScalarRuntimeType {
  public:
    const EnumScalarType &type() const noexcept { return static_cast<const EnumScalarType &>(ScalarRuntimeType::type()); }

    virtual std::uint64_t value_bits(const details::ScalarData &value) const = 0;
    virtual void construct_from_bits(void *destination, std::uint64_t value, allocator &memory) const = 0;

  protected:
    EnumScalarRuntimeType(const EnumScalarType &type, std::size_t size, std::size_t alignment,
                          bool uses_variable_memory, bool requires_finalization,
                          bool supports_byte_copy_initialization) noexcept
        : ScalarRuntimeType{type, size, alignment, uses_variable_memory, requires_finalization,
                            supports_byte_copy_initialization} {}
};

namespace details {

template <native_enum E> E enum_scalar_value(const ScalarData &value) {
    const auto &runtime_type = static_cast<const EnumScalarRuntimeType &>(value.runtime_type());
    return enum_from_value_bits<E>(runtime_type.value_bits(value));
}

} // namespace details

} // namespace hg
