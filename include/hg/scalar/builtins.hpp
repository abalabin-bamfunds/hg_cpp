#pragma once

#include <hg/evaluation_time.hpp>
#include <hg/scalar/buffer.hpp>
#include <hg/scalar/bytes.hpp>
#include <hg/scalar/string.hpp>
#include <hg/scalar/time_of_day.hpp>
#include <hg/util/symbol.hpp>

#include <tp/tpack.h>

#include <chrono>
#include <cstddef>
#include <cstdint>

namespace hg {

using byte = std::byte;
using i64 = std::int64_t;
using date_t = std::chrono::sys_days;
using date_time_t = EvaluationTime;
using timedelta_t = std::chrono::microseconds;
using symbol = util::symbol;

namespace details {

// Drives generic handling of the atomic scalar declarations supplied by the engine.
inline constexpr auto builtin_scalar_declarations =
    tp::tpack_v<byte, bool, i64, double, date_time_t, timedelta_t, string, bytes, symbol, date_t, time_of_day_t>;
using BuiltinScalarTypes = decltype(builtin_scalar_declarations);

} // namespace details

} // namespace hg
