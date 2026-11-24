#pragma once

#include <hg/evaluation_time.hpp>
#include <hg/scalar/value.hpp>
#include <hg/time_series/item_id.hpp>
#include <hg/util/runtime_bunch.hpp>

#include <algorithm>
#include <cstddef>
#include <memory_resource>
#include <optional>
#include <vector>

namespace hg {

struct TimeSeriesWindowObservation {
    ScalarValue<> value;
    EvaluationTime time;
};

namespace details {

struct time_series_window_slot {
    EvaluationTime time{MIN_DT};
};

struct time_series_window_storage {
    util::runtime_contiguous_bunch observations;
    std::pmr::vector<item_id_t> slots;
    std::size_t head{};
    std::size_t size{};
    std::size_t removed_count{};
    std::size_t added_head{};
    std::size_t added_count{};
    EvaluationTime change_time{MIN_DT};
    EvaluationTime warmup_start{MIN_DT};
    bool ready{};
    bool cleared{};

    explicit time_series_window_storage(std::pmr::memory_resource &memory = *std::pmr::get_default_resource())
        : slots{&memory} {}

    static std::size_t index(std::size_t start, std::size_t offset, std::size_t capacity) noexcept {
        const auto remaining = capacity - start;
        return offset < remaining ? start + offset : offset - remaining;
    }
};

} // namespace details
} // namespace hg
