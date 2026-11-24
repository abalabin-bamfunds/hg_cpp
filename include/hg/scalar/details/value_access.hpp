#pragma once

#include <hg/scalar/details/data.hpp>
#include <hg/scalar/storage_traits.hpp>
#include <hg/scalar/runtime_type.hpp>
#include <hg/util/scope_exit.hpp>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <memory>
#include <memory_resource>
#include <tuple>
#include <type_traits>
#include <utility>

namespace hg::details {

template <typename T>
inline constexpr bool scalar_storage_has_copy_construct = [] {
    using Traits = scalar_storage_traits<T>;
    using Stored = typename Traits::stored_type;
    return requires(Stored *destination, const Stored &source, allocator &memory) {
        Traits::copy_construct(destination, source, memory);
    };
}();

template <typename T>
inline constexpr bool scalar_storage_has_custom_runtime_type = requires(const ScalarType &type) {
    { scalar_storage_traits<T>::runtime_type(type) } -> std::same_as<const ScalarRuntimeType &>;
};

template <typename T>
inline constexpr bool scalar_storage_copy_uses_runtime_type =
    scalar_storage_has_custom_runtime_type<T> && !scalar_storage_has_copy_construct<T>;

template <typename T> const ScalarRuntimeType *scalar_storage_copy_runtime_type() {
    if constexpr (scalar_storage_copy_uses_runtime_type<T>) {
        return std::addressof(cpp_scalar_runtime_type<T>());
    } else {
        return nullptr;
    }
}

template <typename Stored, typename Arguments, std::size_t... Index>
consteval bool scalar_storage_copy_arguments_are_nothrow(std::index_sequence<Index...>) {
    return std::is_nothrow_constructible_v<
        Stored, decltype(std::get<Index>(std::declval<Arguments>()))...>;
}

template <typename T> consteval bool scalar_storage_copy_is_nothrow() {
    using Traits = scalar_storage_traits<T>;
    using Stored = typename Traits::stored_type;

    if constexpr (scalar_storage_has_copy_construct<T>) {
        return noexcept(Traits::copy_construct(std::declval<Stored *>(), std::declval<const Stored &>(),
                                               std::declval<allocator &>()));
    } else if constexpr (scalar_storage_has_custom_runtime_type<T>) {
        return false;
    } else {
        using Memory = std::pmr::polymorphic_allocator<Stored>;
        if constexpr (requires(Stored *destination, const Stored &source, allocator &memory) {
                          std::uninitialized_construct_using_allocator(
                              destination, Memory{std::addressof(memory.memory_resource())}, source);
                      }) {
            using Arguments = decltype(std::uses_allocator_construction_args<Stored>(
                std::declval<Memory>(), std::declval<const Stored &>()));
            return scalar_storage_copy_arguments_are_nothrow<Stored, Arguments>(
                std::make_index_sequence<std::tuple_size_v<Arguments>>{});
        } else {
            return false;
        }
    }
}

template <typename T>
void copy_scalar_storage_from_traits(typename scalar_storage_traits<T>::stored_type *destination,
                                     const typename scalar_storage_traits<T>::stored_type &source,
                                     allocator &memory) {
    using Traits = scalar_storage_traits<T>;
    using Stored = typename Traits::stored_type;

    if constexpr (scalar_storage_has_copy_construct<T>) {
        Traits::copy_construct(destination, source, memory);
    } else {
        std::uninitialized_construct_using_allocator(
            destination, std::pmr::polymorphic_allocator<Stored>{std::addressof(memory.memory_resource())}, source);
    }
}

template <typename T>
void copy_scalar_storage(typename scalar_storage_traits<T>::stored_type *destination,
                         const typename scalar_storage_traits<T>::stored_type &source, allocator &memory,
                         const ScalarRuntimeType *runtime_type) {
    if constexpr (scalar_storage_copy_uses_runtime_type<T>) {
        runtime_type->copy_construct(destination, std::addressof(source), memory);
    } else {
        copy_scalar_storage_from_traits<T>(destination, source, memory);
    }
}

template <typename T>
inline constexpr bool scalar_storage_has_borrow_value = [] {
    if constexpr (std::same_as<T, void>) {
        return false;
    } else {
        return requires(const typename scalar_storage_traits<T>::value_type &value) {
            { scalar_storage_traits<T>::borrow_value(value) } -> std::same_as<ScalarData>;
        };
    }
}();

template <typename T> consteval bool scalar_source_is_nothrow() {
    using Traits = scalar_storage_traits<T>;
    using Value = typename Traits::value_type;

    if constexpr (scalar_storage_has_borrow_value<T>) {
        return noexcept(Traits::borrow_value(std::declval<const Value &>()));
    } else if constexpr (requires(const ScalarType &type) {
                             { Traits::runtime_type(type) } -> std::same_as<const ScalarRuntimeType &>;
                         }) {
        return false;
    } else {
        return true;
    }
}

template <typename T>
[[nodiscard]] ScalarData make_scalar_source(const typename scalar_storage_traits<T>::value_type &value)
    noexcept(scalar_source_is_nothrow<T>()) {
    if constexpr (scalar_storage_has_borrow_value<T>) {
        return scalar_storage_traits<T>::borrow_value(value);
    } else {
        return {cpp_scalar_runtime_type<T>(), std::addressof(value), ScalarDataMode::source_view};
    }
}

template <typename T>
concept scalar_exposes_value = requires(const Scalar<T> &scalar) { scalar.value(); };

template <typename T>
inline constexpr bool inline_scalar_value =
    !scalar_storage_traits<T>::uses_variable_memory && !scalar_storage_traits<T>::requires_finalization &&
    std::same_as<scalar_stored_t<T>, typename scalar_storage_traits<T>::value_type> &&
    std::is_trivially_copyable_v<scalar_stored_t<T>> && sizeof(scalar_stored_t<T>) <= sizeof(std::uintptr_t);

template <typename T> typename scalar_storage_traits<T>::value_type inline_value(std::uintptr_t data) noexcept {
    using Traits = scalar_storage_traits<T>;
    using Stored = typename Traits::stored_type;

    auto bytes = std::array<std::byte, sizeof(Stored)>{};
    std::memcpy(bytes.data(), std::addressof(data), bytes.size());
    return Traits::read(std::bit_cast<Stored>(bytes));
}

template <typename T> typename scalar_storage_traits<T>::value_type scalar_data_value(const ScalarData &source) {
    using Traits = scalar_storage_traits<T>;
    using Stored = typename Traits::stored_type;
    using Value = typename Traits::value_type;

    if constexpr (!scalar_storage_supports_alternative_layouts<T>) {
        if (source.mode() == ScalarDataMode::source_view) {
            return *reinterpret_cast<const std::remove_cvref_t<Value> *>(source.data_word());
        }

        if (source.mode() == ScalarDataMode::inline_value) {
            if constexpr (inline_scalar_value<T>) {
                return inline_value<T>(source.data_word());
            }
            return Traits::read(*static_cast<const Stored *>(source.data()));
        }

        if (source.mode() == ScalarDataMode::shared_view || source.mode() == ScalarDataMode::shared_value) {
            if constexpr (std::is_pointer_v<Stored> && requires { Traits::uses_shared_handle; }) {
                if constexpr (Traits::uses_shared_handle) {
                    return Traits::read(reinterpret_cast<Stored>(source.data_word()));
                }
            }
        }

        return Traits::read(*static_cast<const Stored *>(source.data()));
    } else if constexpr (requires {
                             static_cast<Value (*)(const ScalarData &)>(&Traits::read_value);
                         }) {
        return Traits::read_value(source);
    } else if constexpr (std::is_reference_v<Value>) {
        static_assert(!std::is_reference_v<Value>,
                      "alternative-layout scalar storage traits with a reference value_type must provide "
                      "read_value(const ScalarData &)");
        std::terminate();
    } else {
        if constexpr (inline_scalar_value<T>) {
            if (source.mode() == ScalarDataMode::inline_value) {
                return inline_value<T>(source.data_word());
            }
        }
        if (&source.runtime_type() == &cpp_scalar_runtime_type<T>()) {
            return Traits::read(*reinterpret_cast<const Stored *>(source.data()));
        }

        alignas(Value) std::byte storage[sizeof(Value)];
        source.runtime_type().read_value(source.mode(), source.data_word(), storage);
        auto *value = reinterpret_cast<Value *>(storage);
        [[maybe_unused]] const auto cleanup = util::scope_exit{[value]() noexcept { std::destroy_at(value); }};
        return std::move(*value);
    }
}

template <typename T>
concept scalar_value_supports_arrow =
    std::is_pointer_v<std::remove_cvref_t<typename scalar_storage_traits<T>::value_type>> ||
    std::is_class_v<std::remove_cvref_t<typename scalar_storage_traits<T>::value_type>> ||
    std::is_union_v<std::remove_cvref_t<typename scalar_storage_traits<T>::value_type>>;

template <typename T> class ScalarValueArrowProxy {
  public:
    explicit ScalarValueArrowProxy(T value) noexcept(std::is_nothrow_move_constructible_v<T>)
        : value_{std::move(value)} {}

    const T *operator->() const noexcept { return std::addressof(value_); }

  private:
    T value_;
};

template <typename T>
[[nodiscard]] auto scalar_value_arrow(typename scalar_storage_traits<T>::value_type value) noexcept {
    using Value = typename scalar_storage_traits<T>::value_type;

    if constexpr (std::is_pointer_v<std::remove_cvref_t<Value>>) {
        return value;
    } else if constexpr (std::is_lvalue_reference_v<Value>) {
        return std::addressof(value);
    } else {
        return ScalarValueArrowProxy<Value>{std::move(value)};
    }
}

} // namespace hg::details
