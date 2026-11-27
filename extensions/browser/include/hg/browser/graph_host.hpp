#pragma once

#include <hg/browser/adaptor_description.hpp>
#include <hg/browser/cycle_outputs.hpp>
#include <hg/browser/browser_values.hpp>
#include <hg/queue_handle.hpp>

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace hg {
class CompiledGraph;
}

namespace hg::browser {

class BrowserTypes;
struct BrowserPreparedValue;

struct EvaluationResult {
    std::vector<std::shared_ptr<CycleOutputs>> outputs;
    std::optional<EvaluationTime> next_deadline;
    std::size_t cycles{};
    bool output_pressure{};
};

class GraphHost {
  public:
    GraphHost(std::shared_ptr<const CompiledGraph> graph,
              std::vector<std::shared_ptr<const AdaptorDescription>> adaptors, BrowserLimits limits = {});
    ~GraphHost();

    GraphHost(const GraphHost &) = delete;
    GraphHost &operator=(const GraphHost &) = delete;

    void start(EvaluationTime start_time);
    // The callback schedules evaluation only. It must not reenter this GraphHost.
    void set_wakeup_callback(std::function<void()> callback);
    EvaluationResult evaluate(EvaluationTime now, std::size_t cycle_budget);
    std::vector<std::shared_ptr<CycleOutputs>> drain_outputs();
    std::vector<BrowserPortDescription> ports();
    std::vector<BrowserAdaptorInfo> adaptors() const;
    std::shared_ptr<BrowserValues> values() const noexcept;
    BrowserTypes &types() noexcept;
    bool queue_is_open(std::uint32_t port_id) const noexcept;
    bool write(std::uint32_t port_id, const literal::TimeSeriesLiteral &value);
    bool write(std::uint32_t port_id, const BrowserPreparedValue &value);
    void stop() noexcept;
    void dispose() noexcept;
    bool running() const noexcept;

  private:
    class Implementation;
    std::unique_ptr<Implementation> implementation_;
};

} // namespace hg::browser
