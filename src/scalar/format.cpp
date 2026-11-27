#include <hg/scalar/format.hpp>

#include <hg/scalar/bundle/scalar.hpp>
#include <hg/scalar/dict/scalar.hpp>
#include <hg/scalar/list/scalar.hpp>
#include <hg/scalar/set/scalar.hpp>
#include <hg/scalar/struct/scalar.hpp>
#include <hg/scalar/tuple/scalar.hpp>
#include <hg/type/scalar_type.hpp>
#include <hg/util/static_storage.hpp>

#include <fmt/chrono.h>
#include <fmt/ranges.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace hg {
namespace {

template <typename... Arguments>
void write(fmt::format_context &context, fmt::format_string<Arguments...> pattern, Arguments &&...arguments) {
    context.advance_to(fmt::format_to(context.out(), pattern, std::forward<Arguments>(arguments)...));
}

void format_value(Scalar<SCALAR> value, fmt::format_context &context);

void format_byte(Scalar<byte> value, fmt::format_context &context) {
    write(context, "{}", std::to_integer<unsigned int>(value.value()));
}

void format_bytes(Scalar<bytes> value, fmt::format_context &context) {
    write(context, "bytes(\"");
    for (const auto item : value.value()) {
        write(context, "{:02x}", std::to_integer<unsigned int>(item));
    }
    write(context, "\")");
}

void format_date_time(Scalar<date_time_t> value, fmt::format_context &context) {
    write(context, "{:%Y-%m-%dT%H:%M:%S}Z", value.value());
}

void format_date(Scalar<date_t> value, fmt::format_context &context) {
    constexpr auto first_day = std::chrono::sys_days{
        std::chrono::year::min() / std::chrono::January / std::chrono::day{1}};
    constexpr auto last_day = std::chrono::sys_days{
        std::chrono::year::max() / std::chrono::December / std::chrono::day{31}};
    const auto day = value.value();
    if (day < first_day || day > last_day) {
        throw std::out_of_range{"date_t is outside the supported chrono calendar"};
    }
    const auto date = std::chrono::year_month_day{day};
    write(context, "{:%Y-%m-%d}",
          fmt::year_month_day{fmt::year{static_cast<int>(date.year())},
                              fmt::month{static_cast<unsigned>(date.month())},
                              fmt::day{static_cast<unsigned>(date.day())}});
}

void format_time_of_day(time_of_day_t value, fmt::format_context &context) {
    const auto time = value.time_since_midnight();
    write(context, "{:%H:%M:%S}.{:06}", std::chrono::floor<std::chrono::seconds>(time), time.count() % 1'000'000);
}

void format_duration(timedelta_t value, fmt::format_context &context) {
    using Rep = timedelta_t::rep;
    using UnsignedRep = std::make_unsigned_t<Rep>;

    const auto count = value.count();
    const auto negative = count < 0;
    const auto magnitude = negative ? UnsignedRep{0} - static_cast<UnsignedRep>(count)
                                    : static_cast<UnsignedRep>(count);
    constexpr auto microseconds_per_day = UnsignedRep{24} * 60 * 60 * 1'000'000;

    const auto days = magnitude / microseconds_per_day;
    const auto remainder = magnitude % microseconds_per_day;
    if (negative) {
        write(context, "-");
    }
    if (days != 0) {
        write(context, "{}d ", days);
    }

    write(context, "{:%H:%M:%S}", timedelta_t{static_cast<Rep>(remainder)});
}

void format_string(std::string_view value, fmt::format_context &context) { write(context, "{:?}", value); }

void format_enum(Scalar<ENUM> value, fmt::format_context &context) {
    const auto bits = value.value_bits();
    if (const auto *member = value.type().member(bits); member != nullptr) {
        write(context, "{}.{}", value.type().name().text(), member->name.text());
    } else if (value.type().underlying_is_signed()) {
        write(context, "{}", value.type().signed_value(bits));
    } else {
        write(context, "{}", bits);
    }
}

void format_value(Scalar<SCALAR> value, fmt::format_context &context) {
    value.visit(
        [&](const Scalar<byte> *item) { format_byte(*item, context); },
        [&](const Scalar<bytes> *item) { format_bytes(*item, context); },
        [&](const Scalar<bool> *item) { write(context, "{}", item->value()); },
        [&](const Scalar<i64> *item) { write(context, "{}", item->value()); },
        [&](const Scalar<double> *item) { write(context, "{}", item->value()); },
        [&](const Scalar<date_t> *item) { format_date(*item, context); },
        [&](const Scalar<time_of_day_t> *item) { format_time_of_day(item->value(), context); },
        [&](const Scalar<date_time_t> *item) { format_date_time(*item, context); },
        [&](const Scalar<timedelta_t> *item) { format_duration(item->value(), context); },
        [&](const Scalar<string> *item) { format_string(item->value(), context); },
        [&](const Scalar<symbol> *item) { format_string(item->value().text(), context); },
        [&](const Scalar<List<SCALAR>> *items) {
            write(context, "[");
            for (auto index = std::size_t{}; index < items->size(); ++index) {
                if (index != 0) {
                    write(context, ", ");
                }
                format_value((*items)[index], context);
            }
            write(context, "]");
        },
        [&](const Scalar<Set<SCALAR>> *items) {
            if (items->empty()) {
                write(context, "set()");
                return;
            }

            auto values = std::vector<std::string>{};
            values.reserve(items->size());
            items->for_each([&](Scalar<SCALAR> item) { values.push_back(fmt::format("{}", item)); });
            std::ranges::sort(values);
            write(context, "{{{}}}", fmt::join(values, ", "));
        },
        [&](const Scalar<Dict<SCALAR, SCALAR>> *items) {
            auto entries = std::vector<std::string>{};
            entries.reserve(items->size());
            items->for_each([&](Scalar<SCALAR> key, Scalar<SCALAR> item) {
                entries.push_back(fmt::format("{}: {}", key, item));
            });
            std::ranges::sort(entries);
            write(context, "{{{}}}", fmt::join(entries, ", "));
        },
        [&](const Scalar<TUPLE> *items) {
            write(context, "(");
            for (auto index = std::size_t{}; index < items->size(); ++index) {
                if (index != 0) {
                    write(context, ", ");
                }
                format_value((*items)[index], context);
            }
            if (items->size() == 1) {
                write(context, ",");
            }
            write(context, ")");
        },
        [&](const Scalar<STRUCT> *items) {
            write(context, "{{");
            for (auto index = std::size_t{}; index < items->field_count(); ++index) {
                if (index != 0) {
                    write(context, ", ");
                }
                format_string(items->field_name(index), context);
                write(context, ": ");
                format_value((*items)[index], context);
            }
            write(context, "}}");
        },
        [&](const Scalar<ENUM> *item) { format_enum(*item, context); },
        [&](const Scalar<HIERARCHICAL> *items) {
            write(context, "{{");
            auto first = true;
            for (auto index = std::size_t{}; index < items->field_count(); ++index) {
                if (!items->present(index)) {
                    continue;
                }
                if (!first) {
                    write(context, ", ");
                }
                format_string(items->field_name(index), context);
                write(context, ": ");
                format_value((*items)[index], context);
                first = false;
            }
            write(context, "}}");
        },
        [&](const Scalar<> *extension) {
            const auto &dispatch = ScalarDispatch<ScalarFormatOperations>::instance();
            const auto *operations = dispatch.find(extension->runtime_type(), &ScalarFormatOperations::format);
            if (operations == nullptr) {
                const auto name = extension->type().format_name();
                throw fmt::format_error{fmt::format("no scalar formatter registered for `{}`", name)};
            }
            operations->format(*extension, context);
        },
        ddv::noop);
}

void format_native_int(Scalar<> value, fmt::format_context &context) {
    write(context, "{}", Scalar<int>::from(value).value());
}

void format_native_float(Scalar<> value, fmt::format_context &context) {
    write(context, "{}", Scalar<float>::from(value).value());
}

} // namespace

template <> ScalarDispatch<ScalarFormatOperations> &ScalarDispatch<ScalarFormatOperations>::instance() noexcept {
    static auto dispatch = util::static_storage<ScalarDispatch<ScalarFormatOperations>>{};
    static const auto initialized = [&] {
        auto &operations = dispatch.get();
        (void)operations.add(int_type(), ScalarFormatOperations{&format_native_int});
        (void)operations.add(float_type(), ScalarFormatOperations{&format_native_float});
        return true;
    }();
    (void)initialized;
    return dispatch.get();
}

void format_scalar(Scalar<> value, fmt::format_context &context) {
    format_value(Scalar<SCALAR>::from(value), context);
}

} // namespace hg
