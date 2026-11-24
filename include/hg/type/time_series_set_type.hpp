#pragma once

#include <hg/type/guarantee_parameter.hpp>
#include <hg/type/scalar_type.hpp>
#include <hg/type/time_series_type.hpp>

namespace hg {

class TimeSeriesSetType : public TimeSeriesType {
  public:
    VISITOR_SUPPORT()

    void append_name(std::string &result) const override;
    void append_qualified_name(std::string &result) const override;
    const ScalarType &item_type() const noexcept { return *item_type_; }
    void for_each_child_type(void *context, ChildVisitor visitor) const override { visitor(context, item_type()); }
    [[nodiscard]] const TimeSeriesType &with_guarantee(GuaranteeParameter guarantee) const override;
    [[nodiscard]] bool do_match(const Type &supplied, TypeMap &type_map) const override;

  protected:
    TimeSeriesSetType(const ScalarType &item_type, GuaranteeParameter guarantee)
        : TimeSeriesType(guarantee), item_type_(&item_type) {}

  private:
    const ScalarType *item_type_;
};

class GenericTimeSeriesSetType final : public TimeSeriesSetType {
  public:
    GenericTimeSeriesSetType(const ScalarType &item_type, GuaranteeParameter guarantee)
        : TimeSeriesSetType(item_type, guarantee) {}

    bool is_resolved() const noexcept override { return false; }
    [[nodiscard]] const Type &resolve(const TypeMap &type_map) const override;
};

const TimeSeriesSetType &time_series_set_type(const ScalarType &item_type, TimeSeriesGuarantee guarantee);
const TimeSeriesSetType &time_series_set_type(const ScalarType &item_type, GuaranteeParameter guarantee);
const GenericTimeSeriesSetType &generic_time_series_set_type(const ScalarType &item_type,
                                                             GuaranteeParameter guarantee);

} // namespace hg
