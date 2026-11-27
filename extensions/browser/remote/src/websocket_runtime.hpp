#pragma once

#include <hg/browser/details/graph_host_wakeup.hpp>
#include <hg/queue_handle.hpp>
#include <hg/scalar/list/scalar.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/util/buffer.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>

#ifdef __EMSCRIPTEN__
#include <emscripten/val.h>
#endif

namespace hg::browser::internal {

class BrowserRemoteRuntime {
  public:
    BrowserRemoteRuntime(Queue ingress, std::shared_ptr<GraphHostWakeup> wakeup, allocator memory,
                         std::size_t max_message_size, std::size_t max_buffered_bytes);
    ~BrowserRemoteRuntime();

    BrowserRemoteRuntime(const BrowserRemoteRuntime &) = delete;
    BrowserRemoteRuntime &operator=(const BrowserRemoteRuntime &) = delete;

    i64 connect(std::string address);
    void close(i64 connection_id, std::uint16_t code = 1000, std::string reason = {}) noexcept;
    void fail(i64 connection_id, std::string reason) noexcept;
    bool send(i64 connection_id, Scalar<List<List<buffer>>> messages);
    void stop() noexcept;

    static void socket_opened(void *connection) noexcept;
    static void socket_closed(void *connection) noexcept;
#ifdef __EMSCRIPTEN__
    static void socket_message(void *connection, emscripten::EM_VAL payload, std::size_t size) noexcept;
#endif

  private:
    struct Connection {
        Connection(BrowserRemoteRuntime &runtime, i64 id) : runtime{runtime}, id{id} {}

        BrowserRemoteRuntime &runtime;
        i64 id;
        bool attached{true};
        bool opened{};
    };

    void opened(Connection &connection) noexcept;
    void closed(Connection &connection) noexcept;
    void fail(Connection &connection, std::string reason) noexcept;
#ifdef __EMSCRIPTEN__
    void receive(Connection &connection, emscripten::val payload, std::size_t size) noexcept;
#endif
    bool send(Connection &connection, Scalar<List<buffer>> message);
    void write_opened(i64 connection_id);
    bool write_connecting(i64 connection_id);
    void write_message(i64 connection_id, buffer message);
    void write_removed(i64 connection_id) noexcept;

    Queue ingress_;
    std::shared_ptr<GraphHostWakeup> wakeup_;
    allocator memory_;
    std::size_t max_message_size_;
    std::size_t max_buffered_bytes_;
    i64 next_connection_id_{1};
    std::unordered_map<i64, std::unique_ptr<Connection>> connections_;
};

} // namespace hg::browser::internal
