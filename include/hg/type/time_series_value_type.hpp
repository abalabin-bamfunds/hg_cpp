#pragma once

#include <hg/type/guarantee_parameter.hpp>
#include <hg/type/scalar_type.hpp>
#include <hg/type/time_series_type.hpp>

namespace hg {

class TimeSeriesValueType : public TimeSeriesType {
  public:
    VISITOR_SUPPORT()

    void append_name(std::string &result) const override;
    void append_qualified_name(std::string &result) const override;
    const ScalarType &value_type() const noexcept { return *value_type_; }
    void for_each_child_type(void *context, ChildVisitor visitor) const override { visitor(context, value_type()); }
    [[nodiscard]] const TimeSeriesType &with_guarantee(GuaranteeParameter guarantee) const override;

  protected:
    TimeSeriesValueType(const ScalarType &value_type, GuaranteeParameter guarantee)
        : TimeSeriesType(guarantee), value_type_(&value_type) {}

    [[nodiscard]] bool do_match(const Type &supplied, TypeMap &type_map) const override;

  private:
    const ScalarType *value_type_;
};

const TimeSeriesValueType &time_series_value_type(const ScalarType &value_type, TimeSeriesGuarantee guarantee);
const TimeSeriesValueType &time_series_value_type(const ScalarType &value_type, GuaranteeParameter guarantee);

class GenericTimeSeriesValueType final : public TimeSeriesValueType {
  public:
    GenericTimeSeriesValueType(const ScalarType &value_type, GuaranteeParameter guarantee)
        : TimeSeriesValueType(value_type, guarantee) {}

    bool is_resolved() const noexcept override { return false; }
    [[nodiscard]] const Type &resolve(const TypeMap &type_map) const override;
};

const GenericTimeSeriesValueType &generic_time_series_value_type(const ScalarType &value_type,
                                                                 GuaranteeParameter guarantee);

} // namespace hg
