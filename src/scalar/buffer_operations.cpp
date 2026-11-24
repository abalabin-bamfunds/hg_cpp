#include <hg/scalar/buffer_operations.hpp>
#include <hg/scalar/buffer.hpp>
#include <hg/scalar/enum/runtime_type.hpp>
#include <hg/scalar/enum/scalar.hpp>
#include <hg/scalar/enum/scalar_type.hpp>
#include <hg/runtime_type_registry.hpp>
#include <hg/time_series/wire_tick_encoding.hpp>
#include <hg/type/scalar_type.hpp>
#include <hg/util/static_storage.hpp>

#include <algorithm>
#include <functional>
#include <limits>
#include <stdexcept>

namespace hg {
namespace {

struct EnumValueConstruction {
    std::uint64_t bits;

    static void construct(void *context, const ScalarRuntimeType &runtime_type, void *destination,
                          allocator &memory) {
        const auto bits = static_cast<const EnumValueConstruction *>(context)->bits;
        static_cast<const EnumScalarRuntimeType &>(runtime_type).construct_from_bits(destination, bits, memory);
    }
};

ScalarValue<> read_enum_value(const EnumScalarType &type, std::uint64_t bits) {
    if (type.normalize_value_bits(bits) != bits) {
        throw std::invalid_argument{"enum encoding contains bits outside its underlying numeric width"};
    }
    auto construction = EnumValueConstruction{type.normalize_value_bits(bits)};
    const auto &runtime_type = static_cast<const EnumScalarRuntimeType &>(resolve_default_scalar_runtime_type(type));
    return ScalarValue<>::from_construction(runtime_type, {&construction, &EnumValueConstruction::construct});
}

void write_enum_value(Scalar<> scalar, ScalarBufferWriteContext &writer, allocator &) {
    const auto value = Scalar<ENUM>::from(scalar);
    const auto bits = value.type().normalize_value_bits(value.value_bits());
    switch (value.type().underlying_size()) {
    case 1:
        writer.write(static_cast<std::uint8_t>(bits));
        return;
    case 2:
        writer.write(static_cast<std::uint16_t>(bits));
        return;
    case 4:
        writer.write(static_cast<std::uint32_t>(bits));
        return;
    case 8:
        writer.write(bits);
        return;
    default:
        throw std::logic_error{"enum storage has an unsupported underlying width"};
    }
}

void project_enum_value(Scalar<> scalar, ScalarBufferProjectionContext &projection) {
    const auto value = Scalar<ENUM>::from(scalar);
    switch (value.type().underlying_size()) {
    case 1:
        projection.emplace<std::uint8_t>();
        return;
    case 2:
        projection.emplace<std::uint16_t>();
        return;
    case 4:
        projection.emplace<std::uint32_t>();
        return;
    case 8:
        projection.emplace<std::uint64_t>();
        return;
    default:
        throw std::logic_error{"enum storage has an unsupported underlying width"};
    }
}

void write_wire_enum_value(Scalar<> scalar, WireTickWriteContext &writer, allocator &) {
    const auto value = Scalar<ENUM>::from(scalar);
    const auto bits = value.type().normalize_value_bits(value.value_bits());
    switch (value.type().underlying_size()) {
    case 1:
        writer.write_integer(static_cast<std::uint8_t>(bits));
        return;
    case 2:
        writer.write_integer(static_cast<std::uint16_t>(bits));
        return;
    case 4:
        writer.write_integer(static_cast<std::uint32_t>(bits));
        return;
    case 8:
        writer.write_integer(bits);
        return;
    default:
        throw std::logic_error{"enum storage has an unsupported underlying width"};
    }
}

void discard_enum_value(util::buffer_reader &reader, std::size_t size) {
    switch (size) {
    case 1:
        reader.skip<std::uint8_t>();
        return;
    case 2:
        reader.skip<std::uint16_t>();
        return;
    case 4:
        reader.skip<std::uint32_t>();
        return;
    case 8:
        reader.skip<std::uint64_t>();
        return;
    default:
        throw std::logic_error{"enum storage has an unsupported underlying width"};
    }
}

std::uint64_t read_enum_bits(util::buffer_reader &reader, std::size_t size) {
    switch (size) {
    case 1:
        return reader.read<std::uint8_t>();
    case 2:
        return reader.read<std::uint16_t>();
    case 4:
        return reader.read<std::uint32_t>();
    case 8:
        return reader.read<std::uint64_t>();
    default:
        throw std::logic_error{"enum storage has an unsupported underlying width"};
    }
}

std::uint64_t read_wire_enum_bits(WireTickReadContext &reader, std::size_t size) {
    switch (size) {
    case 1:
        return reader.read_integer<std::uint8_t>();
    case 2:
        return reader.read_integer<std::uint16_t>();
    case 4:
        return reader.read_integer<std::uint32_t>();
    case 8:
        return reader.read_integer<std::uint64_t>();
    default:
        throw std::logic_error{"enum storage has an unsupported underlying width"};
    }
}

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

template <typename Consume> void read_buffer(const ScalarType &, WireTickReadContext &reader, Consume &&consume) {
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

template <typename Consume> void read_enum_value(const EnumScalarType &type, util::buffer_reader &reader,
                                                  Consume &&consume) {
    auto value = read_enum_value(type, read_enum_bits(reader, type.underlying_size()));
    std::invoke(std::forward<Consume>(consume), Scalar<ENUM>::from(value));
}

template <typename Consume> void read_wire_enum_value(const EnumScalarType &type, WireTickReadContext &reader,
                                                       Consume &&consume) {
    auto value = read_enum_value(type, read_wire_enum_bits(reader, type.underlying_size()));
    std::invoke(std::forward<Consume>(consume), Scalar<ENUM>::from(value));
}

} // namespace

template <> ScalarDispatch<ScalarBufferOperations> &ScalarDispatch<ScalarBufferOperations>::instance() noexcept {
    static auto dispatch = util::static_storage<ScalarDispatch<ScalarBufferOperations>>{};
    auto &result = dispatch.get();
    static const auto registered = [&] {
        auto enum_operations = ScalarBufferOperations{};
        enum_operations.set_write(&write_enum_value);
        enum_operations.set_project(&project_enum_value);
        enum_operations.set_read<ENUM>([](const ScalarType &type, auto &reader, auto consume) {
            read_enum_value(static_cast<const EnumScalarType &>(type), reader, consume);
        });
        enum_operations.set_discard([](const ScalarType &type, util::buffer_reader &reader) {
            discard_enum_value(reader, static_cast<const EnumScalarType &>(type).underlying_size());
        });
        enum_operations.set_wire_write(&write_wire_enum_value);
        enum_operations.set_wire_read<ENUM>([](const ScalarType &type, auto &reader, auto consume) {
            read_wire_enum_value(static_cast<const EnumScalarType &>(type), reader, consume);
        });
        const auto enum_registered = result.add<EnumScalarType>(std::move(enum_operations));

        auto int_operations = ScalarBufferOperations{};
        int_operations.set_wire_write<int>([](Scalar<int> value, WireTickWriteContext &writer, allocator &) {
            writer.write_scalar<int>(value.value());
        });
        int_operations.set_wire_read<int>([](const ScalarType &, auto &reader, auto consume) {
            const auto value = reader.template read_scalar<int>();
            consume(Scalar<int>::from(value));
        });
        const auto int_registered = result.add(cpp_scalar_type<int>(), std::move(int_operations));

        auto float_operations = ScalarBufferOperations{};
        float_operations.set_wire_write<float>([](Scalar<float> value, WireTickWriteContext &writer, allocator &) {
            writer.write_scalar<float>(value.value());
        });
        float_operations.set_wire_read<float>([](const ScalarType &, auto &reader, auto consume) {
            const auto value = reader.template read_scalar<float>();
            consume(Scalar<float>::from(value));
        });
        const auto float_registered = result.add(cpp_scalar_type<float>(), std::move(float_operations));

        auto operations = ScalarBufferOperations{};
        operations.set_wire_write<buffer>(&write_buffer);
        operations.set_wire_read<buffer>([](const ScalarType &type, auto &reader, auto consume) {
            read_buffer(type, reader, consume);
        });
        const auto buffer_registered = result.add(cpp_scalar_type<buffer>(), std::move(operations));
        return enum_registered && int_registered && float_registered && buffer_registered;
    }();
    (void)registered;
    return result;
}

} // namespace hg
