#pragma once

#include <hg/type/guarantee_variable.hpp>

#include <optional>
#include <variant>

namespace hg {

class GuaranteeParameter {
  public:
    GuaranteeParameter() = default;
    GuaranteeParameter(TimeSeriesGuarantee value) : value_(value) {}
    GuaranteeParameter(const GuaranteeVariable &variable) : value_(&variable) {}

    bool is_resolved() const noexcept { return std::holds_alternative<TimeSeriesGuarantee>(value_); }

    std::optional<TimeSeriesGuarantee> value() const noexcept {
        if (const auto *value = std::get_if<TimeSeriesGuarantee>(&value_)) {
            return *value;
        }

        return std::nullopt;
    }

    const GuaranteeVariable *variable() const noexcept {
        if (const auto *variable = std::get_if<const GuaranteeVariable *>(&value_)) {
            return *variable;
        }

        return nullptr;
    }

    bool operator==(const GuaranteeParameter &) const noexcept = default;

    [[nodiscard]] bool match(TimeSeriesGuarantee supplied, TypeMap &type_map) const;
    [[nodiscard]] TimeSeriesGuarantee resolve(const TypeMap &type_map) const;

  private:
    std::variant<std::monostate, TimeSeriesGuarantee, const GuaranteeVariable *> value_;
};

} // namespace hg
