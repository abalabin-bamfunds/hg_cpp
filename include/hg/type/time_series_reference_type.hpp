#pragma once

#include <hg/type/guarantee_parameter.hpp>
#include <hg/type/time_series_type.hpp>

namespace hg {

class TimeSeriesReferenceType : public TimeSeriesType {
  public:
    VISITOR_SUPPORT()

    void append_name(std::string &result) const override;
    void append_qualified_name(std::string &result) const override;
    bool contains_reference() const final { return true; }
    const TimeSeriesType &target_type() const noexcept override { return *target_type_; }
    void for_each_child_type(void *context, ChildVisitor visitor) const override { visitor(context, target_type()); }
    const TimeSeriesType &dereferenced_type() const override;
    const TimeSeriesType &reference_free_type() const override;
    TimeSeriesGuarantee reference_limit() const;
    [[nodiscard]] const TimeSeriesType &with_guarantee(GuaranteeParameter guarantee) const override;
    [[nodiscard]] const TimeSeriesType &do_with_guarantees_from(
        const TimeSeriesType &source, std::optional<TimeSeriesGuarantee> reference_limit) const override;
    const TimeSeriesType *common_type(const TimeSeriesType &other) const override;

  protected:
    TimeSeriesReferenceType(const TimeSeriesType &target_type, GuaranteeParameter guarantee)
        : TimeSeriesType(guarantee), target_type_(&target_type) {}

  private:
    const TimeSeriesType *target_type_;
};

class GenericTimeSeriesReferenceType;

const TimeSeriesReferenceType &time_series_reference_type(const TimeSeriesType &target_type,
                                                          TimeSeriesGuarantee guarantee);
const TimeSeriesReferenceType &time_series_reference_type(const TimeSeriesType &target_type,
                                                          GuaranteeParameter guarantee);
namespace details {
// Engine-only transport for a changing reference-valued output across an inherited graph boundary.
const TimeSeriesReferenceType &inherited_reference_transport_type(const TimeSeriesReferenceType &target_type);
}
// The returned type has process lifetime. The target type must also have process lifetime.
const GenericTimeSeriesReferenceType &generic_time_series_reference_type(
    const TimeSeriesType &target_type, TimeSeriesGuarantee guarantee);

class GenericTimeSeriesReferenceType final : public TimeSeriesReferenceType {
  public:
    GenericTimeSeriesReferenceType(const TimeSeriesType &target_type, GuaranteeParameter guarantee)
        : TimeSeriesReferenceType(target_type, guarantee) {}

    bool is_resolved() const noexcept override { return false; }
    [[nodiscard]] const Type &resolve(const TypeMap &type_map) const override;
};

const GenericTimeSeriesReferenceType &generic_time_series_reference_type(const TimeSeriesType &target_type,
                                                                         GuaranteeParameter guarantee);

} // namespace hg
