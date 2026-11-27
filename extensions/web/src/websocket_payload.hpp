#pragma once

#include <boost/asio/buffer.hpp>

#include <hg/scalar/buffer.hpp>
#include <hg/scalar/list/runtime_type.hpp>
#include <hg/scalar/list/scalar.hpp>
#include <hg/scalar/runtime_type.hpp>
#include <hg/scalar/string.hpp>
#include <hg/scalar/bytes.hpp>
#include <hg/scalar/value.hpp>
#include <hg/type/scalar_type.hpp>
#include <hg/scalar/list/scalar_type.hpp>

#include <cstddef>
#include <array>
#include <cstdint>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include <unicode/utf8.h>

namespace hg::web::details {

inline bool valid_websocket_text(std::string_view text) noexcept {
    if (text.size() > static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max())) return false;
    auto index = std::int32_t{};
    const auto size = static_cast<std::int32_t>(text.size());
    const auto *data = reinterpret_cast<const std::uint8_t *>(text.data());
    while (index < size) {
        UChar32 code_point{};
        U8_NEXT(data, index, size, code_point);
        if (code_point < 0) return false;
    }
    return true;
}

class WebSocketPayload {
  public:
    explicit WebSocketPayload(ScalarValue<> value) : value_{std::move(value)} {
        value_.view().visit(
            [&](const Scalar<string> *text) {
                const auto data = text->value();
                if (!valid_websocket_text(data)) {
                    throw std::invalid_argument{"WebSocket text payload must be valid UTF-8"};
                }
                text_ = true;
                single_buffer_ = boost::asio::buffer(data.data(), data.size());
                has_single_buffer_ = true;
            },
            [&](const Scalar<bytes> *bytes) {
                const auto data = bytes->value();
                single_buffer_ = boost::asio::buffer(data.data(), data.size());
                has_single_buffer_ = true;
            },
            [&](const Scalar<List<SCALAR>> *buffers) {
                for (auto index = std::size_t{}; index < buffers->size(); ++index) {
                    const auto generic_item = (*buffers)[index];
                    const auto item = Scalar<buffer>::from(generic_item);
                    auto reader = util::buffer_reader{item.value()};
                    while (true) {
                        const auto data = reader.readable();
                        if (data.empty()) break;
                        append_buffer(boost::asio::buffer(data.data(), data.size()));
                        reader.consume(data.size());
                    }
                }
            },
            [&](auto scalar) {
                (void)scalar;
                throw std::invalid_argument{"WebSocket payload must be string, bytes, or List<buffer>"};
            });
    }

    WebSocketPayload(const WebSocketPayload &) = delete;
    WebSocketPayload &operator=(const WebSocketPayload &) = delete;
    WebSocketPayload(WebSocketPayload &&) noexcept = default;
    WebSocketPayload &operator=(WebSocketPayload &&) noexcept = default;

    bool text() const noexcept { return text_; }
    bool gathered() const noexcept { return !gather_buffers_.empty(); }
    boost::asio::const_buffer single_buffer() const noexcept { return single_buffer_; }
    // Async writers copy the sequence, so the span keeps that copy to a pointer and size.
    // Keep this payload alive until an asynchronous write completes.
    std::span<const boost::asio::const_buffer> gather_buffers() const noexcept { return gather_buffers_; }

  private:
    void append_buffer(boost::asio::const_buffer buffer) {
        if (!has_single_buffer_) {
            single_buffer_ = buffer;
            has_single_buffer_ = true;
            return;
        }
        if (gather_buffers_.empty()) gather_buffers_.push_back(single_buffer_);
        gather_buffers_.push_back(buffer);
    }

    ScalarValue<> value_;
    boost::asio::const_buffer single_buffer_;
    std::vector<boost::asio::const_buffer> gather_buffers_;
    bool has_single_buffer_{};
    bool text_{};
};

class WebSocketPayloadCodec {
  public:
    explicit WebSocketPayloadCodec(const hg::ScalarRuntimeType &payload_runtime_type)
        : payload_type_{&payload_runtime_type.type()} {
        payload_runtime_type.type().visit(
            [&](const BuiltinScalarType *builtin) {
                builtin->visit_builtin_type([&]<typename T>() {
                    if constexpr (std::same_as<T, string>) {
                        text_ = true;
                    } else if constexpr (std::same_as<T, bytes>) {
                        text_ = false;
                    } else {
                        throw std::invalid_argument{"WebSocket payload must be string, bytes, or List<buffer>"};
                    }
                });
            },
            [&](const ListScalarType *list) {
                if (&list->item_type() != &hg::details::scalar_type_for<buffer>()) {
                    throw std::invalid_argument{"WebSocket payload must be string, bytes, or List<buffer>"};
                }
                buffer_list_ = true;
            },
            [&](auto) {
                throw std::invalid_argument{"WebSocket payload must be string, bytes, or List<buffer>"};
            });
    }

    bool accepts_frame(bool binary) const noexcept { return text_ != binary; }
    const ScalarType &payload_type() const noexcept { return *payload_type_; }

    ScalarValue<> decode(bool binary, std::span<const std::byte> data) const {
        if (!accepts_frame(binary)) {
            throw std::invalid_argument{"WebSocket frame type does not match its payload type"};
        }
        if (text_) {
            const auto text = std::string_view{reinterpret_cast<const char *>(data.data()), data.size()};
            return ScalarValue<>{ScalarValue<string>{text}};
        }
        if (!buffer_list_) {
            return ScalarValue<>{ScalarValue<bytes>{data}};
        }

        auto payload = buffer{};
        if (!data.empty()) {
            payload = buffer::contiguous(data.size());
            auto writer = util::buffer_writer{payload};
            writer.write_bytes(data);
            writer.commit();
        }
        const auto values = std::array{std::move(payload)};
        return ScalarValue<>{ScalarValue<List<buffer>>{values}};
    }

  private:
    const ScalarType *payload_type_;
    bool text_{};
    bool buffer_list_{};
};

} // namespace hg::web::details
