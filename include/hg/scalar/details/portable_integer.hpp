#pragma once

#include <hg/scalar/buffer_operations.hpp>

#include <bit>
#include <concepts>
#include <span>

namespace hg::details {

template <std::unsigned_integral T> void write_little_endian(ScalarBufferWriteContext &writer, T value) {
    static_assert(std::endian::native == std::endian::little || std::endian::native == std::endian::big);
    if constexpr (std::endian::native == std::endian::big) {
        value = std::byteswap(value);
    }
    writer.write_bytes(std::as_bytes(std::span{&value, std::size_t{1}}));
}

template <std::unsigned_integral T> T read_little_endian(util::buffer_reader &reader) {
    static_assert(std::endian::native == std::endian::little || std::endian::native == std::endian::big);
    auto value = reader.read_raw<T>();
    if constexpr (std::endian::native == std::endian::big) {
        value = std::byteswap(value);
    }
    return value;
}

} // namespace hg::details
