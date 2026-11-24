#pragma once

#include <hg/evaluation_profiler.hpp>
#include <hg/scalar/builtins.hpp>

#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace hg {

struct EvaluationProfilerReportOptions {
    bool nested_labels{};
};

struct EvaluationProfilerReportRow {
    std::optional<std::size_t> parent_index;
    symbol name;
    std::string path;
    std::uint64_t evaluations{};
    std::uint64_t own_nanoseconds{};
    std::uint64_t total_nanoseconds{};
};

class EvaluationProfilerReport {
  public:
    explicit EvaluationProfilerReport(const EvaluationProfilerInterval &interval,
                                      EvaluationProfilerReportOptions options = {});

    std::span<const EvaluationProfilerReportRow> rows() const noexcept { return rows_; }
    void write(std::ostream &stream) const;
    std::string text() const;

  private:
    std::vector<EvaluationProfilerReportRow> rows_;
};

} // namespace hg
