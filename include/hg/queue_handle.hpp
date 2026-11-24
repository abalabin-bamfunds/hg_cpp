#pragma once

#include <hg/literal/time_series_literal.hpp>

#include <memory>

namespace hg {

namespace details {
class QueueMessageWriter;
class QueueWriteGate;
} // namespace details

// A queue handle writes to one destination. Copies share the chain writer state, and distinct handles may write
// concurrently. Do not copy a handle or overlap writes through it during a write.
class Queue {
  public:
    // Engine construction API. The gate owns write admission; the writer shares the supplied chain's state.
    Queue(std::shared_ptr<details::QueueWriteGate> gate, std::unique_ptr<details::QueueMessageWriter> writer) noexcept;

    Queue() noexcept;
    Queue(const Queue &other);
    Queue &operator=(const Queue &other);
    Queue(Queue &&other) noexcept;
    Queue &operator=(Queue &&other) noexcept;
    ~Queue();

    // Returns false for a default, moved-from, or closed handle and for root SKIP. Serialization errors propagate
    // while open; closure rejects a write before it inspects the literal.
    bool write(const ::literal::TimeSeriesLiteral &literal);

    // Returns false for a default, moved-from, or closed handle.
    bool is_open() const noexcept;

  private:
    void swap(Queue &other) noexcept;

    std::shared_ptr<details::QueueWriteGate> gate_;
    std::unique_ptr<details::QueueMessageWriter> writer_;
};

} // namespace hg
