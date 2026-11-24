#pragma once

#include <hg/evaluation_profiler.hpp>
#include <hg/python/export.hpp>

#include <nanobind/nanobind.h>

#include <chrono>

namespace hg::python {

HG_PYTHON_API void bind_evaluation_profiler_reports(nanobind::module_ &module);
HG_PYTHON_API void add_evaluation_profiler_report(EvaluationProfiler &profiler, std::chrono::microseconds every,
                                                  nanobind::handle callback);

} // namespace hg::python
