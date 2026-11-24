#pragma once

#include <hg/graph/wiring_template.hpp>
#include <hg/library/export.hpp>
#include <hg/protocol/reconnect.hpp>
#include <hg/remote_transports.hpp>

#include <string>

namespace hg::protocol {

// Registers the in-process transport and its connection services on the given transport set.
HG_LIBRARY_EXPORT void register_in_process_remote_transport(RemoteTransports &transports,
                                                            ReconnectOptions reconnect_options = {});

// Receives protocol messages at address and passes decoded requests to process_requests.
[[nodiscard]] HG_LIBRARY_EXPORT WiringTemplate in_process_handler(std::string address,
                                                                   WiringTemplate process_requests);

} // namespace hg::protocol
