#pragma once

#include <hg/scalar/enum/runtime_type.hpp>
#include <hg/scalar/scalar.hpp>

namespace hg {

template <> class Scalar<ENUM> {
  public:
    Scalar(const Scalar &) noexcept = default;
    Scalar &operator=(const Scalar &) noexcept = default;
    Scalar(Scalar &&) noexcept = default;
    Scalar &operator=(Scalar &&) noexcept = default;

    const EnumScalarType &type() const noexcept { return runtime_type().type(); }
    const EnumScalarRuntimeType &runtime_type() const noexcept {
        return static_cast<const EnumScalarRuntimeType &>(value_.runtime_type());
    }
    std::uint64_t value_bits() const { return runtime_type().value_bits(value_); }
    const void *data() const noexcept { return value_.data(); }

    std::size_t hash() const { return value_.hash(); }

    template <typename Other>
        requires requires(const Other &other) { details::scalar_data(other); }
    bool equals(const Other &other) const {
        return value_.equals(details::scalar_data(other));
    }

    template <typename... Functions> decltype(auto) visit(Functions &&...functions) const {
        return Scalar<>::from(*this).visit(std::forward<Functions>(functions)...);
    }

    [[nodiscard]] static Scalar from(const ScalarRuntimeType &runtime_type, const void *data) noexcept {
        return Scalar{runtime_type.borrow(data)};
    }
    template <typename Source> [[nodiscard]] static Scalar from(const Scalar<Source> &value) noexcept {
        return Scalar{details::scalar_data(value)};
    }
    template <typename Source> static Scalar from(const Scalar<Source> &&) = delete;
    template <typename Source> [[nodiscard]] static Scalar from(const ScalarValue<Source> &value) noexcept {
        return Scalar{details::scalar_data(value)};
    }
    template <typename Source> static Scalar from(const ScalarValue<Source> &&) = delete;

    using scalar_type = ENUM;

  private:
    template <typename U> friend const details::ScalarData &details::scalar_data(const Scalar<U> &) noexcept;

    explicit Scalar(details::ScalarData value) noexcept : value_{value} {}

    details::ScalarData value_;
};

} // namespace hg
