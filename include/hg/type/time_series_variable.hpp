#pragma once

#include <hg/time_series/time_series_variable.hpp>
#include <hg/type/details/declaration_variables.hpp>
#include <hg/type/guarantee_variable_instance.hpp>
#include <hg/type/time_series_type.hpp>
#include <hg/type/type_variable.hpp>
#include <hg/type/type_registry.hpp>
#include <hg/util/static_storage.hpp>

#include <optional>

namespace hg {

class GenericTimeSeriesVariableType final : public TimeSeriesType {
  public:
    GenericTimeSeriesVariableType(const TypeVariableType<TimeSeriesType> &variable, GuaranteeParameter guarantee)
        : TimeSeriesType(guarantee), variable_(&variable) {}

    void append_name(std::string &result) const override;
    bool is_resolved() const noexcept override { return false; }
    [[nodiscard]] const Type &resolve(const TypeMap &type_map) const override;
    [[nodiscard]] const TimeSeriesType &with_guarantee(GuaranteeParameter guarantee) const override;
    const TypeVariableType<TimeSeriesType> &variable() const noexcept { return *variable_; }
    void for_each_child_type(void *context, Type::ChildVisitor visitor) const override {
        visitor(context, variable());
    }
    [[nodiscard]] bool do_match(const Type &supplied, TypeMap &type_map) const override;
    [[nodiscard]] bool do_match(const Type &supplied, TypeMap &type_map,
                                std::optional<TimeSeriesGuarantee> reference_limit) const override;

  private:
    const TypeVariableType<TimeSeriesType> *variable_;
};

const GenericTimeSeriesVariableType &generic_time_series_variable_type(
    const TypeVariableType<TimeSeriesType> &variable, GuaranteeParameter guarantee);

namespace details {

template <typename Declaration> struct TimeSeriesVariableInstance;

template <util::compile_time_string Name> struct TimeSeriesVariableInstance<TimeSeriesVariable<Name>> {
    static const TypeVariableType<TimeSeriesType> &get() {
        static const auto &variable = TypeRegistry::instance().get_or_create_static<
            TimeSeriesVariable<Name>, TypeVariableType<TimeSeriesType>>([&]() -> const auto & {
                static const auto variable = util::static_storage<TypeVariableType<TimeSeriesType>>{util::symbol{Name.view()}};
                return variable.get();
            });

        return variable;
    }
};

template <typename Variable, auto Guarantee>
struct TimeSeriesVariableInstance<TimeSeriesVariableWithGuarantee<Variable, Guarantee>> {
    static const GenericTimeSeriesVariableType &get() {
        static const auto &variable = generic_time_series_variable_type(TimeSeriesVariableInstance<Variable>::get(),
                                                                        guarantee_parameter<Guarantee>());
        return variable;
    }
};

template <time_series_variable Declaration> const TimeSeriesType &time_series_variable_instance() {
    return TimeSeriesVariableInstance<Declaration>::get();
}

template <util::compile_time_string Name> struct declaration_variable_traits<TimeSeriesVariable<Name>> {
    using Declaration = TimeSeriesVariable<Name>;

    template <typename Visitor> static void for_each(Visitor &&visitor) {
        std::forward<Visitor>(visitor).template operator()<Declaration>(TimeSeriesVariableInstance<Declaration>::get());
    }
};

template <typename Variable, auto Guarantee>
struct declaration_variable_traits<TimeSeriesVariableWithGuarantee<Variable, Guarantee>> {
    template <typename Visitor> static void for_each(Visitor &&visitor) {
        for_each_declaration_variable<Variable>(visitor);
        if constexpr (guarantee_variable_declaration<decltype(Guarantee)>) {
            using Declaration = std::remove_cv_t<decltype(Guarantee)>;
            visitor.template operator()<Declaration>(guarantee_variable_instance<Guarantee>());
        }
    }
};

} // namespace details

} // namespace hg
