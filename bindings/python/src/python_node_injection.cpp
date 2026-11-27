#include <hg/python/python_node_injection.hpp>

#include <hg/python/chrono.hpp>
#include <hg/graph/runtime_graph.hpp>

#include <nanobind/stl/string.h>

#include <string>
#include <string_view>
#include <stdexcept>

namespace nb = nanobind;
using namespace nanobind::literals;

namespace hg::python {

EvaluationContext &NodeCallbackAccess::get() const {
    if (generator_clock != nullptr) {
        if (generator_clock->current == nullptr) {
            throw std::runtime_error{"a Python generator clock was used outside generator advancement"};
        }
        return *generator_clock->current;
    }
    if (!lifetime->active(generation)) {
        throw std::runtime_error{"a Python node injectable was used outside its callback"};
    }
    return context;
}

EvaluationTime PythonEvaluationClock::evaluation_time() const { return access_.get().evaluation_time(); }

EvaluationTime PythonEvaluationClock::now() const { return access_.get().wall_clock().now(); }

ScheduleHandle PythonScheduler::schedule_at(EvaluationTime time) const { return access_.get().schedule_at(time); }

void PythonScheduler::cancel(ScheduleHandle handle) const { access_.get().cancel(handle); }

ScheduleHandle PythonScheduler::schedule_wall_clock_at(EvaluationTime time) const {
    return access_.get().schedule_wall_clock_at(time);
}

bool PythonScheduler::timer_fired(ScheduleHandle handle) const { return access_.get().timer_fired(handle); }

void PythonLogger::debug(nb::handle message, nb::args arguments) const {
    log(logging::Level::debug, message, arguments);
}

void PythonLogger::info(nb::handle message, nb::args arguments) const {
    log(logging::Level::info, message, arguments);
}

void PythonLogger::warning(nb::handle message, nb::args arguments) const {
    log(logging::Level::warning, message, arguments);
}

void PythonLogger::error(nb::handle message, nb::args arguments) const {
    log(logging::Level::error, message, arguments);
}

void PythonLogger::critical(nb::handle message, nb::args arguments) const {
    log(logging::Level::critical, message, arguments);
}

void PythonLogger::log(logging::Level value, nb::handle message, nb::args arguments) const {
    auto &context = access_.get();
    if (!logging::enabled(value)) {
        return;
    }

    auto formatted = nb::steal<nb::object>(PyObject_Str(message.ptr()));
    if (!formatted) {
        nb::raise_python_error();
    }
    if (PyTuple_Size(arguments.ptr()) != 0) {
        auto formatted_with_arguments = nb::steal<nb::object>(
            PyNumber_Remainder(formatted.ptr(), arguments.ptr()));
        if (!formatted_with_arguments) {
            nb::raise_python_error();
        }
        formatted = std::move(formatted_with_arguments);
    }

    Py_ssize_t message_size{};
    const auto *message_data = PyUnicode_AsUTF8AndSize(formatted.ptr(), &message_size);
    if (message_data == nullptr) {
        nb::raise_python_error();
    }

    auto &graph = context.runtime_graph();
    auto prefixed_message = fmt::format("[graph={} node={}] {}", graph.instance_id().value,
                                        graph.compiled_graph().wiring_path(context.node_index()).text(),
                                        std::string_view{message_data, static_cast<std::size_t>(message_size)});
    logging::details::submit(value, [formatted_text = std::move(prefixed_message)] { return formatted_text; });
}

void bind_node_injectables(nb::module_ &module) {
    nb::class_<ScheduleHandle>(module, "ScheduleHandle")
        .def("__bool__", [](const ScheduleHandle &handle) { return static_cast<bool>(handle); });

    nb::class_<PythonEvaluationClock>(module, "EvaluationClock")
        .def_prop_ro("evaluation_time", &PythonEvaluationClock::evaluation_time)
        .def_prop_ro("now", &PythonEvaluationClock::now);

    nb::class_<PythonScheduler>(module, "Scheduler")
        .def("schedule_at", &PythonScheduler::schedule_at, "time"_a)
        .def("cancel", &PythonScheduler::cancel, "handle"_a)
        .def("schedule_wall_clock_at", &PythonScheduler::schedule_wall_clock_at, "time"_a)
        .def("timer_fired", &PythonScheduler::timer_fired, "handle"_a);

    nb::class_<PythonLogger>(module, "_Logger")
        .def("debug", &PythonLogger::debug, "message"_a, "args"_a)
        .def("info", &PythonLogger::info, "message"_a, "args"_a)
        .def("warning", &PythonLogger::warning, "message"_a, "args"_a)
        .def("error", &PythonLogger::error, "message"_a, "args"_a)
        .def("critical", &PythonLogger::critical, "message"_a, "args"_a);

    auto native_logging = module.def_submodule("logging");
    nb::enum_<logging::Level>(native_logging, "Level")
        .value("trace", logging::Level::trace)
        .value("debug", logging::Level::debug)
        .value("info", logging::Level::info)
        .value("warning", logging::Level::warning)
        .value("error", logging::Level::error)
        .value("critical", logging::Level::critical)
        .value("off", logging::Level::off);
    nb::class_<logging::Config>(native_logging, "Config")
        .def(nb::init<>())
        .def_rw("level", &logging::Config::level)
        .def_rw("file", &logging::Config::file)
        .def_rw("std_err", &logging::Config::std_err)
        .def_rw("pattern", &logging::Config::pattern)
        .def_rw("time_pattern", &logging::Config::time_pattern)
        .def_rw("utc", &logging::Config::utc);
    native_logging.def("initialize", &logging::initialize, "config"_a = logging::Config{});
    native_logging.def("set_level", &logging::set_level, "value"_a);
    native_logging.def("level", &logging::level);
    native_logging.def("enabled", &logging::enabled, "value"_a);
    native_logging.def("flush", &logging::flush);
}

} // namespace hg::python
