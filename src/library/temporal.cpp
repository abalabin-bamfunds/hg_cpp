#include "registration.hpp"

#include <hg/graph.hpp>
#include <hg/library/operators.hpp>
#include <hg/node.hpp>
#include <hg/overload.hpp>
#include <hg/scalar/list/scalar.hpp>
#include <hg/scalar/value.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/tsl/tsl.hpp>
#include <hg/type/scalar_type.hpp>

#include <fmt/chrono.h>
#include <fmt/format.h>

#include <chrono>
#include <array>
#include <charconv>
#include <cstdint>
#include <limits>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace hg::operators::details {
namespace {

using namespace hg::literals;

using ATTRIBUTE = ScalarVariable<"TEMPORAL_ATTRIBUTE", string, symbol>;
using VALUE = hg::operators::VALUE;
template <template <typename, auto...> typename Field>
using TEMPORAL_NAMED = BundleSchemaVariableDeclaration<"TEMPORAL_NAMED", Field>;
inline constexpr auto G = guarantee_variable<"TEMPORAL_GETATTR_G">;
inline constexpr auto COMPONENT_G = guarantee_variable<"TEMPORAL_COMPONENT_G">;

constexpr auto microseconds_per_second = i64{1'000'000};
constexpr auto microseconds_per_day = i64{86'400} * microseconds_per_second;
constexpr auto microseconds_per_hour = i64{3'600} * microseconds_per_second;
constexpr auto microseconds_per_minute = i64{60} * microseconds_per_second;

std::chrono::year_month_day calendar_date(std::chrono::sys_days day) {
    constexpr auto first_day = std::chrono::sys_days{
        std::chrono::year::min() / std::chrono::January / std::chrono::day{1}};
    constexpr auto last_day = std::chrono::sys_days{
        std::chrono::year::max() / std::chrono::December / std::chrono::day{31}};
    if (day < first_day || day > last_day) {
        throw std::out_of_range{"date_time_t calendar field is outside the supported year range"};
    }
    return std::chrono::year_month_day{day};
}

std::chrono::year_month_day calendar_date(date_time_t timestamp) {
    return calendar_date(std::chrono::floor<std::chrono::days>(timestamp));
}

unsigned weekday_encoding(std::chrono::sys_days day) {
    auto weekday = day.time_since_epoch().count() % 7;
    if (weekday < 0) {
        weekday += 7;
    }
    return static_cast<unsigned>((weekday + 4) % 7);
}

i64 time_of_day_microseconds(date_time_t timestamp) {
    auto remainder = timestamp.time_since_epoch().count() % microseconds_per_day;
    if (remainder < 0) {
        remainder += microseconds_per_day;
    }
    return remainder;
}

std::optional<std::string_view> attribute_name(const Scalar<ATTRIBUTE> &name) {
    const auto value = Scalar<>::from(name);
    if (&value.type() == &symbol_type()) {
        const auto symbol_name = scalar_cast<symbol>(value).value();
        if (!symbol_name.has_value()) {
            return std::nullopt;
        }
        return symbol_name.text();
    }
    return scalar_cast<string>(value).value();
}

std::optional<std::string_view> attribute_name(const WiringArguments &arguments) {
    const auto value = arguments.scalar("name");
    if (!value) {
        return std::nullopt;
    }
    return attribute_name(Scalar<ATTRIBUTE>::from(*value));
}

struct date_getattr_graph {
    wp<TS<date_t, G>> value;
    Scalar<ATTRIBUTE> name;

    wp<TS<i64, G>> wire() const {
        const auto name = attribute_name(this->name);
        if (!name) {
            throw std::invalid_argument{"date_t getattr requires a supported attribute name"};
        }
        const auto field = *name;
        if (field == "year") {
            static const auto year = node([](In<TS<date_t, G>> date, Out<TS<i64, G>> output) {
                output.set(static_cast<int>(calendar_date(date.value()).year()));
            });
            return year(value);
        }
        if (field == "month") {
            static const auto month = node([](In<TS<date_t, G>> date, Out<TS<i64, G>> output) {
                output.set(static_cast<unsigned>(calendar_date(date.value()).month()));
            });
            return month(value);
        }
        if (field == "day") {
            static const auto day = node([](In<TS<date_t, G>> date, Out<TS<i64, G>> output) {
                output.set(static_cast<unsigned>(calendar_date(date.value()).day()));
            });
            return day(value);
        }
        if (field == "weekday") {
            static const auto weekday = node([](In<TS<date_t, G>> date, Out<TS<i64, G>> output) {
                const auto encoding = weekday_encoding(date.value());
                output.set(static_cast<i64>((encoding + 6U) % 7U));
            });
            return weekday(value);
        }
        if (field != "isoweekday") {
            throw std::invalid_argument{"unsupported date_t attribute"};
        }

        static const auto isoweekday = node([](In<TS<date_t, G>> date, Out<TS<i64, G>> output) {
            const auto encoding = weekday_encoding(date.value());
            output.set(encoding == 0 ? 7 : encoding);
        });
        return isoweekday(value);
    }
};

struct date_time_getattr_graph {
    wp<TS<date_time_t, G>> value;
    Scalar<ATTRIBUTE> name;

    wp<TS<i64, G>> wire() const {
        const auto name = attribute_name(this->name);
        if (!name) {
            throw std::invalid_argument{"date_time_t getattr requires a supported attribute name"};
        }
        const auto field = *name;
        if (field == "year") {
            static const auto year = node([](In<TS<date_time_t, G>> timestamp, Out<TS<i64, G>> output) {
                const auto date = calendar_date(timestamp.value());
                output.set(static_cast<i64>(static_cast<int>(date.year())));
            });
            return year(value);
        }
        if (field == "month") {
            static const auto month = node([](In<TS<date_time_t, G>> timestamp, Out<TS<i64, G>> output) {
                const auto date = calendar_date(timestamp.value());
                output.set(static_cast<i64>(static_cast<unsigned>(date.month())));
            });
            return month(value);
        }
        if (field == "day") {
            static const auto day = node([](In<TS<date_time_t, G>> timestamp, Out<TS<i64, G>> output) {
                const auto date = calendar_date(timestamp.value());
                output.set(static_cast<i64>(static_cast<unsigned>(date.day())));
            });
            return day(value);
        }
        if (field == "hour") {
            static const auto hour = node([](In<TS<date_time_t, G>> timestamp, Out<TS<i64, G>> output) {
                output.set(time_of_day_microseconds(timestamp.value()) / microseconds_per_hour);
            });
            return hour(value);
        }
        if (field == "minute") {
            static const auto minute = node([](In<TS<date_time_t, G>> timestamp, Out<TS<i64, G>> output) {
                output.set(time_of_day_microseconds(timestamp.value()) / microseconds_per_minute % 60);
            });
            return minute(value);
        }
        if (field == "second") {
            static const auto second = node([](In<TS<date_time_t, G>> timestamp, Out<TS<i64, G>> output) {
                output.set(time_of_day_microseconds(timestamp.value()) / microseconds_per_second % 60);
            });
            return second(value);
        }
        if (field == "microsecond") {
            static const auto microsecond = node([](In<TS<date_time_t, G>> timestamp, Out<TS<i64, G>> output) {
                output.set(time_of_day_microseconds(timestamp.value()) % microseconds_per_second);
            });
            return microsecond(value);
        }
        if (field == "weekday") {
            static const auto weekday = node([](In<TS<date_time_t, G>> timestamp, Out<TS<i64, G>> output) {
                const auto day = std::chrono::floor<std::chrono::days>(timestamp.value());
                const auto weekday = weekday_encoding(day);
                output.set(static_cast<i64>((weekday + 6U) % 7U));
            });
            return weekday(value);
        }

        if (field != "isoweekday") {
            throw std::invalid_argument{"unsupported date_time_t attribute"};
        }

        static const auto isoweekday = node([](In<TS<date_time_t, G>> timestamp, Out<TS<i64, G>> output) {
            const auto day = std::chrono::floor<std::chrono::days>(timestamp.value());
            const auto weekday = weekday_encoding(day);
            output.set(weekday == 0 ? 7 : weekday);
        });
        return isoweekday(value);
    }
};

struct time_of_day_getattr_graph {
    wp<TS<time_of_day_t, G>> value;
    Scalar<ATTRIBUTE> name;

    wp<TS<i64, G>> wire() const {
        const auto name = attribute_name(this->name);
        if (!name) {
            throw std::invalid_argument{"time_of_day_t getattr requires a supported attribute name"};
        }
        const auto field = *name;
        if (field == "hour") {
            static const auto hour = node([](In<TS<time_of_day_t, G>> time, Out<TS<i64, G>> output) {
                output.set(time.value().time_since_midnight().count() / microseconds_per_hour);
            });
            return hour(value);
        }
        if (field == "minute") {
            static const auto minute = node([](In<TS<time_of_day_t, G>> time, Out<TS<i64, G>> output) {
                output.set(time.value().time_since_midnight().count() / microseconds_per_minute % 60);
            });
            return minute(value);
        }
        if (field == "second") {
            static const auto second = node([](In<TS<time_of_day_t, G>> time, Out<TS<i64, G>> output) {
                output.set(time.value().time_since_midnight().count() / microseconds_per_second % 60);
            });
            return second(value);
        }
        if (field != "microsecond") {
            throw std::invalid_argument{"unsupported time_of_day_t attribute"};
        }
        static const auto microsecond = node([](In<TS<time_of_day_t, G>> time, Out<TS<i64, G>> output) {
            output.set(time.value().time_since_midnight().count() % microseconds_per_second);
        });
        return microsecond(value);
    }
};

struct timedelta_getattr_graph {
    wp<TS<timedelta_t, G>> value;
    Scalar<ATTRIBUTE> name;

    static const ScalarType *resolve(VALUE, const WiringArguments &arguments) {
        const auto name = attribute_name(arguments);
        if (!name) {
            throw std::invalid_argument{"timedelta_t getattr requires a supported attribute name"};
        }
        if (*name == "days" || *name == "seconds" || *name == "microseconds") {
            return &hg::details::scalar_type_for<i64>();
        }
        if (*name == "total_seconds") {
            return &hg::details::scalar_type_for<double>();
        }
        throw std::invalid_argument{"unsupported timedelta_t attribute"};
    }

    wp<TS<VALUE, G>> wire() const {
        const auto name = attribute_name(this->name);
        if (!name) {
            throw std::invalid_argument{"timedelta_t getattr requires a supported attribute name"};
        }
        const auto field = *name;
        if (field == "days") {
            static const auto days = node([](In<TS<timedelta_t, G>> duration, Out<TS<i64, G>> output) {
                output.set(std::chrono::floor<std::chrono::days>(duration.value()).count());
            });
            return wp<TS<VALUE, G>>{days(value)};
        }
        if (field == "seconds") {
            static const auto seconds = node([](In<TS<timedelta_t, G>> duration, Out<TS<i64, G>> output) {
                auto remainder = duration.value().count() % microseconds_per_day;
                if (remainder < 0) {
                    remainder += microseconds_per_day;
                }
                output.set(remainder / microseconds_per_second);
            });
            return wp<TS<VALUE, G>>{seconds(value)};
        }

        if (field == "microseconds") {
            static const auto microseconds = node([](In<TS<timedelta_t, G>> duration, Out<TS<i64, G>> output) {
                auto remainder = duration.value().count() % microseconds_per_second;
                if (remainder < 0) {
                    remainder += microseconds_per_second;
                }
                output.set(remainder);
            });
            return wp<TS<VALUE, G>>{microseconds(value)};
        }

        if (field != "total_seconds") {
            throw std::invalid_argument{"unsupported timedelta_t attribute"};
        }

        static const auto total_seconds = node([](In<TS<timedelta_t, G>> duration, Out<TS<double, G>> output) {
            output.set(static_cast<double>(duration.value().count()) / 1'000'000.0);
        });
        return wp<TS<VALUE, G>>{total_seconds(value)};
    }
};

struct temporal_overloads {
    overload<getattr> getattr_date{graph<date_getattr_graph>()};
    overload<getattr> getattr_date_time_i64{graph<date_time_getattr_graph>()};
    overload<getattr> getattr_time_of_day{graph<time_of_day_getattr_graph>()};
    overload<getattr> getattr_timedelta{graph<VALUE, timedelta_getattr_graph>()};
};

struct temporal_conversion_overloads {
    static time_of_day_t parse_time_of_day(std::string_view text) {
        if (text.size() < 8 || text[2] != ':' || text[5] != ':') {
            throw std::invalid_argument{"time must use ISO form HH:MM:SS[.ffffff]"};
        }
        const auto hour = parse_component(text.substr(0, 2));
        const auto minute = parse_component(text.substr(3, 2));
        const auto second = parse_component(text.substr(6, 2));
        if (hour > 23 || minute > 59 || second > 59) {
            throw std::invalid_argument{"time contains an invalid time of day"};
        }

        auto position = std::size_t{8};
        auto microsecond = 0U;
        if (position < text.size()) {
            if (text[position] != '.') {
                throw std::invalid_argument{"time must use ISO form HH:MM:SS[.ffffff]"};
            }
            const auto fraction_begin = ++position;
            while (position < text.size() && text[position] >= '0' && text[position] <= '9') {
                ++position;
            }
            const auto fraction_length = position - fraction_begin;
            if (fraction_length == 0 || fraction_length > 6 || position != text.size()) {
                throw std::invalid_argument{"time fraction must contain one to six digits"};
            }
            microsecond = parse_component(text.substr(fraction_begin, fraction_length));
            for (auto index = fraction_length; index < 6; ++index) {
                microsecond *= 10;
            }
        }
        return time_of_day_t{std::chrono::hours{hour} + std::chrono::minutes{minute} +
                             std::chrono::seconds{second} + std::chrono::microseconds{microsecond}};
    }

    static std::string time_of_day_text(time_of_day_t value) {
        const auto time = value.time_since_midnight();
        const auto whole_seconds = std::chrono::floor<std::chrono::seconds>(time);
        auto text = fmt::format("{:%H:%M:%S}", whole_seconds);
        const auto microseconds = (time - whole_seconds).count();
        if (microseconds != 0) {
            text.append(fmt::format(".{:06}", microseconds));
        }
        return text;
    }

    static unsigned parse_component(std::string_view text) {
        auto value = 0U;
        const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
        if (result.ec != std::errc{} || result.ptr != text.data() + text.size()) {
            throw std::invalid_argument{"invalid ISO date or timestamp"};
        }
        return value;
    }

    static date_t parse_date(std::string_view text) {
        if (text.size() != 10 || text[4] != '-' || text[7] != '-') {
            throw std::invalid_argument{"date must use ISO form YYYY-MM-DD"};
        }

        const auto year = parse_component(text.substr(0, 4));
        const auto month = parse_component(text.substr(5, 2));
        const auto day = parse_component(text.substr(8, 2));
        const auto calendar = std::chrono::year{static_cast<int>(year)} / std::chrono::month{month} /
                              std::chrono::day{day};
        if (year == 0 || !calendar.ok()) {
            throw std::invalid_argument{"date is outside the supported ISO calendar"};
        }
        return std::chrono::sys_days{calendar};
    }

    static date_time_t date_time_at_midnight(date_t date) {
        constexpr auto maximum_days = std::numeric_limits<i64>::max() / microseconds_per_day;
        constexpr auto minimum_days = std::numeric_limits<i64>::min() / microseconds_per_day;
        const auto days = static_cast<i64>(date.time_since_epoch().count());
        if (days < minimum_days || days > maximum_days) {
            throw std::overflow_error{"date_t midnight is outside the date_time_t range"};
        }
        return date_time_t{timedelta_t{days * microseconds_per_day}};
    }

    static i64 checked_timestamp_add(i64 lhs, i64 rhs) {
        constexpr auto maximum = std::numeric_limits<i64>::max();
        constexpr auto minimum = std::numeric_limits<i64>::min();
        if ((rhs > 0 && lhs > maximum - rhs) || (rhs < 0 && lhs < minimum - rhs)) {
            throw std::overflow_error{"ISO timestamp is outside the date_time_t range"};
        }
        return lhs + rhs;
    }

    static date_time_t parse_date_time(std::string_view text) {
        const auto date = parse_date(text.substr(0, 10));
        if (text.size() == 10) {
            return date_time_at_midnight(date);
        }
        if (text.size() < 19 || (text[10] != 'T' && text[10] != ' ') || text[13] != ':' || text[16] != ':') {
            throw std::invalid_argument{
                "timestamp must use ISO form YYYY-MM-DDTHH:MM:SS[.ffffff][Z|+HH:MM|-HH:MM]"};
        }

        const auto hour = parse_component(text.substr(11, 2));
        const auto minute = parse_component(text.substr(14, 2));
        const auto second = parse_component(text.substr(17, 2));
        if (hour > 23 || minute > 59 || second > 59) {
            throw std::invalid_argument{"timestamp contains an invalid time of day"};
        }

        auto position = std::size_t{19};
        auto microsecond = 0U;
        if (position < text.size() && text[position] == '.') {
            ++position;
            const auto fraction_begin = position;
            while (position < text.size() && text[position] >= '0' && text[position] <= '9') {
                ++position;
            }
            const auto fraction_length = position - fraction_begin;
            if (fraction_length == 0 || fraction_length > 6) {
                throw std::invalid_argument{"timestamp fraction must contain one to six digits"};
            }
            microsecond = parse_component(text.substr(fraction_begin, fraction_length));
            for (auto index = fraction_length; index < 6; ++index) {
                microsecond *= 10;
            }
        }

        auto offset_minutes = 0;
        if (position < text.size() && text[position] == 'Z') {
            ++position;
        } else if (position < text.size() && (text[position] == '+' || text[position] == '-')) {
            const auto sign = text[position] == '+' ? 1 : -1;
            if (text.size() - position != 6 || text[position + 3] != ':') {
                throw std::invalid_argument{"timestamp offset must use ISO form +HH:MM or -HH:MM"};
            }
            const auto offset_hour = parse_component(text.substr(position + 1, 2));
            const auto offset_minute = parse_component(text.substr(position + 4, 2));
            if (offset_hour > 23 || offset_minute > 59) {
                throw std::invalid_argument{"timestamp contains an invalid UTC offset"};
            }
            offset_minutes = sign * static_cast<int>(offset_hour * 60 + offset_minute);
            position += 6;
        }
        if (position != text.size()) {
            throw std::invalid_argument{"timestamp contains trailing characters"};
        }

        const auto daytime = std::chrono::hours{hour} + std::chrono::minutes{minute} +
                             std::chrono::seconds{second} + std::chrono::microseconds{microsecond};
        const auto midnight = date_time_at_midnight(date).time_since_epoch().count();
        const auto local = checked_timestamp_add(midnight, daytime.count());
        const auto offset = i64{offset_minutes} * microseconds_per_minute;
        return date_time_t{timedelta_t{checked_timestamp_add(local, -offset)}};
    }

    static std::string date_text(date_t value) {
        constexpr auto first_day = date_t{std::chrono::year{1} / std::chrono::January / std::chrono::day{1}};
        constexpr auto last_day = date_t{std::chrono::year{9999} / std::chrono::December / std::chrono::day{31}};
        if (value < first_day || value > last_day) {
            throw std::out_of_range{"date_t is outside the supported ISO calendar"};
        }
        const auto date = std::chrono::year_month_day{value};
        return fmt::format("{:%Y-%m-%d}",
                           fmt::year_month_day{fmt::year{static_cast<int>(date.year())},
                                               fmt::month{static_cast<unsigned>(date.month())},
                                               fmt::day{static_cast<unsigned>(date.day())}});
    }

    static RequirementResult convert_result_matches(const WiringArguments &arguments) {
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

    overload<convert> convert_date_from_string{eval = [](std::string_view text) { return parse_date(text); },
                                                require = convert_result_matches};
    overload<convert> convert_date_from_symbol{eval = [](symbol text) { return parse_date(text.text()); },
                                               require = convert_result_matches};
    overload<convert> convert_date_from_date_time{eval = [](date_time_t timestamp) {
        return std::chrono::floor<std::chrono::days>(timestamp);
    }, require = convert_result_matches};
    overload<convert> convert_date_time_from_string{eval = [](std::string_view text) { return parse_date_time(text); },
                                                    require = convert_result_matches};
    overload<convert> convert_date_time_from_symbol{eval = [](symbol text) {
        return parse_date_time(text.text());
    }, require = convert_result_matches};
    overload<convert> convert_date_time_from_date{eval = [](date_t date) {
        return date_time_at_midnight(date);
    }, require = convert_result_matches};
    overload<convert> convert_date_to_string{eval = [](date_t date) { return date_text(date); },
                                             require = convert_result_matches};
    overload<convert> convert_date_to_symbol{eval = [](date_t date) { return symbol{date_text(date)}; },
                                             require = convert_result_matches};
    overload<convert> convert_time_of_day_from_string{eval = [](std::string_view text) {
        return parse_time_of_day(text);
    }, require = convert_result_matches};
    overload<convert> convert_time_of_day_from_symbol{eval = [](symbol text) {
        return parse_time_of_day(text.text());
    }, require = convert_result_matches};
    overload<convert> convert_time_of_day_from_date_time{eval = [](date_time_t timestamp) {
        return time_of_day_t{std::chrono::microseconds{time_of_day_microseconds(timestamp)}};
    }, require = convert_result_matches};
    overload<convert> convert_time_of_day_to_string{eval = [](time_of_day_t time) {
        return time_of_day_text(time);
    }, require = convert_result_matches};
    overload<convert> convert_time_of_day_to_symbol{eval = [](time_of_day_t time) {
        return symbol{time_of_day_text(time)};
    }, require = convert_result_matches};
};

struct temporal_combine_overloads {
    static date_t make_date(i64 year, i64 month, i64 day) {
        if (year < 1 || year > 9999 || month < 1 || month > 12 || day < 1 || day > 31) {
            throw std::invalid_argument{"date components are outside the supported calendar"};
        }

        const auto calendar = std::chrono::year{static_cast<int>(year)} /
                              std::chrono::month{static_cast<unsigned>(month)} /
                              std::chrono::day{static_cast<unsigned>(day)};
        if (!calendar.ok()) {
            throw std::invalid_argument{"date components do not form a valid calendar date"};
        }
        return std::chrono::sys_days{calendar};
    }

    static const TimeSeriesType *requested_result(const WiringArguments &arguments) {
        const auto *mapping = arguments.type_map().find(::hg::details::type_parameter<OUT>());
        const auto *requested_mapping = mapping == nullptr ? nullptr : std::get_if<const Type *>(mapping);
        return requested_mapping == nullptr || *requested_mapping == nullptr
                   ? nullptr
                   : type_cast<TimeSeriesType>(*requested_mapping);
    }

    static const TimeSeriesValueType *result_value_type(const WiringArguments &arguments) {
        const auto *result = requested_result(arguments);
        return result == nullptr ? nullptr : type_cast<TimeSeriesValueType>(&result->target_type());
    }

    static RequirementResult require_combine_date(const WiringArguments &arguments) {
        const auto *value = result_value_type(arguments);
        if (value == nullptr || &value->value_type() != &date_type()) {
            return reject("combine date fields requires a TS<date_t> result");
        }
        return accept;
    }

    static RequirementResult require_combine_timedelta(const WiringArguments &arguments) {
        const auto *value = result_value_type(arguments);
        if (value == nullptr || &value->value_type() != &timedelta_type()) {
            return reject("combine duration components requires a TS<timedelta_t> result");
        }

        constexpr auto names = std::array<std::string_view, 7>{
            "weeks", "days", "hours", "minutes", "seconds", "milliseconds", "microseconds"};
        for (auto index = std::size_t{}; index < arguments.size(); ++index) {
            if (std::ranges::find(names, arguments.argument_name(index).text()) == names.end()) {
                return reject("combine[TS<timedelta_t>] accepts only named duration components");
            }
        }
        return accept;
    }

    struct combine_timedelta_component {
        i64 factor;
        i64 minimum;
        i64 maximum;
        bool required;

        i64 add_component(i64 total, i64 value) const {
            constexpr auto total_maximum = std::numeric_limits<i64>::max();
            constexpr auto total_minimum = std::numeric_limits<i64>::min();
            if (value > maximum || value < minimum) {
                throw std::overflow_error{"combined timedelta_t is outside the i64 microsecond range"};
            }

            const auto contribution = value * factor;
            if ((contribution > 0 && total > total_maximum - contribution) ||
                (contribution < 0 && total < total_minimum - contribution)) {
                throw std::overflow_error{"combined timedelta_t is outside the i64 microsecond range"};
            }
            return total + contribution;
        }
    };

    struct combine_timedelta_impl {
        In<TSL<TS<i64, COMPONENT_G>, SIZE>, InputValidity::all_valid> values;
        Scalar<List<combine_timedelta_component>> components;
        Scalar<timedelta_t> base;
        Out<TS<timedelta_t, COMPONENT_G>> output;

        void evaluate() const {
            auto total = base.value().count();
            const auto component_metadata = components.value();
            for (auto index = std::size_t{}; index < values.size(); ++index) {
                const auto component = component_metadata[index];
                total = component.add_component(total, values[index].value());
            }
            output.set(timedelta_t{total});
        }
    };

    struct combine_timedelta_optional {
        In<TSL<TS<i64, COMPONENT_G>, SIZE>, optional> values;
        Scalar<List<combine_timedelta_component>> components;
        Scalar<timedelta_t> base;
        Out<TS<timedelta_t>> output;

        void evaluate() const {
            auto total = base.value().count();
            const auto component_metadata = components.value();
            for (auto index = std::size_t{}; index < values.size(); ++index) {
                const auto value = values[index];
                const auto component = component_metadata[index];
                if (!value.valid()) {
                    if (component.required) {
                        output.invalidate();
                        return;
                    }
                    continue;
                }

                total = component.add_component(total, value.value());
            }
            output.set(timedelta_t{total});
        }
    };

    overload<combine> combine_date{graph<OUT>(require = require_combine_date,
                                               [](wp<TS<i64>, "year"_n> year, wp<TS<i64>, "month"_n> month,
                                                  wp<TS<i64>, "day"_n> day) {
        static const auto construct = node([](i64 year, i64 month, i64 day) { return make_date(year, month, day); });
        return construct(year, month, day).template as<OUT>();
    })};

    overload<combine> combine_timedelta{graph<OUT>(require = require_combine_timedelta,
        [](wp<TSB<TEMPORAL_NAMED>, "values"_n, var_kwargs, optional> values) -> wp<OUT> {
            constexpr auto names = std::array<std::string_view, 7>{
                "weeks", "days", "hours", "minutes", "seconds", "milliseconds", "microseconds"};
            constexpr auto factors = std::array<i64, 7>{
                7 * microseconds_per_day,
                microseconds_per_day,
                microseconds_per_hour,
                microseconds_per_minute,
                microseconds_per_second,
                1'000,
                1,
            };

            auto base = i64{};
            auto points = std::vector<WiringPoint>{};
            auto component_metadata = std::vector<combine_timedelta_component>{};
            points.reserve(values.size());
            component_metadata.reserve(values.size());
            auto all_required = true;

            for (auto index = std::size_t{}; index < values.size(); ++index) {
                const auto argument = values[index];
                const auto name = argument.name()->text();
                const auto component = static_cast<std::size_t>(std::distance(names.begin(),
                    std::ranges::find(names, name)));
                const auto factor = factors[component];
                const auto minimum = std::numeric_limits<i64>::min() / factor;
                const auto maximum = std::numeric_limits<i64>::max() / factor;
                const auto component_info = combine_timedelta_component{factor, minimum, maximum, true};

                if (argument.is_scalar()) {
                    const auto scalar = argument.scalar();
                    if (&scalar.type() != &int64_type()) {
                        throw WiringError{"timedelta_t components must be integer scalars or time series"};
                    }
                    base = component_info.add_component(base, scalar_cast<i64>(scalar).value());
                    continue;
                }

                const auto point = argument.time_series();
                if (!TS<i64>::type().accepts(point.type())) {
                    throw WiringError{"timedelta_t components must be integer scalars or time series"};
                }
                points.push_back(point);
                auto series_component = component_info;
                series_component.required = !argument.requires_optional();
                component_metadata.push_back(series_component);
                all_required &= series_component.required;
            }

            if (points.empty()) {
                return operators::const_(timedelta_t{base}).template as<OUT>();
            }

            const auto components = tsl(std::span<const WiringPoint>{points});
            if (all_required) {
                static const auto construct = node<combine_timedelta_impl>();
                const auto component_values = ScalarValue<List<combine_timedelta_component>>{component_metadata};
                const auto base_value = ScalarValue<timedelta_t>{timedelta_t{base}};
                const auto result = construct(components, component_values, base_value);
                return result.template as<OUT>();
            }

            static const auto construct = node<combine_timedelta_optional>();
            const auto component_values = ScalarValue<List<combine_timedelta_component>>{component_metadata};
            const auto base_value = ScalarValue<timedelta_t>{timedelta_t{base}};
            const auto result = construct(components, component_values, base_value);
            return result.template as<OUT>();
        })};
};

} // namespace

void register_temporal_operators() {
    register_overloads<temporal_overloads>();
    register_overloads<temporal_conversion_overloads>();
    register_overloads<temporal_combine_overloads>();
}

} // namespace hg::operators::details
