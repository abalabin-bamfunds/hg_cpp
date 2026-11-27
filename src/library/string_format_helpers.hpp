#pragma once

#include <hg/scalar/scalar.hpp>

#include <fmt/args.h>
#include <fmt/chrono.h>

#include <chrono>
#include <cstddef>
#include <stdexcept>
#include <utility>

namespace hg::operators::details {

template <typename VALUE>
void push_format_argument(fmt::dynamic_format_arg_store<fmt::format_context> &store, const char *name,
                          VALUE value) {
    if (name == nullptr) {
        store.push_back(value);
    } else {
        store.push_back(fmt::arg(name, value));
    }
}

template <typename FALLBACK>
void push_scalar_format_argument(fmt::dynamic_format_arg_store<fmt::format_context> &store, const char *name,
                                 Scalar<SCALAR> value, FALLBACK &&push_fallback) {
    value.visit(
        [&](const Scalar<byte> *item) {
            push_format_argument(store, name, std::to_integer<unsigned int>(item->value()));
        },
        [&](const Scalar<bool> *item) { push_format_argument(store, name, item->value()); },
        [&](const Scalar<i64> *item) { push_format_argument(store, name, item->value()); },
        [&](const Scalar<double> *item) { push_format_argument(store, name, item->value()); },
        [&](const Scalar<date_t> *item) {
            constexpr auto first_day = std::chrono::sys_days{
                std::chrono::year::min() / std::chrono::January / std::chrono::day{1}};
            constexpr auto last_day = std::chrono::sys_days{
                std::chrono::year::max() / std::chrono::December / std::chrono::day{31}};
            const auto day = item->value();
            if (day < first_day || day > last_day) {
                throw std::out_of_range{"date_t is outside the supported chrono calendar"};
            }
            push_format_argument(store, name, day);
        },
        [&](const Scalar<date_time_t> *item) { push_format_argument(store, name, item->value()); },
        [&](const Scalar<time_of_day_t> *item) {
            const auto time = item->value().time_since_midnight();
            auto text = fmt::format("{:%H:%M:%S}.{:06}", std::chrono::floor<std::chrono::seconds>(time),
                                    time.count() % 1'000'000);
            push_format_argument(store, name, std::move(text));
        },
        [&](const Scalar<timedelta_t> *item) { push_format_argument(store, name, item->value()); },
        [&](const Scalar<string> *item) { push_format_argument(store, name, item->value()); },
        [&](const Scalar<symbol> *item) { push_format_argument(store, name, item->value().text()); },
        [&](const auto *) { std::forward<FALLBACK>(push_fallback)(store, name, value); }, ddv::noop);
}

} // namespace hg::operators::details
