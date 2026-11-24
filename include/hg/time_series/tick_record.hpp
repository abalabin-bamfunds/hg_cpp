#pragma once

#include <hg/scalar/buffer_operations.hpp>
#include <hg/util/buffer.hpp>

#include <cstdint>

namespace hg::details {

enum class TickOperation : std::uint8_t { add, tick, remove, end };

struct TickHeader {
    static constexpr std::uint8_t operation_mask = 0x03;
    static constexpr std::uint8_t valid_mask = 0x04;
    static constexpr std::uint8_t known_mask = operation_mask | valid_mask;

    TickOperation operation;
    bool valid;

    static TickHeader read(util::buffer_reader &reader);
    void write(ScalarBufferWriteContext &writer) const;
};

} // namespace hg::details
