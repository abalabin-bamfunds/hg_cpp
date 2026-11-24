#pragma once

#include <hg/allocator.hpp>
#include <hg/scalar/buffer_operations.hpp>
#include <hg/scalar/bytes_builder.hpp>
#include <hg/scalar/details/portable_buffer_codec.hpp>
#include <hg/scalar/details/portable_integer.hpp>
#include <hg/scalar/details/value_storage.hpp>
#include <hg/scalar/list/scalar.hpp>
#include <hg/scalar/string_builder.hpp>
#include <hg/scalar/value.hpp>
#include <hg/queue_mode.hpp>
#include <hg/time_series/dispatch.hpp>
#include <hg/time_series/queue_operations.hpp>
#include <hg/time_series/tick_operations.hpp>
#include <hg/time_series/tick_record.hpp>
#include <hg/time_series/time_series_runtime_type.hpp>
#include <hg/time_series/time_series_type.hpp>
#include <hg/type/scalar_type.hpp>
#include <hg/util/buffer.hpp>
#include <hg/util/hash_set.hpp>

#include <algorithm>
#include <bit>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace hg {

namespace details {
template <typename T> struct WireScalarEncoding;
struct WireTickEncoding;

struct SymbolIdHash {
    std::size_t operator()(symbol value) const noexcept { return value.id(); }
};
}

struct SymbolResolver {
    void *context{};
    symbol (*resolve)(void *, std::uint32_t){};

    symbol operator()(std::uint32_t id) const { return resolve(context, id); }
};

class WireTickWriteContext {
  public:
    WireTickWriteContext(ScalarBufferWriteContext &writer, allocator &memory,
                         util::hash_set<symbol, details::SymbolIdHash> &symbols) noexcept
        : writer{writer}, memory{memory}, symbols_{&symbols} {}

    void write_bytes(std::span<const std::byte> bytes) { writer.write_bytes(bytes); }

    template <std::unsigned_integral T> void write_integer(T value) {
        details::write_little_endian(writer, value);
    }

    template <std::signed_integral T> void write_integer(T value) {
        using Unsigned = std::make_unsigned_t<T>;
        write_integer(std::bit_cast<Unsigned>(value));
    }

    template <typename T> void write_scalar(typename scalar_storage_traits<T>::value_type value) {
        details::WireScalarEncoding<T>::write(std::forward<decltype(value)>(value), *this);
    }

    template <typename T> void write_scalar(Scalar<T> value);

    void write_symbol(symbol value) {
        if (value.has_value()) {
            (void)symbols_->insert(value, memory.memory_resource());
        }
        write_integer(value.id());
    }

    void write_scalar(Scalar<> value, const ScalarType &type) { details::write_portable_scalar(value, type, *this); }

    ScalarBufferWriteContext &writer;
    allocator &memory;

  private:
    util::hash_set<symbol, details::SymbolIdHash> *symbols_;
};

class WireTickReadContext {
  public:
    allocator &memory;

    WireTickReadContext(Scalar<List<buffer>> buffers, allocator &memory, SymbolResolver symbols)
        : memory{memory}, buffers_{buffers}, symbols_{symbols}, reader_{buffer{}} {
        if (symbols_.resolve == nullptr) {
            throw std::invalid_argument{"portable symbol resolution requires a mapping callback"};
        }
    }

    static constexpr bool consuming() noexcept { return false; }

    void next_field() {
        if (!reader_.readable().empty()) {
            return;
        }

        while (next_buffer_ < buffers_.size()) {
            const auto next = util::buffer_reader{buffers_[next_buffer_++].value()};
            reader_.resume_from(next);
            if (!reader_.readable().empty()) {
                return;
            }
        }
        throw std::out_of_range{"portable time series tick has insufficient bytes"};
    }

    void read_bytes(std::span<std::byte> bytes) { reader_.read_bytes(bytes); }

    void require_bytes(std::size_t size, const char *message) {
        auto probe = reader_.fork();
        try {
            probe.consume(size);
        } catch (const std::out_of_range &) {
            throw std::invalid_argument{message};
        }
    }

    template <std::unsigned_integral T> T read_integer() { return details::read_little_endian<T>(reader_); }

    template <std::signed_integral T> T read_integer() {
        using Unsigned = std::make_unsigned_t<T>;
        return std::bit_cast<T>(read_integer<Unsigned>());
    }

    template <typename T>
        requires(!std::is_reference_v<typename scalar_storage_traits<T>::value_type> &&
                 !details::scalar_uses_shared_handle<T> && !details::scalar_storage_has_borrow_value<T> &&
                 std::copy_constructible<std::remove_cvref_t<typename scalar_storage_traits<T>::value_type>>)
    std::remove_cvref_t<typename scalar_storage_traits<T>::value_type> read_scalar() {
        return details::WireScalarEncoding<T>::read(*this);
    }

    template <typename T, typename Function> void visit_scalar(Function &&function) {
        if constexpr (requires { details::WireScalarEncoding<T>::visit(*this, function); }) {
            details::WireScalarEncoding<T>::visit(*this, std::forward<Function>(function));
        } else {
            auto value = details::WireScalarEncoding<T>::read(*this);
            std::invoke(std::forward<Function>(function), Scalar<T>::from(value),
                        static_cast<ScalarValue<T> *>(nullptr));
        }
    }

    template <typename Function> void visit_scalar(const ScalarType &type, Function &&function) {
        type.visit(
            [&](const BuiltinScalarType *builtin) {
                builtin->visit_builtin_type([&]<typename T>() {
                    visit_scalar<T>(std::forward<Function>(function));
                });
            },
            [&](const ScalarType *) {
                auto owned = details::read_portable_scalar(*this, type);
                std::invoke(function, owned.view(), std::addressof(owned));
            },
            ddv::noop);
    }

    util::buffer_reader &reader() noexcept { return reader_; }

    symbol resolve_symbol(std::uint32_t id) const {
        if (id == std::numeric_limits<std::uint32_t>::max()) {
            return symbol{};
        }
        return symbols_(id);
    }

    bool has_remaining() {
        if (!reader_.readable().empty()) {
            return true;
        }
        for (auto index = next_buffer_; index < buffers_.size(); ++index) {
            auto reader = util::buffer_reader{buffers_[index].value()};
            if (!reader.readable().empty()) {
                return true;
            }
        }
        return false;
    }

  private:
    Scalar<List<buffer>> buffers_;
    SymbolResolver symbols_;
    util::buffer_reader reader_;
    std::size_t next_buffer_{};
};

namespace details {

template <typename T> struct WireScalarEncoding {
    static constexpr std::size_t minimum_size = 0;
    using Value = typename scalar_storage_traits<T>::value_type;

    static void write(Value value, WireTickWriteContext &writer)
        requires(!std::same_as<Value, Scalar<T>>)
    {
        auto owned = ScalarValue<T>{std::forward<Value>(value), writer.memory};
        write_portable_scalar(Scalar<>::from(owned), cpp_scalar_type<T>(), writer);
    }

    static void write(Scalar<T> value, WireTickWriteContext &writer) {
        if constexpr (details::generic_scalar<T>) {
            write_portable_scalar(Scalar<>::from(value), value.type(), writer);
        } else {
            write_portable_scalar(Scalar<>::from(value), cpp_scalar_type<T>(), writer);
        }
    }

    static Value read(WireTickReadContext &reader) {
        auto owned = read_portable_scalar(reader, cpp_scalar_type<T>());
        const auto scalar = scalar_cast<T>(owned.view());
        return scalar.value();
    }

    template <typename Function>
    static void visit(WireTickReadContext &reader, Function &&function) {
        auto owned = read_portable_scalar(reader, cpp_scalar_type<T>());
        const auto scalar = scalar_cast<T>(owned.view());
        std::invoke(std::forward<Function>(function), scalar, std::addressof(owned));
    }

};

template <std::unsigned_integral T> struct WireScalarEncoding<T> {
    static constexpr std::size_t minimum_size = sizeof(T);
    using Value = typename scalar_storage_traits<T>::value_type;

    static void write(Value value, WireTickWriteContext &writer) {
        writer.write_integer(value);
    }
    static Value read(WireTickReadContext &reader) { return reader.template read_integer<T>(); }
};

template <std::signed_integral T> struct WireScalarEncoding<T> {
    static constexpr std::size_t minimum_size = sizeof(T);
    using Value = typename scalar_storage_traits<T>::value_type;

    static void write(Value value, WireTickWriteContext &writer) {
        using Unsigned = std::make_unsigned_t<T>;
        writer.write_integer(std::bit_cast<Unsigned>(value));
    }
    static Value read(WireTickReadContext &reader) {
        using Unsigned = std::make_unsigned_t<T>;
        return std::bit_cast<T>(reader.template read_integer<Unsigned>());
    }
};

template <> struct WireScalarEncoding<byte> {
    static constexpr std::size_t minimum_size = 1;
    static void write(byte value, WireTickWriteContext &writer) {
        writer.write_integer(std::to_integer<std::uint8_t>(value));
    }
    static byte read(WireTickReadContext &reader) {
        return static_cast<byte>(reader.template read_integer<std::uint8_t>());
    }
};

template <> struct WireScalarEncoding<bool> {
    static constexpr std::size_t minimum_size = 1;
    static void write(bool value, WireTickWriteContext &writer) {
        writer.write_integer(static_cast<std::uint8_t>(value));
    }
    static bool read(WireTickReadContext &reader) {
        const auto value = reader.template read_integer<std::uint8_t>();
        if (value > 1) {
            throw std::invalid_argument{"portable Boolean value must be zero or one"};
        }
        return value != 0;
    }
};

template <> struct WireScalarEncoding<float> {
    static constexpr std::size_t minimum_size = sizeof(std::uint32_t);
    static void write(float value, WireTickWriteContext &writer) {
        static_assert(sizeof(float) == sizeof(std::uint32_t));
        writer.write_integer(std::bit_cast<std::uint32_t>(value));
    }
    static float read(WireTickReadContext &reader) {
        static_assert(sizeof(float) == sizeof(std::uint32_t));
        return std::bit_cast<float>(reader.template read_integer<std::uint32_t>());
    }
};

template <> struct WireScalarEncoding<double> {
    static constexpr std::size_t minimum_size = sizeof(std::uint64_t);
    static void write(double value, WireTickWriteContext &writer) {
        static_assert(std::numeric_limits<double>::is_iec559 && sizeof(double) == sizeof(std::uint64_t));
        writer.write_integer(std::bit_cast<std::uint64_t>(value));
    }
    static double read(WireTickReadContext &reader) {
        static_assert(std::numeric_limits<double>::is_iec559 && sizeof(double) == sizeof(std::uint64_t));
        return std::bit_cast<double>(reader.template read_integer<std::uint64_t>());
    }
};

template <> struct WireScalarEncoding<date_time_t> {
    static constexpr std::size_t minimum_size = sizeof(std::uint64_t);
    static void write(date_time_t value, WireTickWriteContext &writer) {
        writer.write_integer(std::bit_cast<std::uint64_t>(value.time_since_epoch().count()));
    }
    static date_time_t read(WireTickReadContext &reader) {
        return date_time_t{std::chrono::microseconds{
            std::bit_cast<std::int64_t>(reader.template read_integer<std::uint64_t>())}};
    }
};

template <> struct WireScalarEncoding<date_t> {
    static constexpr std::size_t minimum_size = sizeof(std::uint64_t);
    static void write(date_t value, WireTickWriteContext &writer) {
        const auto days = value.time_since_epoch().count();
        if (!std::in_range<std::int64_t>(days)) {
            throw std::overflow_error{"date_t day count is outside the portable wire range"};
        }
        writer.write_integer(std::bit_cast<std::uint64_t>(static_cast<std::int64_t>(days)));
    }
    static date_t read(WireTickReadContext &reader) {
        const auto days = std::bit_cast<std::int64_t>(reader.template read_integer<std::uint64_t>());
        if (!std::in_range<std::chrono::days::rep>(days)) {
            throw std::invalid_argument{"date_t day count is outside the local date range"};
        }
        return date_t{std::chrono::days{static_cast<std::chrono::days::rep>(days)}};
    }
};

template <> struct WireScalarEncoding<timedelta_t> {
    static constexpr std::size_t minimum_size = sizeof(std::uint64_t);
    static void write(timedelta_t value, WireTickWriteContext &writer) {
        writer.write_integer(std::bit_cast<std::uint64_t>(value.count()));
    }
    static timedelta_t read(WireTickReadContext &reader) {
        return timedelta_t{std::bit_cast<std::int64_t>(reader.template read_integer<std::uint64_t>())};
    }
};

template <> struct WireScalarEncoding<int> {
    static constexpr std::size_t minimum_size = sizeof(std::uint32_t);

    static void write(int value, WireTickWriteContext &writer) {
        static_assert(sizeof(int) == sizeof(std::int32_t));
        writer.write_integer(std::bit_cast<std::uint32_t>(static_cast<std::int32_t>(value)));
    }

    static int read(WireTickReadContext &reader) {
        static_assert(sizeof(int) == sizeof(std::int32_t));
        const auto value = std::bit_cast<std::int32_t>(reader.template read_integer<std::uint32_t>());
        return static_cast<int>(value);
    }
};

template <> struct WireScalarEncoding<string> {
    static constexpr std::size_t minimum_size = sizeof(std::uint32_t);
    using Value = typename scalar_storage_traits<string>::value_type;

    static void write(Value value, WireTickWriteContext &writer) {
        if (value.size() > std::numeric_limits<std::uint32_t>::max()) {
            throw std::length_error{"portable text exceeds the 32-bit wire limit"};
        }
        writer.write_integer(static_cast<std::uint32_t>(value.size()));
        writer.write_bytes(std::as_bytes(std::span{value.data(), value.size()}));
    }

    template <typename Function>
    static void visit(WireTickReadContext &context, Function &&function) {
        const auto size = context.template read_integer<std::uint32_t>();
        auto &reader = context.reader();
        auto probe = reader.fork();
        try {
            probe.consume(size);
        } catch (const std::out_of_range &) {
            throw std::invalid_argument{"portable text exceeds the remaining payload"};
        }
        auto builder = StringBuilder{context.memory, size};
        auto remaining = static_cast<std::size_t>(size);
        while (remaining != 0) {
            const auto bytes = reader.readable();
            const auto count = std::min(remaining, bytes.size());
            builder.append(std::string_view{reinterpret_cast<const char *>(bytes.data()), count});
            reader.consume(count);
            remaining -= count;
        }
        auto owned = std::move(builder).finish();
        std::invoke(std::forward<Function>(function), owned.view(), std::addressof(owned));
    }

};

template <> struct WireScalarEncoding<bytes> {
    static constexpr std::size_t minimum_size = sizeof(std::uint32_t);
    using Value = typename scalar_storage_traits<bytes>::value_type;

    static void write(Value value, WireTickWriteContext &writer) {
        if (value.size() > std::numeric_limits<std::uint32_t>::max()) {
            throw std::length_error{"portable byte sequence exceeds the 32-bit wire limit"};
        }
        writer.write_integer(static_cast<std::uint32_t>(value.size()));
        writer.write_bytes(std::as_bytes(value));
    }

    template <typename Function>
    static void visit(WireTickReadContext &context, Function &&function) {
        const auto size = context.template read_integer<std::uint32_t>();
        auto &reader = context.reader();
        auto probe = reader.fork();
        try {
            probe.consume(size);
        } catch (const std::out_of_range &) {
            throw std::invalid_argument{"portable byte sequence exceeds the remaining payload"};
        }
        auto builder = BytesBuilder{context.memory, size};
        auto remaining = static_cast<std::size_t>(size);
        while (remaining != 0) {
            auto tail = builder.writable_tail();
            const auto count = std::min(remaining, tail.size());
            reader.read_bytes(tail.first(count));
            builder.commit(count);
            remaining -= count;
        }
        auto owned = std::move(builder).finish();
        std::invoke(std::forward<Function>(function), owned.view(), std::addressof(owned));
    }

};

template <> struct WireScalarEncoding<symbol> {
    static constexpr std::size_t minimum_size = sizeof(std::uint32_t);
    using Value = typename scalar_storage_traits<symbol>::value_type;

    static void write(Value value, WireTickWriteContext &writer) {
        writer.write_symbol(value);
    }

    static symbol read(WireTickReadContext &reader) {
        return reader.resolve_symbol(reader.template read_integer<std::uint32_t>());
    }
};

} // namespace details

namespace details {

struct WireTickEncoding {
    using WriteContext = WireTickWriteContext;
    using ReadContext = WireTickReadContext;

    template <std::integral Integer>
        requires(!std::same_as<Integer, bool>)
    static void write_integer(WireTickWriteContext &writer, Integer value) {
        writer.write_integer(value);
    }

    static void write_header(WireTickWriteContext &writer, const TickHeader &header) { header.write(writer.writer); }

    static util::buffer_reader &reader(WireTickReadContext &context) { return context.reader(); }

    static TickHeader read_header(WireTickReadContext &context) {
        context.next_field();
        return TickHeader::read(context.reader());
    }

    template <std::integral Integer>
        requires(!std::same_as<Integer, bool>)
    static Integer read_integer(WireTickReadContext &reader) {
        reader.next_field();
        return reader.template read_integer<Integer>();
    }

    template <typename T>
        requires(!std::same_as<T, SCALAR>)
    static void write_scalar(WireTickWriteContext &writer, const Scalar<T> &value) {
        if constexpr (requires { WireScalarEncoding<T>::write(value, writer); }) {
            WireScalarEncoding<T>::write(value, writer);
        } else {
            WireScalarEncoding<T>::write(value.value(), writer);
        }
    }

    static void write_scalar(WireTickWriteContext &writer, const Scalar<SCALAR> &value) {
        const auto &type = value.type();
        if (const auto *builtin = type_cast<BuiltinScalarType>(&type)) {
            builtin->visit_builtin_type([&]<typename T>() {
                write_scalar<T>(writer, scalar_cast<T>(value));
            });
            return;
        }

        writer.write_scalar(Scalar<>::from(value), type);
    }

    static void write_scalar(WireTickWriteContext &writer, const Scalar<> &value) {
        writer.write_scalar(Scalar<>::from(value), value.type());
    }

    static void write_scalar(WireTickWriteContext &writer, const Scalar<SCALAR> &value, const ScalarType &type) {
        if (const auto *builtin = type_cast<BuiltinScalarType>(&type)) {
            builtin->visit_builtin_type([&]<typename T>() {
                write_scalar<T>(writer, scalar_cast<T>(value));
            });
            return;
        }

        writer.write_scalar(Scalar<>::from(value), type);
    }

    static void write_scalar(WireTickWriteContext &writer, const Scalar<> &value, const ScalarType &type) {
        writer.write_scalar(Scalar<>::from(value), type);
    }

    template <typename Input>
    static void write_time_series(const Input &input, WireTickWriteContext &writer,
                                  allocator &memory,
                                  const TimeSeriesDispatch<TimeSeriesTickOperations> &dispatch) {
        if (const auto *runtime_operations = dispatch.find_exact(input.runtime_type());
            runtime_operations != nullptr && runtime_operations->has_wire_write()) {
            runtime_operations->write_wire(input, writer, memory);
            return;
        }
        const auto *type_operations = dispatch.find_exact(input.runtime_type().type());
        if (type_operations != nullptr && type_operations->has_wire_write()) {
            type_operations->write_wire(input, writer, memory);
            return;
        }
        throw std::invalid_argument{"no tick write operation is registered for this time series type"};
    }

    static bool visit_scalar(WireTickReadContext &reader, const ScalarType &type,
                             auto &&function, std::exception_ptr *) {
        reader.next_field();
        reader.visit_scalar(type, std::forward<decltype(function)>(function));
        return true;
    }

    static void discard_child(util::buffer_reader &, const TimeSeriesDispatch<TimeSeriesTickOperations> &, QueueMode,
                              const TimeSeriesDispatch<TimeSeriesQueueOperations> *, const TimeSeriesType &,
                              TickHeader) noexcept {}

    static void discard_scalar(util::buffer_reader &, const TimeSeriesDispatch<TimeSeriesTickOperations> &, QueueMode,
                               const TimeSeriesDispatch<TimeSeriesQueueOperations> *, const ScalarType &) noexcept {}

    static bool replay_time_series(WireTickReadContext &reader,
                                   const TimeSeriesDispatch<TimeSeriesTickOperations> &dispatch,
                                   const TimeSeriesRuntimeType &runtime_type, OutputState &state) {
        const auto *operations = dispatch.find_exact(runtime_type);
        if (operations != nullptr && operations->has_wire_replay()) {
            reader.next_field();
            operations->replay_wire(reader, state);
            return true;
        }
        const auto *type_operations = dispatch.find_exact(runtime_type.type());
        if (type_operations != nullptr && type_operations->has_wire_replay()) {
            reader.next_field();
            type_operations->replay_wire(reader, state);
            return true;
        }
        return false;
    }

    static void rollback(util::buffer_writer &writer, const TimeSeriesType &,
                         const TimeSeriesDispatch<TimeSeriesTickOperations> &) noexcept {
        writer.rollback();
    }
};

} // namespace details

template <typename T> void WireTickWriteContext::write_scalar(Scalar<T> value) {
    details::WireTickEncoding::write_scalar(*this, value);
}

} // namespace hg
