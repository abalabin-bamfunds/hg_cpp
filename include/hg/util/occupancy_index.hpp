#pragma once

#include <hg/util/byte_copy.hpp>
#include <hg/util/index.hpp>

#include <algorithm>
#include <bit>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory_resource>
#include <span>
#include <stdexcept>
#include <type_traits>

namespace hg::util {

// Tracks occupied 32-bit positions and reuses the lowest available position.
// The caller must use one memory resource for all storage changes and release storage before destruction.
class occupancy_index {
  public:
    using size_type = std::uint32_t;
    using iterator = index<>::iterator;

    static constexpr auto npos = std::numeric_limits<size_type>::max();
    static constexpr bool supports_byte_copy_initialization = true;

    occupancy_index() = default;

    occupancy_index(const occupancy_index &) = delete;
    occupancy_index &operator=(const occupancy_index &) = delete;
    occupancy_index(occupancy_index &&) = delete;
    occupancy_index &operator=(occupancy_index &&) = delete;

    [[nodiscard]] size_type acquire(std::pmr::memory_resource &memory) {
        const auto position = next_free_;
        if (position == npos) {
            throw std::length_error{"occupancy index is full"};
        }

        positions_.set(position, memory);
        ++count_;
        next_free_ = positions_.first_unset(position + 1);

        return position;
    }

    // Acquires the lowest free positions in increasing order. Allocation failure leaves membership unchanged.
    void acquire_many(std::span<size_type> positions, std::pmr::memory_resource &memory) {
        if (positions.empty())
            return;
        if (positions.size() > static_cast<std::size_t>(npos - count_))
            throw std::length_error{"occupancy index is full"};

        auto cursor = std::uint64_t{next_free_};
        auto remaining = positions.size();
        auto written = std::size_t{};
        while (remaining != 0) {
            if (cursor >= npos)
                throw std::length_error{"occupancy index is full"};
            const auto chunk = static_cast<size_type>(std::min(std::uint64_t{64}, std::uint64_t{npos} - cursor));
            auto available = ~positions_.read_bits(static_cast<size_type>(cursor), chunk) & details::low_bits(chunk);
            while (available != 0 && remaining != 0) {
                positions[written++] = static_cast<size_type>(cursor + std::countr_zero(available));
                available &= available - 1;
                --remaining;
            }
            cursor += chunk;
        }

        const auto end = static_cast<size_type>(std::uint64_t{positions.back()} + 1);
        positions_.grow(end, memory);

        auto run_first = positions.front();
        auto run_count = size_type{1};
        for (auto index = std::size_t{1}; index != positions.size(); ++index) {
            if (positions[index] == positions[index - 1] + 1) {
                ++run_count;
                continue;
            }
            positions_.set_range(run_first, run_count, memory);
            run_first = positions[index];
            run_count = 1;
        }
        positions_.set_range(run_first, run_count, memory);

        count_ += static_cast<size_type>(positions.size());
        next_free_ = positions_.first_unset(end);
    }

    bool set(size_type position, std::pmr::memory_resource &memory) {
        if (!positions_.set(position, memory)) {
            return false;
        }

        ++count_;
        if (position == next_free_) {
            next_free_ = positions_.first_unset(position + 1);
        }

        return true;
    }

    bool reset(size_type position) noexcept {
        if (!positions_.reset(position)) {
            return false;
        }

        --count_;
        next_free_ = std::min(next_free_, position);

        return true;
    }

    // Resets positions in arbitrary order. Repeated IDs have no additional effect.
    void reset_many(std::span<const size_type> positions) noexcept {
        auto run_first = size_type{};
        auto run_count = std::uint64_t{};
        auto has_run = false;

        const auto reset_run = [&](size_type first, std::uint64_t count) noexcept {
            auto position = std::uint64_t{first};
            auto remaining = count;
            while (remaining != 0) {
                const auto chunk = static_cast<size_type>(std::min(std::uint64_t{64}, remaining));
                const auto bits = positions_.read_bits(static_cast<size_type>(position), chunk);
                if (bits != 0) {
                    positions_.reset_range(static_cast<size_type>(position), chunk);
                    count_ -= static_cast<size_type>(std::popcount(bits));
                    next_free_ = std::min(next_free_, static_cast<size_type>(position + std::countr_zero(bits)));
                }
                position += chunk;
                remaining -= chunk;
            }
        };

        for (const auto id : positions) {
            if (id == npos)
                continue;
            if (has_run && std::uint64_t{id} == std::uint64_t{run_first} + run_count) {
                ++run_count;
                continue;
            }

            if (has_run)
                reset_run(run_first, run_count);
            run_first = id;
            run_count = 1;
            has_run = true;
        }
        if (has_run)
            reset_run(run_first, run_count);
    }

    // Moves [source, source + count) to destination without allocation and clears source-only bits. Extent and
    // count are unchanged. Both ranges must fit in extent(), and destination bits outside the source range must be
    // clear.
    void relocate(size_type source, size_type destination, size_type count) noexcept {
        if (count == 0 || source == destination) {
            return;
        }

        positions_.relocate(source, destination, count);
        next_free_ = positions_.first_unset(std::min(next_free_, std::min(source, destination)));
    }

    void trim(std::pmr::memory_resource &memory) noexcept {
        positions_.trim(memory);
        next_free_ = std::min(next_free_, positions_.size());
    }

    void release(std::pmr::memory_resource &memory) noexcept {
        count_ = 0;
        next_free_ = 0;
        positions_.release(memory);
    }

    bool contains(size_type position) const noexcept { return positions_.contains(position); }
    size_type size() const noexcept { return count_; }
    bool empty() const noexcept { return count_ == 0; }
    bool dense() const noexcept { return count_ == positions_.size(); }
    size_type extent() const noexcept { return positions_.size(); }
    size_type capacity() const noexcept { return positions_.capacity(); }

    // Calls function with each [first, end) live position run. The callback must not mutate this index.
    template <typename Function> void for_each_run(Function &&function) const {
        auto first = positions_.first_set();
        while (first != positions_.size()) {
            const auto end = positions_.first_unset(first);
            std::invoke(function, first, end);
            first = positions_.first_set(end);
        }
    }

    void swap(occupancy_index &other) noexcept {
        positions_.swap(other.positions_);
        std::swap(count_, other.count_);
        std::swap(next_free_, other.next_free_);
    }

    iterator begin() const noexcept { return positions_.begin(); }
    iterator end() const noexcept { return positions_.end(); }

  private:
    index<> positions_;
    size_type count_{};
    size_type next_free_{};
};

static_assert(byte_copy_initializable<occupancy_index>);

} // namespace hg::util
