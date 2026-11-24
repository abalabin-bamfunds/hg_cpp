#include "registration.hpp"

#include <hg/evaluation_context.hpp>
#include <hg/graph.hpp>
#include <hg/library/operators.hpp>
#include <hg/node.hpp>
#include <hg/overload.hpp>
#include <hg/time_series/tick_serializer.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/util/buffer.hpp>
#include <hg/util/hash_set.hpp>
#include <hg/util/scope_exit.hpp>

#include <array>
#include <stdexcept>

namespace hg::operators::details {
namespace {

struct SerialiseNode {
    In<TS_T, optional> value;
    Out<TSB<SerialisedMessage>> output;

    void evaluate(EvaluationContext *context) const {
        auto encoded = util::buffer::chain(256);
        auto memory = allocator{};
        auto writer = WireTimeSeriesTickWriter{encoded, memory};
        auto symbol_set = util::hash_set<symbol, hg::details::SymbolIdHash>{};
        auto release_symbols = util::scope_exit{[&]() noexcept { symbol_set.release(memory.memory_resource()); }};
        if (!writer.write(value, context->evaluation_time(), symbol_set)) {
            return;
        }

        auto buffer_value = ScalarValue<List<buffer>>{std::array{encoded}};
        auto symbols_value = ScalarValue<Set<symbol>>{symbol_set};

        output->buffers.set_value(std::move(buffer_value));
        output->symbols.set_value(std::move(symbols_value));
    }
};

struct DeserialiseNode {
    In<TS<List<buffer>>, optional> buffers;
    In<TSD<i64, TS<symbol, TimeSeriesGuarantee::final>>, passive, optional> symbols;
    Out<OUT> output;

    void evaluate() const {
        if (!buffers.valid()) {
            return;
        }

        auto memory = allocator{};
        const auto resolver = SymbolResolver{
            const_cast<void *>(static_cast<const void *>(std::addressof(symbols))),
            [](void *context, std::uint32_t id) {
                const auto &mapping = *static_cast<const In<TSD<i64, TS<symbol, TimeSeriesGuarantee::final>>,
                                                         passive, optional> *>(context);
                if (!mapping.valid()) {
                    throw std::invalid_argument{"portable symbol mapping is absent"};
                }
                const auto key = static_cast<i64>(id);
                if (!mapping.contains(key)) {
                    throw std::invalid_argument{"portable symbol mapping has no entry for the identifier"};
                }
                const auto value = mapping[key];
                if (!value.valid()) {
                    throw std::invalid_argument{"portable symbol mapping entry is invalid"};
                }
                return value.value_view().value();
            }};
        auto context = WireTickReadContext{buffers.value_view(), memory, resolver};
        auto replay = hg::details::TimeSeriesTickReplay<hg::details::WireTickEncoding>{
            context, TimeSeriesDispatch<TimeSeriesTickOperations>::instance()};
        replay.apply_erased(output.runtime_type().type(), output);
        if (context.has_remaining()) {
            throw std::invalid_argument{"portable time series tick contains trailing bytes"};
        }
    }
};

struct tick_serialization_overloads {
    overload<serialise, SerialiseNode> serialise_impl;
    overload<deserialise> deserialise_impl{graph<OUT>(
        [implementation = node<DeserialiseNode>()](const WiringArguments &arguments,
                                                   wp<TSB<ReceivedMessage>> message) -> wp<OUT> {
            return implementation[arguments.type_map()](message->buffers, message->symbols);
        })};
};

} // namespace

void register_tick_serialization_operators() { register_overloads<tick_serialization_overloads>(); }

} // namespace hg::operators::details
