#pragma once

#include <hg/type/schema.hpp>
#include <hg/type/time_series_guarantee.hpp>
#include <hg/type/type.hpp>

#include <functional>
#include <optional>

namespace hg::python {

class TypeDescriptor {
  public:
    explicit TypeDescriptor(const Type &type, bool accepts_absent_scalar = false,
                            std::optional<TimeSeriesGuarantee> minimum_guarantee = std::nullopt,
                            bool valid_items = false, bool context = false) noexcept
        : type_{&type}, accepts_absent_scalar_{accepts_absent_scalar}, minimum_guarantee_{minimum_guarantee},
          valid_items_{valid_items}, context_{context} {}
    explicit TypeDescriptor(const Schema &schema) noexcept : type_{&schema}, schema_{&schema} {}
    TypeDescriptor(const TypeDescriptor &value, bool accepts_time_series_value) noexcept
        : type_{value.type_}, schema_{value.schema_}, accepts_absent_scalar_{value.accepts_absent_scalar_},
          accepts_time_series_value_{accepts_time_series_value}, minimum_guarantee_{value.minimum_guarantee_},
          valid_items_{value.valid_items_}, context_{value.context_} {}

    const Type &type() const noexcept { return *type_; }
    const Schema *schema() const noexcept { return schema_; }
    bool accepts_absent_scalar() const noexcept { return accepts_absent_scalar_; }
    bool accepts_time_series_value() const noexcept { return accepts_time_series_value_; }
    std::optional<TimeSeriesGuarantee> minimum_guarantee() const noexcept { return minimum_guarantee_; }
    bool valid_items() const noexcept { return valid_items_; }
    bool context() const noexcept { return context_; }
    bool is_resolved() const noexcept { return type_->is_resolved(); }

    bool operator==(const TypeDescriptor &) const noexcept = default;

    std::size_t hash() const noexcept {
        auto result = std::hash<const Type *>{}(type_);
        const auto combine = [&result](std::size_t value) {
            result ^= value + 0x9e3779b9 + (result << 6) + (result >> 2);
        };
        combine(std::hash<bool>{}(accepts_absent_scalar_));
        combine(std::hash<bool>{}(accepts_time_series_value_));
        combine(std::hash<std::optional<TimeSeriesGuarantee>>{}(minimum_guarantee_));
        combine(std::hash<bool>{}(valid_items_));
        combine(std::hash<bool>{}(context_));
        return result;
    }

  private:
    const Type *type_;
    const Schema *schema_{};
    bool accepts_absent_scalar_{};
    bool accepts_time_series_value_{};
    std::optional<TimeSeriesGuarantee> minimum_guarantee_;
    bool valid_items_{};
    bool context_{};
};

} // namespace hg::python
