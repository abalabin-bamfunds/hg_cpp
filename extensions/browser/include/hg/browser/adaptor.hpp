#pragma once

#include <hg/browser/adaptor_description.hpp>
#include <hg/browser/cycle_outputs.hpp>
#include <hg/queue_handle.hpp>

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <unordered_map>

namespace hg::browser {

class Adaptor {
  public:
    explicit Adaptor(std::shared_ptr<const AdaptorDescription> description);
    ~Adaptor();

    Adaptor(const Adaptor &) = delete;
    Adaptor &operator=(const Adaptor &) = delete;

    const AdaptorDescription &description() const noexcept { return *description_; }
    void attach(const PortDescription &port, Queue queue);
    void detach(std::uint32_t id) noexcept;
    bool is_open(std::uint32_t id) const noexcept;
    bool write(std::uint32_t id, const literal::TimeSeriesLiteral &value);
    void begin_cycle(CycleOutputs &cycle_outputs) noexcept;
    void end_cycle() noexcept;
    template <typename Input> bool capture(const PortDescription &port, const Input &input, EvaluationTime now) {
        if (port.direction != PortDirection::sink || port.type == nullptr) {
            throw std::invalid_argument{"browser capture requires a typed sink port"};
        }
        if (cycle_outputs_ == nullptr) {
            throw std::logic_error{"browser sink captured outside an evaluation cycle"};
        }
        return cycle_outputs_->capture(port, input, now);
    }

  private:
    std::shared_ptr<const AdaptorDescription> description_;
    std::unordered_map<std::uint32_t, Queue> queues_;
    CycleOutputs *cycle_outputs_{};
};

} // namespace hg::browser
