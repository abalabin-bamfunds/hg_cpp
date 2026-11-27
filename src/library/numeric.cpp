#include "registration.hpp"

#include <hg/graph.hpp>
#include <hg/library/operators.hpp>
#include <hg/node.hpp>
#include <hg/overload.hpp>
#include <hg/scalar/enum/scalar.hpp>
#include <hg/time_series/tsl/tsl.hpp>
#include <hg/type/time_series_value_type.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <variant>

namespace hg::operators::details {
namespace {

// Unsigned arithmetic followed by C++20 signed conversion defines modulo-2^64 wrapping.
i64 wrapping_add(i64 lhs, i64 rhs) noexcept {
    return static_cast<i64>(static_cast<std::uint64_t>(lhs) + static_cast<std::uint64_t>(rhs));
}

i64 wrapping_subtract(i64 lhs, i64 rhs) noexcept {
    return static_cast<i64>(static_cast<std::uint64_t>(lhs) - static_cast<std::uint64_t>(rhs));
}

i64 wrapping_multiply(i64 lhs, i64 rhs) noexcept {
    return static_cast<i64>(static_cast<std::uint64_t>(lhs) * static_cast<std::uint64_t>(rhs));
}

i64 wrapping_negate(i64 value) noexcept {
    return static_cast<i64>(std::uint64_t{} - static_cast<std::uint64_t>(value));
}

inline constexpr auto DIVMOD_G = guarantee_variable<"DIVMOD_G">;

struct add_sub_overloads {
    static date_t date_with_duration(date_t value, timedelta_t duration, bool subtract) {
        using Rep = date_t::duration::rep;
        const auto date_days = static_cast<i64>(value.time_since_epoch().count());
        const auto duration_days = static_cast<i64>(std::chrono::floor<std::chrono::days>(duration).count());
        const auto offset = subtract ? -duration_days : duration_days;
        constexpr auto minimum = static_cast<i64>(std::numeric_limits<Rep>::min());
        constexpr auto maximum = static_cast<i64>(std::numeric_limits<Rep>::max());

        if ((offset > 0 && date_days > maximum - offset) || (offset < 0 && date_days < minimum - offset)) {
            throw std::overflow_error{"date arithmetic is outside the date_t range"};
        }
        return date_t{std::chrono::days{static_cast<Rep>(date_days + offset)}};
    }

    static timedelta_t date_difference(date_t lhs, date_t rhs) {
        using Unsigned = std::make_unsigned_t<timedelta_t::rep>;
        constexpr auto microseconds_per_day = timedelta_t::rep{86'400'000'000};
        constexpr auto maximum_days = std::numeric_limits<timedelta_t::rep>::max() / microseconds_per_day;
        const auto left_days = static_cast<timedelta_t::rep>(lhs.time_since_epoch().count());
        const auto right_days = static_cast<timedelta_t::rep>(rhs.time_since_epoch().count());
        const auto difference = left_days >= right_days
                                    ? static_cast<Unsigned>(left_days) - static_cast<Unsigned>(right_days)
                                    : static_cast<Unsigned>(right_days) - static_cast<Unsigned>(left_days);
        if (difference > static_cast<Unsigned>(maximum_days)) {
            throw std::overflow_error{"date difference is outside the timedelta_t range"};
        }

        const auto microseconds = static_cast<timedelta_t::rep>(difference) * microseconds_per_day;
        return timedelta_t{left_days >= right_days ? microseconds : -microseconds};
    }

    // Addition.
    overload<add> add_double{[](double lhs, double rhs) { return lhs + rhs; }};
    overload<add> add_i64{[](i64 lhs, i64 rhs) { return wrapping_add(lhs, rhs); }};
    overload<add> add_timedelta{[](timedelta_t lhs, timedelta_t rhs) {
        return timedelta_t{wrapping_add(lhs.count(), rhs.count())};
    }};
    overload<add> add_date_timedelta{[](date_t lhs, timedelta_t rhs) {
        return date_with_duration(lhs, rhs, false);
    }};
    overload<add> add_timedelta_date{[](timedelta_t lhs, date_t rhs) {
        return date_with_duration(rhs, lhs, false);
    }};
    overload<add> add_double_optional{[](std::optional<double> lhs, std::optional<double> rhs) {
        return lhs.value_or(0.0) + rhs.value_or(0.0);
    }};
    overload<add> add_i64_optional{[](std::optional<i64> lhs, std::optional<i64> rhs) {
        return wrapping_add(lhs.value_or(0), rhs.value_or(0));
    }};
    overload<add> add_timedelta_optional{[](std::optional<timedelta_t> lhs, std::optional<timedelta_t> rhs) {
        return timedelta_t{wrapping_add(lhs.value_or(timedelta_t{}).count(), rhs.value_or(timedelta_t{}).count())};
    }};
    overload<add> add_date_time_timedelta{[](date_time_t timestamp, timedelta_t duration) {
        return date_time_t{timedelta_t{wrapping_add(timestamp.time_since_epoch().count(), duration.count())}};
    }};
    overload<add> add_timedelta_date_time{[](timedelta_t duration, date_time_t timestamp) {
        return date_time_t{timedelta_t{wrapping_add(timestamp.time_since_epoch().count(), duration.count())}};
    }};

    // Subtraction.
    overload<sub> sub_i64{[](i64 lhs, i64 rhs) { return wrapping_subtract(lhs, rhs); }};
    overload<sub> sub_double{[](double lhs, double rhs) { return lhs - rhs; }};
    overload<sub> sub_timedelta{[](timedelta_t lhs, timedelta_t rhs) {
        return timedelta_t{wrapping_subtract(lhs.count(), rhs.count())};
    }};
    overload<sub> sub_date_timedelta{[](date_t lhs, timedelta_t rhs) {
        return date_with_duration(lhs, rhs, true);
    }};
    overload<sub> sub_date{[](date_t lhs, date_t rhs) { return date_difference(lhs, rhs); }};
    overload<sub> sub_date_time_timedelta{[](date_time_t timestamp, timedelta_t duration) {
        return date_time_t{timedelta_t{wrapping_subtract(timestamp.time_since_epoch().count(), duration.count())}};
    }};
    overload<sub> sub_date_time{[](date_time_t lhs, date_time_t rhs) {
        return timedelta_t{wrapping_subtract(lhs.time_since_epoch().count(), rhs.time_since_epoch().count())};
    }};
};

struct mul_div_overloads {
    static i64 integer_round_division(i64 numerator, i64 denominator) {
        if (denominator == 0) {
            throw std::domain_error{"division by zero"};
        }

        auto unsigned_numerator = static_cast<std::uint64_t>(numerator);
        if (numerator < 0) {
            unsigned_numerator = std::uint64_t{} - unsigned_numerator;
        }

        auto unsigned_denominator = static_cast<std::uint64_t>(denominator);
        if (denominator < 0) {
            unsigned_denominator = std::uint64_t{} - unsigned_denominator;
        }

        auto quotient = unsigned_numerator / unsigned_denominator;
        const auto remainder = unsigned_numerator % unsigned_denominator;
        const auto distance_to_next = unsigned_denominator - remainder;
        if (remainder > distance_to_next || (remainder == distance_to_next && (quotient & 1U) != 0)) {
            ++quotient;
        }

        if ((numerator < 0) != (denominator < 0)) {
            return static_cast<i64>(std::uint64_t{} - quotient);
        }
        return static_cast<i64>(quotient);
    }

    static long double round_ties_to_even(long double value) noexcept {
        const auto lower = std::floor(value);
        const auto fraction = value - lower;
        if (fraction < 0.5L) {
            return lower;
        }
        if (fraction > 0.5L) {
            return lower + 1.0L;
        }
        return std::fmod(lower, 2.0L) == 0.0L ? lower : lower + 1.0L;
    }

    static i64 rounded_duration_count(long double value) {
        if (!std::isfinite(value)) {
            throw std::overflow_error{"scaled duration is outside the i64 range"};
        }

        const auto rounded = round_ties_to_even(value);
        const auto limit = std::ldexp(1.0L, 63);
        if (rounded < -limit || rounded >= limit) {
            throw std::overflow_error{"scaled duration is outside the i64 range"};
        }
        return static_cast<i64>(rounded);
    }

    static timedelta_t scale_duration(timedelta_t value, double factor) {
        return timedelta_t{rounded_duration_count(static_cast<long double>(value.count()) * factor)};
    }

    static timedelta_t divide_duration(timedelta_t value, double divisor) {
        if (!std::isfinite(divisor)) {
            throw std::domain_error{"duration divisor must be finite"};
        }
        if (divisor == 0.0) {
            throw std::domain_error{"division by zero"};
        }
        return timedelta_t{rounded_duration_count(static_cast<long double>(value.count()) / divisor)};
    }

    // Multiplication.
    overload<mul> mul_i64{[](i64 lhs, i64 rhs) { return wrapping_multiply(lhs, rhs); }};
    overload<mul> mul_double{[](double lhs, double rhs) { return lhs * rhs; }};
    overload<mul> mul_i64_optional{[](std::optional<i64> lhs, std::optional<i64> rhs) {
        return wrapping_multiply(lhs.value_or(1), rhs.value_or(1));
    }};
    overload<mul> mul_double_optional{[](std::optional<double> lhs, std::optional<double> rhs) {
        return lhs.value_or(1.0) * rhs.value_or(1.0);
    }};
    overload<mul> mul_timedelta_i64{[](timedelta_t value, i64 factor) {
        return timedelta_t{wrapping_multiply(value.count(), factor)};
    }};
    overload<mul> mul_i64_timedelta{[](i64 factor, timedelta_t value) {
        return timedelta_t{wrapping_multiply(value.count(), factor)};
    }};
    overload<mul> mul_timedelta_double{[](timedelta_t value, double factor) {
        return scale_duration(value, factor);
    }};
    overload<mul> mul_double_timedelta{[](double factor, timedelta_t value) {
        return scale_duration(value, factor);
    }};

    // Division.
    overload<div> div_i64{[](i64 lhs, i64 rhs) {
        if (rhs == 0) {
            throw std::domain_error{"division by zero"};
        }
        return static_cast<double>(lhs) / static_cast<double>(rhs);
    }};
    overload<div> div_double{[](double lhs, double rhs) {
        if (rhs == 0.0) {
            throw std::domain_error{"division by zero"};
        }
        return lhs / rhs;
    }};

    static std::optional<double> divide_with_policy(double lhs, double rhs, Scalar<DivideByZero> policy) {
        if (rhs != 0.0) {
            return lhs / rhs;
        }

        switch (policy.value()) {
        case DivideByZero::error:
            throw std::domain_error{"division by zero"};
        case DivideByZero::nan:
            return std::numeric_limits<double>::quiet_NaN();
        case DivideByZero::inf:
            return std::numeric_limits<double>::infinity();
        case DivideByZero::none:
            return std::nullopt;
        case DivideByZero::zero:
            return 0.0;
        case DivideByZero::one:
            return 1.0;
        }

        throw std::invalid_argument{"unknown divide-by-zero policy"};
    }

    overload<div> div_i64_with_policy{node({"lhs", "rhs", "divide_by_zero"},
        [](i64 lhs, i64 rhs, Scalar<DivideByZero> divide_by_zero) -> std::optional<double> {
            return divide_with_policy(static_cast<double>(lhs), static_cast<double>(rhs), divide_by_zero);
        })};

    overload<div> div_double_with_policy{node({"lhs", "rhs", "divide_by_zero"},
        [](double lhs, double rhs, Scalar<DivideByZero> divide_by_zero) -> std::optional<double> {
            return divide_with_policy(lhs, rhs, divide_by_zero);
        })};

    overload<div> div_timedelta_i64{[](timedelta_t value, i64 divisor) {
        return timedelta_t{integer_round_division(value.count(), divisor)};
    }};
    overload<div> div_timedelta_double{[](timedelta_t value, double divisor) {
        return divide_duration(value, divisor);
    }};
    overload<div> div_timedelta{[](timedelta_t lhs, timedelta_t rhs) {
        if (rhs.count() == 0) {
            throw std::domain_error{"division by zero"};
        }
        return static_cast<double>(lhs.count()) / static_cast<double>(rhs.count());
    }};

};

struct floordiv_mod_overloads {
    // Floor division.
    static i64 integer_floor_division(i64 lhs, i64 rhs) {
        if (rhs == 0) {
            throw std::domain_error{"division by zero"};
        }
        if (lhs == std::numeric_limits<i64>::min() && rhs == -1) {
            return std::numeric_limits<i64>::min();
        }

        auto quotient = lhs / rhs;
        const auto remainder = lhs % rhs;
        if (remainder != 0 && (remainder < 0) != (rhs < 0)) {
            --quotient;
        }
        return quotient;
    }

    static double float_floor_division(double lhs, double rhs) {
        if (rhs == 0.0) {
            throw std::domain_error{"division by zero"};
        }

        auto remainder = std::fmod(lhs, rhs);
        auto quotient = (lhs - remainder) / rhs;
        if (remainder != 0.0) {
            if (std::signbit(remainder) != std::signbit(rhs)) {
                quotient -= 1.0;
            }
        }

        if (quotient == 0.0) {
            return std::copysign(0.0, lhs / rhs);
        }

        auto result = std::floor(quotient);
        if (quotient - result > 0.5) {
            result += 1.0;
        }
        return result;
    }

    overload<floordiv> floordiv_i64{[](i64 lhs, i64 rhs) { return integer_floor_division(lhs, rhs); }};
    overload<floordiv> floordiv_double{[](double lhs, double rhs) { return float_floor_division(lhs, rhs); }};
    overload<floordiv> floordiv_timedelta{[](timedelta_t lhs, timedelta_t rhs) {
        return integer_floor_division(lhs.count(), rhs.count());
    }};

    // Modulo.
    static i64 integer_modulo(i64 lhs, i64 rhs) {
        if (rhs == 0) {
            throw std::domain_error{"modulo by zero"};
        }
        if (lhs == std::numeric_limits<i64>::min() && rhs == -1) {
            return 0;
        }

        auto remainder = lhs % rhs;
        if (remainder != 0 && (remainder < 0) != (rhs < 0)) {
            remainder += rhs;
        }
        return remainder;
    }

    static double float_modulo(double lhs, double rhs) {
        if (rhs == 0.0) {
            throw std::domain_error{"modulo by zero"};
        }

        auto remainder = std::fmod(lhs, rhs);
        if (remainder != 0.0) {
            if (std::signbit(remainder) != std::signbit(rhs)) {
                remainder += rhs;
            }
        } else {
            remainder = std::copysign(0.0, rhs);
        }
        return remainder;
    }

    overload<mod> mod_i64{[](i64 lhs, i64 rhs) { return integer_modulo(lhs, rhs); }};
    overload<mod> mod_double{[](double lhs, double rhs) { return float_modulo(lhs, rhs); }};

};

struct power_overloads {
    static i64 integer_power(i64 lhs, i64 rhs) {
        if (rhs < 0) {
            throw std::domain_error{"an integer exponent must be nonnegative"};
        }

        auto result = std::uint64_t{1};
        auto factor = static_cast<std::uint64_t>(lhs);
        auto exponent = static_cast<std::uint64_t>(rhs);
        while (exponent != 0) {
            if ((exponent & 1U) != 0) {
                result *= factor;
            }
            exponent >>= 1U;
            if (exponent != 0) {
                factor *= factor;
            }
        }
        return static_cast<i64>(result);
    }

    static double floating_power(double lhs, double rhs) {
        if (lhs == 0.0 && rhs < 0.0) {
            throw std::domain_error{"zero cannot be raised to a negative power"};
        }
        if (lhs < 0.0 && std::isfinite(rhs) && std::trunc(rhs) != rhs) {
            throw std::domain_error{"a negative base with a fractional exponent has a complex result"};
        }
        return std::pow(lhs, rhs);
    }

    overload<pow> pow_i64{[](i64 lhs, i64 rhs) { return integer_power(lhs, rhs); }};
    overload<pow> pow_double{[](double lhs, double rhs) { return floating_power(lhs, rhs); }};
};

struct bitwise_overloads {
    overload<bit_and> bit_and_i64{[](i64 lhs, i64 rhs) { return lhs & rhs; }};
    overload<bit_or> bit_or_i64{[](i64 lhs, i64 rhs) { return lhs | rhs; }};
    overload<bit_xor> bit_xor_i64{[](i64 lhs, i64 rhs) { return lhs ^ rhs; }};

    // Shift counts are checked before shifting to avoid undefined behavior.
    overload<lshift> lshift_i64{[](i64 lhs, i64 rhs) {
        if (rhs < 0) {
            throw std::domain_error{"shift count must be nonnegative"};
        }
        if (rhs >= 64) {
            return i64{0};
        }
        return static_cast<i64>(static_cast<std::uint64_t>(lhs) << static_cast<unsigned>(rhs));
    }};
    overload<rshift> rshift_i64{[](i64 lhs, i64 rhs) {
        if (rhs < 0) {
            throw std::domain_error{"shift count must be nonnegative"};
        }
        if (rhs >= 64) {
            return lhs < 0 ? i64{-1} : i64{0};
        }
        return lhs >> static_cast<unsigned>(rhs);
    }};
};

struct quotient_remainder_overloads {
    overload<divmod> divmod_i64{graph([](wp<TS<i64, DIVMOD_G>> lhs, wp<TS<i64, DIVMOD_G>> rhs) {
        return tsl(hg::operators::floordiv(lhs, rhs), hg::operators::mod(lhs, rhs));
    })};
    overload<divmod> divmod_double{graph([](wp<TS<double, DIVMOD_G>> lhs, wp<TS<double, DIVMOD_G>> rhs) {
        return tsl(hg::operators::floordiv(lhs, rhs), hg::operators::mod(lhs, rhs));
    })};
    overload<divmod> divmod_time_series_scalar{graph([](wp<TS<NUMERIC, DIVMOD_G>> lhs, Scalar<NUMERIC> rhs) {
        const auto value = hg::operators::const_(rhs);
        return tsl(hg::operators::floordiv(lhs, value), hg::operators::mod(lhs, value));
    })};
    overload<divmod> divmod_scalar_time_series{graph([](Scalar<NUMERIC> lhs, wp<TS<NUMERIC, DIVMOD_G>> rhs) {
        const auto value = hg::operators::const_(lhs);
        return tsl(hg::operators::floordiv(value, rhs), hg::operators::mod(value, rhs));
    })};
    overload<divmod> divmod_i64_scalars{graph([](Scalar<i64> lhs, Scalar<i64> rhs) {
        const auto left = hg::operators::const_(lhs);
        const auto right = hg::operators::const_(rhs);
        return tsl(hg::operators::floordiv(left, right), hg::operators::mod(left, right));
    })};
    overload<divmod> divmod_double_scalars{graph([](Scalar<double> lhs, Scalar<double> rhs) {
        const auto left = hg::operators::const_(lhs);
        const auto right = hg::operators::const_(rhs);
        return tsl(hg::operators::floordiv(left, right), hg::operators::mod(left, right));
    })};
};

struct transform_overloads {
    // Rounding.
    static double round_ties_to_even(double value) {
        auto rounded = std::round(value);
        if (std::abs(value - rounded) == 0.5) {
            rounded = 2.0 * std::round(value / 2.0);
        }
        return rounded;
    }

    static double round_decimal(double value, i64 ndigits) {
        if (!std::isfinite(value) || value == 0.0) {
            return value;
        }
        if (ndigits == 0) {
            return round_ties_to_even(value);
        }
        if (ndigits > 323) {
            return value;
        }
        if (ndigits < -308) {
            return std::copysign(0.0, value);
        }

        if (ndigits < 0) {
            const auto scale = std::pow(10.0, static_cast<int>(-ndigits));
            const auto rounded = round_ties_to_even(value / scale);
            const auto result = rounded * scale;
            if (!std::isfinite(result)) {
                throw std::overflow_error{"rounded result is outside the double range"};
            }
            return result;
        }

        const auto precision = static_cast<int>(ndigits);
        const auto scale_precision = std::min(precision, 308);
        const auto scale = std::pow(10.0, scale_precision);
        // Split the scale so subnormal values support precision above 308 digits.
        const auto remaining_precision = precision - scale_precision;
        const auto remaining_scale = remaining_precision == 0 ? 1.0 : std::pow(10.0, remaining_precision);
        const auto scaled = (value * scale) * remaining_scale;
        if (!std::isfinite(scaled)) {
            return value;
        }

        return (round_ties_to_even(scaled) / remaining_scale) / scale;
    }

    overload<round> round_double{[](double value) { return round_decimal(value, 0); }};
    overload<round> round_double_precision{[](double value, i64 ndigits) { return round_decimal(value, ndigits); }};

    // Conversion.
    static RequirementResult result_matches(const WiringArguments &arguments) {
        const auto *mapping = arguments.type_map().find(::hg::details::type_parameter<CONVERT_RESULT>());
        const auto *target_mapping = mapping == nullptr ? nullptr : std::get_if<const Type *>(mapping);
        const auto *target = target_mapping == nullptr || *target_mapping == nullptr
                                 ? nullptr
                                 : type_cast<TimeSeriesType>(*target_mapping);
        if (target == nullptr) {
            return reject("convert requires an explicit resolved time-series result type");
        }

        if (!target->accepts(*arguments.resolved_output_type())) {
            return reject("the requested conversion result type does not match this overload");
        }
        return accept;
    }
    overload<convert> convert_i64{eval = [](i64 value) { return value; }, require = result_matches};
    overload<convert> convert_i64_to_double{eval = [](i64 value) { return static_cast<double>(value); },
                                            require = result_matches};
    overload<convert> convert_double_to_i64{
        eval = [](double value) {
            const auto limit = std::ldexp(1.0, 63);
            if (std::isnan(value)) {
                throw std::domain_error{"cannot convert NaN to i64"};
            }
            if (value < -limit || value >= limit) {
                throw std::overflow_error{"value is outside the i64 range"};
            }
            return static_cast<i64>(value);
        },
        require = result_matches};
    overload<convert> convert_double{eval = [](double value) { return value; }, require = result_matches};

    // Positive.
    overload<pos> pos_i64{[](i64 value) { return value; }};
    overload<pos> pos_double{[](double value) { return value; }};
    overload<pos> pos_timedelta{[](timedelta_t value) { return value; }};

    // Inversion.
    overload<invert> invert_impl{[](i64 value) { return ~value; }};

    // Negative.
    overload<neg> neg_i64{[](i64 value) { return wrapping_negate(value); }};
    overload<neg> neg_double{[](double value) { return -value; }};
    overload<neg> neg_timedelta{[](timedelta_t value) { return timedelta_t{wrapping_negate(value.count())}; }};

    // Absolute value.
    overload<abs> abs_i64{[](i64 value) { return value < 0 ? wrapping_negate(value) : value; }};
    overload<abs> abs_double{[](double value) { return std::abs(value); }};
    overload<abs> abs_timedelta{[](timedelta_t value) {
        const auto count = value.count();
        return timedelta_t{count < 0 ? wrapping_negate(count) : count};
    }};

    // Natural logarithm and sign.
    overload<ln> ln_impl{[](double value) {
        if (value <= 0.0) {
            throw std::domain_error{"natural logarithm requires a positive value"};
        }
        return std::log(value);
    }};

    overload<sign> sign_i64{[](i64 value) { return static_cast<i64>((value > 0) - (value < 0)); }};
    overload<sign> sign_double{[](double value) {
        if (std::isnan(value)) {
            return value;
        }
        if (value == 0.0) {
            return 0.0;
        }
        return std::copysign(1.0, value);
    }};

};

i64 compare_enum_values(Scalar<ENUM> lhs, Scalar<ENUM> rhs) {
    const auto &type = lhs.type();
    const auto left = lhs.value_bits();
    const auto right = rhs.value_bits();
    if (!type.underlying_is_signed()) {
        if (left == right) {
            return CmpResult::EQ;
        }
        return left < right ? CmpResult::LT : CmpResult::GT;
    }

    const auto signed_left = type.signed_value(left);
    const auto signed_right = type.signed_value(right);
    if (signed_left == signed_right) {
        return CmpResult::EQ;
    }
    return signed_left < signed_right ? CmpResult::LT : CmpResult::GT;
}

struct equality_overloads {
    // Equality.
    overload<eq> eq_i64{[](i64 lhs, i64 rhs) { return lhs == rhs; }};
    overload<eq> eq_double{[](double lhs, double rhs) { return lhs == rhs; }};
    overload<eq> eq_date{[](date_t lhs, date_t rhs) { return lhs == rhs; }};
    overload<eq> eq_time_of_day{[](time_of_day_t lhs, time_of_day_t rhs) { return lhs == rhs; }};
    overload<eq> eq_date_time{[](date_time_t lhs, date_time_t rhs) { return lhs == rhs; }};
    overload<eq> eq_timedelta{[](timedelta_t lhs, timedelta_t rhs) { return lhs == rhs; }};

    // Inequality.
    overload<ne> ne_i64{[](i64 lhs, i64 rhs) { return lhs != rhs; }};
    overload<ne> ne_double{[](double lhs, double rhs) { return lhs != rhs; }};
    overload<ne> ne_date{[](date_t lhs, date_t rhs) { return lhs != rhs; }};
    overload<ne> ne_time_of_day{[](time_of_day_t lhs, time_of_day_t rhs) { return lhs != rhs; }};
    overload<ne> ne_date_time{[](date_time_t lhs, date_time_t rhs) { return lhs != rhs; }};
    overload<ne> ne_timedelta{[](timedelta_t lhs, timedelta_t rhs) { return lhs != rhs; }};
};

struct ordering_overloads {
    // Ordering.
    overload<lt> lt_i64{[](i64 lhs, i64 rhs) { return lhs < rhs; }};
    overload<lt> lt_double{[](double lhs, double rhs) { return lhs < rhs; }};
    overload<lt> lt_date{[](date_t lhs, date_t rhs) { return lhs < rhs; }};
    overload<lt> lt_time_of_day{[](time_of_day_t lhs, time_of_day_t rhs) { return lhs < rhs; }};
    overload<lt> lt_date_time{[](date_time_t lhs, date_time_t rhs) { return lhs < rhs; }};
    overload<lt> lt_timedelta{[](timedelta_t lhs, timedelta_t rhs) { return lhs < rhs; }};

    overload<le> le_i64{[](i64 lhs, i64 rhs) { return lhs <= rhs; }};
    overload<le> le_double{[](double lhs, double rhs) { return lhs <= rhs; }};
    overload<le> le_date{[](date_t lhs, date_t rhs) { return lhs <= rhs; }};
    overload<le> le_time_of_day{[](time_of_day_t lhs, time_of_day_t rhs) { return lhs <= rhs; }};
    overload<le> le_date_time{[](date_time_t lhs, date_time_t rhs) { return lhs <= rhs; }};
    overload<le> le_timedelta{[](timedelta_t lhs, timedelta_t rhs) { return lhs <= rhs; }};

    overload<gt> gt_i64{[](i64 lhs, i64 rhs) { return lhs > rhs; }};
    overload<gt> gt_double{[](double lhs, double rhs) { return lhs > rhs; }};
    overload<gt> gt_date{[](date_t lhs, date_t rhs) { return lhs > rhs; }};
    overload<gt> gt_time_of_day{[](time_of_day_t lhs, time_of_day_t rhs) { return lhs > rhs; }};
    overload<gt> gt_date_time{[](date_time_t lhs, date_time_t rhs) { return lhs > rhs; }};
    overload<gt> gt_timedelta{[](timedelta_t lhs, timedelta_t rhs) { return lhs > rhs; }};

    overload<ge> ge_i64{[](i64 lhs, i64 rhs) { return lhs >= rhs; }};
    overload<ge> ge_double{[](double lhs, double rhs) { return lhs >= rhs; }};
    overload<ge> ge_date{[](date_t lhs, date_t rhs) { return lhs >= rhs; }};
    overload<ge> ge_time_of_day{[](time_of_day_t lhs, time_of_day_t rhs) { return lhs >= rhs; }};
    overload<ge> ge_date_time{[](date_time_t lhs, date_time_t rhs) { return lhs >= rhs; }};
    overload<ge> ge_timedelta{[](timedelta_t lhs, timedelta_t rhs) { return lhs >= rhs; }};

    // Comparison result.
    static i64 compare(auto lhs, auto rhs) {
        if (lhs == rhs) {
            return CmpResult::EQ;
        }
        return lhs < rhs ? CmpResult::LT : CmpResult::GT;
    }

    overload<cmp_> cmp_i64{[](i64 lhs, i64 rhs) { return compare(lhs, rhs); }};
    overload<cmp_> cmp_double{[](double lhs, double rhs) { return compare(lhs, rhs); }};
    overload<cmp_> cmp_string{[](std::string_view lhs, std::string_view rhs) { return compare(lhs, rhs); }};
    overload<cmp_> cmp_date{[](date_t lhs, date_t rhs) { return compare(lhs, rhs); }};
    overload<cmp_> cmp_time_of_day{[](time_of_day_t lhs, time_of_day_t rhs) { return compare(lhs, rhs); }};
    overload<cmp_> cmp_date_time{[](date_time_t lhs, date_time_t rhs) { return compare(lhs, rhs); }};
    overload<cmp_> cmp_timedelta{[](timedelta_t lhs, timedelta_t rhs) { return compare(lhs, rhs); }};
};

struct enum_comparison_overloads {
    overload<eq> eq_enum{[](In<TS<ENUM>> lhs, In<TS<ENUM>> rhs) {
        return lhs.value_view().equals(rhs.value_view());
    }};
    overload<ne> ne_enum{[](In<TS<ENUM>> lhs, In<TS<ENUM>> rhs) {
        return !lhs.value_view().equals(rhs.value_view());
    }};
    overload<lt> lt_enum{[](In<TS<ENUM>> lhs, In<TS<ENUM>> rhs) {
        return compare_enum_values(lhs.value_view(), rhs.value_view()) == CmpResult::LT;
    }};
    overload<le> le_enum{[](In<TS<ENUM>> lhs, In<TS<ENUM>> rhs) {
        return compare_enum_values(lhs.value_view(), rhs.value_view()) != CmpResult::GT;
    }};
    overload<gt> gt_enum{[](In<TS<ENUM>> lhs, In<TS<ENUM>> rhs) {
        return compare_enum_values(lhs.value_view(), rhs.value_view()) == CmpResult::GT;
    }};
    overload<ge> ge_enum{[](In<TS<ENUM>> lhs, In<TS<ENUM>> rhs) {
        return compare_enum_values(lhs.value_view(), rhs.value_view()) != CmpResult::LT;
    }};
    overload<cmp_> cmp_enum{[](In<TS<ENUM>> lhs, In<TS<ENUM>> rhs) {
        return compare_enum_values(lhs.value_view(), rhs.value_view());
    }};
};

} // namespace

void register_numeric_operators() {
    register_overloads<add_sub_overloads>();
    register_overloads<mul_div_overloads>();
    register_overloads<floordiv_mod_overloads>();
    register_overloads<power_overloads>();
    register_overloads<bitwise_overloads>();
    register_overloads<quotient_remainder_overloads>();
    register_overloads<transform_overloads>();
    register_overloads<equality_overloads>();
    register_overloads<ordering_overloads>();
    register_overloads<enum_comparison_overloads>();
}

} // namespace hg::operators::details
