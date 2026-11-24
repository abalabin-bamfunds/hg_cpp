#include "registration.hpp"

#include <hg/evaluation_context.hpp>
#include <hg/graph.hpp>
#include <hg/library/key_value.hpp>
#include <hg/library/operators.hpp>
#include <hg/node.hpp>
#include <hg/overload.hpp>
#include <hg/scalar/dict/scalar.hpp>
#include <hg/scalar/list/scalar.hpp>
#include <hg/scalar/set/scalar.hpp>
#include <hg/scalar/value.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/tsb/tsb_output.hpp>
#include <hg/time_series/tsd/tsd_input.hpp>
#include <hg/time_series/tsl/tsl_input.hpp>
#include <hg/time_series/tss/tss_input.hpp>

#include <cstddef>
#include <deque>
#include <utility>

namespace hg::operators::details {
namespace {

inline constexpr auto INPUT_G = guarantee_variable<"EMIT_INPUT_G">;
inline constexpr auto ITEM_G = guarantee_variable<"EMIT_ITEM_G">;
using KEY = KEY_VALUE_KEY;
using VALUE = KEY_VALUE_VALUE;

template <typename Item> struct emission_queue {
    explicit emission_queue(allocator &memory) : values{&memory.memory_resource()} {}

    template <typename... Arguments> void append(Arguments &&...arguments) {
        values.emplace_back(std::forward<Arguments>(arguments)...);
    }

    template <typename Publish> void publish(EvaluationContext &context, Publish &&publish_value) {
        if (values.empty()) {
            return;
        }

        const auto now = context.evaluation_time();
        std::forward<Publish>(publish_value)(values.front());
        values.pop_front();
        if (values.empty()) {
            return;
        }

        context.schedule_at(now + EvaluationTime::duration{1});
    }

  private:
    std::pmr::deque<Item> values;
};

using scalar_queue = emission_queue<ScalarValue<>>;

struct dictionary_value {
    dictionary_value(const Scalar<KEY> &key, const Scalar<VALUE> &value, allocator &memory)
        : key{key, memory}, value{value, memory} {}

    ScalarValue<> key;
    ScalarValue<> value;
};

using dictionary_queue = emission_queue<dictionary_value>;

struct emit_overloads {
    static const TimeSeriesType *requested_output(const WiringArguments &arguments) {
        const auto *mapping = arguments.type_map().find(::hg::details::type_parameter<OUT>());
        const auto *requested = mapping == nullptr ? nullptr : std::get_if<const Type *>(mapping);
        return requested == nullptr || *requested == nullptr ? nullptr : type_cast<TimeSeriesType>(*requested);
    }

    static RequirementResult require_output(const WiringArguments &arguments) {
        const auto *requested = requested_output(arguments);
        const auto *resolved = arguments.resolved_output_type();
        if (requested != nullptr && !requested->accepts(*resolved)) {
            return reject("emit requires an output type compatible with the emitted values");
        }
        if (requested != nullptr && requested->guarantee().value() &&
            *requested->guarantee().value() != TimeSeriesGuarantee::ordinary) {
            return reject("emit requires an ordinary output guarantee");
        }
        return accept;
    }

    template <typename Queue, typename... Arguments>
    static void append(Queue *&queue, allocator &memory, Arguments &&...arguments) {
        if (queue == nullptr) {
            queue = memory.new_object<Queue>(memory);
        }
        queue->append(std::forward<Arguments>(arguments)...);
    }

    template <typename Queue> static void release(Queue *&queue, EvaluationContext &context) noexcept {
        if (queue == nullptr) {
            return;
        }
        auto memory = context.runtime_graph().allocation();
        memory.delete_object(queue);
        queue = nullptr;
    }

    // Scalar collection values emit every item in their current value.
    struct emit_list_to_value_impl {
        static constexpr bool uses_timed_scheduling = true;

        In<TS<List<VALUE>, INPUT_G>, optional> value;
        In<SIGNAL, optional> reset;
        State<scalar_queue *> pending;
        Out<TS<VALUE>> output;

        static RequirementResult require(const WiringArguments &arguments) {
            return emit_overloads::require_output(arguments);
        }

        void evaluate(EvaluationContext *context) const {
            if (reset.valid() && reset.modified()) {
                emit_overloads::release(*pending, *context);
            }
            auto memory = context->runtime_graph().allocation();
            if (value.valid() && value.modified()) {
                const auto values = value.value_view();
                for (auto index = std::size_t{}; index < values.size(); ++index) {
                    emit_overloads::append(*pending, memory, values[index], memory);
                }
            }
            if (*pending != nullptr) {
                (*pending)->publish(*context, [&](ScalarValue<> &item) { output.set_value(std::move(item)); });
            }
        }

        void stop(EvaluationContext *context) const noexcept { emit_overloads::release(*pending, *context); }
        void finalize(EvaluationContext *context) const noexcept { emit_overloads::release(*pending, *context); }
    };

    overload<emit, emit_list_to_value_impl> emit_list_to_value;
    overload<emit> emit_list_without_reset{graph<OUT>(
        [](const WiringArguments &arguments, wp<TS<List<VALUE>, INPUT_G>, optional> value) -> wp<OUT> {
            static const auto implementation = node<emit_list_to_value_impl>();
            return wp<OUT>{implementation[arguments.type_map()](value, nothing[type<TS<bool>>]())};
        })};

    struct emit_set_to_value_impl {
        static constexpr bool uses_timed_scheduling = true;

        In<TS<Set<VALUE>, INPUT_G>, optional> value;
        In<SIGNAL, optional> reset;
        State<scalar_queue *> pending;
        Out<TS<VALUE>> output;

        static RequirementResult require(const WiringArguments &arguments) {
            return emit_overloads::require_output(arguments);
        }

        void evaluate(EvaluationContext *context) const {
            if (reset.valid() && reset.modified()) {
                emit_overloads::release(*pending, *context);
            }
            auto memory = context->runtime_graph().allocation();
            if (value.valid() && value.modified()) {
                value.value_view().for_each([&](const auto &item) {
                    emit_overloads::append(*pending, memory, item, memory);
                });
            }
            if (*pending != nullptr) {
                (*pending)->publish(*context, [&](ScalarValue<> &item) { output.set_value(std::move(item)); });
            }
        }

        void stop(EvaluationContext *context) const noexcept { emit_overloads::release(*pending, *context); }
        void finalize(EvaluationContext *context) const noexcept { emit_overloads::release(*pending, *context); }
    };

    overload<emit, emit_set_to_value_impl> emit_set_to_value;
    overload<emit> emit_set_without_reset{graph<OUT>(
        [](const WiringArguments &arguments, wp<TS<Set<VALUE>, INPUT_G>, optional> value) -> wp<OUT> {
            static const auto implementation = node<emit_set_to_value_impl>();
            return wp<OUT>{implementation[arguments.type_map()](value, nothing[type<TS<bool>>]())};
        })};

    struct emit_dict_to_bundle_impl {
        static constexpr bool uses_timed_scheduling = true;

        In<TS<Dict<KEY, VALUE>, INPUT_G>, optional> value;
        In<SIGNAL, optional> reset;
        State<dictionary_queue *> pending;
        Out<TSB<key_value>> output;

        static RequirementResult require(const WiringArguments &arguments) {
            return emit_overloads::require_output(arguments);
        }

        void evaluate(EvaluationContext *context) const {
            if (reset.valid() && reset.modified()) {
                emit_overloads::release(*pending, *context);
            }
            auto memory = context->runtime_graph().allocation();
            if (value.valid() && value.modified()) {
                value.value_view().for_each([&](const auto &key, const auto &item) {
                    emit_overloads::append(*pending, memory, key, item, memory);
                });
            }
            if (*pending != nullptr) {
                (*pending)->publish(*context, [&](dictionary_value &item) {
                    output->key.set_value(std::move(item.key));
                    output->value.set_value(std::move(item.value));
                });
            }
        }

        void stop(EvaluationContext *context) const noexcept { emit_overloads::release(*pending, *context); }
        void finalize(EvaluationContext *context) const noexcept { emit_overloads::release(*pending, *context); }
    };

    overload<emit, emit_dict_to_bundle_impl> emit_dict_to_bundle;
    overload<emit> emit_dict_without_reset{graph<OUT>(
        [](const WiringArguments &arguments, wp<TS<Dict<KEY, VALUE>, INPUT_G>, optional> value) -> wp<OUT> {
            static const auto implementation = node<emit_dict_to_bundle_impl>();
            return wp<OUT>{implementation[arguments.type_map()](value, nothing[type<TS<bool>>]())};
        })};

    struct emit_tss_to_value_changes_impl {
        static constexpr bool uses_timed_scheduling = true;

        In<TSS<VALUE, INPUT_G>, optional> value;
        In<SIGNAL, optional> reset;
        State<scalar_queue *> pending;
        Out<TS<VALUE>> output;

        static RequirementResult require(const WiringArguments &arguments) {
            return emit_overloads::require_output(arguments);
        }

        void evaluate(EvaluationContext *context) const {
            if (reset.valid() && reset.modified()) {
                emit_overloads::release(*pending, *context);
            }
            auto memory = context->runtime_graph().allocation();
            if (value.valid() && value.modified()) {
                value.for_each_added([&](const auto &item) {
                    emit_overloads::append(*pending, memory, item, memory);
                });
            }
            if (*pending != nullptr) {
                (*pending)->publish(*context, [&](ScalarValue<> &item) { output.set_value(std::move(item)); });
            }
        }

        void stop(EvaluationContext *context) const noexcept { emit_overloads::release(*pending, *context); }
        void finalize(EvaluationContext *context) const noexcept { emit_overloads::release(*pending, *context); }
    };

    overload<emit, emit_tss_to_value_changes_impl> emit_tss_to_value_changes;
    overload<emit> emit_tss_without_reset{graph<OUT>(
        [](const WiringArguments &arguments, wp<TSS<VALUE, INPUT_G>, optional> value) -> wp<OUT> {
            static const auto implementation = node<emit_tss_to_value_changes_impl>();
            return wp<OUT>{implementation[arguments.type_map()](value, nothing[type<TS<bool>>]())};
        })};

    struct emit_tsl_to_value_changes_impl {
        static constexpr bool uses_timed_scheduling = true;

        In<TSL<TS<VALUE, ITEM_G>, SIZE, INPUT_G>, optional> value;
        In<SIGNAL, optional> reset;
        State<scalar_queue *> pending;
        Out<TS<VALUE>> output;

        static RequirementResult require(const WiringArguments &arguments) {
            return emit_overloads::require_output(arguments);
        }

        void evaluate(EvaluationContext *context) const {
            if (reset.valid() && reset.modified()) {
                emit_overloads::release(*pending, *context);
            }
            auto memory = context->runtime_graph().allocation();
            if (value.valid() && value.modified()) {
                auto append_item = [&](item_id_t index) {
                    const auto item = value[index];
                    if (item.valid()) {
                        emit_overloads::append(*pending, memory, item.value_view(), memory);
                    }
                };
                value.for_each_added(append_item);
                value.for_each_updated(append_item);
            }
            if (*pending != nullptr) {
                (*pending)->publish(*context, [&](ScalarValue<> &item) { output.set_value(std::move(item)); });
            }
        }

        void stop(EvaluationContext *context) const noexcept { emit_overloads::release(*pending, *context); }
        void finalize(EvaluationContext *context) const noexcept { emit_overloads::release(*pending, *context); }
    };

    overload<emit, emit_tsl_to_value_changes_impl> emit_tsl_to_value_changes;
    overload<emit> emit_tsl_without_reset{graph<OUT>(
        [](const WiringArguments &arguments, wp<TSL<TS<VALUE, ITEM_G>, SIZE, INPUT_G>, optional> value) -> wp<OUT> {
            static const auto implementation = node<emit_tsl_to_value_changes_impl>();
            return wp<OUT>{implementation[arguments.type_map()](value, nothing[type<TS<bool>>]())};
        })};

    struct emit_tsd_to_bundle_changes_impl {
        static constexpr bool uses_timed_scheduling = true;

        In<TSD<KEY, TS<VALUE, ITEM_G>, INPUT_G>, optional> value;
        In<SIGNAL, optional> reset;
        State<dictionary_queue *> pending;
        Out<TSB<key_value>> output;

        static RequirementResult require(const WiringArguments &arguments) {
            return emit_overloads::require_output(arguments);
        }

        void evaluate(EvaluationContext *context) const {
            if (reset.valid() && reset.modified()) {
                emit_overloads::release(*pending, *context);
            }
            auto memory = context->runtime_graph().allocation();
            if (value.valid() && value.modified()) {
                const auto append_item = [&](const auto &key) {
                    const auto item = value[key];
                    if (item.valid()) {
                        emit_overloads::append(*pending, memory, key, item.value_view(), memory);
                    }
                };
                value.for_each_added(append_item);
                value.for_each_updated(append_item);
            }
            if (*pending != nullptr) {
                (*pending)->publish(*context, [&](dictionary_value &item) {
                    output->key.set_value(std::move(item.key));
                    output->value.set_value(std::move(item.value));
                });
            }
        }

        void stop(EvaluationContext *context) const noexcept { emit_overloads::release(*pending, *context); }
        void finalize(EvaluationContext *context) const noexcept { emit_overloads::release(*pending, *context); }
    };

    overload<emit, emit_tsd_to_bundle_changes_impl> emit_tsd_to_bundle_changes;
    overload<emit> emit_tsd_without_reset{graph<OUT>(
        [](const WiringArguments &arguments, wp<TSD<KEY, TS<VALUE, ITEM_G>, INPUT_G>, optional> value) -> wp<OUT> {
            static const auto implementation = node<emit_tsd_to_bundle_changes_impl>();
            return wp<OUT>{implementation[arguments.type_map()](value, nothing[type<TS<bool>>]())};
        })};
};

} // namespace

void register_emit_operators() { register_overloads<emit_overloads>(); }

} // namespace hg::operators::details
