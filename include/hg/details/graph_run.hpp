#pragma once

#include <hg/evaluation_time.hpp>
#include <hg/export.hpp>
#include <hg/literal/time_series_literal.hpp>
#include <hg/util/buffer.hpp>

#include <cstddef>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <vector>

namespace literal {
class Sentinel;
}

namespace hg {

class GraphWiring;
class GraphRunLiteralInput;
class FixedItemTimeSeriesType;
class TimeSeriesRuntimeType;
class TimeSeriesType;
class TimeSeriesBundleType;
class TimeSeriesDictionaryType;
class TimeSeriesListType;
class TimeSeriesSetType;
class TimeSeriesValueType;
class TimeSeriesWindowType;
class WiringPoint;
template <typename T> class Scalar;
struct GraphRunInput;
struct GraphRunOptions;

namespace details {

struct HG_EXPORT CapturedValues {
  private:
    struct StoredEvent {
        EvaluationTime time;
        util::buffer bytes;
    };

    EvaluationTime start_time_;
    std::optional<util::buffer> bytes;
    std::unique_ptr<util::buffer_reader> tail;
    const TimeSeriesType *type_{};

  public:
    explicit CapturedValues(EvaluationTime start_time);

    CapturedValues(CapturedValues &&other) noexcept;

    CapturedValues(const CapturedValues &) = delete;
    CapturedValues &operator=(const CapturedValues &) = delete;
    CapturedValues &operator=(CapturedValues &&) = delete;

    ~CapturedValues();

    void set_type(const TimeSeriesType &type);
    const TimeSeriesType *type() const noexcept { return type_; }
    EvaluationTime start_time() const noexcept { return start_time_; }
    auto events() const noexcept {
        return events_ | std::views::transform([](const StoredEvent &event) { return event.time; });
    }
    std::size_t size() const noexcept { return size_; }
    void set_cycle_count(std::size_t count) noexcept;

    void set_start_time(EvaluationTime time) noexcept;
    util::buffer begin_tick() const;
    void set(EvaluationTime time, util::buffer bytes);
    const util::buffer *event(std::size_t index) const noexcept;
    const util::buffer &event_data(std::size_t index) const;

  private:
    std::vector<StoredEvent> events_;
    std::size_t size_{};
    std::size_t cycle_count_{};
};

class HG_EXPORT LiteralMatcher {
  private:
    class Comparison;

  public:
    static bool matches_sequence(const CapturedValues &actual, const TimeSeriesType *type,
                                 std::span<const literal::TimeSeriesLiteral> expected);
    static bool matches_sequence(std::span<const std::optional<util::buffer>> actual, const TimeSeriesType *type,
                                 std::span<const literal::TimeSeriesLiteral> expected);
    // Compare one nested child tick and advance past its complete payload on success.
    static bool matches_child(util::buffer_reader &reader, const TimeSeriesType &type,
                              const literal::TimeSeriesLiteral &expected);
    static bool matches_tick(const util::buffer *actual, const TimeSeriesType *type,
                             const literal::TimeSeriesLiteral &expected);
    static bool matches_tick(const std::optional<util::buffer> &actual, const TimeSeriesType *type,
                             const literal::TimeSeriesLiteral &expected);

  private:
    static bool is_sentinel(const literal::ScalarLiteral &value, const literal::Sentinel &expected);
    static bool matches_tick(const util::buffer *actual, const TimeSeriesType *type,
                             const literal::TimeSeriesLiteral &expected, std::size_t tick_index,
                             Comparison &comparison);
    static bool matches_child(util::buffer_reader &reader, const TimeSeriesType &type,
                              const literal::TimeSeriesLiteral &expected, std::size_t tick_index,
                              Comparison &comparison);
    static bool matches_payload(util::buffer_reader &reader, const TimeSeriesType &type, bool valid,
                                const literal::TimeSeriesLiteral &expected, Comparison &comparison,
                                std::size_t tick_index);
    static bool matches_scalar(util::buffer_reader &reader, const TimeSeriesValueType &type,
                               const literal::TimeSeriesLiteral &expected);
    static bool matches_window(util::buffer_reader &reader, const TimeSeriesWindowType &type,
                               const literal::TimeSeriesLiteral &expected);
    static bool matches_list(util::buffer_reader &reader, const TimeSeriesListType &type,
                             const literal::TimeSeriesLiteral &expected, Comparison &comparison,
                             std::size_t tick_index);
    static bool matches_set(util::buffer_reader &reader, const TimeSeriesSetType &type,
                            const literal::TimeSeriesLiteral &expected);
    static bool matches_dictionary(util::buffer_reader &reader, const TimeSeriesDictionaryType &type,
                                   const literal::TimeSeriesLiteral &expected, Comparison &comparison,
                                   std::size_t tick_index);
    static bool matches_bundle(util::buffer_reader &reader, const TimeSeriesBundleType &type,
                               const literal::TimeSeriesLiteral &expected, Comparison &comparison,
                               std::size_t tick_index);

    template <typename SelectorMatches>
    static bool matches_indexed(util::buffer_reader &reader, const FixedItemTimeSeriesType &type,
                                const literal::TimeSeriesLiteral &expected, const char *pair_error,
                                SelectorMatches &&selector_matches, Comparison &comparison, std::size_t tick_index);

    static bool matches_scalar_literal(Scalar<void> actual, const literal::ScalarLiteral &expected);

    template <typename Predicate>
    static void mark_skips(std::span<const literal::TimeSeriesLiteral> expected, std::vector<bool> &matched,
                           Predicate &&is_skip);

    static bool all_expected_matched(const std::vector<bool> &matched);
};

HG_EXPORT CapturedValues finish_graph_run(GraphWiring &wiring, CapturedValues &captured,
                                          const GraphRunOptions &options);
HG_EXPORT void capture_output(WiringPoint output, CapturedValues &captured);
HG_EXPORT WiringPoint wire_literal_source(const GraphRunLiteralInput &input, const TimeSeriesRuntimeType &runtime_type);
HG_EXPORT WiringPoint wire_runtime_source(const GraphRunInput &input);

} // namespace details
} // namespace hg
