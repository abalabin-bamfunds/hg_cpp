#pragma once

#include <hg/protocol/reconnect.hpp>
#include <hg/remote_transports.hpp>

#include <cstddef>

namespace hg::browser {

struct BrowserRemoteTransportOptions {
    protocol::ReconnectOptions reconnect;
    std::size_t max_message_size{16U * 1024U * 1024U};
    std::size_t max_buffered_bytes{32U * 1024U * 1024U};

    void validate() const;
};

// Registers ws and wss with RemoteTransports.
void register_remote_transport(RemoteTransports &transports, BrowserRemoteTransportOptions options = {});

} // namespace hg::browser
