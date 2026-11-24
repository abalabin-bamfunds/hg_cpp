#pragma once

#include <hg/allocator.hpp>
#include <hg/export.hpp>
#include <hg/scalar/buffer_operations.hpp>
#include <hg/time_series/dispatch.hpp>
#include <hg/time_series/time_series_input.hpp>
#include <hg/time_series/time_series_output.hpp>

#include <concepts>
#include <functional>
#include <utility>

namespace hg {

class NativeTickWriteContext;
class NativeTickReadContext;
class WireTickWriteContext;
class WireTickReadContext;

struct TimeSeriesTickOperations {
    using NativeWrite = std::function<void(const In<TS_T> &, NativeTickWriteContext &, allocator &)>;
    using WireWrite = std::function<void(const In<TS_T> &, WireTickWriteContext &, allocator &)>;
    using NativeReplay = std::function<void(NativeTickReadContext &, OutputState &)>;
    using WireReplay = std::function<void(WireTickReadContext &, OutputState &)>;
    using NativeDiscard = std::function<void(const TimeSeriesType &, NativeTickReadContext &)>;

    template <typename Series, typename Function> static TimeSeriesTickOperations for_write(Function &&function) {
        auto operations = TimeSeriesTickOperations{};
        operations.set_write<Series>(std::forward<Function>(function));
        return operations;
    }

    template <typename Output, typename Function> static TimeSeriesTickOperations for_replay(Function &&function) {
        auto operations = TimeSeriesTickOperations{};
        operations.set_replay<Output>(std::forward<Function>(function));
        return operations;
    }

    template <typename Function> static TimeSeriesTickOperations for_discard(Function &&function) {
        auto operations = TimeSeriesTickOperations{};
        operations.set_discard(std::forward<Function>(function));
        return operations;
    }

    template <typename Series, typename Output = Out<Series>, typename WriteHandler, typename ReplayHandler,
              typename DiscardHandler>
    static TimeSeriesTickOperations for_type(WriteHandler &&write, ReplayHandler &&replay,
                                             DiscardHandler &&discard) {
        auto operations = TimeSeriesTickOperations{};
        operations.set_write<Series>(std::forward<WriteHandler>(write));
        operations.set_replay<Output>(std::forward<ReplayHandler>(replay));
        operations.set_discard(std::forward<DiscardHandler>(discard));
        return operations;
    }

    template <typename Series, typename Function> bool set_write(Function &&function) {
        if (native_write_ || wire_write_) {
            return false;
        }
        auto handler = std::decay_t<Function>{std::forward<Function>(function)};
        auto native = typed_write<Series, NativeTickWriteContext>(handler);
        auto wire = typed_write<Series, WireTickWriteContext>(handler);
        native_write_ = std::move(native);
        wire_write_ = std::move(wire);
        return true;
    }

    template <typename Output, typename Function> bool set_replay(Function &&function) {
        if (native_replay_ || wire_replay_) {
            return false;
        }
        auto handler = std::decay_t<Function>{std::forward<Function>(function)};
        auto native = typed_replay<Output, NativeTickReadContext>(handler);
        auto wire = typed_replay<Output, WireTickReadContext>(handler);
        native_replay_ = std::move(native);
        wire_replay_ = std::move(wire);
        return true;
    }

    template <typename Function> bool set_discard(Function &&function) {
        if (native_discard_) {
            return false;
        }
        native_discard_ = NativeDiscard{std::forward<Function>(function)};
        return true;
    }

    bool has_write() const noexcept { return static_cast<bool>(native_write_); }
    bool has_wire_write() const noexcept { return static_cast<bool>(wire_write_); }
    bool has_replay() const noexcept { return static_cast<bool>(native_replay_); }
    bool has_wire_replay() const noexcept { return static_cast<bool>(wire_replay_); }
    bool has_discard() const noexcept { return static_cast<bool>(native_discard_); }

    void write(const In<TS_T> &input, NativeTickWriteContext &writer, allocator &memory) const {
        native_write_(input, writer, memory);
    }

    void write_wire(const In<TS_T> &input, WireTickWriteContext &writer, allocator &memory) const {
        wire_write_(input, writer, memory);
    }

    void replay(NativeTickReadContext &reader, OutputState &state) const { native_replay_(reader, state); }
    void replay_wire(WireTickReadContext &reader, OutputState &state) const { wire_replay_(reader, state); }
    void discard(const TimeSeriesType &type, NativeTickReadContext &reader) const { native_discard_(type, reader); }

  private:
    template <typename Series, typename Context, typename Function> static auto typed_write(Function function) {
        return std::function<void(const In<TS_T> &, Context &, allocator &)>{
            [function = std::move(function)](const In<TS_T> &input, Context &writer, allocator &memory) {
                std::invoke(function, input.template as<Series>(), writer, memory);
            }};
    }

    template <typename Output, typename Context, typename Function> static auto typed_replay(Function function) {
        return std::function<void(Context &, OutputState &)>{
            [function = std::move(function)](Context &reader, OutputState &state) {
                const auto erased = Out<TS_T>{TimeSeriesOutputBinding{state}};
                if constexpr (std::same_as<Output, Out<TS_T>>) {
                    std::invoke(function, reader, erased);
                } else {
                    const auto output = erased.template as_output<Output>();
                    std::invoke(function, reader, output);
                }
            }};
    }

    NativeWrite native_write_;
    WireWrite wire_write_;
    NativeReplay native_replay_;
    WireReplay wire_replay_;
    NativeDiscard native_discard_;
};

template <> HG_EXPORT TimeSeriesDispatch<TimeSeriesTickOperations> &
TimeSeriesDispatch<TimeSeriesTickOperations>::instance() noexcept;

} // namespace hg
