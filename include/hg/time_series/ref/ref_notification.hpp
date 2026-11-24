#pragma once

#include <hg/graph/output_notification.hpp>
#include <hg/time_series/ref/ref_storage.hpp>

#include <cstddef>
#include <cstdint>
#include <span>

namespace hg {

class TimeSeriesRuntimeType;
class CompiledNode;

namespace details {

class ReferenceInputSampleLookup;

class ReferenceInputSubscriber {
  public:
    ReferenceInputSubscriber(std::uint32_t input_offset, std::uint32_t node_index, bool active, bool required,
                             bool controlled_activity, const TimeSeriesRuntimeType &requested_runtime_type,
                             bool sampled_reference) noexcept
        : requested_runtime_type_{&requested_runtime_type},
          input_offset_{input_offset | (sampled_reference ? sample_flag : std::uint32_t{})},
          node_index_and_flags_{node_index | (active ? active_flag : 0) | (required ? required_flag : 0) |
                                (controlled_activity ? controlled_activity_flag : 0)} {}

    const TimeSeriesRuntimeType &requested_runtime_type() const noexcept { return *requested_runtime_type_; }
    std::size_t input_offset() const noexcept { return input_offset_ & ~sample_flag; }
    bool sampled_reference() const noexcept { return (input_offset_ & sample_flag) != 0; }
    std::size_t node_index() const noexcept { return node_index_and_flags_ & node_index_mask; }
    bool active() const noexcept { return (node_index_and_flags_ & active_flag) != 0; }
    bool required() const noexcept { return (node_index_and_flags_ & required_flag) != 0; }
    bool controlled_activity() const noexcept { return (node_index_and_flags_ & controlled_activity_flag) != 0; }

    void update_input(OutputChangeContext &context, ReferenceInputSampleLookup &samples,
                      Reference reference,
                      std::size_t notification_data,
                      InputNotificationFunction notification, const CompiledNode *compiled_node) const;

  private:
    static constexpr std::uint32_t active_flag = std::uint32_t{1} << 31;
    static constexpr std::uint32_t required_flag = std::uint32_t{1} << 30;
    static constexpr std::uint32_t controlled_activity_flag = std::uint32_t{1} << 29;
    static constexpr std::uint32_t sample_flag = 1;
    static constexpr std::uint32_t node_index_mask = controlled_activity_flag - 1;

    const TimeSeriesRuntimeType *requested_runtime_type_;
    std::uint32_t input_offset_;
    std::uint32_t node_index_and_flags_;
};

class ReferenceInputNotificationSubscriber {
  public:
    ReferenceInputNotificationSubscriber(std::uint32_t input_offset, std::size_t notification_data,
                                         std::uint32_t node_index, bool active, bool required, bool controlled_activity,
                                         const TimeSeriesRuntimeType &requested_runtime_type,
                                         bool sampled_reference,
                                         InputNotificationFunction notification,
                                         const CompiledNode *compiled_node) noexcept
        : subscription_{input_offset, node_index, active, required, controlled_activity, requested_runtime_type,
                       sampled_reference},
          notification_data_{notification_data}, notification_{notification}, compiled_node_{compiled_node} {}

    const ReferenceInputSubscriber &subscription() const noexcept { return subscription_; }
    std::size_t notification_data() const noexcept { return notification_data_; }
    InputNotificationFunction notification() const noexcept { return notification_; }
    const CompiledNode *compiled_node() const noexcept { return compiled_node_; }

  private:
    ReferenceInputSubscriber subscription_;
    std::size_t notification_data_;
    InputNotificationFunction notification_;
    const CompiledNode *compiled_node_;
};

struct ReferenceInputNotificationHeader {
    std::uint32_t subscriber_count;
    std::uint32_t notifying_subscriber_count;
};

void notify_reference_inputs(OutputChangeContext &context, const TimeSeriesRuntimeType *runtime_type, const void *value,
                             OutputChange change, std::span<const std::byte> records);
void notify_reference_inputs_with_notifications(OutputChangeContext &context,
                                                const TimeSeriesRuntimeType *runtime_type, const void *value,
                                                OutputChange change, std::span<const std::byte> records);
void notify_mixed_reference_inputs(OutputChangeContext &context, const TimeSeriesRuntimeType *runtime_type,
                                   const void *value, OutputChange change, std::span<const std::byte> records);

static_assert(sizeof(ReferenceInputSubscriber) == 2 * sizeof(void *));
static_assert(sizeof(ReferenceInputNotificationSubscriber) == 5 * sizeof(void *));

} // namespace details
} // namespace hg
