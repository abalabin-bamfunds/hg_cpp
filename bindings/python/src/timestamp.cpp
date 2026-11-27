#include <hg/python/chrono.hpp>

#include <hg/python/node_definition.hpp>
#include <hg/python/object.hpp>

#include <Python.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <iterator>
#include <limits>
#include <utility>

namespace hg::python {
namespace {

Object interned_name(const char *name) {
    auto *value = PyUnicode_InternFromString(name);
    if (value == nullptr) {
        nanobind::raise_python_error();
    }
    auto owner = nanobind::steal<nanobind::object>(value);
    return Object{owner};
}

struct TimestampMetadata {
    Object date_type;
    Object datetime_type;
    Object time_type;
    Object timedelta_type;
    Object year;
    Object month;
    Object day;
    Object hour;
    Object minute;
    Object second;
    Object microsecond;
    Object days;
    Object seconds;
    Object microseconds;
    Object utcoffset;

    TimestampMetadata() {
        const auto module = nanobind::module_::import_("datetime");
        date_type = Object{module.attr("date")};
        datetime_type = Object{module.attr("datetime")};
        time_type = Object{module.attr("time")};
        timedelta_type = Object{module.attr("timedelta")};
        year = interned_name("year");
        month = interned_name("month");
        day = interned_name("day");
        hour = interned_name("hour");
        minute = interned_name("minute");
        second = interned_name("second");
        microsecond = interned_name("microsecond");
        days = interned_name("days");
        seconds = interned_name("seconds");
        microseconds = interned_name("microseconds");
        utcoffset = interned_name("utcoffset");
    }
};

const TimestampMetadata &metadata() {
    static const TimestampMetadata value{};
    return value;
}

TimestampReadResult rejected_value(bool strict, const char *message) {
    if (!strict) {
        return TimestampReadResult::rejected;
    }
    PyErr_SetString(PyExc_TypeError, message);
    return TimestampReadResult::error;
}

bool integer_attribute(nanobind::handle source, const Object &name, std::int64_t &value) {
    auto *field = PyObject_GetAttr(source.ptr(), name.get().ptr());
    if (field == nullptr) {
        return false;
    }
    const auto converted = PyLong_AsLongLong(field);
    Py_DECREF(field);
    if (converted == -1 && PyErr_Occurred() != nullptr) {
        return false;
    }
    value = static_cast<std::int64_t>(converted);
    return true;
}

} // namespace

TimestampReadResult read_evaluation_time(nanobind::handle source, EvaluationTime &value, bool strict) {
    const auto &cached = metadata();
    auto *datetime_type = reinterpret_cast<PyTypeObject *>(cached.datetime_type.get().ptr());
    if (PyType_IsSubtype(Py_TYPE(source.ptr()), datetime_type) == 0) {
        return rejected_value(strict, "expected datetime.datetime for hgraph.date_time_t");
    }

    auto *offset_method = PyObject_GetAttr(source.ptr(), cached.utcoffset.get().ptr());
    if (offset_method == nullptr) {
        return TimestampReadResult::error;
    }
    auto *offset = PyObject_CallNoArgs(offset_method);
    Py_DECREF(offset_method);
    if (offset == nullptr) {
        return TimestampReadResult::error;
    }
    const auto naive = offset == Py_None;
    Py_DECREF(offset);
    if (!naive) {
        return rejected_value(strict, "expected a timezone-naive datetime for hgraph.date_time_t");
    }

    std::int64_t parts[7];
    const std::array names{&cached.year, &cached.month, &cached.day, &cached.hour, &cached.minute, &cached.second,
                           &cached.microsecond};
    for (std::size_t index = 0; index < std::size(parts); ++index) {
        if (!integer_attribute(source, *names[index], parts[index])) {
            return TimestampReadResult::error;
        }
    }

    using namespace std::chrono;
    if (parts[0] < 1 || parts[0] > 9999 || parts[1] < 1 || parts[1] > 12 || parts[2] < 1 || parts[2] > 31 ||
        parts[3] < 0 || parts[3] >= 24 || parts[4] < 0 || parts[4] >= 60 || parts[5] < 0 || parts[5] >= 60 ||
        parts[6] < 0 || parts[6] >= 1'000'000) {
        return rejected_value(strict, "expected a valid timezone-naive datetime for hgraph.date_time_t");
    }
    const auto date = year{static_cast<int>(parts[0])} / month{static_cast<unsigned int>(parts[1])} /
                      day{static_cast<unsigned int>(parts[2])};
    if (!date.ok()) {
        return rejected_value(strict, "expected a valid timezone-naive datetime for hgraph.date_time_t");
    }

    value = EvaluationTime{sys_days{date}} + hours{parts[3]} + minutes{parts[4]} + seconds{parts[5]} +
            microseconds{parts[6]};
    return TimestampReadResult::converted;
}

TimestampReadResult read_date(nanobind::handle source, date_t &value, bool strict) {
    const auto &cached = metadata();
    auto *date_type = reinterpret_cast<PyTypeObject *>(cached.date_type.get().ptr());
    auto *datetime_type = reinterpret_cast<PyTypeObject *>(cached.datetime_type.get().ptr());
    if (PyType_IsSubtype(Py_TYPE(source.ptr()), date_type) == 0 ||
        PyType_IsSubtype(Py_TYPE(source.ptr()), datetime_type) != 0) {
        return rejected_value(strict, "expected datetime.date for hgraph.date_t");
    }

    std::int64_t parts[3];
    const std::array names{&cached.year, &cached.month, &cached.day};
    for (std::size_t index = 0; index < std::size(parts); ++index) {
        if (!integer_attribute(source, *names[index], parts[index])) {
            return TimestampReadResult::error;
        }
    }
    if (parts[0] < 1 || parts[0] > 9999 || parts[1] < 1 || parts[1] > 12 || parts[2] < 1 || parts[2] > 31) {
        return rejected_value(strict, "expected a valid datetime.date for hgraph.date_t");
    }

    using namespace std::chrono;
    const auto date = year{static_cast<int>(parts[0])} / month{static_cast<unsigned>(parts[1])} /
                      day{static_cast<unsigned>(parts[2])};
    if (!date.ok()) {
        return rejected_value(strict, "expected a valid datetime.date for hgraph.date_t");
    }

    value = sys_days{date};
    return TimestampReadResult::converted;
}

TimestampReadResult read_time_of_day(nanobind::handle source, time_of_day_t &value, bool strict) {
    const auto &cached = metadata();
    auto *time_type = reinterpret_cast<PyTypeObject *>(cached.time_type.get().ptr());
    if (PyType_IsSubtype(Py_TYPE(source.ptr()), time_type) == 0) {
        return rejected_value(strict, "expected datetime.time for hgraph.time_of_day_t");
    }

    auto *offset_method = PyObject_GetAttr(source.ptr(), cached.utcoffset.get().ptr());
    if (offset_method == nullptr) {
        return TimestampReadResult::error;
    }
    auto *offset = PyObject_CallNoArgs(offset_method);
    Py_DECREF(offset_method);
    if (offset == nullptr) {
        return TimestampReadResult::error;
    }
    const auto naive = offset == Py_None;
    Py_DECREF(offset);
    if (!naive) {
        return rejected_value(strict, "expected a timezone-naive datetime.time for hgraph.time_of_day_t");
    }

    std::int64_t parts[4];
    const std::array names{&cached.hour, &cached.minute, &cached.second, &cached.microsecond};
    for (std::size_t index = 0; index < std::size(parts); ++index) {
        if (!integer_attribute(source, *names[index], parts[index])) {
            return TimestampReadResult::error;
        }
    }
    if (parts[0] < 0 || parts[0] >= 24 || parts[1] < 0 || parts[1] >= 60 || parts[2] < 0 || parts[2] >= 60 ||
        parts[3] < 0 || parts[3] >= 1'000'000) {
        return rejected_value(strict, "expected a valid timezone-naive datetime.time for hgraph.time_of_day_t");
    }

    value = time_of_day_t{std::chrono::hours{parts[0]} + std::chrono::minutes{parts[1]} +
                          std::chrono::seconds{parts[2]} + std::chrono::microseconds{parts[3]}};
    return TimestampReadResult::converted;
}

TimestampReadResult read_timedelta(nanobind::handle source, std::chrono::microseconds &value, bool strict) {
    const auto &cached = metadata();
    auto *timedelta_type = reinterpret_cast<PyTypeObject *>(cached.timedelta_type.get().ptr());
    if (PyType_IsSubtype(Py_TYPE(source.ptr()), timedelta_type) == 0) {
        return rejected_value(strict, "expected datetime.timedelta for hgraph.timedelta_t");
    }

    std::int64_t days{};
    std::int64_t seconds{};
    std::int64_t microseconds{};
    if (!integer_attribute(source, cached.days, days) || !integer_attribute(source, cached.seconds, seconds) ||
        !integer_attribute(source, cached.microseconds, microseconds)) {
        return TimestampReadResult::error;
    }
    if (seconds < 0 || seconds >= 86'400 || microseconds < 0 || microseconds >= 1'000'000) {
        return rejected_value(strict, "expected normalized datetime.timedelta fields for hgraph.timedelta_t");
    }

    constexpr auto microseconds_per_day = std::uint64_t{86'400'000'000};
    const auto remainder = static_cast<std::uint64_t>(seconds) * 1'000'000 + static_cast<std::uint64_t>(microseconds);
    const auto maximum_magnitude = std::uint64_t{1} << 63;
    std::int64_t count{};
    if (days >= 0) {
        const auto positive_days = static_cast<std::uint64_t>(days);
        const auto maximum = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
        if (positive_days > (maximum - remainder) / microseconds_per_day) {
            PyErr_SetString(PyExc_OverflowError, "datetime.timedelta is outside the hgraph.timedelta_t range");
            return TimestampReadResult::error;
        }
        count = static_cast<std::int64_t>(positive_days * microseconds_per_day + remainder);
    } else {
        const auto negative_days = static_cast<std::uint64_t>(-(days + 1)) + 1;
        const auto whole_days = negative_days - 1;
        const auto tail = microseconds_per_day - remainder;
        if (whole_days > maximum_magnitude / microseconds_per_day ||
            whole_days * microseconds_per_day > maximum_magnitude - tail) {
            PyErr_SetString(PyExc_OverflowError, "datetime.timedelta is outside the hgraph.timedelta_t range");
            return TimestampReadResult::error;
        }
        const auto magnitude = whole_days * microseconds_per_day + tail;
        count = magnitude == maximum_magnitude ? std::numeric_limits<std::int64_t>::min()
                                               : -static_cast<std::int64_t>(magnitude);
    }

    value = std::chrono::microseconds{count};
    return TimestampReadResult::converted;
}

PythonNodeDefinition::RuntimeState::~RuntimeState() noexcept {
    if (cached_timedelta_ != nullptr) {
        Object::release_reference(cached_timedelta_);
    }
}

TimestampReadResult PythonNodeDefinition::RuntimeState::read_generator_time(nanobind::handle source,
                                                                             EvaluationTime current_time,
                                                                             EvaluationTime &when) {
    if (source.ptr() == cached_timedelta_) {
        when = current_time + cached_delay_;
        return TimestampReadResult::converted;
    }

    const auto absolute_time = read_evaluation_time(source, when, false);
    if (absolute_time != TimestampReadResult::rejected) {
        return absolute_time;
    }

    auto delay = std::chrono::microseconds{};
    const auto relative_time = read_timedelta(source, delay, false);
    if (relative_time != TimestampReadResult::converted) {
        return relative_time;
    }

    auto *timedelta_type = reinterpret_cast<PyTypeObject *>(metadata().timedelta_type.get().ptr());
    if (Py_TYPE(source.ptr()) == timedelta_type) {
        Py_INCREF(source.ptr());
        auto *previous = std::exchange(cached_timedelta_, source.ptr());
        cached_delay_ = delay;
        Py_XDECREF(previous);
    }

    when = current_time + delay;
    return TimestampReadResult::converted;
}

} // namespace hg::python
