#pragma once

#include <hg/type/size_variable.hpp>

#include <optional>
#include <span>
#include <variant>

namespace hg {

class SizeParameter {
  public:
    SizeParameter() = default;
    SizeParameter(std::size_t value) : value_{value} {}
    SizeParameter(const SizeVariable &variable) : value_{&variable} {}

    bool is_resolved() const noexcept { return std::holds_alternative<std::size_t>(value_); }

    std::optional<std::size_t> value() const noexcept {
        if (const auto *value = std::get_if<std::size_t>(&value_)) {
            return *value;
        }
        return std::nullopt;
    }

    const SizeVariable *variable() const noexcept {
        if (const auto *variable = std::get_if<const SizeVariable *>(&value_)) {
            return *variable;
        }
        return nullptr;
    }

    [[nodiscard]] bool match(std::size_t supplied, TypeMap &type_map) const {
        if (const auto size = value()) {
            return *size == supplied;
        }
        return std::get<const SizeVariable *>(value_)->match(supplied, type_map);
    }

    [[nodiscard]] SizeParameter resolve(const TypeMap &type_map) const {
        if (value()) {
            return *this;
        }
        return variable()->resolve(type_map);
    }

    bool operator==(const SizeParameter &) const noexcept = default;

  private:
    std::variant<std::size_t, const SizeVariable *> value_{std::dynamic_extent};
};

inline SizeParameter SizeVariable::resolve(const TypeMap &type_map) const {
    const auto *mapping = type_map.find(*this);
    if (mapping == nullptr) {
        throw TypeResolutionError{TypeResolutionErrorCode::unmapped_variable, name(),
                                  "size variable has no type map entry"};
    }
    if (const auto *size = std::get_if<Size>(mapping)) {
        return SizeParameter{size->value};
    }
    if (const auto *alias = std::get_if<VariableAlias>(mapping); alias != nullptr && alias->variable == this) {
        return SizeParameter{*this};
    }
    throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, name(),
                              "size variable has a non-size mapping"};
}

} // namespace hg
