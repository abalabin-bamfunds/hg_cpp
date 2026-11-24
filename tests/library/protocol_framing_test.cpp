#include <hg/protocol/framing.hpp>

#include <hg/scalar/buffer_operations.hpp>
#include <hg/scalar/details/portable_integer.hpp>
#include <hg/util/buffer.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {

using namespace hg;
using namespace hg::protocol;

buffer make_buffer(std::span<const std::byte> bytes) {
    auto storage = buffer::contiguous(bytes.size());
    auto result = storage;
    auto writer = util::buffer_writer{std::move(storage)};
    writer.write_bytes(bytes);
    writer.commit();
    return result;
}

buffer make_chain(std::span<const std::byte> bytes, std::size_t block_capacity) {
    auto storage = buffer::chain(block_capacity);
    auto result = storage;
    auto writer = util::buffer_writer{std::move(storage)};
    writer.write_bytes(bytes);
    writer.commit();
    return result;
}

std::vector<std::byte> read_all(buffer value) {
    auto reader = util::buffer_reader{std::move(value)};
    auto result = std::vector<std::byte>{};
    while (true) {
        const auto bytes = reader.readable();
        if (bytes.empty()) {
            break;
        }
        result.insert(result.end(), bytes.begin(), bytes.end());
        reader.consume(bytes.size());
    }
    return result;
}

std::vector<std::byte> read_all(Scalar<List<buffer>> buffers) {
    auto result = std::vector<std::byte>{};
    for (auto index = std::size_t{}; index < buffers.size(); ++index) {
        auto reader = util::buffer_reader{buffers[index].value()};
        while (true) {
            const auto bytes = reader.readable();
            if (bytes.empty()) break;
            result.insert(result.end(), bytes.begin(), bytes.end());
            reader.consume(bytes.size());
        }
    }
    return result;
}

buffer gather(Scalar<List<buffer>> buffers, std::size_t block_capacity) {
    auto storage = buffer::chain(block_capacity);
    auto result = storage;
    auto writer = util::buffer_writer{std::move(storage)};
    for (auto index = std::size_t{}; index < buffers.size(); ++index) {
        auto reader = util::buffer_reader{buffers[index].value()};
        while (true) {
            const auto bytes = reader.readable();
            if (bytes.empty()) {
                break;
            }
            writer.write_bytes(bytes);
            reader.consume(bytes.size());
        }
    }
    writer.commit();
    return result;
}

buffer gather_contiguous(Scalar<List<buffer>> buffers) {
    auto size = std::size_t{};
    for (auto index = std::size_t{}; index < buffers.size(); ++index) {
        const auto bytes = read_all(buffers[index].value());
        size += bytes.size();
    }

    auto storage = buffer::contiguous(size);
    auto result = storage;
    auto writer = util::buffer_writer{std::move(storage)};
    for (auto index = std::size_t{}; index < buffers.size(); ++index) {
        auto reader = util::buffer_reader{buffers[index].value()};
        while (true) {
            const auto bytes = reader.readable();
            if (bytes.empty()) {
                break;
            }
            writer.write_bytes(bytes);
            reader.consume(bytes.size());
        }
    }
    writer.commit();
    return result;
}

TEST_CASE("protocol symbol definitions carry an ID and remaining text",
          "[protocol][framing][coverage-exempt]") {
    const auto empty_text = encode_symbol_definition(17, "");
    const auto empty_decoded = std::get<SymbolDefinition>(decode(gather(empty_text.view(), 2)));
    CHECK(empty_decoded.id == 17);
    CHECK(empty_decoded.text.empty());

    const auto named = encode_symbol_definition(0x01020304, "topic");
    const auto encoded_name = named.view()[0].value();
    const auto segmented_name = ScalarValue<List<buffer>>{std::vector<buffer>{encoded_name.chunk(0, 2), buffer{},
                                                                               encoded_name.chunk(2, 5),
                                                                               encoded_name.chunk(5, 7), buffer{},
                                                                               encoded_name.chunk(7, 10)}};
    const auto segmented = std::get<SymbolDefinition>(decode(segmented_name.view()));
    CHECK(segmented.id == 0x01020304);
    CHECK(segmented.text == "topic");

    CHECK_THROWS_AS(encode_symbol_definition(null_symbol_id, ""), std::invalid_argument);
    const auto null_record = std::array{std::byte{0}, std::byte{0xff}, std::byte{0xff}, std::byte{0xff},
                                        std::byte{0xff}};
    CHECK_THROWS_AS(decode(make_buffer(null_record)), std::invalid_argument);

    CHECK(named.view().size() == 1);
    const auto encoded = read_all(gather_contiguous(named.view()));
    CHECK(encoded == std::vector<std::byte>{std::byte{0}, std::byte{4}, std::byte{3}, std::byte{2}, std::byte{1},
                                             std::byte{'t'}, std::byte{'o'}, std::byte{'p'}, std::byte{'i'},
                                             std::byte{'c'}});
}

TEST_CASE("data framing retains payload buffers and decodes the payload view without copying",
          "[protocol][framing][coverage-exempt]") {
    const auto payload_bytes = std::array{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}};
    auto payload = make_buffer(payload_bytes);
    const auto payload_start = payload.bytes().data();
    const auto payload_value = ScalarValue<List<buffer>>{std::array{payload}};
    const auto encoded = encode_data(-42, payload_value.view());

    const auto segments = encoded.view();
    REQUIRE(segments.size() == 2);
    CHECK(segments[1].value().bytes().data() == payload_start);
    CHECK(segments[1].value().bytes().size() == payload_bytes.size());

    const auto decoded = std::get<ClientData>(decode(segments));
    CHECK(decoded.client_id == -42);
    CHECK(decoded.payload.view().size() == 1);
    CHECK(decoded.payload.view()[0].value().bytes().data() == payload_start);
    CHECK(read_all(decoded.payload.view()) == std::vector<std::byte>{payload_bytes.begin(), payload_bytes.end()});
}

TEST_CASE("data decoding retains segmented payload handles after a segmented header",
          "[protocol][framing][coverage-exempt]") {
    const auto first_bytes = std::array{std::byte{0xa}, std::byte{0xb}};
    const auto second_bytes = std::array{std::byte{0xc}, std::byte{0xd}, std::byte{0xe}};
    auto first = make_buffer(first_bytes);
    auto second = make_buffer(second_bytes);
    const auto first_start = first.bytes().data();
    const auto second_start = second.bytes().data();
    const auto payload = ScalarValue<List<buffer>>{std::array{first, buffer{}, second}};
    const auto encoded = encode_data(19, payload.view());
    const auto header = encoded.view()[0].value();
    const auto message = ScalarValue<List<buffer>>{
        std::vector<buffer>{header.chunk(0, 4), header.chunk(4, 9), buffer{}, first, buffer{}, second}};

    const auto decoded = std::get<ClientData>(decode(message.view()));
    REQUIRE(decoded.client_id == 19);
    REQUIRE(decoded.payload.view().size() == 4);
    CHECK(decoded.payload.view()[0].value().empty());
    CHECK(decoded.payload.view()[1].value().bytes().data() == first_start);
    CHECK(decoded.payload.view()[2].value().empty());
    CHECK(decoded.payload.view()[3].value().bytes().data() == second_start);
    const auto expected = std::array{std::byte{0xa}, std::byte{0xb}, std::byte{0xc}, std::byte{0xd}, std::byte{0xe}};
    CHECK(read_all(decoded.payload.view()) == std::vector<std::byte>{expected.begin(), expected.end()});
}

TEST_CASE("decoded payload views retain their owner and stop at a sliced message boundary",
          "[protocol][framing][coverage-exempt]") {
    const auto payload_bytes = std::array{std::byte{0xa}, std::byte{0xb}, std::byte{0xc}};
    const auto decoded = [&] {
        const auto source = make_buffer(payload_bytes);
        const auto payload = ScalarValue<List<buffer>>{std::array{source}};
        const auto encoded = encode_data(19, payload.view());
        auto input = gather_contiguous(encoded.view());
        return std::get<ClientData>(decode(std::move(input)));
    }();
    CHECK(read_all(decoded.payload.view()) == std::vector<std::byte>{payload_bytes.begin(), payload_bytes.end()});

    auto complete_bytes = std::array{std::byte{1}, std::byte{1}, std::byte{0}, std::byte{0}, std::byte{0},
                                     std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0xa},
                                     std::byte{0xb}, std::byte{0xc}, std::byte{0xdd}, std::byte{0xee}};
    auto storage = make_buffer(complete_bytes);
    auto message = storage.chunk(0, 12);
    const auto sliced = std::get<ClientData>(decode(std::move(message)));
    CHECK(read_all(sliced.payload.view()) == std::vector<std::byte>{payload_bytes.begin(), payload_bytes.end()});
}

TEST_CASE("data framing preserves chained payload buffers for gather writes", "[protocol][framing][coverage-exempt]") {
    const auto payload_bytes = std::array{std::byte{9}, std::byte{8}, std::byte{7}, std::byte{6}, std::byte{5},
                                          std::byte{4}, std::byte{3}};
    auto payload = make_chain(payload_bytes, 2);
    const auto payload_value = ScalarValue<List<buffer>>{std::array{payload}};
    const auto encoded = encode_data(71, payload_value.view());

    const auto segments = encoded.view();
    REQUIRE(segments.size() == 2);
    CHECK(segments[1].value().type() == util::buffer_type::single_writer_chain);
    CHECK(read_all(segments[1].value()) == std::vector<std::byte>{payload_bytes.begin(), payload_bytes.end()});

    const auto decoded = std::get<ClientData>(decode(gather(segments, 3)));
    CHECK(decoded.client_id == 71);
    CHECK(read_all(decoded.payload.view()) == std::vector<std::byte>{payload_bytes.begin(), payload_bytes.end()});
}

TEST_CASE("data framing decodes an empty payload as an empty list", "[protocol][framing][coverage-exempt]") {
    const auto payload = ScalarValue<List<buffer>>{std::vector<buffer>{}};
    const auto encoded = encode_data(-7, payload.view());
    const auto segments = encoded.view();
    REQUIRE(segments.size() == 1);

    const auto decoded = std::get<ClientData>(decode(gather_contiguous(segments)));
    CHECK(decoded.client_id == -7);
    CHECK(decoded.payload.view().empty());
}

TEST_CASE("removal framing has an exact header", "[protocol][framing][coverage-exempt]") {
    const auto encoded = encode_removal(-1234);
    const auto decoded = std::get<ClientRemoval>(decode(gather(encoded.view(), 4)));
    CHECK(decoded.client_id == -1234);

    const auto bytes = std::array{std::byte{2}, std::byte{1}, std::byte{0}, std::byte{0}, std::byte{0},
                                  std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0xff}};
    CHECK_THROWS_AS(decode(make_buffer(bytes)), std::invalid_argument);
    const auto trailing = ScalarValue<List<buffer>>{std::vector<buffer>{encoded.view()[0].value(), buffer{},
                                                                         make_buffer(std::array{std::byte{0xff}})}};
    CHECK_THROWS_AS(decode(trailing.view()), std::invalid_argument);
}

TEST_CASE("framing rejects unknown and truncated records", "[protocol][framing][coverage-exempt]") {
    const auto unknown = std::array{std::byte{3}};
    CHECK_THROWS_AS(decode(make_buffer(unknown)), std::invalid_argument);

    const auto truncated_symbol = std::array{std::byte{0}, std::byte{1}, std::byte{2}};
    const auto truncated_data = std::array{std::byte{1}, std::byte{1}, std::byte{2}};
    const auto truncated_removal = std::array{std::byte{2}, std::byte{1}, std::byte{2}};
    CHECK_THROWS_AS(decode(make_buffer(truncated_symbol)), std::invalid_argument);
    CHECK_THROWS_AS(decode(make_buffer(truncated_data)), std::invalid_argument);
    CHECK_THROWS_AS(decode(make_buffer(truncated_removal)), std::invalid_argument);
}

} // namespace
