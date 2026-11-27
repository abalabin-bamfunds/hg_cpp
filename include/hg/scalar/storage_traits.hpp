#pragma once

#include <hg/allocator.hpp>
#include <hg/scalar/builtins.hpp>
#include <hg/scalar/enum/declaration.hpp>
#include <hg/scalar/details/bytes_storage.hpp>
#include <hg/scalar/details/string_storage.hpp>
#include <hg/scalar/opaque.hpp>
#include <hg/scalar/string.hpp>
#include <hg/scalar/struct/declaration.hpp>
#include <hg/util/buffer.hpp>

#include <concepts>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <memory_resource>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace hg {

class ScalarData;

namespace details {
using ScalarData = ::hg::ScalarData;
}

// Defines the canonical C++ storage, read view, intrinsic operations, and lifecycle for a scalar declaration.
// Scalar providers specialize this trait in their public interface.
template <typename T> struct scalar_storage_traits {
    using stored_type = T;
    using value_type = T;

    static constexpr bool supports_equality = std::equality_comparable<value_type>;
    static constexpr bool supports_hash = std::same_as<T, byte> || std::same_as<T, date_t> ||
                                          std::same_as<T, time_of_day_t> ||
                                          std::same_as<T, date_time_t> ||
                                          std::same_as<T, timedelta_t> || std::same_as<T, symbol> ||
                                          requires(value_type value) { std::hash<value_type>{}(value); };
    static constexpr bool supports_alternative_layouts = false;
    static constexpr bool uses_shared_handle = false;
    static constexpr bool uses_variable_memory = false;
    static constexpr bool requires_finalization = !std::is_trivially_destructible_v<stored_type>;
    static constexpr bool assign_uses_memory_resource = false;

    static value_type read(const stored_type &value) noexcept { return value; }

    static std::size_t hash(value_type value) {
        if constexpr (std::same_as<T, byte>) {
            return std::to_integer<std::size_t>(value);
        } else if constexpr (std::same_as<T, date_t>) {
            return std::hash<date_t::duration::rep>{}(value.time_since_epoch().count());
        } else if constexpr (std::same_as<T, time_of_day_t>) {
            return std::hash<std::int64_t>{}(value.time_since_midnight().count());
        } else if constexpr (std::same_as<T, date_time_t>) {
            return std::hash<date_time_t::rep>{}(value.time_since_epoch().count());
        } else if constexpr (std::same_as<T, timedelta_t>) {
            return std::hash<timedelta_t::rep>{}(value.count());
        } else if constexpr (std::same_as<T, symbol>) {
            return std::hash<std::string_view>{}(value.text());
        } else {
            return std::hash<value_type>{}(value);
        }
    }

    static bool equals(value_type left, value_type right) { return left == right; }

    static void construct(stored_type *destination, value_type value, allocator &) {
        std::construct_at(destination, std::move(value));
    }

    static void assign(stored_type &destination, value_type value, allocator &)
        requires std::assignable_from<stored_type &, value_type>
    {
        destination = std::move(value);
    }

    static void destroy(stored_type *value, allocator &) noexcept { std::destroy_at(value); }
};

namespace details {

template <native_enum E> E enum_scalar_value(const ScalarData &value);

} // namespace details

template <details::native_enum E> struct scalar_storage_traits<E> {
    using stored_type = E;
    using value_type = E;

    static constexpr bool supports_equality = true;
    static constexpr bool supports_hash = true;
    static constexpr bool supports_alternative_layouts = true;
    static constexpr bool uses_shared_handle = false;
    static constexpr bool uses_variable_memory = false;
    static constexpr bool requires_finalization = false;
    static constexpr bool assign_uses_memory_resource = false;

    static value_type read(const stored_type &value) noexcept { return value; }
    static value_type read_value(const ScalarData &value) { return details::enum_scalar_value<E>(value); }

    static std::size_t hash(value_type value) { return std::hash<std::uint64_t>{}(details::enum_value_bits(value)); }
    static bool equals(value_type left, value_type right) { return left == right; }

    static void construct(stored_type *destination, value_type value, allocator &) {
        std::construct_at(destination, value);
    }

    static void assign(stored_type &destination, value_type value, allocator &) { destination = value; }
    static void destroy(stored_type *value, allocator &) noexcept { std::destroy_at(value); }
};

namespace details {

inline std::size_t combine_scalar_hash(std::size_t result, std::size_t field) noexcept {
    constexpr auto constant = std::size_t{0x9e3779b9};
    return result ^ (field + constant + (result << 6) + (result >> 2));
}

template <native_struct T, std::size_t... Index>
std::size_t hash_native_struct(const T &value, std::index_sequence<Index...>) {
    const auto members = util::aggregate_members(value);
    auto result = std::size_t{};
    ((result = combine_scalar_hash(
          result,
          scalar_storage_traits<std::remove_cv_t<util::aggregate_member_type<Index, T>>>::hash(std::get<Index>(members)))),
     ...);
    return result;
}

template <native_struct T, std::size_t... Index>
bool equal_native_struct(const T &left, const T &right, std::index_sequence<Index...>) {
    const auto left_members = util::aggregate_members(left);
    const auto right_members = util::aggregate_members(right);
    return (scalar_storage_traits<std::remove_cv_t<util::aggregate_member_type<Index, T>>>::equals(
                std::get<Index>(left_members), std::get<Index>(right_members)) &&
            ...);
}

} // namespace details

template <native_struct T> struct scalar_storage_traits<T> {
    using stored_type = T;
    using value_type = std::conditional_t<(sizeof(T) <= sizeof(std::uintptr_t)), T, const T &>;

    static constexpr bool supports_equality = true;
    static constexpr bool supports_hash = true;
    static constexpr bool supports_alternative_layouts = false;
    static constexpr bool uses_shared_handle = false;
    static constexpr bool uses_variable_memory = false;
    static constexpr bool requires_finalization = false;
    static constexpr bool assign_uses_memory_resource = false;

    static value_type read(const stored_type &value) noexcept { return value; }

    static std::size_t hash(const stored_type &value) {
        return details::hash_native_struct(value, std::make_index_sequence<util::aggregate_member_count<T>>{});
    }

    static bool equals(const stored_type &left, const stored_type &right) {
        return details::equal_native_struct(left, right,
                                            std::make_index_sequence<util::aggregate_member_count<T>>{});
    }

    static void construct(stored_type *destination, const stored_type &value, allocator &) {
        std::construct_at(destination, value);
    }

    static void assign(stored_type &destination, const stored_type &value, allocator &) {
        std::destroy_at(std::addressof(destination));
        std::construct_at(std::addressof(destination), value);
    }

    static void destroy(stored_type *value, allocator &) noexcept { std::destroy_at(value); }
};

template <> struct scalar_storage_traits<string> {
    using stored_type = details::StringStorage *;
    using value_type = std::string_view;

    static constexpr bool supports_equality = true;
    static constexpr bool supports_hash = true;
    static constexpr bool supports_alternative_layouts = false;
    static constexpr bool uses_shared_handle = true;
    static constexpr bool uses_variable_memory = true;
    static constexpr bool requires_finalization = true;
    static constexpr bool assign_uses_memory_resource = true;

    static value_type read(const stored_type &value) noexcept {
        return value == nullptr ? std::string_view{} : value->value();
    }

    static std::size_t hash(value_type value) { return std::hash<value_type>{}(value); }

    static bool equals(value_type left, value_type right) { return left == right; }

    static void construct(stored_type *destination, value_type value, allocator &memory) {
        std::construct_at(destination, details::StringStorage::copy(value, memory));
    }

    static void copy_construct(stored_type *destination, const stored_type &source, allocator &) noexcept {
        if (source != nullptr) {
            source->lifetime().retain();
        }
        std::construct_at(destination, source);
    }

    static void assign(stored_type &destination, value_type value, allocator &memory) {
        auto *replacement = details::StringStorage::copy(value, memory);
        auto *previous = std::exchange(destination, replacement);
        if (previous != nullptr) {
            previous->release();
        }
    }

    static void destroy(stored_type *value, allocator &) noexcept {
        if (*value != nullptr) {
            (*value)->release();
            *value = nullptr;
        }
    }
};

template <> struct scalar_storage_traits<bytes> {
    using stored_type = details::BytesStorage *;
    using value_type = std::span<const std::byte>;

    static constexpr bool supports_equality = true;
    static constexpr bool supports_hash = true;
    static constexpr bool supports_alternative_layouts = false;
    static constexpr bool uses_shared_handle = true;
    static constexpr bool uses_variable_memory = true;
    static constexpr bool requires_finalization = true;
    static constexpr bool assign_uses_memory_resource = true;

    static value_type read(const stored_type &value) noexcept {
        return value == nullptr ? value_type{} : value->value();
    }

    static std::size_t hash(value_type value) {
        const auto text = value.empty()
                              ? std::string_view{}
                              : std::string_view{reinterpret_cast<const char *>(value.data()), value.size()};
        return std::hash<std::string_view>{}(text);
    }

    static bool equals(value_type left, value_type right) {
        return left.size() == right.size() && std::equal(left.begin(), left.end(), right.begin());
    }

    static void construct(stored_type *destination, value_type value, allocator &memory) {
        std::construct_at(destination, details::BytesStorage::copy(value, memory));
    }

    static void copy_construct(stored_type *destination, const stored_type &source, allocator &) noexcept {
        if (source != nullptr) {
            source->retain();
        }
        std::construct_at(destination, source);
    }

    static void assign(stored_type &destination, value_type value, allocator &memory) {
        auto *replacement = details::BytesStorage::copy(value, memory);
        auto *previous = std::exchange(destination, replacement);
        if (previous != nullptr) {
            previous->release();
        }
    }

    static void destroy(stored_type *value, allocator &) noexcept {
        if (*value != nullptr) {
            (*value)->release();
            *value = nullptr;
        }
    }
};

template <> struct scalar_storage_traits<buffer> {
    using stored_type = buffer;
    using value_type = const buffer &;

    static constexpr bool supports_equality = false;
    static constexpr bool supports_hash = false;
    static constexpr bool supports_alternative_layouts = false;
    static constexpr bool uses_shared_handle = false;
    static constexpr bool uses_variable_memory = false;
    static constexpr bool requires_finalization = true;
    static constexpr bool assign_uses_memory_resource = false;

    static value_type read(const stored_type &value) { return value; }

    static void construct(stored_type *destination, value_type value, allocator &) {
        std::construct_at(destination, value);
    }

    static void assign(stored_type &destination, value_type value, allocator &) { destination = value; }

    static void destroy(stored_type *value, allocator &) noexcept { std::destroy_at(value); }
};

template <typename T> struct scalar_storage_traits<Opaque<T>> {
    using stored_type = T;
    using value_type =
        std::conditional_t<std::is_trivially_copyable_v<T> && sizeof(T) <= sizeof(std::uintptr_t), T, const T &>;

    static constexpr bool supports_equality = false;
    static constexpr bool supports_hash = false;
    static constexpr bool supports_alternative_layouts = false;
    static constexpr bool uses_shared_handle = false;
    static constexpr bool uses_variable_memory = false;
    static constexpr bool requires_finalization = !std::is_trivially_destructible_v<stored_type>;
    static constexpr bool assign_uses_memory_resource = false;

    static value_type read(const stored_type &value) noexcept { return value; }

    static void copy_construct(stored_type *destination, const stored_type &source, allocator &) {
        std::construct_at(destination, source);
    }

    template <typename Source>
    static void construct(stored_type *destination, Source &&value, allocator &) {
        std::construct_at(destination, std::forward<Source>(value));
    }

    static void assign(stored_type &destination, const stored_type &value, allocator &)
        requires std::is_copy_assignable_v<stored_type>
    {
        destination = value;
    }

    static void destroy(stored_type *value, allocator &) noexcept { std::destroy_at(value); }
};

namespace details {

template <typename T> using scalar_stored_t = typename scalar_storage_traits<T>::stored_type;

template <typename T> inline constexpr bool scalar_storage_supports_alternative_layouts = [] {
    if constexpr (requires { scalar_storage_traits<T>::supports_alternative_layouts; }) {
        return scalar_storage_traits<T>::supports_alternative_layouts;
    } else {
        return true;
    }
}();

} // namespace details

} // namespace hg
