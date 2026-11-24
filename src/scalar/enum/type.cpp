#include <hg/scalar/enum/scalar_type.hpp>

#include <algorithm>
#include <stdexcept>
#include <typeindex>
#include <utility>

namespace hg::details {

const EnumScalarType &canonical_enum_scalar_type(const std::type_info &identity, util::symbol full_name,
                                                 util::symbol name, std::size_t underlying_size,
                                                 std::size_t underlying_bit_width,
                                                 bool underlying_is_signed,
                                                 std::span<const EnumScalarMember> members) {
    const auto &type = TypeRegistry::instance().get_or_create<EnumScalarType, std::hash<std::type_index>>(
        std::type_index{identity}, [&] {
            return std::make_unique<EnumScalarType>(full_name, name, underlying_size, underlying_bit_width,
                                                    underlying_is_signed,
                                                    std::vector<EnumScalarMember>{members.begin(), members.end()});
        });

    const auto same_members = type.members().size() == members.size() &&
                              std::equal(type.members().begin(), type.members().end(), members.begin());
    if (type.full_name() != full_name || type.name() != name || type.underlying_size() != underlying_size ||
        type.underlying_bit_width() != underlying_bit_width ||
        type.underlying_is_signed() != underlying_is_signed || !same_members) {
        throw std::logic_error{"conflicting native enum declaration: " + std::string{full_name.text()}};
    }

    return type;
}

} // namespace hg::details
