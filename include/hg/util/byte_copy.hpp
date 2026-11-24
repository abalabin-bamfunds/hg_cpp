#pragma once

#include <type_traits>

namespace hg::util {

// A type can opt in when only its default state supports byte-copy initialization. Live values must use the type's
// normal copy and destruction operations.
template <typename T>
concept byte_copy_initializable =
    (std::is_trivially_destructible_v<T> && std::is_trivially_copyable_v<T> && std::is_default_constructible_v<T>) ||
    (std::is_nothrow_default_constructible_v<T> && requires { requires T::supports_byte_copy_initialization; });

} // namespace hg::util
