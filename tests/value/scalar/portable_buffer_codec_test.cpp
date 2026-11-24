#include "test_scalar_provider.hpp"

#include <hg/scalar/buffer.hpp>
#include <hg/scalar/buffer_operations.hpp>
#include <hg/scalar/details/portable_buffer_codec.hpp>
#include <hg/scalar/details/portable_integer.hpp>
#include <hg/scalar/list/scalar_type.hpp>
#include <hg/scalar/opaque.hpp>
#include <hg/scalar/tuple/scalar.hpp>
#include <hg/time_series/tick_codec.hpp>
#include <hg/util/buffer.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

using namespace hg;

namespace {

struct RuntimeValue {
    std::uint32_t number;
};

struct SemanticValue {
    std::uint32_t number;
};

using RuntimeScalar = Opaque<RuntimeValue>;
using SemanticScalar = Opaque<SemanticValue>;

struct ProviderCounts {
    int runtime_writes{};
    int runtime_reads{};
    int semantic_writes{};
    int semantic_reads{};
    int native_writes{};
    int native_reads{};
    int provider_view_writes{};
};

ProviderCounts &provider_counts() {
    static auto counts = ProviderCounts{};
    return counts;
}

template <typename ScalarType, typename Value>
void read_provider(WireTickReadContext &reader, std::uint8_t marker, auto consume, int &reads) {
    ++reads;
    if (reader.read_integer<std::uint8_t>() != marker) {
        throw std::invalid_argument{"portable provider marker does not match"};
    }
    const auto number = reader.read_integer<std::uint32_t>();
    const auto value = ScalarValue<ScalarType>{Value{number}};
    consume(value.view());
}

bool register_provider_operations() {
    static const auto registered = [] {
        auto &dispatch = ScalarDispatch<ScalarBufferOperations>::instance();

        auto runtime = ScalarBufferOperations{};
        runtime.set_wire_write<RuntimeScalar>([](Scalar<RuntimeScalar> value, auto &writer, allocator &) {
            ++provider_counts().runtime_writes;
            writer.write_integer(std::uint8_t{0xa1});
            writer.write_integer(value.value().number);
        });
        runtime.set_wire_read<RuntimeScalar>([](auto &reader, auto consume) {
            read_provider<RuntimeScalar, RuntimeValue>(reader, 0xa1, consume, provider_counts().runtime_reads);
        });
        runtime.set_write<RuntimeScalar>([](Scalar<RuntimeScalar> value, auto &writer, allocator &) {
            ++provider_counts().native_writes;
            writer.write(std::uint8_t{0xc1});
            writer.write(value.value().number);
        });
        runtime.set_read<RuntimeScalar>([](auto &reader, auto consume) {
            ++provider_counts().native_reads;
            if (reader.template read<std::uint8_t>() != 0xc1) {
                throw std::invalid_argument{"native provider marker does not match"};
            }
            auto value = ScalarValue<RuntimeScalar>{RuntimeValue{reader.template read<std::uint32_t>()}};
            consume(value.view());
        });

        auto semantic = ScalarBufferOperations{};
        semantic.set_wire_write<RuntimeScalar>([](Scalar<RuntimeScalar> value, auto &writer, allocator &) {
            ++provider_counts().semantic_writes;
            writer.write_integer(std::uint8_t{0xa2});
            writer.write_integer(value.value().number);
        });
        semantic.set_wire_read<RuntimeScalar>([](auto &reader, auto consume) {
            read_provider<RuntimeScalar, RuntimeValue>(reader, 0xa2, consume, provider_counts().semantic_reads);
        });

        auto semantic_scalar = ScalarBufferOperations{};
        semantic_scalar.set_wire_write<SemanticScalar>([](Scalar<SemanticScalar> value, auto &writer, allocator &) {
            ++provider_counts().semantic_writes;
            writer.write_integer(std::uint8_t{0xb1});
            writer.write_integer(value.value().number);
        });
        semantic_scalar.set_wire_read<SemanticScalar>([](auto &reader, auto consume) {
            read_provider<SemanticScalar, SemanticValue>(reader, 0xb1, consume, provider_counts().semantic_reads);
        });

        auto provider_runtime = ScalarBufferOperations{};
        provider_runtime.set_wire_write<test_scalar_provider::value>(
            [](Scalar<test_scalar_provider::value> value, WireTickWriteContext &writer, allocator &) {
                ++provider_counts().provider_view_writes;
                writer.write_integer(std::uint8_t{0xd1});
                writer.write_integer(value.value().get());
            });

        return dispatch.add(cpp_scalar_type<RuntimeScalar>(), std::move(semantic)) &&
               dispatch.add(cpp_scalar_type<SemanticScalar>(), std::move(semantic_scalar)) &&
               dispatch.add(cpp_scalar_runtime_type<RuntimeScalar>(), std::move(runtime)) &&
               dispatch.add(test_scalar_provider::immutable_snapshot_runtime_type(), std::move(provider_runtime));
    }();
    return registered;
}

template <typename T> util::buffer encode_scalar(Scalar<T> value) {
    auto encoded = util::buffer::chain(2);
    auto writer = util::buffer_writer{encoded};
    auto buffer_context = ScalarBufferWriteContext{writer};
    auto memory = allocator{};
    auto context = WireTickWriteContext{buffer_context, memory};
    context.write_scalar(value);
    writer.commit();
    return encoded;
}

template <typename T> util::buffer encode_scalar_via_policy(Scalar<T> value) {
    auto encoded = util::buffer::chain(2);
    auto writer = util::buffer_writer{encoded};
    auto buffer_context = ScalarBufferWriteContext{writer};
    auto memory = allocator{};
    details::WireTickEncoding::write_scalar(buffer_context, memory, value);
    writer.commit();
    return encoded;
}

ScalarValue<> decode_scalar(const util::buffer &encoded, const ScalarType &type) {
    auto reader = util::buffer_reader{encoded};
    auto memory = allocator{};
    auto context = WireTickReadContext{reader, memory};
    return details::read_portable_scalar(context, type);
}

std::vector<std::byte> read_bytes(const util::buffer &encoded) {
    auto reader = util::buffer_reader{encoded};
    auto result = std::vector<std::byte>{};
    for (;;) {
        const auto bytes = reader.readable();
        if (bytes.empty()) {
            break;
        }
        result.insert(result.end(), bytes.begin(), bytes.end());
        reader.consume(bytes.size());
    }
    return result;
}

} // namespace

TEST_CASE("portable scalar integers use little-endian bytes across buffer blocks",
          "[feature:scalar-storage][scalar:i64]") {
    const auto value = ScalarValue<i64>{0x0102030405060708};
    const auto encoded = encode_scalar(value.view());
    const auto expected = std::array{std::byte{0x08}, std::byte{0x07}, std::byte{0x06}, std::byte{0x05},
                                     std::byte{0x04}, std::byte{0x03}, std::byte{0x02}, std::byte{0x01}};

    CHECK(read_bytes(encoded) == std::vector<std::byte>(expected.begin(), expected.end()));
    const auto decoded = decode_scalar(encoded, int64_type());
    CHECK(scalar_cast<i64>(decoded.view()).value() == value.view().value());
}

TEST_CASE("portable buffer scalars retain their bytes across chained blocks",
          "[feature:scalar-storage]") {
    const auto payload = std::array{std::byte{0x00}, std::byte{0x7f}, std::byte{0xff}, std::byte{0x31}};
    auto buffer = util::buffer::chain(2);
    auto writer = util::buffer_writer{buffer};
    writer.write_bytes(payload);
    writer.commit();
    const auto source = ScalarValue<hg::buffer>{buffer};
    const auto encoded = encode_scalar(source.view());
    const auto decoded = decode_scalar(encoded, cpp_scalar_type<hg::buffer>());
    const auto value = scalar_cast<hg::buffer>(decoded.view()).value();

    CHECK(read_bytes(value) == std::vector<std::byte>(payload.begin(), payload.end()));
}

TEST_CASE("portable empty buffer scalars round trip without allocating storage", "[feature:scalar-storage]") {
    const auto source = ScalarValue<hg::buffer>{util::buffer{}};
    const auto encoded = encode_scalar(source.view());
    const auto decoded = decode_scalar(encoded, cpp_scalar_type<hg::buffer>());
    const auto value = scalar_cast<hg::buffer>(decoded.view()).value();

    CHECK(read_bytes(encoded) == std::vector<std::byte>(sizeof(std::uint32_t)));
    CHECK(value.empty());
    CHECK(read_bytes(value).empty());
}

TEST_CASE("native scalar visits retain and transfer owned values across chained blocks",
          "[feature:scalar-storage][scalar:string][storage:variable]") {
    constexpr auto prefix = std::array{std::byte{0x11}, std::byte{0x22}, std::byte{0x33}};
    const auto source = ScalarValue<string>{"native value in a later block"};

    auto buffer = util::buffer::chain(2);
    {
        auto writer = util::buffer_writer{buffer};
        auto context = ScalarBufferWriteContext{writer};
        context.write_bytes(prefix);
        context.write(ScalarValue<>{source.view()});
        writer.commit();
    }

    auto borrow_reader = util::buffer_reader{buffer};
    borrow_reader.consume(prefix.size());
    auto borrowed_text = std::string{};
    auto borrow_context = NativeTickReadContext{borrow_reader, false};
    borrow_context.visit_scalar<string>([&](Scalar<string> value, auto *) { borrowed_text = value.value(); });
    CHECK(borrowed_text == source.view().value());

    auto consume_reader = util::buffer_reader{buffer};
    consume_reader.consume(prefix.size());
    auto consumed_value = std::optional<ScalarValue<>>{};
    auto consume_context = NativeTickReadContext{consume_reader, true};
    consume_context.visit_scalar<string>([&](Scalar<string> value, auto *owned) {
        REQUIRE(owned != nullptr);
        CHECK(value.value() == source.view().value());
        consumed_value.emplace(std::move(*owned));
    });
    REQUIRE(consumed_value.has_value());
    CHECK(scalar_cast<string>(consumed_value->view()).value() == source.view().value());
}

TEST_CASE("portable symbols preserve null and empty values",
          "[feature:scalar-storage][scalar:symbol]") {
    const auto null_symbol = ScalarValue<symbol>{symbol{}};
    const auto empty_symbol = ScalarValue<symbol>{symbol{""}};
    const auto encoded_null = encode_scalar(null_symbol.view());
    const auto encoded_empty = encode_scalar(empty_symbol.view());

    CHECK(read_bytes(encoded_null) == std::vector<std::byte>{std::byte{0}});
    CHECK(read_bytes(encoded_empty) ==
          std::vector<std::byte>{std::byte{1}, std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0}});
    const auto decoded_null = decode_scalar(encoded_null, symbol_type());
    const auto decoded_empty_value = decode_scalar(encoded_empty, symbol_type());
    CHECK_FALSE(scalar_cast<symbol>(decoded_null.view()).value().has_value());
    const auto decoded_empty = scalar_cast<symbol>(decoded_empty_value.view()).value();
    CHECK(decoded_empty.has_value());
    CHECK(decoded_empty.text().empty());
}

TEST_CASE("portable scalar composites recursively encode nested tuple and list values",
          "[feature:scalar-storage][scalar:tuple][scalar:list][scalar:symbol]") {
    using Item = Tuple<i64, symbol>;
    using Value = List<Item>;
    const auto source = ScalarValue<Value>{std::array{std::pair{i64{7}, symbol{"alpha"}},
                                                      std::pair{i64{9}, symbol{"beta"}}}};
    const auto context_encoded = encode_scalar(source.view());
    const auto policy_encoded = encode_scalar_via_policy(source.view());
    CHECK(read_bytes(context_encoded) == read_bytes(policy_encoded));
    const auto decoded = decode_scalar(context_encoded, source.view().type());
    const auto values = scalar_cast<Value>(decoded.view());

    REQUIRE(values.size() == 2);
    CHECK(values[0].get<0>().value() == 7);
    CHECK(values[0].get<1>().value() == symbol{"alpha"});
    CHECK(values[1].get<0>().value() == 9);
    CHECK(values[1].get<1>().value() == symbol{"beta"});
}

TEST_CASE("portable scalar codecs use exact-runtime handlers before semantic handlers",
          "[feature:scalar-storage][scalar:generic][declaration:runtime]") {
    REQUIRE(register_provider_operations());
    provider_counts() = {};

    using Nested = Tuple<RuntimeScalar, SemanticScalar>;
    const auto source = ScalarValue<Nested>{std::tuple{RuntimeValue{42}, SemanticValue{84}}};
    const auto decoded = decode_scalar(encode_scalar(source.view()), source.view().type());
    const auto result = scalar_cast<Nested>(decoded.view());

    CHECK(result.get<0>().value().number == 42);
    CHECK(result.get<1>().value().number == 84);
    CHECK(provider_counts().runtime_writes == 1);
    CHECK(provider_counts().runtime_reads == 1);
    CHECK(provider_counts().semantic_writes == 1);
    CHECK(provider_counts().semantic_reads == 1);
}

TEST_CASE("wire typed extension views preserve their runtime representation",
          "[feature:scalar-storage][scalar:generic][declaration:runtime]") {
    REQUIRE(register_provider_operations());
    provider_counts() = {};

    using ProviderValue = test_scalar_provider::value;
    const auto storage = test_scalar_provider::immutable_snapshot_storage{.number = 57};
    const auto source = Scalar<ProviderValue>::from(test_scalar_provider::immutable_snapshot_runtime_type(), &storage);
    auto encoded = util::buffer::chain(2);
    auto writer = util::buffer_writer{encoded};
    auto buffer_context = ScalarBufferWriteContext{writer};
    auto memory = allocator{};
    auto context = WireTickWriteContext{buffer_context, memory};
    context.write_scalar(source);
    writer.commit();

    auto reader = util::buffer_reader{encoded};
    auto read_context = WireTickReadContext{reader, memory};
    CHECK(read_context.read_integer<std::uint8_t>() == 0xd1);
    CHECK(read_context.read_integer<int>() == 57);
    CHECK(reader.readable().empty());
    CHECK(provider_counts().provider_view_writes == 1);
}

TEST_CASE("wire raw extension values use registered wire handlers",
          "[feature:scalar-storage][scalar:generic][declaration:runtime]") {
    REQUIRE(register_provider_operations());
    provider_counts() = {};

    auto encoded = util::buffer::chain(2);
    auto writer = util::buffer_writer{encoded};
    auto buffer_context = ScalarBufferWriteContext{writer};
    auto memory = allocator{};
    auto context = WireTickWriteContext{buffer_context, memory};
    context.write_scalar<RuntimeScalar>(RuntimeValue{73});
    writer.commit();

    const auto decoded = decode_scalar(encoded, cpp_scalar_type<RuntimeScalar>());
    CHECK(scalar_cast<RuntimeScalar>(decoded.view()).value().number == 73);
    CHECK(provider_counts().runtime_writes == 1);
    CHECK(provider_counts().runtime_reads == 1);
    CHECK(provider_counts().semantic_writes == 0);
    CHECK(provider_counts().semantic_reads == 0);
}

TEST_CASE("native raw extension values use registered native handlers",
          "[feature:scalar-storage][scalar:generic][declaration:runtime]") {
    REQUIRE(register_provider_operations());
    provider_counts() = {};

    auto encoded = util::buffer::chain(2);
    auto writer = util::buffer_writer{encoded};
    auto buffer_context = ScalarBufferWriteContext{writer};
    auto memory = allocator{};
    auto context = NativeTickWriteContext{buffer_context, memory};
    context.write_scalar<RuntimeScalar>(RuntimeValue{91});
    writer.commit();

    auto reader = util::buffer_reader{encoded};
    auto read_context = NativeTickReadContext{reader, false};
    auto decoded_number = std::uint32_t{};
    read_context.visit_scalar<RuntimeScalar>([&](Scalar<RuntimeScalar> value, auto *) {
        decoded_number = value.value().number;
    });

    CHECK(decoded_number == 91);
    CHECK(reader.readable().empty());
    CHECK(provider_counts().native_writes == 1);
    CHECK(provider_counts().native_reads == 1);
}

TEST_CASE("portable scalar decoding rejects truncated and invalid payloads",
          "[feature:scalar-storage][scalar:i64]") {
    auto short_payload = util::buffer::chain(2);
    auto short_writer = util::buffer_writer{short_payload};
    const auto short_bytes = std::array{std::byte{0x01}, std::byte{0x02}, std::byte{0x03}};
    short_writer.write_bytes(short_bytes);
    short_writer.commit();
    CHECK_THROWS(decode_scalar(short_payload, int64_type()));

    auto invalid_bool = util::buffer::chain(1);
    auto bool_writer = util::buffer_writer{invalid_bool};
    const auto invalid_value = std::array{std::byte{0x02}};
    bool_writer.write_bytes(invalid_value);
    bool_writer.commit();
    CHECK_THROWS_AS(decode_scalar(invalid_bool, bool_type()), std::invalid_argument);

    auto truncated_text = util::buffer::chain(2);
    auto text_writer = util::buffer_writer{truncated_text};
    auto text_buffer_writer = ScalarBufferWriteContext{text_writer};
    details::write_little_endian(text_buffer_writer, std::uint32_t{4});
    text_writer.write_bytes(std::array{std::byte{0x78}});
    text_writer.commit();
    CHECK_THROWS_AS(decode_scalar(truncated_text, string_type()), std::invalid_argument);

    auto oversized_list = util::buffer::chain(2);
    auto list_writer = util::buffer_writer{oversized_list};
    auto list_buffer_writer = ScalarBufferWriteContext{list_writer};
    details::write_little_endian(list_buffer_writer, std::numeric_limits<std::uint32_t>::max());
    list_writer.commit();
    CHECK_THROWS_AS(decode_scalar(oversized_list, cpp_scalar_type<List<i64>>()), std::invalid_argument);
}
