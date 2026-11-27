#pragma once

#include <hg/browser/adaptor_description.hpp>
#include <hg/graph/graph_wiring.hpp>
#include <hg/graph/wiring_point.hpp>
#include <hg/queue_mode.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace hg::browser {

class AdaptorDefinition {
  public:
    AdaptorDefinition(util::symbol key, util::symbol contract,
                     std::optional<ScalarValue<>> config = std::nullopt, std::string role = {},
                     std::vector<AdaptorScalarArgument> arguments = {});

    WiringPoint queue(util::symbol name, const TimeSeriesType &type, QueueMode mode = QueueMode::standard);
    void sink(util::symbol name, WiringPoint input);
    void sink(util::symbol name, WiringPoint input, const TimeSeriesType &type);
    std::shared_ptr<const AdaptorDescription> freeze(const GraphWiring &wiring, std::uint32_t first_port_id = 0);

  private:
    struct PendingPort {
        util::symbol name;
        PortDirection direction;
        const TimeSeriesType *type;
        std::uint32_t slot;
        QueueMode mode;
    };

    void require_open() const;
    void add_port(util::symbol name, PortDirection direction, const TimeSeriesType &type, QueueMode mode);

    util::symbol key_;
    util::symbol contract_;
    std::optional<ScalarValue<>> config_;
    std::string role_;
    std::vector<AdaptorScalarArgument> arguments_;
    std::vector<PendingPort> ports_;
    bool frozen_{};
};

} // namespace hg::browser
