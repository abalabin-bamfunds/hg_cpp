#pragma once

#include <hg/type/schema.hpp>
#include <hg/type/time_series_guarantee.hpp>
#include <hg/type/type_map.hpp>
#include <hg/type/type_resolution_error.hpp>
#include <hg/type/type.hpp>

#include <functional>
#include <memory>
#include <optional>

namespace hg::python {

// Extension authors use TypeDescriptor to exchange normalized native types with HG's Python bindings.
// The descriptor owns mapping state; its referenced native Type and Schema objects must outlive the descriptor.
class TypeDescriptor {
  public:
    explicit TypeDescriptor(const Type &type, bool accepts_absent_scalar = false,
                            std::optional<TimeSeriesGuarantee> minimum_guarantee = std::nullopt,
                            bool valid_items = false, bool context = false,
                            std::shared_ptr<const TypeMap> type_map = {})
        : type_{&type}, schema_{dynamic_cast<const Schema *>(&type)}, accepts_absent_scalar_{accepts_absent_scalar},
          minimum_guarantee_{minimum_guarantee}, valid_items_{valid_items}, context_{context} {
        if (type_map == nullptr || type.is_resolved()) {
            return;
        }

        try {
            type_ = &type.resolve(*type_map);
            schema_ = dynamic_cast<const Schema *>(type_);
        } catch (const TypeResolutionError &error) {
            if (error.code() != TypeResolutionErrorCode::unmapped_variable) {
                throw;
            }
            type_map_ = std::move(type_map);
        }
    }
    explicit TypeDescriptor(const Schema &schema) noexcept : type_{&schema}, schema_{&schema} {}
    TypeDescriptor(const TypeDescriptor &value, bool accepts_time_series_value) noexcept
        : type_{value.type_}, schema_{value.schema_}, accepts_absent_scalar_{value.accepts_absent_scalar_},
          accepts_time_series_value_{accepts_time_series_value}, minimum_guarantee_{value.minimum_guarantee_},
          valid_items_{value.valid_items_}, context_{value.context_}, type_map_{value.type_map_} {}

    const Type &type() const noexcept { return *type_; }
    const Schema *schema() const noexcept { return schema_; }
    bool accepts_absent_scalar() const noexcept { return accepts_absent_scalar_; }
    bool accepts_time_series_value() const noexcept { return accepts_time_series_value_; }
    std::optional<TimeSeriesGuarantee> minimum_guarantee() const noexcept { return minimum_guarantee_; }
    bool valid_items() const noexcept { return valid_items_; }
    bool context() const noexcept { return context_; }
    bool is_resolved() const noexcept { return type_->is_resolved(); }
    const TypeMap *type_map() const noexcept { return type_map_.get(); }

    TypeDescriptor with_type(const Type &type) const {
        auto result = *this;
        result.type_ = &type;
        result.schema_ = dynamic_cast<const Schema *>(&type);
        return result;
    }

    TypeDescriptor child(const Type &type, bool accepts_absent_scalar = false) const {
        return TypeDescriptor{type, accepts_absent_scalar, std::nullopt, false, false, type_map_};
    }

    bool operator==(const TypeDescriptor &other) const {
        if (accepts_absent_scalar_ != other.accepts_absent_scalar_ ||
            accepts_time_series_value_ != other.accepts_time_series_value_ ||
            minimum_guarantee_ != other.minimum_guarantee_ || valid_items_ != other.valid_items_ ||
            context_ != other.context_ || schema_ != other.schema_ || type_ != other.type_) {
            return false;
        }

        if (type_->is_resolved()) {
            return true;
        }

        if (type_map_ == nullptr || other.type_map_ == nullptr) {
            return type_map_ == nullptr && other.type_map_ == nullptr;
        }
        return type_map_->has_same_mappings(*other.type_map_);
    }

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
    std::shared_ptr<const TypeMap> type_map_;
};

} // namespace hg::python
