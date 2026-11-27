#pragma once

#include <hg/evaluation_time.hpp>
#include <hg/scalar/builtins.hpp>
#include <hg/python/export.hpp>

#include <nanobind/stl/chrono.h>
#include <nanobind/nanobind.h>

#include <chrono>
#include <cstdint>

namespace hg::python {

enum class TimestampReadResult { converted, rejected, error };

// The caller must hold the GIL and pass a non-null source. Rejection leaves PyErr clear unless strict is true;
// strict rejection sets TypeError. Property and integer-conversion errors preserve PyErr, and duration overflow
// sets OverflowError in either mode.
HG_PYTHON_API TimestampReadResult read_evaluation_time(
    nanobind::handle source, EvaluationTime &value, bool strict);
HG_PYTHON_API TimestampReadResult read_date(nanobind::handle source, date_t &value, bool strict);
HG_PYTHON_API TimestampReadResult read_time_of_day(nanobind::handle source, time_of_day_t &value, bool strict);
HG_PYTHON_API TimestampReadResult read_timedelta(
    nanobind::handle source, std::chrono::microseconds &value, bool strict);

} // namespace hg::python

namespace nanobind::detail {

// HG timestamps use timezone-naive UTC calendar fields and exact microseconds.
template <> class type_caster<hg::EvaluationTime> {
  public:
    NB_TYPE_CASTER(hg::EvaluationTime, const_name("datetime.datetime"))

    bool from_python(handle source, std::uint32_t, cleanup_list *) noexcept {
        if (!source) {
            return false;
        }
        auto result = hg::python::TimestampReadResult::error;
        try {
            result = hg::python::read_evaluation_time(source, value, false);
        } catch (...) {
            PyErr_Clear();
            return false;
        }
        if (result != hg::python::TimestampReadResult::converted) {
            PyErr_Clear();
            return false;
        }
        return true;
    }

    static handle from_cpp(hg::EvaluationTime source, rv_policy, cleanup_list *cleanup) noexcept {
        using namespace std::chrono;
        constexpr auto first = sys_days{year{1} / January / 1};
        constexpr auto last = sys_days{year{10000} / January / 1};
        if (source < first || source >= last) {
            PyErr_SetString(PyExc_OverflowError, "hgraph.EvaluationTime is outside the datetime.datetime range");
            return {};
        }

        const auto date = floor<days>(source);
        const auto calendar = year_month_day{date};
        const auto time = hh_mm_ss{source - date};
        return pack_datetime(static_cast<int>(calendar.year()), static_cast<unsigned int>(calendar.month()),
                             static_cast<unsigned int>(calendar.day()), static_cast<int>(time.hours().count()),
                             static_cast<int>(time.minutes().count()), static_cast<int>(time.seconds().count()),
                             static_cast<int>(time.subseconds().count()), cleanup);
    }
};

} // namespace nanobind::detail
