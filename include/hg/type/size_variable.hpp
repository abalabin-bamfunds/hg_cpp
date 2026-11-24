#pragma once

#include <hg/type/size.hpp>
#include <hg/type/type_map.hpp>
#include <hg/type/type_resolution_error.hpp>
#include <hg/type/variable.hpp>

namespace hg {

class SizeParameter;

class SizeVariable final : public Variable {
  public:
    using Variable::Variable;

    [[nodiscard]] bool match(std::size_t supplied, TypeMap &type_map) const {
        if (const auto *mapping = type_map.find(*this)) {
            const auto *size = std::get_if<Size>(mapping);
            if (size == nullptr) {
                throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, name(),
                                          "size variable has a non-size mapping"};
            }
            return size->value == supplied;
        }

        type_map.set(*this, Size{supplied});
        return true;
    }

    [[nodiscard]] SizeParameter resolve(const TypeMap &type_map) const;
};

} // namespace hg
