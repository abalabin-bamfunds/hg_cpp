#pragma once

#include <hg/type/guarantee_parameter.hpp>
#include <hg/type/scalar_type.hpp>
#include <hg/type/time_series_type.hpp>
#include <hg/type/window_period.hpp>

namespace hg {

class TimeSeriesWindowType : public TimeSeriesType {
  public:
    VISITOR_SUPPORT()

    void format_name(std::string &result) const override;
    void format_qualified_name(std::string &result) const override;
    const ScalarType &item_type() const noexcept { return *item_type_; }
    const WindowPeriodParameter &period() const noexcept { return period_; }
    const WindowPeriodParameter &minimum() const noexcept { return minimum_; }
    const TimeSeriesType &with_guarantee(TimeSeriesGuarantee guarantee) const override;
    const TimeSeriesType &with_guarantee_limit(TimeSeriesGuarantee limit) const override;
    const TimeSeriesType *common_type(const TimeSeriesType &other) const override;
    [[nodiscard]] bool do_match(const Type &supplied, TypeMap &type_map) const override;
    [[nodiscard]] bool do_match(const Type &supplied, TypeMap &type_map,
                                std::optional<TimeSeriesGuarantee> reference_limit) const override;

  protected:
    TimeSeriesWindowType(const ScalarType &item_type, WindowPeriodParameter period,
                         WindowPeriodParameter minimum, GuaranteeParameter guarantee)
        : TimeSeriesType{guarantee}, item_type_{&item_type}, period_{period}, minimum_{minimum} {}

  private:
    const ScalarType *item_type_;
    WindowPeriodParameter period_;
    WindowPeriodParameter minimum_;
};

class GenericTimeSeriesWindowType final : public TimeSeriesWindowType {
  public:
    GenericTimeSeriesWindowType(const ScalarType &item_type, WindowPeriodParameter period,
                                WindowPeriodParameter minimum, GuaranteeParameter guarantee)
        : TimeSeriesWindowType{item_type, period, minimum, guarantee} {}

    bool is_resolved() const noexcept override { return false; }
    [[nodiscard]] const Type &resolve(const TypeMap &type_map) const override;
};

const TimeSeriesWindowType &time_series_window_type(const ScalarType &item_type, WindowPeriod period,
                                                    WindowPeriod minimum, TimeSeriesGuarantee guarantee);
const TimeSeriesWindowType &time_series_window_type(const ScalarType &item_type,
                                                    WindowPeriodParameter period,
                                                    WindowPeriodParameter minimum,
                                                    GuaranteeParameter guarantee);
const GenericTimeSeriesWindowType &generic_time_series_window_type(
    const ScalarType &item_type, WindowPeriodParameter period,
    WindowPeriodParameter minimum, GuaranteeParameter guarantee);

} // namespace hg
