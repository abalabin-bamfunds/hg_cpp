#pragma once

#include <hg/library/export.hpp>
#include <hg/library/operators.hpp>
#include <hg/time_series/tsb/tsb.hpp>

namespace hg::protocol {

template <template <typename, auto...> typename Field> struct SenderOutput {
    Field<TS<List<List<buffer>>>> messages;
    Field<TS<string>> error;
};

template <template <typename, auto...> typename Field> struct ReceiverOutput {
    Field<TSD<i64, TS<List<buffer>>>> clients;
    Field<TSD<i64, TS<symbol, TimeSeriesGuarantee::final>>> symbols;
    Field<TS<string>> error;
};

[[nodiscard]] HG_LIBRARY_EXPORT wp<TSB<SenderOutput>>
protocol_sender(wp<TSD<i64, TSB<operators::SerialisedMessage>>> outgoing, wp<TS<bool>> reset);

// Sends each valid initial payload once per client and connection, before that client's request data. An initial
// payload must be valid when the client first activates; an invalid value means that connection has no opener.
// Initial changes after activation are used after reset, when the current values are sampled again.
[[nodiscard]] HG_LIBRARY_EXPORT wp<TSB<SenderOutput>>
protocol_sender(wp<TSD<i64, TSB<operators::SerialisedMessage>>> outgoing, wp<TS<bool>> reset,
               wp<TSD<i64, TSB<operators::SerialisedMessage>>> initial);

[[nodiscard]] HG_LIBRARY_EXPORT wp<TSB<ReceiverOutput>> protocol_receiver(wp<TS<List<buffer>>> incoming,
                                                                          wp<TS<bool>> reset);

[[nodiscard]] HG_LIBRARY_EXPORT wp<TSD<i64, TSB<operators::ReceivedMessage>>>
protocol_received_messages(wp<TSD<i64, TS<List<buffer>>>> clients,
                           wp<TSD<i64, TS<symbol>>> symbols);

} // namespace hg::protocol
