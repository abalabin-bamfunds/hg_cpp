#include "registration.hpp"

#include <hg/evaluation_context.hpp>
#include <hg/library/operators.hpp>
#include <hg/logging.hpp>
#include <hg/node.hpp>
#include <hg/overload.hpp>

#include <stdexcept>
#include <string>

namespace hg::operators::details {
namespace {

using namespace hg::literals;

struct graph_utility_overloads {
    overload<assert_> assert_impl{
        node({"condition"_n, "error_msg"_n}, [](In<TS<bool>> condition, Scalar<string> message) {
            if (!condition.value()) {
                throw std::runtime_error{std::string{message.value()}};
            }
        })};

    overload<assert_> assert_string_time_series{
        node({"condition"_n, "error_msg"_n}, [](In<TS<bool>> condition, In<TS<string>, passive> message) {
            if (!condition.value()) {
                throw std::runtime_error{std::string{message.value()}};
            }
        })};

    overload<null_sink> null_sink_impl{node({"value"_n}, [](In<TS_T, optional>) {})};

    struct stop_engine_impl {
        In<SIGNAL, optional> signal;
        Scalar<string> msg;

        void evaluate(EvaluationContext *context) const {
            HG_LOG_INFO("stop_engine: {}", msg.value());
            context->request_stop();
        }
    };

    overload<stop_engine, stop_engine_impl> stop_engine_impl;
};

} // namespace

void register_graph_utility_operators() { register_overloads<graph_utility_overloads>(); }

} // namespace hg::operators::details
