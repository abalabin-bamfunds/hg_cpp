#include <hg/time_series/tsw/tsw_runtime_type.hpp>

#include <hg/scalar/scalar.hpp>
#include <hg/time_series/details/input_data.hpp>
#include <hg/time_series/output_state.hpp>
#include <hg/time_series/tsw/tsw_input.hpp>
#include <hg/type/type_registry.hpp>
#include <hg/util/scope_exit.hpp>
#include <hg/util/static_storage.hpp>
#include "tsw_reference_sample.hpp"

#include <algorithm>
#include <cassert>
#include <memory>
#include <memory_resource>
#include <ranges>
#include <stdexcept>
#include <vector>

namespace hg {
namespace {

using Storage = details::time_series_window_storage;
using Slot = details::time_series_window_slot;

} // namespace

TimeSeriesWindowRuntimeType::TimeSeriesWindowRuntimeType(const TimeSeriesWindowType &type,
                                                         const ScalarRuntimeType &item) noexcept
    : TimeSeriesWindowRuntimeType{type, item, sizeof(Storage), alignof(Storage), true,
                                  item.requires_finalization(), true} {}

TimeSeriesWindowRuntimeType::TimeSeriesWindowRuntimeType(const TimeSeriesWindowType &type,
                                                         const ScalarRuntimeType &item, std::size_t value_size,
                                                         std::size_t value_alignment, bool uses_variable_memory,
                                                         bool requires_finalization,
                                                         bool supports_byte_copy_initialization) noexcept
    : TimeSeriesRuntimeType{type, value_size, value_alignment, uses_variable_memory, requires_finalization,
                            supports_byte_copy_initialization},
      item_{&item}, layout_{make_slot_layout(item)} {}

TimeSeriesWindowRuntimeType::SlotLayout
TimeSeriesWindowRuntimeType::make_slot_layout(const ScalarRuntimeType &item) noexcept {
    const auto alignment = std::max(alignof(Slot), item.alignment());
    const auto value_offset = (sizeof(Slot) + item.alignment() - 1) / item.alignment() * item.alignment();
    return {util::runtime_item_layout{value_offset + item.size(), alignment}, value_offset};
}

std::size_t TimeSeriesWindowRuntimeType::observation_count(const void *value) const noexcept {
    return value == nullptr ? 0 : storage(value).size;
}

ScalarData TimeSeriesWindowRuntimeType::observation(const void *value, std::size_t index) const {
    const auto &window = storage(value);
    if (index >= window.size) {
        throw std::out_of_range{"time series window observation index is out of range"};
    }
    return observation_data(window, Storage::index(window.head, index, window.slots.size()));
}

EvaluationTime TimeSeriesWindowRuntimeType::observation_time(const void *value, std::size_t index) const {
    const auto &window = storage(value);
    if (index >= window.size) {
        throw std::out_of_range{"time series window observation index is out of range"};
    }
    return observation_slot(window, Storage::index(window.head, index, window.slots.size())).time;
}

std::size_t TimeSeriesWindowRuntimeType::added_count(const void *value) const noexcept {
    return value == nullptr ? 0 : storage(value).added_count;
}

ScalarData TimeSeriesWindowRuntimeType::added_observation(const void *value, std::size_t index) const {
    const auto &window = storage(value);
    if (index >= window.added_count) {
        throw std::out_of_range{"time series window added observation index is out of range"};
    }
    return observation_data(window, Storage::index(window.added_head, index, window.slots.size()));
}

EvaluationTime TimeSeriesWindowRuntimeType::added_time(const void *value, std::size_t index) const {
    const auto &window = storage(value);
    if (index >= window.added_count) {
        throw std::out_of_range{"time series window added observation index is out of range"};
    }
    return observation_slot(window, Storage::index(window.added_head, index, window.slots.size())).time;
}

std::size_t TimeSeriesWindowRuntimeType::removed_count(const void *value) const noexcept {
    return value == nullptr ? 0 : storage(value).removed_count;
}

ScalarData TimeSeriesWindowRuntimeType::removed_observation(const void *value, std::size_t index) const {
    const auto &window = storage(value);
    if (index >= window.removed_count) {
        throw std::out_of_range{"time series window removed observation index is out of range"};
    }
    const auto start = Storage::index(window.head, window.slots.size() - window.removed_count,
                                      window.slots.size());
    return observation_data(window, Storage::index(start, index, window.slots.size()));
}

EvaluationTime TimeSeriesWindowRuntimeType::removed_time(const void *value, std::size_t index) const {
    const auto &window = storage(value);
    if (index >= window.removed_count) {
        throw std::out_of_range{"time series window removed observation index is out of range"};
    }
    const auto start = Storage::index(window.head, window.slots.size() - window.removed_count,
                                      window.slots.size());
    return observation_slot(window, Storage::index(start, index, window.slots.size())).time;
}

bool TimeSeriesWindowRuntimeType::cleared(const void *value) const noexcept {
    return value != nullptr && storage(value).cleared;
}

EvaluationTime TimeSeriesWindowRuntimeType::warmup_start(const void *value) const noexcept {
    return value == nullptr ? MIN_DT : storage(value).warmup_start;
}

bool TimeSeriesWindowRuntimeType::ready(const void *value) const noexcept {
    return value != nullptr && storage(value).ready;
}

bool TimeSeriesWindowRuntimeType::all_valid(const TimeSeriesState &last_updated, const void *value) const noexcept {
    return last_updated.valid() && ready(value);
}

void TimeSeriesWindowRuntimeType::construct_initial_value(void *destination) const noexcept {
    std::construct_at(static_cast<Storage *>(destination));
}

void TimeSeriesWindowRuntimeType::construct_runtime_value(void *destination, allocator &memory) const {
    std::construct_at(static_cast<Storage *>(destination), memory.memory_resource());
}

void TimeSeriesWindowRuntimeType::destroy_value(void *value, allocator &memory) const noexcept {
    auto &window = storage(value);
    window.observations.release_with(layout_.bunch, memory.memory_resource(), [&](void *item) noexcept {
        item_runtime_type().destroy(scalar_storage(item), memory);
        std::destroy_at(static_cast<Slot *>(item));
    });
    std::destroy_at(&window);
}

details::ReferenceSampleFactory TimeSeriesWindowRuntimeType::reference_sample_factory() const noexcept {
    return &details::create_sampled_time_series_window;
}

void TimeSeriesWindowRuntimeType::invalidate_output(const OutputState &output) const {
    if (!output.valid()) {
        return;
    }
    require_count_window();
    auto &window = storage(output.mutable_data());
    begin_change(window, output.evaluation_time());
    if (window.added_count != 0 || window.removed_count != 0 || window.cleared) {
        throw std::logic_error{"a time series window cannot be invalidated after a mutation"};
    }
    remove_prefix(window, window.size);
    window.warmup_start = MIN_DT;
    window.ready = false;
    output.invalidate_value();
}

void TimeSeriesWindowRuntimeType::copy_tick(const TimeSeriesInputData &input, OutputState &output) const {
    require_count_window();
    auto source = In<TSW<SCALAR, PERIOD, MIN_PERIOD>>{input};
    if (!source.modified() || source.last_updated() != output.evaluation_time()) {
        return;
    }
    if (!source.valid()) {
        invalidate_output(output);
        return;
    }
    auto additions = std::pmr::vector<TimeSeriesWindowObservation>{
        std::pmr::polymorphic_allocator<TimeSeriesWindowObservation>{&output.allocator().memory_resource()}};
    additions.reserve(source.runtime_type().added_count(source.input_data().data()));
    source.for_each_added_time_value([&](EvaluationTime time, auto value) {
        additions.push_back({ScalarValue<>{value, output.allocator()}, time});
    });

    const auto start = source.warmup_start();
    const auto removed = source.cleared() ? 0 : source.runtime_type().removed_count(source.input_data().data());
    apply_delta(output, source.cleared(), removed, additions,
                start == MIN_DT ? std::nullopt : std::optional<EvaluationTime>{start},
                source.warmup_complete());
}

void TimeSeriesWindowRuntimeType::copy(const TimeSeriesInputData &input, OutputState &output) const {
    require_count_window();
    auto source = In<TSW<SCALAR, PERIOD, MIN_PERIOD>>{input};
    if (!source.valid()) {
        invalidate_output(output);
        return;
    }

    auto additions = std::pmr::vector<TimeSeriesWindowObservation>{
        std::pmr::polymorphic_allocator<TimeSeriesWindowObservation>{&output.allocator().memory_resource()}};
    additions.reserve(source.size());
    source.for_each_time_value([&](EvaluationTime time, auto value) {
        additions.push_back({ScalarValue<>{value, output.allocator()}, time});
    });
    const auto start = source.warmup_start();
    apply_delta(output, false, observation_count(output.data()), additions,
                start == MIN_DT ? std::nullopt : std::optional<EvaluationTime>{start},
                source.warmup_complete());
}

void TimeSeriesWindowRuntimeType::push(OutputState &output, const ScalarData &value) const {
    require_count_window();
    append_at(output, value, output.evaluation_time());
}

void TimeSeriesWindowRuntimeType::push(OutputState &output, ScalarValue<> value) const {
    require_count_window();
    if (!item_runtime_type().accepts_input(value.runtime_type())) {
        throw std::invalid_argument{"time series window received an incompatible scalar value"};
    }
    auto &window = storage(output.mutable_data());
    begin_change(window, output.evaluation_time());
    if (window.added_count != 0) {
        throw std::logic_error{"a time series window can append only once per evaluation"};
    }
    ensure_capacity(window, window.removed_count + window.size + 1, output.allocator());
    if (window_type().period().value()->is_count() &&
        window.size == static_cast<std::size_t>(window_type().period().value()->value)) {
        remove_prefix(window, 1);
    }
    append(window, std::move(value), output.evaluation_time());
    if (window.warmup_start == MIN_DT && window_type().period().value()->is_duration()) {
        window.warmup_start = output.evaluation_time();
    }
    update_readiness(output);
    output.publish();
}

void TimeSeriesWindowRuntimeType::clear(OutputState &output) const {
    auto &window = storage(output.mutable_data());
    begin_change(window, output.evaluation_time());
    if (window.added_count != 0) {
        throw std::logic_error{"a time series window cannot be cleared after an append"};
    }
    remove_prefix(window, window.size);
    window.added_count = 0;
    window.cleared = true;
    window.warmup_start = MIN_DT;
    window.ready = false;
    output.publish();
}

void TimeSeriesWindowRuntimeType::expire(OutputState &output) const {
    if (!window_type().period().value()->is_duration()) {
        return;
    }
    auto &window = storage(output.mutable_data());
    begin_change(window, output.evaluation_time());
    const auto period = std::chrono::microseconds{window_type().period().value()->value};
    auto expired = std::size_t{};
    while (expired < window.size) {
        const auto index = Storage::index(window.head, expired, window.slots.size());
        const auto &entry = observation_slot(window, index);
        if (entry.time + period > output.evaluation_time()) {
            break;
        }
        ++expired;
    }
    if (expired == 0) {
        return;
    }
    remove_prefix(window, expired);
    output.publish();
}

void TimeSeriesWindowRuntimeType::update_readiness(OutputState &output) const {
    auto &window = storage(output.mutable_data());
    begin_change(window, output.evaluation_time());
    const auto minimum = *window_type().minimum().value();
    const auto ready_now = minimum.is_count()
                               ? window.size >= static_cast<std::size_t>(minimum.value)
                               : window.warmup_start != MIN_DT &&
                                     (minimum.value == 0 || output.evaluation_time() - window.warmup_start >=
                                                                std::chrono::microseconds{minimum.value});
    if (ready_now == window.ready) {
        return;
    }
    window.ready = ready_now;
    output.publish();
}

std::optional<EvaluationTime> TimeSeriesWindowRuntimeType::next_deadline(const OutputState &output) const noexcept {
    if (output.data() == nullptr || !window_type().period().value()->is_duration()) {
        return std::nullopt;
    }
    const auto &window = storage(output.data());
    auto result = std::optional<EvaluationTime>{};
    if (!window.ready && window.warmup_start != MIN_DT) {
        result = window.warmup_start + std::chrono::microseconds{window_type().minimum().value()->value};
    }
    if (window.size != 0) {
        const auto expiry = observation_slot(window, window.head).time +
                            std::chrono::microseconds{window_type().period().value()->value};
        if (!result || expiry < *result) {
            result = expiry;
        }
    }
    return result;
}

void TimeSeriesWindowRuntimeType::append_at(OutputState &output, const ScalarData &value,
                                            EvaluationTime observation_time) const {
    if (!item_runtime_type().accepts_input(value.runtime_type())) {
        throw std::invalid_argument{"time series window received an incompatible scalar value"};
    }
    auto &window = storage(output.mutable_data());
    begin_change(window, output.evaluation_time());
    if (window.added_count != 0) {
        throw std::logic_error{"a time series window can append only once per evaluation"};
    }
    ensure_capacity(window, window.removed_count + window.size + 1, output.allocator());
    if (window_type().period().value()->is_count() &&
        window.size == static_cast<std::size_t>(window_type().period().value()->value)) {
        remove_prefix(window, 1);
    }
    append(window, value, observation_time);
    if (window.warmup_start == MIN_DT && window_type().period().value()->is_duration()) {
        window.warmup_start = observation_time;
    }
    update_readiness(output);
    output.publish();
}

void TimeSeriesWindowRuntimeType::apply_delta(OutputState &output, bool is_cleared, std::size_t removed_prefix,
                                              std::span<TimeSeriesWindowObservation> added,
                                              std::optional<EvaluationTime> warmup_start,
                                              bool warmup_complete) const {
    auto &window = storage(output.mutable_data());
    begin_change(window, output.evaluation_time());
    if (is_cleared) {
        remove_prefix(window, window.size);
        window.added_count = 0;
        window.cleared = true;
        window.warmup_start = MIN_DT;
        window.ready = false;
        removed_prefix = 0;
    }
    if (removed_prefix > window.size) {
        throw std::out_of_range{"time series window delta removes more observations than available"};
    }
    for (const auto &observation : added) {
        if (!item_runtime_type().accepts_input(observation.value.runtime_type())) {
            throw std::invalid_argument{"time series window delta has an incompatible scalar value"};
        }
    }
    ensure_capacity(window, window.removed_count + window.size + added.size(), output.allocator());
    remove_prefix(window, removed_prefix);
    for (auto &observation : added) {
        if (window.warmup_start == MIN_DT && window_type().period().value()->is_duration()) {
            window.warmup_start = observation.time;
        }
        append(window, std::move(observation.value), observation.time);
    }
    if (warmup_start) {
        window.warmup_start = *warmup_start;
    }
    const auto minimum = *window_type().minimum().value();
    window.ready = minimum.is_count() ? window.size >= static_cast<std::size_t>(minimum.value) : warmup_complete;
    output.publish();
}

void TimeSeriesWindowRuntimeType::require_count_window() const {
    const auto period = window_type().period().value();
    if (!period || !period->is_count()) {
        throw std::invalid_argument{"only count time series windows support direct output mutation"};
    }
}

const Slot &TimeSeriesWindowRuntimeType::observation_slot(const Storage &window,
                                                          std::size_t logical_slot) const noexcept {
    const auto id = window.slots[logical_slot];
    const auto &slot = *static_cast<const Slot *>(window.observations.get(id, layout_.bunch));
    return slot;
}

ScalarData TimeSeriesWindowRuntimeType::observation_data(const Storage &window,
                                                        std::size_t logical_slot) const noexcept {
    const auto id = window.slots[logical_slot];
    const auto *slot = static_cast<const std::byte *>(window.observations.get(id, layout_.bunch));
    return item_runtime_type().borrow(slot + layout_.value_offset);
}

void TimeSeriesWindowRuntimeType::begin_change(Storage &window, EvaluationTime time) const noexcept {
    if (window.change_time == time) {
        return;
    }
    window.removed_count = 0;
    window.added_count = 0;
    window.cleared = false;
    window.change_time = time;
}

void TimeSeriesWindowRuntimeType::ensure_capacity(Storage &window, std::size_t required, allocator &memory) const {
    const auto old_capacity = window.slots.size();
    if (required <= old_capacity) {
        return;
    }
    if (required >= key_set_item_id) {
        throw std::length_error{"time series window exceeds the supported observation count"};
    }

    auto capacity = std::max<std::size_t>(4, old_capacity);
    const auto maximum_capacity = static_cast<std::size_t>(key_set_item_id - 1);
    while (capacity < required) {
        capacity = capacity > maximum_capacity / 2 ? required : capacity * 2;
    }
    auto replacement = std::pmr::vector<item_id_t>{window.slots.get_allocator()};
    replacement.resize(capacity);

    const auto start = old_capacity == 0
                           ? 0
                           : Storage::index(window.head, old_capacity - window.removed_count, old_capacity);
    for (auto offset = std::size_t{}; offset < old_capacity; ++offset) {
        replacement[offset] = window.slots[Storage::index(start, offset, old_capacity)];
    }
    if (window.added_count != 0) {
        window.added_head = Storage::index(window.added_head, old_capacity - start, old_capacity);
    }

    auto rollback_new_slots = util::scope_exit{[&]() noexcept {
        while (window.observations.size() > old_capacity) {
            window.observations.pop_back_with(layout_.bunch, memory.memory_resource(), [&](void *item) noexcept {
                item_runtime_type().destroy(scalar_storage(item), memory);
                std::destroy_at(static_cast<Slot *>(item));
            });
        }
    }};
    for (auto id = old_capacity; id < capacity; ++id) {
        window.observations.emplace_back_with(layout_.bunch, memory.memory_resource(), [&](void *item) {
            auto *slot = std::construct_at(static_cast<Slot *>(item));
            try {
                item_runtime_type().construct_runtime_value(scalar_storage(item), memory);
            } catch (...) {
                std::destroy_at(slot);
                throw;
            }
        });
        replacement[id] = static_cast<item_id_t>(id);
    }
    window.slots = std::move(replacement);
    window.head = window.removed_count;
    rollback_new_slots.release();
}

void TimeSeriesWindowRuntimeType::remove_prefix(Storage &window, std::size_t count) const noexcept {
    count = std::min(count, window.size);
    if (count == 0) {
        return;
    }
    window.head = Storage::index(window.head, count, window.slots.size());
    window.size -= count;
    window.removed_count += count;
}

void TimeSeriesWindowRuntimeType::append(Storage &window, const ScalarData &value, EvaluationTime time) const {
    const auto logical_slot = Storage::index(window.head, window.size, window.slots.size());
    const auto id = window.slots[logical_slot];
    auto *slot_bytes = static_cast<std::byte *>(window.observations.get(id, layout_.bunch));
    item_runtime_type().assign_from_input(scalar_storage(slot_bytes), value);
    auto *slot = reinterpret_cast<Slot *>(slot_bytes);
    slot->time = time;
    if (window.added_count == 0) {
        window.added_head = logical_slot;
    }
    ++window.size;
    ++window.added_count;
}

void TimeSeriesWindowRuntimeType::append(Storage &window, ScalarValue<> value, EvaluationTime time) const {
    const auto logical_slot = Storage::index(window.head, window.size, window.slots.size());
    const auto id = window.slots[logical_slot];
    auto *slot_bytes = static_cast<std::byte *>(window.observations.get(id, layout_.bunch));
    std::move(value).move_to(item_runtime_type(), scalar_storage(slot_bytes));
    auto *slot = reinterpret_cast<Slot *>(slot_bytes);
    slot->time = time;
    if (window.added_count == 0) {
        window.added_head = logical_slot;
    }
    ++window.size;
    ++window.added_count;
}

void *TimeSeriesWindowRuntimeType::scalar_storage(void *slot) const noexcept {
    return static_cast<std::byte *>(slot) + layout_.value_offset;
}

const TimeSeriesWindowRuntimeType &time_series_window_runtime_type(const TimeSeriesWindowType &type,
                                                                   const ScalarRuntimeType &item) {
    struct Entry {
        const TimeSeriesWindowType *type;
        const ScalarRuntimeType *item;
        std::unique_ptr<TimeSeriesWindowRuntimeType> runtime_type;
    };

    static auto entries = util::static_storage<std::vector<Entry>>{};
    auto &cache = entries.get();
    const auto found = std::ranges::find_if(cache, [&](const auto &entry) {
        return entry.type == &type && entry.item == &item;
    });
    if (found != cache.end()) {
        return *found->runtime_type;
    }

    auto runtime_type = std::make_unique<TimeSeriesWindowRuntimeType>(type, item);
    auto &result = *runtime_type;
    cache.push_back({&type, &item, std::move(runtime_type)});
    return result;
}

} // namespace hg
