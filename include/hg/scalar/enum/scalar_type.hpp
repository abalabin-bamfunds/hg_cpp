#pragma once

#include <hg/scalar/declaration.hpp>
#include <hg/export.hpp>
#include <hg/scalar/runtime_type.hpp>
#include <hg/type/scalar_type.hpp>
#include <hg/type/type_registry.hpp>
#include <hg/util/symbol.hpp>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <type_traits>
#include <typeindex>
#include <utility>
#include <vector>

namespace hg {

struct EnumScalarMember {
    util::symbol name;
    std::uint64_t value;

    friend bool operator==(const EnumScalarMember &, const EnumScalarMember &) = default;
};

class EnumScalarType final : public ScalarType {
  public:
    using generic_scalar_view = Scalar<ENUM>;

    VISITOR_SUPPORT()

    EnumScalarType(util::symbol full_name, util::symbol name, std::size_t underlying_size,
                   std::size_t underlying_bit_width, bool underlying_is_signed,
                   std::vector<EnumScalarMember> members)
        : full_name_{full_name}, name_{name}, underlying_size_{underlying_size},
          underlying_bit_width_{underlying_bit_width},
          underlying_is_signed_{underlying_is_signed}, members_{std::move(members)} {}

    util::symbol full_name() const noexcept { return full_name_; }
    util::symbol name() const noexcept { return name_; }
    std::span<const EnumScalarMember> members() const noexcept { return members_; }
    std::size_t underlying_size() const noexcept { return underlying_size_; }
    std::size_t underlying_bit_width() const noexcept { return underlying_bit_width_; }
    bool underlying_is_signed() const noexcept { return underlying_is_signed_; }

    std::uint64_t normalize_value_bits(std::uint64_t value) const noexcept {
        const auto width = underlying_bit_width_;
        if (width == 64) {
            return value;
        }
        return value & ((std::uint64_t{1} << width) - 1);
    }

    std::int64_t signed_value(std::uint64_t value) const noexcept {
        const auto width = underlying_bit_width_;
        value = normalize_value_bits(value);
        if (width == 64) {
            return std::bit_cast<std::int64_t>(value);
        }
        const auto sign = std::uint64_t{1} << (width - 1);
        if ((value & sign) != 0) {
            value |= ~std::uint64_t{} << width;
        }
        return std::bit_cast<std::int64_t>(value);
    }

    bool accepts_integer(std::int64_t value) const noexcept {
        const auto width = underlying_bit_width_;
        if (underlying_is_signed_) {
            if (width == 64) {
                return true;
            }
            const auto magnitude = std::int64_t{1} << (width - 1);
            return value >= -magnitude && value < magnitude;
        }
        if (value < 0) {
            return false;
        }
        return width == 64 || static_cast<std::uint64_t>(value) < (std::uint64_t{1} << width);
    }

    const EnumScalarMember *member(std::uint64_t value) const noexcept {
        for (const auto &candidate : members_) {
            if (candidate.value == value) {
                return &candidate;
            }
        }
        return nullptr;
    }

    bool is_resolved() const noexcept override { return true; }
    [[nodiscard]] const Type &resolve(const TypeMap &) const override { return *this; }
    void append_name(std::string &result) const override { result += name_.text(); }
    void append_qualified_name(std::string &result) const override { result += full_name_.text(); }
    bool supports_equality() const noexcept final { return true; }
    bool supports_hash() const noexcept final { return true; }

  private:
    util::symbol full_name_;
    util::symbol name_;
    std::size_t underlying_size_;
    std::size_t underlying_bit_width_;
    bool underlying_is_signed_;
    std::vector<EnumScalarMember> members_;
};

namespace details {

HG_EXPORT void register_enum_scalar_buffer_operations(const EnumScalarType &type);

HG_EXPORT const EnumScalarType &canonical_enum_scalar_type(const std::type_info &identity, util::symbol full_name,
                                                           util::symbol name, std::size_t underlying_size,
                                                           std::size_t underlying_bit_width,
                                                           bool underlying_is_signed,
                                                           std::span<const EnumScalarMember> members);

template <native_enum E, std::size_t... Index>
auto enum_scalar_members(std::index_sequence<Index...>) {
    return std::array<EnumScalarMember, sizeof...(Index)>{
        EnumScalarMember{util::symbol{enum_traits<E>::names[Index]}, enum_value_bits(enum_traits<E>::values[Index])}...};
}

template <native_enum E> const EnumScalarType &enum_scalar_type() {
    using Underlying = std::underlying_type_t<E>;
    constexpr auto underlying_bit_width = std::same_as<Underlying, bool> ? std::size_t{1} : sizeof(Underlying) * 8;
    static const auto members = enum_scalar_members<E>(std::make_index_sequence<enum_traits<E>::values.size()>{});
    static const auto &type = []() -> const EnumScalarType & {
        const auto &resolved = canonical_enum_scalar_type(
            typeid(E), util::symbol{util::type_name<E>()}, util::symbol{util::unqualified_type_name<E>()},
            sizeof(Underlying), underlying_bit_width, std::is_signed_v<Underlying>, members);
        resolved.set_default_runtime_type_factory(&cpp_scalar_runtime_type_for_type<E>);
        register_enum_scalar_buffer_operations(resolved);
        return resolved;
    }();
    return type;
}

inline bool is_enum_scalar(const ScalarType &type) noexcept { return type_cast<EnumScalarType>(&type) != nullptr; }

} // namespace details

template <details::native_enum E> struct scalar_type_traits<E> {
    static const ScalarType &type() { return details::enum_scalar_type<E>(); }
};

template <details::native_enum E> struct scalar_declaration_traits<E> {
    static constexpr bool generic = false;
    static constexpr bool is_collection = false;
    static constexpr bool supports_implicit_argument = true;
    static constexpr bool supports_time_series = true;
};

} // namespace hg
