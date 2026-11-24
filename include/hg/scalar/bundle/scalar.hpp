#pragma once

#include <hg/scalar/bundle/runtime_type.hpp>
#include <hg/scalar/bundle/type.hpp>
#include <hg/scalar/bundle/storage_traits.hpp>
#include <hg/scalar/scalar.hpp>

#include <concepts>
#include <cstddef>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace hg {

template <typename Declaration>
    requires details::hierarchical_scalar_declaration<Declaration> || std::same_as<Declaration, HIERARCHICAL>
class Scalar<Declaration> {
  public:
    Scalar(const Scalar &) noexcept = default;
    Scalar &operator=(const Scalar &) noexcept = default;
    Scalar(Scalar &&) noexcept = default;
    Scalar &operator=(Scalar &&) noexcept = default;

    std::size_t field_count() const noexcept { return type().field_count(); }
    std::string_view field_name(std::size_t index) const { return type().field(index).name.text(); }
    const ScalarType &field_type(std::size_t index) const {
        return static_cast<const ScalarType &>(*type().field(index).type);
    }
    bool present(std::size_t index) const {
        check_index(index);
        return runtime_type().field_present(value_, index);
    }
    Scalar<SCALAR> operator[](std::size_t index) const {
        check_index(index);
        const auto field = Scalar<>::from(runtime_type().field(value_, index));
        return Scalar<SCALAR>::from(field);
    }

    auto value() const
        requires (details::hierarchical_scalar_declaration<Declaration> && !details::generic_scalar<Declaration>)
    {
        return details::scalar_data_value<Declaration>(value_);
    }
    auto operator*() const
        requires (details::hierarchical_scalar_declaration<Declaration> && !details::generic_scalar<Declaration>)
    {
        return value();
    }

    const ResolvedHierarchicalScalarType &type() const noexcept { return runtime_type().type(); }
    const HierarchicalScalarRuntimeType &runtime_type() const noexcept {
        return static_cast<const HierarchicalScalarRuntimeType &>(value_.runtime_type());
    }
    const void *data() const noexcept { return value_.data(); }

    std::size_t hash() const
        requires details::scalar_handle_traits<Declaration>::supports_hash
    {
        return value_.hash();
    }

    template <typename Other>
        requires requires(const Other &other) { details::scalar_data(other); } &&
                 details::scalar_handle_traits<Declaration>::supports_equality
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

    using scalar_type = Declaration;

  private:
    template <typename T> friend const details::ScalarData &details::scalar_data(const Scalar<T> &) noexcept;

    explicit Scalar(details::ScalarData value) noexcept : value_{value} {}

    void check_index(std::size_t index) const {
        if (index >= field_count()) {
            throw std::out_of_range{"hierarchical scalar field index"};
        }
    }

    details::ScalarData value_;
};

template <template <template <typename, auto...> typename> typename Schema>
std::size_t Bundle<Schema>::field_count() const noexcept {
    return type().field_count();
}

template <template <template <typename, auto...> typename> typename Schema>
std::string_view Bundle<Schema>::field_name(std::size_t index) const {
    return type().field(index).name.text();
}

template <template <template <typename, auto...> typename> typename Schema>
const ScalarType &Bundle<Schema>::field_type(std::size_t index) const {
    return static_cast<const ScalarType &>(*type().field(index).type);
}

template <template <template <typename, auto...> typename> typename Schema>
bool Bundle<Schema>::present(std::size_t index) const {
    if (index >= field_count()) {
        throw std::out_of_range{"hierarchical scalar field index"};
    }
    return runtime_type().field_present(value_, index);
}

template <template <template <typename, auto...> typename> typename Schema>
Scalar<SCALAR> Bundle<Schema>::operator[](std::size_t index) const {
    if (index >= field_count()) {
        throw std::out_of_range{"hierarchical scalar field index"};
    }
    const auto field = Scalar<>::from(runtime_type().field(value_, index));
    return Scalar<SCALAR>::from(field);
}

template <template <template <typename, auto...> typename> typename Schema>
const ResolvedHierarchicalScalarType &Bundle<Schema>::type() const noexcept {
    return runtime_type().type();
}

template <template <template <typename, auto...> typename> typename Schema>
const HierarchicalScalarRuntimeType &Bundle<Schema>::runtime_type() const noexcept {
    return static_cast<const HierarchicalScalarRuntimeType &>(value_.runtime_type());
}

namespace details {

template <template <template <typename, auto...> typename> typename Schema>
const ScalarData &scalar_data(const Bundle<Schema> &value) noexcept {
    return value.data();
}

} // namespace details

} // namespace hg
