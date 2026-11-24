#include <hg/protocol/framing.hpp>

#include <hg/scalar/buffer_operations.hpp>
#include <hg/scalar/details/portable_integer.hpp>
#include <hg/util/buffer.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

namespace hg::protocol {
namespace {

constexpr auto symbol_definition_tag = std::uint8_t{0};
constexpr auto client_data_tag = std::uint8_t{1};
constexpr auto client_removal_tag = std::uint8_t{2};

template <std::unsigned_integral ID> buffer make_header(std::uint8_t tag, ID id) {
    auto storage = buffer::contiguous(sizeof(tag) + sizeof(id));
    auto result = storage;
    auto writer = util::buffer_writer{std::move(storage)};
    auto output = ScalarBufferWriteContext{writer};
    output.write_bytes(std::as_bytes(std::span{&tag, std::size_t{1}}));
    details::write_little_endian(output, id);
    writer.commit();
    return result;
}

buffer make_symbol_definition_buffer(std::uint32_t id, std::string_view text) {
    auto storage = buffer::contiguous(sizeof(std::uint8_t) + sizeof(id) + text.size());
    auto result = storage;
    auto writer = util::buffer_writer{std::move(storage)};
    auto output = ScalarBufferWriteContext{writer};
    output.write_bytes(std::as_bytes(std::span{&symbol_definition_tag, std::size_t{1}}));
    details::write_little_endian(output, id);
    output.write_bytes(std::as_bytes(std::span{text.data(), text.size()}));
    writer.commit();
    return result;
}

class MessageReader {
  public:
    explicit MessageReader(Scalar<List<buffer>> buffers) : buffers_{buffers}, reader_{buffer{}} {}

    template <std::unsigned_integral T> T read_little_endian() {
        auto value = T{};
        read_bytes(std::as_writable_bytes(std::span{&value, std::size_t{1}}));
        if constexpr (std::endian::native == std::endian::big) {
            value = std::byteswap(value);
        }
        return value;
    }

    void read_bytes(std::span<std::byte> destination) {
        while (!destination.empty()) {
            if (!advance_to_readable()) {
                throw std::out_of_range{"protocol record is truncated"};
            }

            const auto source = reader_.readable();
            const auto count = std::min(destination.size(), source.size());
            std::memcpy(destination.data(), source.data(), count);
            reader_.consume(count);
            destination = destination.subspan(count);
        }
    }

    std::string read_remaining_text() {
        auto text = std::string{};
        while (advance_to_readable()) {
            const auto bytes = reader_.readable();
            text.append(reinterpret_cast<const char *>(bytes.data()), bytes.size());
            reader_.consume(bytes.size());
        }
        return text;
    }

    bool has_remaining() {
        if (has_reader_ && !reader_.readable().empty()) {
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

    ScalarValue<List<buffer>> take_remaining() {
        auto remaining = std::vector<buffer>{};
        remaining.reserve(buffers_.size() - next_buffer_ + 1);

        if (has_reader_ && !reader_.readable().empty()) {
            const auto source = buffers_[next_buffer_ - 1].value();
            remaining.push_back(source.type() == util::buffer_type::contiguous ? reader_.current_buffer()
                                                                               : reader_.current_block());
        }
        for (auto index = next_buffer_; index < buffers_.size(); ++index) {
            remaining.push_back(buffers_[index].value());
        }
        return ScalarValue<List<buffer>>{std::move(remaining)};
    }

  private:
    bool advance_to_readable() {
        if (has_reader_ && !reader_.readable().empty()) {
            return true;
        }

        while (next_buffer_ < buffers_.size()) {
            auto next = util::buffer_reader{buffers_[next_buffer_++].value()};
            if (next.readable().empty()) {
                continue;
            }
            reader_.resume_from(next);
            has_reader_ = true;
            return true;
        }

        has_reader_ = false;
        return false;
    }

    Scalar<List<buffer>> buffers_;
    util::buffer_reader reader_;
    std::size_t next_buffer_{};
    bool has_reader_{};
};

} // namespace

ScalarValue<List<buffer>> encode_symbol_definition(std::uint32_t id, std::string_view text) {
    if (id == null_symbol_id) {
        throw std::invalid_argument{"the reserved null symbol ID cannot be defined"};
    }
    return ScalarValue<List<buffer>>{std::array{make_symbol_definition_buffer(id, text)}};
}

ScalarValue<List<buffer>> encode_data(std::int64_t client_id, Scalar<List<buffer>> payload) {
    auto buffers = std::vector<buffer>{};
    buffers.reserve(payload.size() + 1);
    buffers.push_back(make_header(client_data_tag, std::bit_cast<std::uint64_t>(client_id)));
    for (auto index = std::size_t{}; index < payload.size(); ++index) {
        buffers.push_back(payload[index].value());
    }
    return ScalarValue<List<buffer>>{buffers};
}

ScalarValue<List<buffer>> encode_removal(std::int64_t client_id) {
    return ScalarValue<List<buffer>>{
        std::array{make_header(client_removal_tag, std::bit_cast<std::uint64_t>(client_id))}};
}

Message decode(Scalar<List<buffer>> message) {
    auto reader = MessageReader{message};
    try {
        const auto tag = reader.read_little_endian<std::uint8_t>();
        switch (tag) {
        case symbol_definition_tag: {
            const auto id = reader.read_little_endian<std::uint32_t>();
            if (id == null_symbol_id) {
                throw std::invalid_argument{"the reserved null symbol ID cannot be defined"};
            }
            return SymbolDefinition{id, reader.read_remaining_text()};
        }
        case client_data_tag: {
            const auto client_id = std::bit_cast<std::int64_t>(reader.read_little_endian<std::uint64_t>());
            return ClientData{client_id, reader.take_remaining()};
        }
        case client_removal_tag: {
            const auto client_id = std::bit_cast<std::int64_t>(reader.read_little_endian<std::uint64_t>());
            if (reader.has_remaining()) {
                throw std::invalid_argument{"protocol removal record contains trailing bytes"};
            }
            return ClientRemoval{client_id};
        }
        default:
            throw std::invalid_argument{"protocol record has an unknown tag"};
        }
    } catch (const std::out_of_range &) {
        throw std::invalid_argument{"protocol record is truncated"};
    }
}

Message decode(buffer message) {
    auto buffers = ScalarValue<List<buffer>>{std::array{std::move(message)}};
    return decode(buffers.view());
}

} // namespace hg::protocol
