#pragma once

#include <hg/allocator.hpp>
#include <hg/scalar/buffer_operations.hpp>
#include <hg/scalar/list/runtime_type.hpp>
#include <hg/scalar/list/scalar_type.hpp>
#include <hg/scalar/value.hpp>
#include <hg/literal/time_series_literal.hpp>
#include <hg/queue_mode.hpp>
#include <hg/time_series/dispatch.hpp>
#include <hg/time_series/native_tick_encoding.hpp>
#include <hg/time_series/queue_operations.hpp>
#include <hg/time_series/tick_operations.hpp>
#include <hg/time_series/tick_record.hpp>
#include <hg/time_series/tsw/tsw_input.hpp>
#include <hg/time_series/tsw/tsw_output.hpp>
#include <hg/time_series/tsw/tsw_runtime_type.hpp>
#include <hg/time_series/wire_tick_encoding.hpp>
#include <hg/time_series/time_series_input.hpp>
#include <hg/time_series/time_series_output.hpp>
#include <hg/time_series/time_series_runtime_type.hpp>
#include <hg/time_series/time_series_type.hpp>
#include <hg/type/scalar_type.hpp>
#include <hg/type/time_series_dict_type.hpp>
#include <hg/type/time_series_set_type.hpp>
#include <hg/type/time_series_value_type.hpp>
#include <hg/util/buffer.hpp>
#include <hg/util/scope_exit.hpp>

#include <cstddef>
#include <cstdint>
#include <concepts>
#include <exception>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

namespace hg {

namespace details {

struct alignas(std::max_align_t) QueueMessageHeader {
    std::uint32_t target;
    std::uint32_t size;
};

template <typename T> void write_bytes(ScalarBufferWriteContext &writer, const T &value) {
    static_assert(std::is_trivially_copyable_v<T>);
    writer.write_bytes(std::as_bytes(std::span{&value, std::size_t{1}}));
}

template <typename Encoding> class TimeSeriesTickWrite {
  public:
    TimeSeriesTickWrite(typename Encoding::WriteContext &context, allocator &memory,
                        const TimeSeriesDispatch<TimeSeriesTickOperations> &dispatch)
        : context_{&context}, memory_{&memory}, dispatch_{&dispatch} {}

    template <typename Variable, auto... Properties>
    bool write(const In<Variable, Properties...> &input, EvaluationTime now) {
        if (input.runtime_type().is_reference()) {
            throw std::invalid_argument{"retained reference time series ticks are not supported"};
        }
        if (input.last_updated() != now || !input.modified()) {
            return false;
        }

        Encoding::write_header(*context_, TickHeader{TickOperation::tick, input.valid()});
        if (input.valid()) {
            write_payload(input, now);
        }
        return true;
    }

    void operator()(In<TS<SCALAR>> *input, EvaluationTime) {
        if (input->valid()) {
            const auto &type = static_cast<const TimeSeriesValueType &>(input->runtime_type().type()).value_type();
            write_scalar(input->value_view(), type);
        }
    }

    void operator()(In<TSL<TS_T, SIZE>> *input, EvaluationTime now) {
        if (!input->valid()) {
            return;
        }

        input->for_each_added([&](item_id_t index) {
            const auto &item = (*input)[index];
            write_child(item, TickOperation::add, now, [&] { write_item_id(index); });
        });
        input->for_each_updated([&](item_id_t index) {
            const auto &item = (*input)[index];
            write_child(item, TickOperation::tick, now, [&] { write_item_id(index); });
        });
        input->for_each_removed([&](item_id_t index) {
            Encoding::write_header(*context_, TickHeader{TickOperation::remove});
            write_item_id(index);
        });
        Encoding::write_header(*context_, TickHeader{TickOperation::end});
    }

    void operator()(In<TSB<SCHEMA>> *input, EvaluationTime now) {
        if (!input->valid()) {
            return;
        }

        input->for_each_updated([&](item_id_t index) {
            const auto &item = (*input)[index];
            write_child(item, TickOperation::tick, now, [&] { write_item_id(index); });
        });
        Encoding::write_header(*context_, TickHeader{TickOperation::end});
    }

    void operator()(In<TSS<SCALAR>> *input, EvaluationTime) {
        const auto &type = static_cast<const TimeSeriesSetType &>(input->runtime_type().type()).item_type();
        input->for_each_added([&](const auto &key) {
            Encoding::write_header(*context_, TickHeader{TickOperation::add});
            write_scalar(key, type);
        });
        input->for_each_removed([&](const auto &key) {
            Encoding::write_header(*context_, TickHeader{TickOperation::remove});
            write_scalar(key, type);
        });
        Encoding::write_header(*context_, TickHeader{TickOperation::end});
    }

    template <typename ITEM, WindowPeriodArgument PERIOD, WindowPeriodArgument MINIMUM, auto... PROPERTIES>
    void operator()(In<TSW<ITEM, PERIOD, MINIMUM, PROPERTIES...>> *input, EvaluationTime) {
        const auto clear = input->cleared();
        const auto removed_count = input->runtime_type().removed_count(input->input_data().data());
        auto added_count = std::size_t{};
        input->for_each_added_time_value([&](EvaluationTime, const Scalar<ITEM> &) { ++added_count; });
        if (!std::in_range<std::uint32_t>(removed_count) || !std::in_range<std::uint32_t>(added_count)) {
            throw std::length_error{"TSW tick exceeds the supported delta size"};
        }

        Encoding::write_integer(*context_, static_cast<std::uint8_t>(clear));
        Encoding::write_integer(*context_, static_cast<std::uint32_t>(removed_count));
        input->for_each_removed_time_value([&](EvaluationTime time, const Scalar<ITEM> &value) {
            Encoding::write_integer(*context_, time.time_since_epoch().count());
            write_scalar(value);
        });
        Encoding::write_integer(*context_, static_cast<std::uint32_t>(added_count));
        input->for_each_added_time_value([&](EvaluationTime time, const Scalar<ITEM> &value) {
            Encoding::write_integer(*context_, time.time_since_epoch().count());
            write_scalar(value);
        });

        const auto period = input->runtime_type().window_type().period().value();
        if (!period) {
            throw std::logic_error{"cannot serialize a TSW with an unresolved period"};
        }
        if (period->is_duration()) {
            Encoding::write_integer(*context_, input->warmup_start().time_since_epoch().count());
            Encoding::write_integer(*context_, static_cast<std::uint8_t>(input->warmup_complete()));
        }
    }

    void operator()(In<TSD<SCALAR, TS_T>> *input, EvaluationTime now) {
        const auto &type =
            static_cast<const TimeSeriesDictionaryType &>(input->runtime_type().type()).key_type();
        input->for_each_removed([&](const auto &key) {
            Encoding::write_header(*context_, TickHeader{TickOperation::remove});
            write_scalar(key, type);
        });

        input->for_each_added([&](const auto &key) {
            const auto item = (*input)[key];
            write_child(item, TickOperation::add, now, [&] { write_scalar(key, type); });
        });
        input->for_each_updated([&](const auto &key) {
            const auto item = (*input)[key];
            write_child(item, TickOperation::tick, now, [&] { write_scalar(key, type); });
        });
        Encoding::write_header(*context_, TickHeader{TickOperation::end});
    }

    void operator()(In<REF<TS_T>> *, EvaluationTime) {
        throw std::invalid_argument{"retained reference time series ticks are not supported"};
    }

    void operator()(In<TS_T> *input, EvaluationTime) {
        if (input->valid()) {
            Encoding::write_time_series(*input, *context_, *memory_, *dispatch_);
        }
    }

  private:
    void write_item_id(item_id_t index) {
        static_assert(sizeof(item_id_t) == sizeof(std::uint32_t));
        Encoding::write_integer(*context_, index);
    }

    template <typename Input, typename WriteIdentity>
    void write_child(const Input &input, TickOperation operation, EvaluationTime now,
                     WriteIdentity &&write_identity) {
        const auto valid = input.valid();
        Encoding::write_header(*context_, TickHeader{operation, valid});
        write_identity();
        if (valid) {
            write_payload(input, now);
        }
    }

    template <typename Input> void write_payload(const Input &input, EvaluationTime now) {
        input.visit(ddv::serial{std::ref(*this)}, now);
    }

    template <typename T> void write_scalar(const Scalar<T> &value) {
        Encoding::write_scalar(*context_, value);
    }

    template <typename T> void write_scalar(const Scalar<T> &value, const ScalarType &type) {
        Encoding::write_scalar(*context_, value, type);
    }

    typename Encoding::WriteContext *context_;
    allocator *memory_;
    const TimeSeriesDispatch<TimeSeriesTickOperations> *dispatch_;
};

template <typename Encoding> class TimeSeriesTickReplay {
  public:
    TimeSeriesTickReplay(typename Encoding::ReadContext &context,
                         const TimeSeriesDispatch<TimeSeriesTickOperations> &dispatch,
                         QueueMode mode = QueueMode::standard,
                         const TimeSeriesDispatch<TimeSeriesQueueOperations> *queue_dispatch = nullptr)
        : context_{&context}, dispatch_{&dispatch}, mode_{mode},
          queue_dispatch_{context.consuming() ? (queue_dispatch != nullptr
                                         ? queue_dispatch
                                         : &TimeSeriesDispatch<TimeSeriesQueueOperations>::instance())
                                  : nullptr} {}

    template <typename Variable>
    void apply_erased(const TimeSeriesType &type, const Out<Variable> &output) {
        const auto header = Encoding::read_header(*context_);
        if (header.operation != TickOperation::tick) {
            throw std::logic_error{"time series tick record does not start with a tick header"};
        }
        apply_payload(type, output, header);
        if (failure_) {
            std::rethrow_exception(failure_);
        }
    }

  private:
    template <typename Output> void apply_payload(const TimeSeriesType &type, const Output &output,
                                                  TickHeader header) {
        output.visit([&](const auto *typed) { apply_concrete(type, *typed, header); }, ddv::noop);
    }

    template <typename Output> void apply_child(const TimeSeriesType &type, const Output &output,
                                                TickHeader header) {
        if (header.operation != TickOperation::add && header.operation != TickOperation::tick) {
            throw std::logic_error{"invalid time series collection entry"};
        }
        if (header.operation == TickOperation::add && !header.valid && !output.valid()) {
            return;
        }
        if (failure_) {
            discard_child(type, header);
            return;
        }
        apply_payload(type, output, header);
    }

    void apply_concrete(const TimeSeriesType &type, const Out<TS<SCALAR>> &output, TickHeader header) {
        const auto &value_type = type_cast<TimeSeriesValueType>(type);
        if (mode_ == QueueMode::batch) {
            if (!context_->consuming()) {
                throw std::logic_error{"batch queue mode requires consuming tick replay"};
            }
            apply_batch_leaf(value_type, output, header);
            return;
        }
        if (!header.valid) {
            mutate([&] { output.invalidate(); });
            return;
        }

        visit_scalar(value_type.value_type(), [&](auto value, auto *owned) {
            mutate([&] {
                if (owned != nullptr) {
                    output.set_value(std::move(*owned));
                } else {
                    output.set_value(value);
                }
            });
        });
    }

    template <typename Owner> struct BatchListConstruction {
        const Scalar<> *value;
        Owner owned;
    };

    template <typename Owner>
    static void construct_batch_item(void *context, const ScalarRuntimeType &runtime_type, void *destination,
                                     allocator &memory) {
        auto &construction = *static_cast<BatchListConstruction<Owner> *>(context);
        if (construction.owned == nullptr) {
            runtime_type.construct_from_input(destination, *construction.value, memory);
            return;
        }

        runtime_type.construct_initial_value(destination);
        auto rollback = util::scope_exit{[&]() noexcept { runtime_type.destroy(destination, memory); }};
        std::move(*construction.owned).move_to(runtime_type, destination);
        rollback.release();
    }

    template <typename Owner>
    static void construct_batch_list(void *context, const ScalarRuntimeType &runtime_type, void *destination,
                                     allocator &memory) {
        auto &construction = *static_cast<BatchListConstruction<Owner> *>(context);
        const auto &list_type = static_cast<const ScalarListRuntimeType &>(runtime_type);
        list_type.construct_initial_value(destination);
        auto rollback = util::scope_exit{[&]() noexcept { list_type.destroy(destination, memory); }};
        list_type.emplace_back_with(destination, memory, {&construction, &construct_batch_item<Owner>});
        rollback.release();
    }

    void apply_batch_leaf(const TimeSeriesValueType &value_type, const Out<TS<SCALAR>> &output, TickHeader header) {
        const auto *list_type = type_cast<ListScalarType>(&value_type.value_type());
        if (list_type == nullptr) {
            throw std::invalid_argument{"batch queue leaves require a scalar list"};
        }
        if (!header.valid) {
            mutate([&] { output.invalidate(); });
            return;
        }

        const auto &scalar_runtime_type = static_cast<const TimeSeriesValueRuntimeType &>(output.runtime_type())
                                              .scalar_runtime_type();
        const auto &list_runtime_type = static_cast<const ScalarListRuntimeType &>(scalar_runtime_type);
        visit_scalar(list_type->item_type(), [&](auto value, auto *owned) {
            const auto erased = Scalar<>::from(value);
            mutate([&] {
                auto &state = output.output_state();
                const auto append = output.valid() && output.last_updated() == state.evaluation_time();
                auto construction = BatchListConstruction<decltype(owned)>{&erased, owned};
                if (append) {
                    list_runtime_type.emplace_back_with(state.mutable_data(), state.allocator(),
                                                        {&construction, &construct_batch_item<decltype(owned)>});
                    state.publish();
                    return;
                }

                (void)scalar_runtime_type.assign_with(
                    state.mutable_data(), {&construction, &construct_batch_list<decltype(owned)>}, false);
                state.publish();
            });
        });
    }

    void apply_concrete(const TimeSeriesType &type, const Out<TSL<TS_T, SIZE>> &output, TickHeader header) {
        const auto &list_type = type_cast<TimeSeriesListType>(type);
        const auto sparse = list_type.item_count() == std::dynamic_extent;
        if (!header.valid) {
            mutate([&] { output.invalidate(); });
            return;
        }
        if (sparse && !output.valid()) {
            mutate([&] { output.clear(); });
        }

        for (;;) {
            const auto item_header = Encoding::read_header(*context_);
            if (item_header.operation == TickOperation::end) {
                break;
            }
            if (item_header.operation == TickOperation::remove) {
                if (!sparse) {
                    throw std::logic_error{"a fixed list tick cannot remove an item"};
                }
                const auto item_id = read_item_id();
                mutate([&] { (void)output.erase(item_id); });
                continue;
            }
            if (item_header.operation != TickOperation::tick && item_header.operation != TickOperation::add) {
                throw std::logic_error{"invalid list tick entry"};
            }
            if (item_header.operation == TickOperation::add && !sparse) {
                throw std::logic_error{"a fixed list tick cannot add an item"};
            }
            const auto item_id = read_item_id();
            apply_child_at(list_type.item_type(item_id), output, item_id, item_header);
        }
    }

    void apply_concrete(const TimeSeriesType &type, const Out<TSB<SCHEMA>> &output, TickHeader header) {
        const auto &bundle_type = type_cast<TimeSeriesBundleType>(type);
        if (!header.valid) {
            mutate([&] { output.invalidate(); });
            return;
        }

        for (;;) {
            const auto item_header = Encoding::read_header(*context_);
            if (item_header.operation == TickOperation::end) {
                break;
            }
            if (item_header.operation != TickOperation::tick) {
                throw std::logic_error{"invalid bundle tick entry"};
            }
            const auto item_id = read_item_id();
            apply_child_at(bundle_type.item_type(item_id), output, item_id, item_header);
        }
    }

    void apply_concrete(const TimeSeriesType &type, const Out<TSS<SCALAR>> &output, TickHeader header) {
        const auto &set_type = type_cast<TimeSeriesSetType>(type);
        if (!header.valid) {
            mutate([&] { output.invalidate(); });
            return;
        }
        if (!output.valid()) {
            mutate([&] { output.clear(); });
        }

        for (;;) {
            const auto entry_header = Encoding::read_header(*context_);
            if (entry_header.operation == TickOperation::end) {
                break;
            }
            if (entry_header.operation != TickOperation::add && entry_header.operation != TickOperation::remove) {
                throw std::logic_error{"invalid TSS tick entry"};
            }
            visit_scalar(set_type.item_type(), [&](auto key, auto *) {
                const auto key_value = Scalar<>::from(key);
                mutate([&] {
                    if (entry_header.operation == TickOperation::add) {
                        output.insert(key_value);
                    } else {
                        output.erase(key_value);
                    }
                });
            });
        }
    }

    template <typename ITEM, WindowPeriodArgument PERIOD, WindowPeriodArgument MINIMUM, auto... PROPERTIES>
    void apply_concrete(const TimeSeriesType &,
                        const Out<TSW<ITEM, PERIOD, MINIMUM, PROPERTIES...>> &output, TickHeader header) {
        const auto &window_runtime = static_cast<const TimeSeriesWindowRuntimeType &>(output.runtime_type());
        const auto period = window_runtime.window_type().period().value();
        if (!period || !period->is_count()) {
            throw std::invalid_argument{"duration TSW ticks cannot be replayed into ordinary outputs"};
        }
        if (!header.valid) {
            mutate([&] { output.invalidate(); });
            return;
        }

        const auto clear_flag = Encoding::template read_integer<std::uint8_t>(*context_);
        if (clear_flag > 1) {
            throw std::logic_error{"invalid count TSW clear flag"};
        }
        const auto clear = clear_flag != 0;
        const auto queued = queue_dispatch_ != nullptr;
        const auto removed_count = queued ? std::uint32_t{}
                                          : Encoding::template read_integer<std::uint32_t>(*context_);
        if (removed_count > static_cast<std::uint64_t>(period->value) ||
            (!clear && removed_count > window_runtime.observation_count(output.output_state().data()))) {
            throw std::logic_error{"invalid count TSW removals"};
        }
        if (!queued) {
            for (auto index = std::uint32_t{}; index < removed_count; ++index) {
                (void)Encoding::template read_integer<EvaluationTime::duration::rep>(*context_);
                if (!visit_scalar(window_runtime.window_type().item_type(), [](auto &&...) {})) {
                    throw std::logic_error{"count TSW removal contains an unreadable scalar"};
                }
            }
        }
        const auto addition_count = Encoding::template read_integer<std::uint32_t>(*context_);
        if (addition_count > static_cast<std::uint64_t>(period->value) ||
            (queued && addition_count > 1)) {
            throw std::logic_error{"invalid count TSW delta"};
        }

        auto single = std::optional<TimeSeriesWindowObservation>{};
        auto multiple = std::vector<TimeSeriesWindowObservation>{};
        if (addition_count > 1) {
            multiple.reserve(addition_count);
        }
        const auto &window_type = window_runtime.window_type();
        for (auto index = std::uint32_t{}; index < addition_count; ++index) {
            const auto time = queued
                                  ? output.output_state().evaluation_time()
                                  : EvaluationTime{EvaluationTime::duration{
                                        Encoding::template read_integer<EvaluationTime::duration::rep>(*context_)}};
            const auto read = visit_scalar(window_type.item_type(), [&](auto value, auto *owned) {
                auto owner = owned == nullptr
                                 ? ScalarValue<>{Scalar<>::from(value), output.output_state().allocator()}
                                 : ScalarValue<>{std::move(*owned)};
                auto observation = TimeSeriesWindowObservation{std::move(owner), time};
                if (addition_count == 1) {
                    single.emplace(std::move(observation));
                } else {
                    multiple.emplace_back(std::move(observation));
                }
            });
            if (!read) {
                throw std::logic_error{"count TSW delta contains an unreadable scalar"};
            }
        }

        auto added = single ? std::span<TimeSeriesWindowObservation>{std::addressof(*single), 1}
                            : std::span<TimeSeriesWindowObservation>{multiple};
        if (queued) {
            mutate([&] {
                if (clear) {
                    window_runtime.clear(output.output_state());
                }
                if (single) {
                    window_runtime.push(output.output_state(), std::move(single->value));
                }
            });
            return;
        }

        mutate([&] {
            window_runtime.apply_delta(output.output_state(), clear, removed_count, added, std::nullopt, true);
        });
    }

    void apply_concrete(const TimeSeriesType &type, const Out<TSD<SCALAR, TS_T>> &output, TickHeader header) {
        const auto &dictionary_type = type_cast<TimeSeriesDictionaryType>(type);
        if (!header.valid) {
            mutate([&] { output.invalidate(); });
            return;
        }
        if (!output.valid()) {
            mutate([&] { output.clear(); });
        }

        for (;;) {
            const auto entry_header = Encoding::read_header(*context_);
            if (entry_header.operation == TickOperation::end) {
                break;
            }
            if (entry_header.operation != TickOperation::add && entry_header.operation != TickOperation::tick &&
                entry_header.operation != TickOperation::remove) {
                throw std::logic_error{"invalid TSD tick entry"};
            }
            const auto key_read = visit_scalar(dictionary_type.key_type(), [&](auto key, auto *) {
                const auto key_value = Scalar<>::from(key);
                if (failure_) {
                    return;
                }
                if (entry_header.operation == TickOperation::remove) {
                    mutate([&] { output.erase(key_value); });
                    return;
                }

                auto child = [&]() -> std::optional<Out<TS_T>> {
                    try {
                        return output[key_value];
                    } catch (...) {
                        if (!context_->consuming()) {
                            throw;
                        }
                        record_failure();
                        discard_child(dictionary_type.value_type(), entry_header);
                        return std::nullopt;
                    }
                }();
                if (child) {
                    apply_child(dictionary_type.value_type(), *child, entry_header);
                }
            });
            if (!key_read && entry_header.operation != TickOperation::remove) {
                discard_child(dictionary_type.value_type(), entry_header);
            }
        }
    }

    void apply_concrete(const TimeSeriesType &, const Out<REF<TS_T>> &, TickHeader) {
        throw std::invalid_argument{"retained reference time series ticks are not supported"};
    }

    void apply_concrete(const TimeSeriesType &, const Out<TS_T> &output, TickHeader header) {
        if (!header.valid) {
            mutate([&] { output.invalidate(); });
            return;
        }
        const auto &runtime_type = output.runtime_type();
        if (context_->consuming()) {
            const auto *operations = queue_dispatch_->find(runtime_type, &TimeSeriesQueueOperations::has_apply);
            if (operations == nullptr) {
                throw std::invalid_argument{"no queue apply operation is registered for this time series runtime"};
            }
            mutate([&] { operations->apply(Encoding::reader(*context_), output.output_state()); });
            return;
        }
        if (Encoding::replay_time_series(*context_, *dispatch_, runtime_type, output.output_state())) {
            return;
        }
        throw std::invalid_argument{"no tick replay operation is registered for this time series representation"};
    }

    template <typename Function> bool visit_scalar(const ScalarType &type, Function &&function) {
        if (failure_) {
            discard_scalar(type);
            return false;
        }

        try {
            return Encoding::visit_scalar(*context_, type, std::forward<Function>(function),
                                          std::addressof(failure_));
        } catch (...) {
            if (!context_->consuming()) {
                throw;
            }
            record_failure();
            return false;
        }
    }

    template <typename Function> void mutate(Function &&function) {
        if (failure_) {
            return;
        }
        try {
            std::invoke(std::forward<Function>(function));
        } catch (...) {
            if (!context_->consuming()) {
                throw;
            }
            record_failure();
        }
    }

    void record_failure() noexcept {
        if (!failure_) {
            failure_ = std::current_exception();
        }
    }

    template <typename Output> void apply_child_at(const TimeSeriesType &type, const Output &output, item_id_t item_id,
                                                   TickHeader header) {
        if (failure_) {
            discard_child(type, header);
            return;
        }
        auto child = [&]() -> std::optional<decltype(output[item_id])> {
            try {
                return output[item_id];
            } catch (...) {
                if (!context_->consuming()) {
                    throw;
                }
                record_failure();
                return std::nullopt;
            }
        }();
        if (!child) {
            discard_child(type, header);
            return;
        }
        apply_child(type, *child, header);
    }

    void discard_child(const TimeSeriesType &type, TickHeader header) {
        Encoding::discard_child(Encoding::reader(*context_), *dispatch_, mode_, queue_dispatch_, type, header);
    }

    void discard_scalar(const ScalarType &type) {
        Encoding::discard_scalar(Encoding::reader(*context_), *dispatch_, mode_, queue_dispatch_, type);
    }

    item_id_t read_item_id() { return Encoding::template read_integer<item_id_t>(*context_); }

    typename Encoding::ReadContext *context_;
    const TimeSeriesDispatch<TimeSeriesTickOperations> *dispatch_;
    QueueMode mode_;
    const TimeSeriesDispatch<TimeSeriesQueueOperations> *queue_dispatch_;
    std::exception_ptr failure_;
};

class QueueTickApply {
  public:
    QueueTickApply(util::buffer_reader &reader, QueueMode mode) noexcept;
    bool apply(OutputState &output);

  private:
    util::buffer_reader *reader_;
    QueueMode mode_;
};

class QueueMessageReader {
  public:
    explicit QueueMessageReader(util::buffer buffer);

    // Skips aborted frames, leaves the next message unread, and defers malformed-frame errors to next_target().
    bool has_pending_target() noexcept;
    std::optional<std::uint32_t> next_target();
    bool apply(OutputState &output, QueueMode mode);
    bool discard(const TimeSeriesType &type, QueueMode mode = QueueMode::standard);
    // Returns a handle at the reader position, including when no bytes are committed. Writers use the block's write
    // position and retain the chain independently of the reader.
    util::buffer current_block();

  private:
    struct Frame {
        QueueMessageHeader header;
        util::buffer body;
        std::size_t extent;
    };

    std::optional<Frame> next_frame();

    util::buffer_reader reader_;
};

class QueueMessageWriter {
  public:
    // The runtime type must outlive each write call. The writer must share the destination chain with its reader.
    QueueMessageWriter(util::concurrent_buffer_writer writer, std::size_t target,
                       const TimeSeriesRuntimeType &runtime_type, allocator memory = {},
                       QueueMode mode = QueueMode::standard);

    // Copies share the destination chain. Copy only when the source is not being mutated.
    QueueMessageWriter(const QueueMessageWriter &other)
        : writer_{other.writer_}, target_{other.target_}, runtime_type_{other.runtime_type_}, memory_{other.memory_},
          mode_{other.mode_} {}
    QueueMessageWriter &operator=(const QueueMessageWriter &) = delete;

    // Write one framed message. Root SKIP returns false without reserving a frame.
    bool write(const literal::TimeSeriesLiteral &literal);

  private:
    std::optional<std::size_t> project(const literal::TimeSeriesLiteral &literal);

    util::concurrent_buffer_writer writer_;
    std::uint32_t target_;
    const TimeSeriesRuntimeType *runtime_type_;
    allocator memory_;
    QueueMode mode_;
};

} // namespace details

template <typename Encoding> class BasicTimeSeriesTickWriter {
  public:
    explicit BasicTimeSeriesTickWriter(util::buffer buffer, allocator memory = {})
        : writer_{std::move(buffer)}, memory_{memory} {}

    template <typename Variable, auto... Properties, typename... ContextArguments>
    // Write a change made at `now`. The caller supplies the evaluation time
    // so an older invalidation is not recorded again when another input ticks.
    bool write(const In<Variable, Properties...> &input, EvaluationTime now,
               ContextArguments &&...context_arguments) {
        const auto &type = input.runtime_type().type();
        const auto &dispatch = TimeSeriesDispatch<TimeSeriesTickOperations>::instance();

        try {
            auto writer = ScalarBufferWriteContext{writer_};
            auto context = typename Encoding::WriteContext{
                writer, memory_, std::forward<ContextArguments>(context_arguments)...};
            auto write = details::TimeSeriesTickWrite<Encoding>{context, memory_, dispatch};
            const auto written = write.write(input, now);
            if (!written) {
                return false;
            }
        } catch (...) {
            const auto failure = std::current_exception();
            try {
                Encoding::rollback(writer_, type, dispatch);
            } catch (...) {
                std::terminate();
            }
            std::rethrow_exception(failure);
        }

        writer_.commit();
        return true;
    }

  private:
    util::buffer_writer writer_;
    allocator memory_;
};

using TimeSeriesTickWriter = BasicTimeSeriesTickWriter<details::NativeTickEncoding>;
using WireTimeSeriesTickWriter = BasicTimeSeriesTickWriter<details::WireTickEncoding>;

class TimeSeriesTickReader {
  public:
    TimeSeriesTickReader(util::buffer buffer, const TimeSeriesType &type)
        : reader_{std::move(buffer)}, type_{&type} {}

    ~TimeSeriesTickReader() {
        if (discard_failed_) {
            return;
        }

        try {
            while (has_next()) {
                discard();
            }
        } catch (...) {
            std::terminate();
        }
    }

    // The reader releases unread records on destruction.
    bool has_next() { return !reader_.readable().empty(); }

    template <typename Variable> bool replay(const Out<Variable> &output) {
        if (!has_next()) {
            return false;
        }

        auto replay_buffer = reader_.fork();
        try {
            auto context = NativeTickReadContext{replay_buffer, false};
            auto replay = details::TimeSeriesTickReplay<details::NativeTickEncoding>{
                context, TimeSeriesDispatch<TimeSeriesTickOperations>::instance()};
            replay.apply_erased(*type_, output);
        } catch (...) {
            try {
                discard_record();
            } catch (...) {
                discard_failed_ = true;
            }
            throw;
        }

        try {
            discard_record();
        } catch (...) {
            discard_failed_ = true;
            throw;
        }
        return true;
    }

    bool discard() {
        if (!has_next()) {
            return false;
        }

        try {
            discard_record();
        } catch (...) {
            discard_failed_ = true;
            throw;
        }
        return true;
    }

  private:
    void discard_record() {
        details::TimeSeriesTickDiscard{reader_, TimeSeriesDispatch<TimeSeriesTickOperations>::instance()}.apply(*type_);
    }

    util::buffer_reader reader_;
    const TimeSeriesType *type_;
    bool discard_failed_{};
};

} // namespace hg
