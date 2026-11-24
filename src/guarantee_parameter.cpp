#include <hg/type/guarantee_parameter.hpp>

namespace hg {

bool GuaranteeParameter::match(TimeSeriesGuarantee supplied, TypeMap &type_map) const {
    if (const auto resolved = value()) {
        return satisfies(supplied, *resolved);
    }

    const auto *guarantee_variable = variable();

    return guarantee_variable == nullptr || guarantee_variable->match(supplied, type_map);
}

GuaranteeParameter GuaranteeParameter::resolve(const TypeMap &type_map) const {
    if (value()) {
        return *this;
    }

    const auto *guarantee_variable = variable();
    if (guarantee_variable == nullptr) {
        throw TypeResolutionError{TypeResolutionErrorCode::unmapped_variable, util::symbol{"guarantee"},
                                  "unspecified guarantee cannot be resolved"};
    }
    return guarantee_variable->resolve(type_map);
}

GuaranteeParameter GuaranteeVariable::resolve(const TypeMap &type_map) const {
    const auto *mapping = type_map.find(*this);
    if (mapping == nullptr) {
        throw TypeResolutionError{TypeResolutionErrorCode::unmapped_variable, name(),
                                  "guarantee variable has no type map entry"};
    }
    if (const auto *guarantee = std::get_if<TimeSeriesGuarantee>(mapping)) {
        return GuaranteeParameter{*guarantee};
    }
    if (const auto *alias = std::get_if<VariableAlias>(mapping); alias != nullptr && alias->variable == this) {
        return GuaranteeParameter{*this};
    }
    throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, name(),
                              "guarantee variable has a non-guarantee mapping"};
}

} // namespace hg
