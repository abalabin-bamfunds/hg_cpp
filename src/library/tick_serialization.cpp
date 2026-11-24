#include "registration.hpp"

#include <hg/evaluation_context.hpp>
#include <hg/library/operators.hpp>
#include <hg/node.hpp>
#include <hg/overload.hpp>
#include <hg/time_series/tick_serializer.hpp>
#include <hg/util/buffer.hpp>

#include <stdexcept>
#include <utility>

namespace hg::operators::details {
namespace {

struct SerialiseNode {
    In<TS_T, optional> value;
    Out<TS<buffer>> output;

    void evaluate(EvaluationContext *context) const {
        auto encoded = util::buffer::chain(256);
        auto writer = WireTimeSeriesTickWriter{encoded};
        if (!writer.write(value, context->evaluation_time())) {
            return;
        }

        output.set(encoded);
    }
};

struct DeserialiseNode {
    In<TS<buffer>, optional> data;
    Out<OUT> output;

    void evaluate() const {
        if (!data.valid()) {
            return;
        }

        auto reader = util::buffer_reader{data.value()};
        auto memory = allocator{};
        auto replay = hg::details::TimeSeriesTickReplay<hg::details::WireTickEncoding>{
            reader, TimeSeriesDispatch<TimeSeriesTickOperations>::instance(), memory};
        replay.apply_erased(output.runtime_type().type(), output);
        if (!reader.readable().empty()) {
            throw std::invalid_argument{"portable time series tick contains trailing bytes"};
        }
    }
};

struct tick_serialization_overloads {
    overload<serialise, SerialiseNode> serialise_impl;
    overload<deserialise, DeserialiseNode> deserialise_impl;
};

} // namespace

void register_tick_serialization_operators() { register_overloads<tick_serialization_overloads>(); }

} // namespace hg::operators::details
