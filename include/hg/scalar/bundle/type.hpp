#pragma once

#include <hg/scalar/data.hpp>
#include <hg/scalar/declaration.hpp>

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <type_traits>

namespace hg {

template <typename T> struct scalar_storage_traits;
template <typename T> class Scalar;
class ScalarType;
class ResolvedHierarchicalScalarType;
class HierarchicalScalarRuntimeType;
template <template <template <typename, auto...> typename> typename Schema> class Bundle;

namespace details {

template <template <template <typename, auto...> typename> typename Schema>
const ScalarData &scalar_data(const Bundle<Schema> &value) noexcept;

} // namespace details

namespace details {

struct scalar_bundle_storage {
    std::uintptr_t handle{};
};

} // namespace details

template <template <template <typename, auto...> typename> typename Schema>
class Bundle {
  public:
    Bundle() = delete;

    template <template <typename, auto...> typename Field>
    using schema_type = Schema<Field>;

    std::size_t field_count() const noexcept;
    std::string_view field_name(std::size_t index) const;
    const ScalarType &field_type(std::size_t index) const;
    bool present(std::size_t index) const;
    Scalar<SCALAR> operator[](std::size_t index) const;

    const ResolvedHierarchicalScalarType &type() const noexcept;
    const HierarchicalScalarRuntimeType &runtime_type() const noexcept;
    const ScalarData &data() const noexcept { return value_; }
    using scalar_type = Bundle<Schema>;

  private:
    template <typename T> friend struct scalar_storage_traits;

    explicit Bundle(ScalarData value) noexcept : value_{value} {}

    ScalarData value_;
};

namespace details {

template <typename T> struct is_hierarchical_scalar_declaration : std::false_type {};

template <template <template <typename, auto...> typename> typename Schema>
struct is_hierarchical_scalar_declaration<Bundle<Schema>> : std::true_type {};

template <typename T>
concept hierarchical_scalar_declaration =
    is_hierarchical_scalar_declaration<std::remove_cvref_t<T>>::value;

} // namespace details

} // namespace hg

static_assert(sizeof(hg::details::scalar_bundle_storage) == sizeof(void *));
static_assert(alignof(hg::details::scalar_bundle_storage) == alignof(void *));
