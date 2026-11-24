#include <hg/scalar/buffer_operations.hpp>
#include <hg/scalar/buffer.hpp>
#include <hg/time_series/wire_tick_encoding.hpp>
#include <hg/type/scalar_type.hpp>
#include <hg/util/static_storage.hpp>

#include <algorithm>
#include <functional>
#include <limits>
#include <stdexcept>

namespace hg {
namespace {

void write_buffer(Scalar<buffer> value, WireTickWriteContext &writer, allocator &) {
    auto reader = util::buffer_reader{value.value()};
    auto size = std::size_t{};
    for (;;) {
        const auto bytes = reader.readable();
        if (bytes.empty()) {
            break;
        }
        if (bytes.size() > std::numeric_limits<std::uint32_t>::max() - size) {
            throw std::length_error{"portable buffer exceeds the 32-bit wire limit"};
        }
        size += bytes.size();
        reader.consume(bytes.size());
    }

    writer.write_integer(static_cast<std::uint32_t>(size));
    auto copy_reader = util::buffer_reader{value.value()};
    for (;;) {
        const auto bytes = copy_reader.readable();
        if (bytes.empty()) {
            break;
        }
        writer.write_bytes(bytes);
        copy_reader.consume(bytes.size());
    }
}

template <typename Consume> void read_buffer(WireTickReadContext &reader, Consume &&consume) {
    const auto size = reader.read_integer<std::uint32_t>();
    reader.require_bytes(size, "portable buffer exceeds the remaining payload");

    if (size == 0) {
        const auto value = util::buffer{};
        consume(Scalar<buffer>::from(value));
        return;
    }

    auto value = util::buffer::chain(size, reader.memory);
    auto writer = util::buffer_writer{value};
    auto remaining = static_cast<std::size_t>(size);
    while (remaining != 0) {
        const auto bytes = reader.reader().readable();
        const auto count = std::min(remaining, bytes.size());
        writer.write_bytes(bytes.first(count));
        reader.reader().consume(count);
        remaining -= count;
    }
    writer.commit();

    auto stored = ScalarValue<buffer>{std::move(value), reader.memory};
    consume(stored.view());
}

} // namespace

template <> ScalarDispatch<ScalarBufferOperations> &ScalarDispatch<ScalarBufferOperations>::instance() noexcept {
    static auto dispatch = util::static_storage<ScalarDispatch<ScalarBufferOperations>>{};
    auto &result = dispatch.get();
    static const auto registered = [&] {
        auto int_operations = ScalarBufferOperations{};
        int_operations.set_wire_write<int>([](Scalar<int> value, WireTickWriteContext &writer, allocator &) {
            writer.write_scalar<int>(value.value());
        });
        int_operations.set_wire_read<int>([](auto &reader, auto consume) {
            const auto value = reader.template read_scalar<int>();
            consume(Scalar<int>::from(value));
        });
        const auto int_registered = result.add(cpp_scalar_type<int>(), std::move(int_operations));

        auto float_operations = ScalarBufferOperations{};
        float_operations.set_wire_write<float>([](Scalar<float> value, WireTickWriteContext &writer, allocator &) {
            writer.write_scalar<float>(value.value());
        });
        float_operations.set_wire_read<float>([](auto &reader, auto consume) {
            const auto value = reader.template read_scalar<float>();
            consume(Scalar<float>::from(value));
        });
        const auto float_registered = result.add(cpp_scalar_type<float>(), std::move(float_operations));

        auto operations = ScalarBufferOperations{};
        operations.set_wire_write<buffer>(&write_buffer);
        operations.set_wire_read<buffer>([](auto &reader, auto consume) { read_buffer(reader, consume); });
        const auto buffer_registered = result.add(cpp_scalar_type<buffer>(), std::move(operations));
        return int_registered && float_registered && buffer_registered;
    }();
    (void)registered;
    return result;
}

} // namespace hg
