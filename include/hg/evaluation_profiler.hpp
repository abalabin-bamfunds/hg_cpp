#pragma once

#include <hg/allocator.hpp>
#include <hg/periodic_callback.hpp>
#include <hg/evaluation_engine.hpp>
#include <hg/evaluation_profile.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

namespace hg {

class RuntimeGraph;

namespace details {
struct EvaluationProfilerIntervalStorage;
struct EvaluationProfilerGraphStorage;
}

struct EvaluationProfilerStats {
    std::uint64_t evaluations{};
    std::uint64_t checkpoint_ticks{};
};

struct EvaluationProfilerCycleStats {
    std::uint64_t cycles{};
    std::uint64_t total_nanoseconds{};
    std::uint64_t min_nanoseconds{};
    std::uint64_t max_nanoseconds{};
};

struct EvaluationProfilerCyclePeriod {
    EvaluationTime start;
    EvaluationProfilerCycleStats timing;
};

struct EvaluationProfilerNodePeriod {
    std::uint32_t node_index;
    EvaluationProfilerStats totals;
};

struct EvaluationProfilerConfig {
    std::chrono::microseconds node_period{std::chrono::minutes{1}};
    std::size_t retained_node_periods{30};
    std::chrono::microseconds outer_period{std::chrono::seconds{1}};
    std::size_t retained_outer_periods{24 * 60 * 60};
};

class EvaluationProfilerNodeView {
  public:
    std::uint32_t node_index() const noexcept;
    std::uint64_t evaluations() const noexcept;
    std::uint64_t checkpoint_ticks() const noexcept;

    // Engine API. The view borrows interval storage and is valid during the report callback.
    EvaluationProfilerNodeView(const details::EvaluationProfilerGraphStorage &storage,
                               std::size_t record_index) noexcept
        : storage_{&storage}, record_index_{record_index} {}

  private:
    const details::EvaluationProfilerGraphStorage *storage_;
    std::size_t record_index_;
};

class EvaluationProfilerNodeRange {
  public:
    class iterator {
      public:
        using value_type = EvaluationProfilerNodeView;
        using difference_type = std::ptrdiff_t;
        using iterator_category = std::forward_iterator_tag;
        using iterator_concept = std::forward_iterator_tag;

        iterator() = default;

        value_type operator*() const noexcept;
        iterator &operator++() noexcept;
        iterator operator++(int) noexcept;
        friend bool operator==(const iterator &, const iterator &) = default;

        // Engine API. The iterator borrows interval storage.
        iterator(const details::EvaluationProfilerGraphStorage *storage, std::size_t index) noexcept
            : storage_{storage}, index_{index} {}

      private:
        const details::EvaluationProfilerGraphStorage *storage_{};
        std::size_t index_{};
    };

    iterator begin() const noexcept;
    iterator end() const noexcept;
    std::size_t size() const noexcept;
    bool empty() const noexcept { return size() == 0; }

    // Engine API. The range borrows interval storage.
    explicit EvaluationProfilerNodeRange(const details::EvaluationProfilerGraphStorage &storage) noexcept
        : storage_{&storage} {}

  private:
    const details::EvaluationProfilerGraphStorage *storage_{};
};

class EvaluationProfilerGraphView {
  public:
    GraphInstanceId graph_id() const noexcept;
    GraphInstanceId parent_graph_id() const noexcept;
    // Index of the parent graph row in the containing interval's graphs() range.
    std::optional<std::size_t> parent_index() const noexcept;
    std::uint32_t owner_node_index() const noexcept;
    const CompiledGraph &compiled_graph() const noexcept;
    std::optional<Scalar<>> label() const noexcept;
    std::uint64_t evaluations() const noexcept;
    std::uint64_t checkpoint_ticks() const noexcept;
    EvaluationProfilerNodeRange nodes() const noexcept;

    // Engine API. The view borrows interval storage and is valid during the report callback.
    explicit EvaluationProfilerGraphView(const details::EvaluationProfilerGraphStorage &storage) noexcept
        : storage_{&storage} {}

  private:
    const details::EvaluationProfilerGraphStorage *storage_;
};

class EvaluationProfilerGraphRange {
  public:
    class iterator {
      public:
        using value_type = EvaluationProfilerGraphView;
        using difference_type = std::ptrdiff_t;
        using iterator_category = std::forward_iterator_tag;
        using iterator_concept = std::forward_iterator_tag;

        iterator() = default;

        value_type operator*() const noexcept;
        iterator &operator++() noexcept;
        iterator operator++(int) noexcept;
        friend bool operator==(const iterator &, const iterator &) = default;

        // Engine API. The iterator borrows interval storage.
        iterator(const details::EvaluationProfilerIntervalStorage *storage, std::size_t index) noexcept
            : storage_{storage}, index_{index} {}

      private:
        const details::EvaluationProfilerIntervalStorage *storage_{};
        std::size_t index_{};
    };

    iterator begin() const noexcept;
    iterator end() const noexcept;
    std::size_t size() const noexcept;
    bool empty() const noexcept { return size() == 0; }

    // Engine API. The range borrows interval storage.
    explicit EvaluationProfilerGraphRange(const details::EvaluationProfilerIntervalStorage &storage) noexcept
        : storage_{&storage} {}

  private:
    const details::EvaluationProfilerIntervalStorage *storage_{};
};

class EvaluationProfilerInterval {
  public:
    EvaluationTime start() const noexcept;
    EvaluationTime end() const noexcept;
    bool final() const noexcept;
    EvaluationProfilerGraphRange graphs() const noexcept;
    double nanoseconds_per_tick() const noexcept;

    // Engine API. The view borrows interval storage and is valid during the report callback.
    explicit EvaluationProfilerInterval(const details::EvaluationProfilerIntervalStorage &storage) noexcept
        : storage_{&storage} {}

  private:
    const details::EvaluationProfilerIntervalStorage *storage_{};
};

struct EvaluationProfilerGraph {
    GraphInstanceId graph_id{};
    GraphInstanceId parent_graph_id{};
    std::uint32_t owner_node_index{};
    const CompiledGraph *compiled_graph{}; // Available only while the graph is active.
    std::size_t node_count{};
    std::optional<ScalarValue<>> label;
    std::optional<EvaluationTime> last_updated;
    EvaluationProfilerStats totals;
    bool active{};
};

// Consumes committed profile records on one thread. Reused graph IDs aggregate
// successive starts into the same period results.
class EvaluationProfiler {
  public:
    using ReportCallback = std::function<void(const EvaluationProfilerInterval &)>;

    class Recorder {
      public:
        explicit Recorder(EvaluationProfiler &profiler) : profiler_{profiler} {}
        void run(RuntimeGraph &runtime_graph, EvaluationTime start_time,
                 EvaluationEngine engine = EvaluationEngine::simulation, std::stop_token stop_token = {},
                 const PeriodicCallback &periodic_callback = {},
                 std::optional<EvaluationTime> stop_time = std::nullopt) const;

      private:
        EvaluationProfiler &profiler_;
    };

    explicit EvaluationProfiler(EvaluationProfilerConfig config = {}, allocator memory = {});
    ~EvaluationProfiler();

    EvaluationProfiler(const EvaluationProfiler &) = delete;
    EvaluationProfiler &operator=(const EvaluationProfiler &) = delete;

    Recorder recorder() noexcept { return Recorder{*this}; }
    // Register before recording. The callback borrows interval data until it returns.
    // Recorder runs callbacks on its reader thread and rethrows failures after cleanup.
    void add_report(std::chrono::microseconds every, ReportCallback callback);
    std::optional<GraphInstanceId> root_graph_id() const noexcept;

    std::size_t poll(EvaluationProfileReader &reader);
    void consume(EvaluationProfileRecord record);
    // The caller guarantees that no later record can contain a cycle started before this time.
    void advance_to(EvaluationTime wall_clock_time);

    const EvaluationProfilerGraph *graph(GraphInstanceId graph_id) const;
    std::vector<GraphInstanceId> graph_ids() const;
    std::optional<EvaluationProfilerStats> node_totals(GraphInstanceId graph_id, std::uint32_t node_index) const;

    // Closed periods only. A period contains complete outer cycles that started in it.
    std::optional<EvaluationProfilerStats> graph_period(GraphInstanceId graph_id,
                                                        EvaluationTime period_start) const;
    std::optional<EvaluationProfilerStats> node_period(GraphInstanceId graph_id, std::uint32_t node_index,
                                                       EvaluationTime period_start) const;
    std::vector<EvaluationTime> node_period_starts() const;
    std::vector<EvaluationProfilerNodePeriod> node_periods(GraphInstanceId graph_id,
                                                            EvaluationTime period_start) const;

    EvaluationProfilerCycleStats outer_totals() const;
    std::optional<EvaluationProfilerCycleStats> outer_period(EvaluationTime period_start) const;
    std::vector<EvaluationProfilerCyclePeriod> outer_periods() const;
    std::string report(std::size_t recent_outer_periods = 10) const;

  private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace hg
