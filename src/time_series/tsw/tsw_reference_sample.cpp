#include "tsw_reference_sample.hpp"

#include <hg/scalar/runtime_type.hpp>
#include <hg/time_series/tsw/tsw_type.hpp>
#include <hg/util/static_storage.hpp>

#include <cassert>
#include <exception>
#include <memory>
#include <ranges>
#include <stdexcept>
#include <vector>

namespace hg::details {
namespace {

class SampledTimeSeriesWindowRuntimeType;

struct SampledTimeSeriesWindow final : ReferenceSample {
    SampledTimeSeriesWindow(const TimeSeriesWindowType &type, ResolvedTimeSeries previous,
                            ResolvedTimeSeries current, EvaluationTime evaluation_time, allocator &memory);

    void retain() noexcept override { ++reference_count; }
    void release() noexcept override;
    TimeSeriesRuntimeType::ConstItem input() const noexcept override;
    ResolvedTimeSeries previous() const noexcept override { return previous_source; }

    const SampledTimeSeriesWindowRuntimeType *runtime_type{};
    std::size_t reference_count{1};
    ResolvedTimeSeries previous_source;
    ResolvedTimeSeries current_source;
    TimeSeriesState sampled_last_updated;
    bool target_changed{};
    bool previous_source_updated{};
    std::size_t removed_count{};
    std::size_t added_count{};
    bool is_cleared{};
    allocator memory;
};

class SampledTimeSeriesWindowRuntimeType final : public TimeSeriesWindowRuntimeType {
  public:
    explicit SampledTimeSeriesWindowRuntimeType(const TimeSeriesWindowType &type)
        : TimeSeriesWindowRuntimeType{type, resolve_default_scalar_runtime_type(type.item_type()),
                                      sizeof(SampledTimeSeriesWindow), alignof(SampledTimeSeriesWindow), false, false,
                                      false} {}

    static const SampledTimeSeriesWindowRuntimeType &for_type(const TimeSeriesWindowType &type);

    std::size_t observation_count(const void *value) const noexcept override;
    ScalarData observation(const void *value, std::size_t index) const override;
    EvaluationTime observation_time(const void *value, std::size_t index) const override;
    std::size_t added_count(const void *value) const noexcept override;
    ScalarData added_observation(const void *value, std::size_t index) const override;
    EvaluationTime added_time(const void *value, std::size_t index) const override;
    std::size_t removed_count(const void *value) const noexcept override;
    ScalarData removed_observation(const void *value, std::size_t index) const override;
    EvaluationTime removed_time(const void *value, std::size_t index) const override;
    bool cleared(const void *value) const noexcept override;
    EvaluationTime warmup_start(const void *value) const noexcept override;
    bool ready(const void *value) const noexcept override;

    void construct_initial_value(void *) const noexcept override { std::terminate(); }
    void destroy_value(void *value, allocator &) const noexcept override {
        static_cast<SampledTimeSeriesWindow *>(value)->release();
    }

    static const TimeSeriesWindowRuntimeType *source_runtime(const ResolvedTimeSeries &source) noexcept {
        return source.runtime_type == nullptr
                   ? nullptr
                   : static_cast<const TimeSeriesWindowRuntimeType *>(source.runtime_type);
    }

    static ScalarData observation(const ResolvedTimeSeries &source, std::size_t index) {
        const auto *runtime_type = source_runtime(source);
        if (runtime_type == nullptr || source.storage == nullptr) {
            throw std::out_of_range{"sampled time series window observation index is out of range"};
        }
        return runtime_type->observation(source.storage, index);
    }

    static EvaluationTime observation_time(const ResolvedTimeSeries &source, std::size_t index) {
        const auto *runtime_type = source_runtime(source);
        if (runtime_type == nullptr || source.storage == nullptr) {
            throw std::out_of_range{"sampled time series window observation index is out of range"};
        }
        return runtime_type->observation_time(source.storage, index);
    }

    static std::size_t observation_count(const ResolvedTimeSeries &source) noexcept {
        const auto *runtime_type = source_runtime(source);
        return runtime_type == nullptr || source.storage == nullptr ? 0
                                                                    : runtime_type->observation_count(source.storage);
    }

    static const SampledTimeSeriesWindow &sample(const void *value) noexcept {
        return *static_cast<const SampledTimeSeriesWindow *>(value);
    }
};

SampledTimeSeriesWindow::SampledTimeSeriesWindow(const TimeSeriesWindowType &type, ResolvedTimeSeries previous,
                                                 ResolvedTimeSeries current, EvaluationTime evaluation_time,
                                                 allocator &memory)
    : runtime_type{&SampledTimeSeriesWindowRuntimeType::for_type(type)}, previous_source{previous},
      current_source{current},
      sampled_last_updated{TimeSeriesState::from_validity_transition(
          evaluation_time, previous.last_updated.valid_before(evaluation_time), current.last_updated.valid())},
      memory{memory} {
    const auto *previous_runtime = SampledTimeSeriesWindowRuntimeType::source_runtime(previous_source);
    const auto *current_runtime = SampledTimeSeriesWindowRuntimeType::source_runtime(current_source);
    const auto previous_count = SampledTimeSeriesWindowRuntimeType::observation_count(previous_source);
    const auto current_count = SampledTimeSeriesWindowRuntimeType::observation_count(current_source);
    previous_source_updated = previous_source.last_updated.time() == evaluation_time;
    target_changed = previous_source.runtime_type != current_source.runtime_type ||
                     previous_source.storage != current_source.storage;
    const auto source_updated = current_source.last_updated.time() == evaluation_time;

    is_cleared = source_updated && current_runtime != nullptr && current_source.storage != nullptr &&
                 current_runtime->cleared(current_source.storage);

    if (!target_changed) {
        if (source_updated && current_runtime != nullptr && current_source.storage != nullptr) {
            removed_count = current_runtime->removed_count(current_source.storage);
            added_count = current_runtime->added_count(current_source.storage);
        }
        return;
    }

    if (previous_runtime != nullptr && previous_source.storage != nullptr) {
        if (previous_source_updated) {
            const auto previous_removed = previous_runtime->removed_count(previous_source.storage);
            const auto previous_added = previous_runtime->added_count(previous_source.storage);
            removed_count = previous_removed + previous_count - previous_added;
        } else {
            removed_count = previous_count;
        }
    }
    added_count = current_count;
}

TimeSeriesRuntimeType::ConstItem SampledTimeSeriesWindow::input() const noexcept {
    return {*runtime_type, sampled_last_updated, this};
}

void SampledTimeSeriesWindow::release() noexcept {
    if (--reference_count == 0) {
        memory.delete_object(this);
    }
}

const SampledTimeSeriesWindowRuntimeType &
SampledTimeSeriesWindowRuntimeType::for_type(const TimeSeriesWindowType &type) {
    struct Entry {
        const TimeSeriesWindowType *type;
        std::unique_ptr<SampledTimeSeriesWindowRuntimeType> runtime_type;
    };

    static auto entries = util::static_storage<std::vector<Entry>>{};
    auto &cache = entries.get();
    const auto found = std::ranges::find(cache, &type, &Entry::type);
    if (found != cache.end()) {
        return *found->runtime_type;
    }

    auto runtime_type = std::make_unique<SampledTimeSeriesWindowRuntimeType>(type);
    auto &result = *runtime_type;
    cache.push_back({&type, std::move(runtime_type)});
    return result;
}

std::size_t SampledTimeSeriesWindowRuntimeType::observation_count(const void *value) const noexcept {
    return observation_count(sample(value).current_source);
}

ScalarData SampledTimeSeriesWindowRuntimeType::observation(const void *value, std::size_t index) const {
    const auto &window = sample(value);
    if (index >= observation_count(window.current_source)) {
        throw std::out_of_range{"sampled time series window observation index is out of range"};
    }
    return observation(window.current_source, index);
}

EvaluationTime SampledTimeSeriesWindowRuntimeType::observation_time(const void *value, std::size_t index) const {
    const auto &window = sample(value);
    if (index >= observation_count(window.current_source)) {
        throw std::out_of_range{"sampled time series window observation index is out of range"};
    }
    return observation_time(window.current_source, index);
}

std::size_t SampledTimeSeriesWindowRuntimeType::added_count(const void *value) const noexcept {
    return sample(value).added_count;
}

ScalarData SampledTimeSeriesWindowRuntimeType::added_observation(const void *value, std::size_t index) const {
    const auto &window = sample(value);
    if (index >= window.added_count) {
        throw std::out_of_range{"sampled time series window added observation index is out of range"};
    }
    if (window.target_changed) {
        return observation(window.current_source, index);
    }
    const auto *runtime_type = source_runtime(window.current_source);
    assert(runtime_type != nullptr && window.current_source.storage != nullptr);
    return runtime_type->added_observation(window.current_source.storage, index);
}

EvaluationTime SampledTimeSeriesWindowRuntimeType::added_time(const void *value, std::size_t index) const {
    const auto &window = sample(value);
    if (index >= window.added_count) {
        throw std::out_of_range{"sampled time series window added observation index is out of range"};
    }
    if (window.target_changed) {
        return observation_time(window.current_source, index);
    }
    const auto *runtime_type = source_runtime(window.current_source);
    assert(runtime_type != nullptr && window.current_source.storage != nullptr);
    return runtime_type->added_time(window.current_source.storage, index);
}

std::size_t SampledTimeSeriesWindowRuntimeType::removed_count(const void *value) const noexcept {
    return sample(value).removed_count;
}

ScalarData SampledTimeSeriesWindowRuntimeType::removed_observation(const void *value, std::size_t index) const {
    const auto &window = sample(value);
    if (index >= window.removed_count) {
        throw std::out_of_range{"sampled time series window removed observation index is out of range"};
    }
    const auto *runtime_type = source_runtime(window.previous_source);
    if (runtime_type == nullptr || window.previous_source.storage == nullptr) {
        throw std::out_of_range{"sampled time series window removed observation index is out of range"};
    }
    if (!window.target_changed) {
        return runtime_type->removed_observation(window.previous_source.storage, index);
    }
    const auto previous_removed =
        window.previous_source_updated ? runtime_type->removed_count(window.previous_source.storage) : 0;
    if (index < previous_removed) {
        return runtime_type->removed_observation(window.previous_source.storage, index);
    }
    return runtime_type->observation(window.previous_source.storage, index - previous_removed);
}

EvaluationTime SampledTimeSeriesWindowRuntimeType::removed_time(const void *value, std::size_t index) const {
    const auto &window = sample(value);
    if (index >= window.removed_count) {
        throw std::out_of_range{"sampled time series window removed observation index is out of range"};
    }
    const auto *runtime_type = source_runtime(window.previous_source);
    if (runtime_type == nullptr || window.previous_source.storage == nullptr) {
        throw std::out_of_range{"sampled time series window removed observation index is out of range"};
    }
    if (!window.target_changed) {
        return runtime_type->removed_time(window.previous_source.storage, index);
    }
    const auto previous_removed =
        window.previous_source_updated ? runtime_type->removed_count(window.previous_source.storage) : 0;
    if (index < previous_removed) {
        return runtime_type->removed_time(window.previous_source.storage, index);
    }
    return runtime_type->observation_time(window.previous_source.storage, index - previous_removed);
}

bool SampledTimeSeriesWindowRuntimeType::cleared(const void *value) const noexcept {
    return sample(value).is_cleared;
}

EvaluationTime SampledTimeSeriesWindowRuntimeType::warmup_start(const void *value) const noexcept {
    const auto &source = sample(value).current_source;
    const auto *runtime_type = source_runtime(source);
    return runtime_type == nullptr || source.storage == nullptr ? MIN_DT : runtime_type->warmup_start(source.storage);
}

bool SampledTimeSeriesWindowRuntimeType::ready(const void *value) const noexcept {
    const auto &source = sample(value).current_source;
    const auto *runtime_type = source_runtime(source);
    return runtime_type != nullptr && source.storage != nullptr && runtime_type->ready(source.storage);
}

} // namespace

ReferenceSample *create_sampled_time_series_window(const TimeSeriesType &type, ResolvedTimeSeries previous,
                                                    ResolvedTimeSeries current, EvaluationTime evaluation_time,
                                                    allocator &memory) {
    if ((previous.runtime_type == nullptr || previous.storage == nullptr) &&
        (current.runtime_type == nullptr || current.storage == nullptr)) {
        return nullptr;
    }

    return memory.new_object<SampledTimeSeriesWindow>(static_cast<const TimeSeriesWindowType &>(type), previous,
                                                       current, evaluation_time, memory);
}

} // namespace hg::details
