#pragma once

#include <hg/graph/details/wiring_record.hpp>
#include <hg/graph/graph_wiring.hpp>

#include "time_series/ref/ref_node.hpp"

#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace hg::details {

class MaterializedCollectionWiringRecord final : public WiringRecord {
  public:
    MaterializedCollectionWiringRecord(WiringPoint output, std::vector<WiringArgument> items)
        : WiringRecord{output.type()}, output_{output}, items_{std::move(items)} {}

    std::optional<NodeCallIdentity> node_call_identity() const noexcept override {
        return output_.record()->node_call_identity();
    }
    const WiringRecord *source_identity() const noexcept override { return output_.record()->source_identity(); }
    std::optional<WiringArgument> collection_argument(std::size_t index) const override {
        return WiringArgument::borrow(items_.at(index));
    }

  private:
    WiringPoint materialize(const TimeSeriesType &requested_type) const override {
        return materialize_reference(point(*this), requested_type);
    }

    WiringPoint output_;
    std::vector<WiringArgument> items_;
};

inline WiringPoint retain_materialized_collection(WiringPoint output, std::vector<WiringArgument> items) {
    auto &wiring = output.record()->wiring();
    auto record = std::make_unique<MaterializedCollectionWiringRecord>(output, std::move(items));
    auto *record_pointer = record.get();
    auto result = wiring.register_record(std::move(record));
    record_pointer->set_wired_output_index(wiring.output_index(output));
    return result;
}

} // namespace hg::details
