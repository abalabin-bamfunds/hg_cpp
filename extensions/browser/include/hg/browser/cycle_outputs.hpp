#pragma once

#include <hg/allocator.hpp>
#include <hg/browser/adaptor_description.hpp>
#include <hg/browser/browser_types.hpp>
#include <hg/time_series/tick_serializer.hpp>
#include <hg/util/buffer.hpp>
#include <hg/util/scope_exit.hpp>

#include <cstddef>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <vector>

namespace hg::browser::internal {
struct CycleOutputsLifetime;
}

namespace hg::browser {

struct BrowserFrameRead {
    BrowserPreparedValue value;
    // The caller releases these handles through the BrowserValues table.
    std::vector<BrowserValueHandle> handles;
};

class CycleOutputs {
  public:
    explicit CycleOutputs(std::shared_ptr<const internal::CycleOutputsLifetime> lifetime,
                          EvaluationTime evaluation_time);

    class Frame {
      public:
        Frame(std::uint32_t target, util::buffer buffer, std::size_t size, const TimeSeriesType &type,
              const TimeSeriesRuntimeType &runtime_type,
              std::shared_ptr<const internal::CycleOutputsLifetime> lifetime) noexcept;
        Frame(const Frame &) = delete;
        Frame &operator=(const Frame &) = delete;
        Frame(Frame &&other) noexcept;
        Frame &operator=(Frame &&other) noexcept;
        ~Frame();

        std::uint32_t target() const noexcept { return target_; }
        std::size_t size() const noexcept { return size_; }
        std::uint32_t type_id() const;
        std::optional<BrowserFrameRead> read(const std::shared_ptr<BrowserValues> &values,
                                             std::shared_ptr<const void> borrow_owner = {}) const;

      private:
        void discard() noexcept;

        std::shared_ptr<const internal::CycleOutputsLifetime> lifetime_;
        std::uint32_t target_;
        std::size_t size_;
        util::buffer buffer_;
        const TimeSeriesType *type_;
        const TimeSeriesRuntimeType *runtime_type_;
    };

    CycleOutputs(const CycleOutputs &) = delete;
    CycleOutputs &operator=(const CycleOutputs &) = delete;
    CycleOutputs(CycleOutputs &&) = delete;
    CycleOutputs &operator=(CycleOutputs &&) = delete;
    ~CycleOutputs();

    EvaluationTime evaluation_time() const noexcept { return evaluation_time_; }
    std::span<const Frame> frames() const noexcept { return frames_; }
    bool empty() const noexcept { return frames_.empty(); }
    std::size_t frame_bytes() const noexcept { return frame_bytes_; }
    bool sealed() const noexcept { return sealed_; }

    template <typename Input> bool capture(const PortDescription &port, const Input &input, EvaluationTime now);
    void seal() noexcept { sealed_ = true; }

  private:
    void retain_frame(std::size_t frame_bytes) noexcept;

    std::shared_ptr<const internal::CycleOutputsLifetime> lifetime_;
    allocator memory_;
    EvaluationTime evaluation_time_;
    std::vector<Frame> frames_;
    std::size_t frame_bytes_{};
    bool sealed_{};
};

template <typename Input>
bool CycleOutputs::capture(const PortDescription &port, const Input &input, EvaluationTime now) {
    if (sealed_) {
        throw std::logic_error{"a sealed browser CycleOutputs cannot capture frames"};
    }
    if (port.direction != PortDirection::sink || port.type == nullptr) {
        throw std::invalid_argument{"browser CycleOutputs capture requires a typed sink port"};
    }

    auto buffer = util::buffer::chain(256, memory_);
    auto writer_buffer = buffer;
    if (!TimeSeriesTickWriter{std::move(writer_buffer), memory_}.write(input, now)) {
        return false;
    }
    auto discard = util::scope_exit{[&]() noexcept {
        try {
            auto reader = util::buffer_reader{buffer};
            hg::details::TimeSeriesTickDiscard{reader, TimeSeriesDispatch<TimeSeriesTickOperations>::instance()}
                .apply(input.runtime_type().type());
        } catch (...) {
            std::terminate();
        }
    }};

    auto frame_size = std::size_t{};
    auto reader = util::buffer_reader{buffer};
    for (auto bytes = reader.readable(); !bytes.empty(); bytes = reader.readable()) {
        if (bytes.size() > std::numeric_limits<std::size_t>::max() - frame_size) {
            throw std::length_error{"browser tick frame size overflows"};
        }
        frame_size += bytes.size();
        reader.consume(bytes.size());
    }
    frames_.emplace_back(port.id, std::move(buffer), frame_size, *port.type, input.runtime_type(), lifetime_);
    discard.release();
    retain_frame(frame_size);
    return true;
}

} // namespace hg::browser
