#include "websocket_runtime.hpp"

#include <hg/literal/time_series_literal.hpp>
#include <hg/scalar/value.hpp>
#include <hg/util/scope_exit.hpp>

#include <array>
#include <exception>
#include <limits>
#include <stdexcept>
#include <utility>
#include <vector>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>

EM_JS(void, browser_remote_open_socket,
      (void *connection, const char *address, std::uint32_t max_message_size), {
          const maximum_message_size = max_message_size >>> 0;
          const sockets = Module.__hgBrowserRemoteSockets || (Module.__hgBrowserRemoteSockets = new Map());
          let socket;
          try {
              socket = new WebSocket(UTF8ToString(address));
          } catch {
              Module._hg_browser_remote_closed(connection);
              return;
          }
          socket.binaryType = "arraybuffer";
          sockets.set(connection, socket);

          const detach = () => {
              if (sockets.get(connection) !== socket) return false;
              sockets.delete(connection);
              socket.onopen = null;
              socket.onmessage = null;
              socket.onerror = null;
              socket.onclose = null;
              return true;
          };
          const close = (code, reason, notify) => {
              if (!detach()) return;
              if (socket.readyState === WebSocket.CONNECTING || socket.readyState === WebSocket.OPEN) {
                  try { socket.close(code, reason); } catch {}
              }
              if (notify) Module._hg_browser_remote_closed(connection);
          };

          socket.onopen = () => Module._hg_browser_remote_opened(connection);
          socket.onerror = () => close(4002, "WebSocket transport error", true);
          socket.onclose = () => {
              if (detach()) Module._hg_browser_remote_closed(connection);
          };
          socket.onmessage = event => {
              if (!(event.data instanceof ArrayBuffer)) {
                  close(4002, "binary messages required", true);
                  return;
              }
              if (event.data.byteLength > maximum_message_size) {
                  close(4002, "message too large", true);
                  return;
              }
              try {
                  Module._hg_browser_remote_message(connection, Emval.toHandle(event.data), event.data.byteLength);
              } catch {
                  close(4002, "message receive failed", true);
              }
          };
      });

EM_JS(void, browser_remote_close_socket, (void *connection, std::uint16_t code, const char *reason), {
    const sockets = Module.__hgBrowserRemoteSockets;
    const socket = sockets?.get(connection);
    if (socket === undefined) return;
    sockets.delete(connection);
    socket.onopen = null;
    socket.onmessage = null;
    socket.onerror = null;
    socket.onclose = null;
    if (socket.readyState === WebSocket.CONNECTING || socket.readyState === WebSocket.OPEN) {
        try { socket.close(code, UTF8ToString(reason)); } catch {}
    }
});

EM_JS(void, browser_remote_copy_message, (emscripten::EM_VAL payload, std::uint32_t destination), {
    HEAPU8.set(new Uint8Array(Emval.toValue(payload)), destination >>> 0);
});

EM_JS(int, browser_remote_send,
      (void *connection, const std::uint32_t *segment_view, std::uint32_t count,
       std::uint32_t max_buffered_bytes), {
          const segment_offset = segment_view >>> 2;
          const maximum_buffered_bytes = max_buffered_bytes >>> 0;
          const socket = Module.__hgBrowserRemoteSockets?.get(connection);
          if (socket === undefined || socket.readyState !== WebSocket.OPEN) return 0;

          let total = 0;
          for (let index = 0; index < count; index += 1) total += HEAPU32[segment_offset + index * 2 + 1];
          if (socket.bufferedAmount + total > maximum_buffered_bytes) {
              socket.onopen = null;
              socket.onmessage = null;
              socket.onerror = null;
              socket.onclose = null;
              Module.__hgBrowserRemoteSockets.delete(connection);
              try { socket.close(4002, "send buffer limit exceeded"); } catch {}
              Module._hg_browser_remote_closed(connection);
              return 0;
          }

          try {
              if (count === 1) {
                  const pointer = HEAPU32[segment_offset];
                  const size = HEAPU32[segment_offset + 1];
                  socket.send(HEAPU8.subarray(pointer, pointer + size));
              } else if (total <= 128 * 1024) {
                  // Small scattered messages avoid Blob construction.
                  const payload = new Uint8Array(total);
                  let offset = 0;
                  for (let index = 0; index < count; index += 1) {
                      const pointer = HEAPU32[segment_offset + index * 2];
                      const size = HEAPU32[segment_offset + index * 2 + 1];
                      payload.set(HEAPU8.subarray(pointer, pointer + size), offset);
                      offset += size;
                  }
                  socket.send(payload);
              } else {
                  const parts = [];
                  for (let index = 0; index < count; index += 1) {
                      const pointer = HEAPU32[segment_offset + index * 2];
                      const size = HEAPU32[segment_offset + index * 2 + 1];
                      parts.push(HEAPU8.subarray(pointer, pointer + size));
                  }
                  socket.send(new Blob(parts));
              }
          } catch {
              socket.onopen = null;
              socket.onmessage = null;
              socket.onerror = null;
              socket.onclose = null;
              Module.__hgBrowserRemoteSockets.delete(connection);
              try { socket.close(4002, "send failed"); } catch {}
              Module._hg_browser_remote_closed(connection);
              return 0;
          }
          return 1;
      });
#endif

namespace hg::browser::internal {
namespace {

struct WasmSegment {
    std::uint32_t pointer;
    std::uint32_t size;
};

#ifdef __EMSCRIPTEN__
static_assert(sizeof(void *) == sizeof(std::uint32_t));
#endif

} // namespace

BrowserRemoteRuntime::BrowserRemoteRuntime(Queue ingress, std::shared_ptr<GraphHostWakeup> wakeup,
                                           allocator memory, std::size_t max_message_size,
                                           std::size_t max_buffered_bytes)
    : ingress_{std::move(ingress)}, wakeup_{std::move(wakeup)}, memory_{memory},
      max_message_size_{max_message_size}, max_buffered_bytes_{max_buffered_bytes} {}

BrowserRemoteRuntime::~BrowserRemoteRuntime() { stop(); }

i64 BrowserRemoteRuntime::connect(std::string address) {
    if (next_connection_id_ == 0 || next_connection_id_ == std::numeric_limits<i64>::max()) {
        throw std::overflow_error{"browser WebSocket connection ID space is exhausted"};
    }

#ifndef __EMSCRIPTEN__
    static_cast<void>(address);
    return 0;
#else
    auto connection = std::make_unique<Connection>(*this, next_connection_id_++);
    auto *connection_pointer = connection.get();
    connections_.emplace(connection_pointer->id, std::move(connection));
    auto erase_connection = util::scope_exit{[&]() noexcept { connections_.erase(connection_pointer->id); }};
    if (!write_connecting(connection_pointer->id)) {
        return 0;
    }
    browser_remote_open_socket(connection_pointer, address.c_str(), static_cast<std::uint32_t>(max_message_size_));
    erase_connection.release();
    return connection_pointer->id;
#endif
}

void BrowserRemoteRuntime::close(i64 connection_id, std::uint16_t code, std::string reason) noexcept {
    const auto found = connections_.find(connection_id);
    if (found == connections_.end()) {
        return;
    }

    auto &connection = *found->second;
    const auto was_attached = connection.attached;
#ifdef __EMSCRIPTEN__
    if (was_attached) {
        browser_remote_close_socket(std::addressof(connection), code, reason.c_str());
    }
#else
    static_cast<void>(code);
    static_cast<void>(reason);
#endif
    connection.attached = false;
    connection.opened = false;
    if (was_attached) {
        write_removed(connection.id);
    }
    connections_.erase(found);
}

void BrowserRemoteRuntime::fail(i64 connection_id, std::string reason) noexcept {
    const auto found = connections_.find(connection_id);
    if (found != connections_.end()) {
        fail(*found->second, std::move(reason));
    }
}

bool BrowserRemoteRuntime::send(i64 connection_id, Scalar<List<List<buffer>>> messages) {
    const auto found = connections_.find(connection_id);
    if (found == connections_.end() || !found->second->attached || !found->second->opened) {
        return false;
    }

    for (auto index = std::size_t{}; index < messages.size(); ++index) {
        if (!send(*found->second, messages[index])) {
            return false;
        }
    }
    return true;
}

void BrowserRemoteRuntime::stop() noexcept {
    while (!connections_.empty()) {
        close(connections_.begin()->first);
    }
}

void BrowserRemoteRuntime::socket_opened(void *value) noexcept {
    auto *connection = static_cast<Connection *>(value);
    connection->runtime.opened(*connection);
}

void BrowserRemoteRuntime::socket_closed(void *value) noexcept {
    auto *connection = static_cast<Connection *>(value);
    connection->runtime.closed(*connection);
}

#ifdef __EMSCRIPTEN__
void BrowserRemoteRuntime::socket_message(void *value, emscripten::EM_VAL payload, std::size_t size) noexcept {
    auto *connection = static_cast<Connection *>(value);
    connection->runtime.receive(*connection, emscripten::val::take_ownership(payload), size);
}

void BrowserRemoteRuntime::receive(Connection &connection, emscripten::val payload, std::size_t size) noexcept {
    if (!connection.attached || !connection.opened) {
        return;
    }
    if (size > max_message_size_) {
        fail(connection, "message too large");
        return;
    }

    try {
        auto message = size == 0 ? buffer{} : util::buffer::contiguous(size, memory_);
        if (size != 0) {
            auto writer = util::buffer_writer{message};
            auto reservation = writer.reserve(size);
            const auto destination = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(
                reservation.bytes().data()));
            browser_remote_copy_message(payload.as_handle(), destination);
            reservation.commit();
        }
        write_message(connection.id, std::move(message));
    } catch (...) {
        wakeup_->report_failure(std::current_exception());
        fail(connection, "message receive failed");
    }
}
#endif

void BrowserRemoteRuntime::opened(Connection &connection) noexcept {
    if (!connection.attached || connection.opened) {
        return;
    }
    connection.opened = true;
    try {
        write_opened(connection.id);
    } catch (...) {
        wakeup_->report_failure(std::current_exception());
        fail(connection, "open event admission failed");
    }
}

void BrowserRemoteRuntime::closed(Connection &connection) noexcept {
    if (!connection.attached) {
        return;
    }
    connection.attached = false;
    connection.opened = false;
    write_removed(connection.id);
}

void BrowserRemoteRuntime::fail(Connection &connection, std::string reason) noexcept {
    if (!connection.attached) {
        return;
    }
#ifdef __EMSCRIPTEN__
    browser_remote_close_socket(std::addressof(connection), 4002, reason.c_str());
#else
    static_cast<void>(reason);
#endif
    closed(connection);
}

bool BrowserRemoteRuntime::send(Connection &connection, Scalar<List<buffer>> message) {
#ifdef __EMSCRIPTEN__
    auto segments = std::vector<WasmSegment>{};
    auto total_size = std::size_t{};
    for (auto index = std::size_t{}; index != message.size(); ++index) {
        auto reader = util::buffer_reader{message[index].value()};
        for (auto bytes = reader.readable(); !bytes.empty(); bytes = reader.readable()) {
            if (bytes.size() > max_message_size_ - total_size) {
                fail(connection, "message too large");
                return false;
            }
            segments.push_back({static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(bytes.data())),
                                static_cast<std::uint32_t>(bytes.size())});
            total_size += bytes.size();
            reader.consume(bytes.size());
        }
    }

    if (browser_remote_send(std::addressof(connection), reinterpret_cast<const std::uint32_t *>(segments.data()),
                            static_cast<std::uint32_t>(segments.size()),
                            static_cast<std::uint32_t>(max_buffered_bytes_)) == 0) {
        return false;
    }
    return true;
#else
    static_cast<void>(connection);
    static_cast<void>(message);
    return false;
#endif
}

void BrowserRemoteRuntime::write_opened(i64 connection_id) {
    if (!ingress_.write(literal::TimeSeriesLiteral{{"connections", {{connection_id, true}}}})) {
        if (ingress_.is_open()) {
            throw std::runtime_error{"browser WebSocket open event was rejected by its graph queue"};
        }
        return;
    }
    wakeup_->notify();
}

bool BrowserRemoteRuntime::write_connecting(i64 connection_id) {
    if (!ingress_.write(literal::TimeSeriesLiteral{{"connections", {{connection_id, false}}}})) {
        if (ingress_.is_open()) {
            throw std::runtime_error{"browser WebSocket connection event was rejected by its graph queue"};
        }
        return false;
    }
    wakeup_->notify();
    return true;
}

void BrowserRemoteRuntime::write_message(i64 connection_id, buffer message) {
    auto payload = ScalarValue<List<buffer>>{std::array{std::move(message)}, memory_};
    if (!ingress_.write(literal::TimeSeriesLiteral{{"messages", {{connection_id, payload.view()}}}})) {
        if (ingress_.is_open()) {
            throw std::runtime_error{"browser WebSocket message was rejected by its graph queue"};
        }
        return;
    }
    wakeup_->notify();
}

void BrowserRemoteRuntime::write_removed(i64 connection_id) noexcept {
    try {
        if (ingress_.write(literal::TimeSeriesLiteral{
                {"connections", {{connection_id, literal::REMOVE}}},
                {"messages", {{connection_id, literal::REMOVE}}},
            })) {
            wakeup_->notify();
        } else if (ingress_.is_open()) {
            throw std::runtime_error{"browser WebSocket connection removal was rejected by its graph queue"};
        }
    } catch (...) {
        if (ingress_.is_open()) {
            wakeup_->report_failure(std::current_exception());
        }
    }
}

} // namespace hg::browser::internal

#ifdef __EMSCRIPTEN__
extern "C" {

EMSCRIPTEN_KEEPALIVE void hg_browser_remote_opened(void *connection) noexcept {
    hg::browser::internal::BrowserRemoteRuntime::socket_opened(connection);
}

EMSCRIPTEN_KEEPALIVE void hg_browser_remote_closed(void *connection) noexcept {
    hg::browser::internal::BrowserRemoteRuntime::socket_closed(connection);
}

EMSCRIPTEN_KEEPALIVE void hg_browser_remote_message(void *connection, emscripten::EM_VAL payload,
                                                    std::size_t size) noexcept {
    hg::browser::internal::BrowserRemoteRuntime::socket_message(connection, payload, size);
}

} // extern "C"
#endif
