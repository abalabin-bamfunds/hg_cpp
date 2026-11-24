#pragma once

#include <hg/library/export.hpp>
#include <hg/queue.hpp>
#include <hg/queue_node.hpp>
#include <hg/scalar/builtins.hpp>
#include <hg/scalar/list/scalar.hpp>
#include <hg/time_series/time_series_type.hpp>
#include <hg/time_series/tsd/tsd_type.hpp>
#include <hg/util/buffer.hpp>

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace hg::details {

struct InProcessDestination {
    Queue queue;
    i64 connection_id{};

    [[nodiscard]] bool write(Scalar<List<buffer>> message) {
        return queue.write(::literal::TimeSeriesLiteral{{connection_id, message}});
    }
};

class HG_LIBRARY_EXPORT InProcessTransport : public std::enable_shared_from_this<InProcessTransport> {
  public:
    explicit InProcessTransport(std::string address = {});

    void start(Queue ingress);
    void stop() noexcept;

    [[nodiscard]] std::optional<i64> connect(std::string_view address);
    // Queues removal on both endpoints; an unknown or disconnected ID is ignored.
    void disconnect(i64 connection_id) noexcept;
    [[nodiscard]] std::optional<InProcessDestination> destination(i64 connection_id) const;
    void release_destination(i64 connection_id) noexcept;

  private:
    [[nodiscard]] i64 allocate_connection_id() noexcept;
    bool write_open(Queue &queue, i64 connection_id);

    std::string address_;
    Queue ingress_;
    i64 next_connection_id_{1};
    std::unordered_map<i64, InProcessDestination> destinations_;
    bool started_{};
};

[[nodiscard]] HG_LIBRARY_EXPORT WiringPoint in_process_transport_input(std::shared_ptr<InProcessTransport> transport);

} // namespace hg::details
