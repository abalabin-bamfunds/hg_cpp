#pragma once

#include <hg/frame/column.hpp>

#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>

namespace hg::frame::details {

class CompensatedSum {
  public:
    double result() const noexcept { return sum_ + correction_; }

    bool add(double value) noexcept {
        const auto next_sum = sum_ + value;
        if (!std::isfinite(next_sum)) {
            set_overflow(next_sum);
            return false;
        }

        const auto sum_is_larger = std::abs(sum_) >= std::abs(value);
        const auto difference = sum_is_larger ? sum_ - next_sum : value - next_sum;
        const auto adjustment = sum_is_larger ? difference + value : difference + sum_;
        const auto next_correction = correction_ + adjustment;
        if (!std::isfinite(next_correction)) {
            set_overflow(next_correction);
            return false;
        }

        sum_ = next_sum;
        correction_ = next_correction;
        return true;
    }

    void reset() noexcept {
        sum_ = 0;
        correction_ = 0;
    }

  private:
    void set_overflow(double value) noexcept {
        sum_ = std::copysign(std::numeric_limits<double>::infinity(), value);
        correction_ = 0;
    }

    double sum_{};
    double correction_{};
};

class IntegerMeanSum {
  public:
    double result() const noexcept { return sum_.result(); }
    std::size_t contribution_count() const noexcept { return contribution_count_; }

    void add(i64 value) noexcept {
        ++contribution_count_;
        sum_.add(static_cast<double>(value));
    }

    void remove(i64 value) noexcept {
        --contribution_count_;
        if (contribution_count_ == 0) {
            sum_.reset();
            return;
        }
        static_cast<void>(sum_.add(-static_cast<double>(value)));
    }

  private:
    CompensatedSum sum_;
    std::size_t contribution_count_{};
};

// Shared arithmetic for column and grouped sums. Owners cache the individual row contributions.
template <numeric_cell_type T> class NumericSum;

template <> class NumericSum<i64> {
  public:
    i64 result() const noexcept { return contribution_count_ == 0 ? i64{} : total_; }

    void add(i64 value) noexcept {
        ++contribution_count_;
        total_ = std::bit_cast<i64>(static_cast<std::uint64_t>(total_) + static_cast<std::uint64_t>(value));
    }

    void remove(i64 value) noexcept {
        --contribution_count_;
        total_ = std::bit_cast<i64>(static_cast<std::uint64_t>(total_) - static_cast<std::uint64_t>(value));
        if (contribution_count_ == 0)
            total_ = 0;
    }

  private:
    i64 total_{};
    std::size_t contribution_count_{};
};

template <> class NumericSum<double> {
  public:
    std::size_t contribution_count() const noexcept { return contribution_count_; }
    double result() const noexcept {
        if (contribution_count_ == 0)
            return 0;
        if (nan_count_ != 0 || (positive_infinity_count_ != 0 && negative_infinity_count_ != 0))
            return std::numeric_limits<double>::quiet_NaN();
        if (positive_infinity_count_ != 0)
            return std::numeric_limits<double>::infinity();
        if (negative_infinity_count_ != 0)
            return -std::numeric_limits<double>::infinity();
        return finite_sum_.result();
    }

    void add(double value) noexcept {
        ++contribution_count_;
        if (std::isnan(value)) {
            ++nan_count_;
        } else if (std::isinf(value)) {
            if (std::signbit(value))
                ++negative_infinity_count_;
            else
                ++positive_infinity_count_;
        } else {
            ++finite_count_;
            accumulate_finite(value);
        }
    }

    void remove(double value) noexcept {
        --contribution_count_;
        if (std::isnan(value)) {
            --nan_count_;
        } else if (std::isinf(value)) {
            if (std::signbit(value))
                --negative_infinity_count_;
            else
                --positive_infinity_count_;
        } else {
            --finite_count_;
            if (finite_count_ == 0) {
                reset_finite_accumulator();
            } else if (!finite_overflow_) {
                accumulate_finite(-value);
            }
        }
    }

    bool finite_overflowed() const noexcept { return finite_overflow_; }

    // Rebuild operations change the finite accumulator only. Contribution and non-finite counts remain unchanged.
    void reset_finite_accumulator() noexcept {
        finite_sum_.reset();
        finite_overflow_ = false;
    }

    void add_finite_contribution(double value) noexcept {
        if (std::isfinite(value))
            accumulate_finite(value);
    }

  private:
    void accumulate_finite(double value) noexcept {
        if (finite_overflow_)
            return;
        finite_overflow_ = !finite_sum_.add(value);
    }

    std::size_t contribution_count_{};
    std::size_t finite_count_{};
    std::size_t positive_infinity_count_{};
    std::size_t negative_infinity_count_{};
    std::size_t nan_count_{};
    CompensatedSum finite_sum_;
    bool finite_overflow_{};
};

} // namespace hg::frame::details
