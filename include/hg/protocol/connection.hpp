#pragma once

#include <hg/graph.hpp>
#include <hg/library/export.hpp>
#include <hg/library/operators.hpp>
#include <hg/literal/value.hpp>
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

namespace details {

struct protocol_sender {
    wp<TSD<i64, TSB<operators::SerialisedMessage>>> outgoing;
    wp<TS<bool>> reset;
    wp<TSD<i64, TSB<operators::SerialisedMessage>>> initial;

    struct defaults {
        Literal initial = Literal(literal::INVALID);
    };

    [[nodiscard]] HG_LIBRARY_EXPORT wp<TSB<SenderOutput>> wire() const;
};

struct protocol_receiver {
    wp<TS<List<buffer>>> incoming;
    wp<TS<bool>> reset;

    [[nodiscard]] HG_LIBRARY_EXPORT wp<TSB<ReceiverOutput>> wire() const;
};

struct protocol_received_messages {
    wp<TSD<i64, TS<List<buffer>>>> clients;
    wp<TSD<i64, TS<symbol>>> symbols;

    [[nodiscard]] HG_LIBRARY_EXPORT wp<TSD<i64, TSB<operators::ReceivedMessage>>> wire() const;
};

} // namespace details

inline const auto protocol_sender = graph<details::protocol_sender>();
inline const auto protocol_receiver = graph<details::protocol_receiver>();
inline const auto protocol_received_messages = graph<details::protocol_received_messages>();

} // namespace hg::protocol
