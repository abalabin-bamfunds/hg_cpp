#pragma once

#include <hg/scalar/data.hpp>
#include <hg/time_series/cpp_runtime_type.hpp>
#include <hg/time_series/time_series_runtime_type.hpp>
#include <hg/time_series/tsw/tsw_type.hpp>
#include <hg/time_series/tsw/tsw_storage.hpp>
#include <hg/type/time_series_window_type.hpp>

#include <optional>
#include <span>

namespace hg {

class TimeSeriesWindowRuntimeType : public TimeSeriesRuntimeType {
  public:
    TimeSeriesWindowRuntimeType(const TimeSeriesWindowType &type, const ScalarRuntimeType &item) noexcept;

    const TimeSeriesWindowType &window_type() const noexcept {
        return static_cast<const TimeSeriesWindowType &>(type());
    }

    bool all_valid(const TimeSeriesState &last_updated, const void *value) const noexcept override;
    void copy_tick(const TimeSeriesInputData &input, OutputState &output) const override;
    void copy(const TimeSeriesInputData &input, OutputState &output) const override;
    void invalidate_output(const OutputState &output) const override;
    void construct_initial_value(void *destination) const noexcept override;
    void construct_runtime_value(void *destination, allocator &memory) const override;
    void destroy_value(void *value, allocator &memory) const noexcept override;
    details::ReferenceSampleFactory reference_sample_factory() const noexcept override;

    // Engine operations for `to_window()` and replay providers. Every operation uses the output's evaluation time
    // and allocator and publishes through its normal containing-output path.
    void push(OutputState &output, const ScalarData &value) const;
    void push(OutputState &output, ScalarValue<> value) const;
    void clear(OutputState &output) const;
    void expire(OutputState &output) const;
    void update_readiness(OutputState &output) const;
    std::optional<EvaluationTime> next_deadline(const OutputState &output) const noexcept;
    void append_at(OutputState &output, const ScalarData &value, EvaluationTime observation_time) const;
    void apply_delta(OutputState &output, bool cleared, std::size_t removed_prefix,
                     std::span<TimeSeriesWindowObservation> added,
                     std::optional<EvaluationTime> warmup_start, bool warmup_complete) const;

    virtual std::size_t observation_count(const void *value) const noexcept;
    virtual ScalarData observation(const void *value, std::size_t index) const;
    virtual EvaluationTime observation_time(const void *value, std::size_t index) const;
    virtual std::size_t added_count(const void *value) const noexcept;
    virtual ScalarData added_observation(const void *value, std::size_t index) const;
    virtual EvaluationTime added_time(const void *value, std::size_t index) const;
    virtual std::size_t removed_count(const void *value) const noexcept;
    virtual ScalarData removed_observation(const void *value, std::size_t index) const;
    virtual EvaluationTime removed_time(const void *value, std::size_t index) const;
    virtual bool cleared(const void *value) const noexcept;
    virtual EvaluationTime warmup_start(const void *value) const noexcept;
    virtual bool ready(const void *value) const noexcept;
    const ScalarRuntimeType &item_runtime_type() const noexcept { return *item_; }
  protected:
    TimeSeriesWindowRuntimeType(const TimeSeriesWindowType &type, const ScalarRuntimeType &item,
                                std::size_t value_size, std::size_t value_alignment,
                                bool uses_variable_memory, bool requires_finalization,
                                bool supports_byte_copy_initialization) noexcept;

  private:
    using Storage = details::time_series_window_storage;

    struct SlotLayout {
        util::runtime_item_layout bunch;
        std::size_t value_offset;
    };

    static SlotLayout make_slot_layout(const ScalarRuntimeType &item) noexcept;
    const details::time_series_window_slot &observation_slot(const Storage &window,
                                                              std::size_t logical_slot) const noexcept;
    ScalarData observation_data(const Storage &window, std::size_t logical_slot) const noexcept;
    void begin_change(Storage &window, EvaluationTime time) const noexcept;
    void ensure_capacity(Storage &window, std::size_t required, allocator &memory) const;
    void remove_prefix(Storage &window, std::size_t count) const noexcept;
    void append(Storage &window, const ScalarData &value, EvaluationTime time) const;
    void append(Storage &window, ScalarValue<> value, EvaluationTime time) const;
    void require_count_window() const;
    Storage &storage(void *value) const noexcept { return *static_cast<Storage *>(value); }
    const Storage &storage(const void *value) const noexcept { return *static_cast<const Storage *>(value); }
    void *scalar_storage(void *slot) const noexcept;

    const ScalarRuntimeType *item_;
    SlotLayout layout_;
};

const TimeSeriesWindowRuntimeType &time_series_window_runtime_type(const TimeSeriesWindowType &type,
                                                                   const ScalarRuntimeType &item);

} // namespace hg

namespace hg::details {

template <typename Item, WindowPeriodArgument Period, WindowPeriodArgument Minimum, auto... Properties>
struct CppTimeSeriesRuntimeType<TSW<Item, Period, Minimum, Properties...>> {
    static const TimeSeriesRuntimeType &get(const TimeSeriesType &type) {
        const auto &window = static_cast<const TimeSeriesWindowType &>(type);
        return time_series_window_runtime_type(window, cpp_scalar_runtime_type<Item>());
    }
};

} // namespace hg::details
