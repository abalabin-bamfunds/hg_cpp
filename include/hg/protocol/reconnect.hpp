#pragma once

#include <hg/graph/wiring_point.hpp>
#include <hg/library/details/wiring_point_operators.hpp>
#include <hg/library/operators.hpp>
#include <hg/scalar/builtins.hpp>
#include <hg/util/named_argument.hpp>

#include <bit>
#include <chrono>
#include <cstdint>
#include <stdexcept>

namespace hg::protocol {

struct ReconnectOptions {
    timedelta_t initial_delay = std::chrono::milliseconds{100};
    timedelta_t max_delay = std::chrono::seconds{30};

    void validate() const {
        if (initial_delay <= timedelta_t{}) {
            throw std::invalid_argument{"reconnect initial_delay must be positive"};
        }
        if (max_delay < initial_delay) {
            throw std::invalid_argument{"reconnect max_delay must be at least initial_delay"};
        }
    }
};

[[nodiscard]] inline wp<TS<bool>> retry_with_backoff(wp<TS<bool>> failures, wp<TS<bool>> success,
                                                     ReconnectOptions options = {}) {
    using namespace hg::literals;
    using namespace operators;
    using operators::pow;
    using operators::random;

    options.validate();
    const auto max_power = static_cast<std::uint64_t>(options.max_delay.count() / options.initial_delay.count());
    const auto max_exponent = static_cast<i64>(std::bit_width(max_power) - 1U);
    const auto failure_count = sums(sample(failures, const_(i64{1})), "reset"_n = success)
                                   .as<TS<i64>>();
    const auto attempt = (failure_count - i64{1}).as<TS<i64>>();
    const auto backoff = if_then_else(
        attempt > max_exponent, const_(options.max_delay),
        options.initial_delay * pow(2.0, convert[type<TS<double>>](clip(attempt, i64{0}, max_exponent))))
                            .as<TS<timedelta_t>>();
    const auto randomized_delay = (backoff * random(failures)).as<TS<timedelta_t>>();
    return delay(failures, randomized_delay).as<TS<bool>>();
}

} // namespace hg::protocol
