#pragma once

#include <hg/library/export.hpp>
#include <hg/library/operators.hpp>
#include <hg/service.hpp>

namespace hg::protocol {

extern HG_LIBRARY_EXPORT const service<auto(TSB<operators::SerialisedMessage>, symbol,
                                            TSB<operators::SerialisedMessage>)
                                           -> TSB<operators::ReceivedMessage>>
    protocol_client;

// Exposes the shared transport state to protocol clients that need connection-scoped graphs.
extern HG_LIBRARY_EXPORT const reference_service<auto(symbol)->TS<bool>> connection_ready;

} // namespace hg::protocol
