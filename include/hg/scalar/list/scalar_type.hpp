#pragma once

#include <hg/scalar/list/type.hpp>
#include <hg/scalar/runtime_type.hpp>
#include <hg/type/details/declaration_variables.hpp>
#include <hg/type/scalar_type.hpp>
#include <hg/type/type_registry.hpp>
#include <hg/util/static_storage.hpp>

namespace hg {

class ListScalarType : public ScalarType {
  public:
    using generic_scalar_view = Scalar<List<SCALAR>>;

    VISITOR_SUPPORT()

    RuntimeTypeFactory default_runtime_type_factory() const noexcept override;
    void format_name(std::string &result) const override;
    void format_qualified_name(std::string &result) const override;
    virtual const ScalarType &item_type() const noexcept = 0;

    bool supports_equality() const noexcept final { return item_type().supports_equality(); }
    bool supports_hash() const noexcept final { return item_type().supports_hash(); }

  protected:
    [[nodiscard]] bool do_match(const Type &supplied, TypeMap &type_map) const override;
};

class GenericListScalarType final : public ListScalarType {
  public:
    explicit GenericListScalarType(const ScalarType &item_type) noexcept : item_type_(&item_type) {}

    bool is_resolved() const noexcept override { return false; }
    [[nodiscard]] const Type &resolve(const TypeMap &type_map) const override;
    const ScalarType &item_type() const noexcept override { return *item_type_; }

  private:
    const ScalarType *item_type_;
};

const ListScalarType &list_scalar_type(const ScalarType &item_type);

template <typename T> struct scalar_type_traits<List<T>> {
    static const ScalarType &type() {
        if constexpr (scalar_declaration_traits<T>::generic) {
            static const auto &type = TypeRegistry::instance().get_or_create_static<
                List<T>, GenericListScalarType>([&]() -> const auto & {
                    static const auto type = util::static_storage<GenericListScalarType>{details::scalar_type_for<T>()};
                    return type.get();
                });

            return type;
        } else {
            const auto &type = list_scalar_type(details::scalar_type_for<T>());
            type.set_default_runtime_type_factory(&details::cpp_scalar_runtime_type_for_type<List<T>>);
            return type;
        }
    }
};

template <typename T> struct scalar_declaration_traits<List<T>> {
    static constexpr bool generic = scalar_declaration_traits<T>::generic;
    static constexpr bool is_collection = true;
    static constexpr bool supports_implicit_argument = scalar_declaration_traits<T>::supports_implicit_argument;
    static constexpr bool supports_time_series = scalar_declaration_traits<T>::supports_time_series;
};

} // namespace hg

namespace hg::details {

template <typename T> struct declaration_variable_traits<List<T>> {
    template <typename Visitor> static void for_each(Visitor &&visitor) {
        for_each_declaration_variable<T>(std::forward<Visitor>(visitor));
    }
};

} // namespace hg::details

#include <hg/scalar/cpp_runtime_type.hpp>
