#pragma once

#include <hg/frame/frame.hpp>

namespace hg::frame::details {

class NativeFrameSeriesRuntimeType final : public FrameSeriesRuntimeType {
  public:
    using ItemLayout = TimeSeriesRuntimeType::ItemLayout;
    using ConstItem = TimeSeriesRuntimeType::ConstItem;
    using MutableItem = TimeSeriesRuntimeType::MutableItem;
    using ItemIdFunction = TimeSeriesRuntimeType::ItemIdFunction;
    using ModifiedItemFunction = TimeSeriesRuntimeType::ModifiedItemFunction;

    explicit NativeFrameSeriesRuntimeType(const TimeSeriesType &type);

    const NativeFrameLayout &layout() const noexcept { return *layout_; }

    std::optional<ItemLayout> try_item_layout(item_id_t id) const override;
    std::size_t item_count(const void *value) const override;
    ConstItem item(const TimeSeriesState &, const void *value, item_id_t id) const override;
    MutableItem item(void *value, item_id_t id) const override;
    void for_each_item_id(const void *value, void *context, ItemIdFunction function) const override;
    bool item_updated(const TimeSeriesState &last_updated, const void *value, item_id_t id) const noexcept override;
    void for_each_updated_item(const TimeSeriesState &last_updated, const void *value, void *context,
                               ItemIdFunction function) const override;
    void for_each_modified_item(const TimeSeriesState &last_updated, const void *value,
                                EvaluationTime evaluation_time, void *context,
                                ModifiedItemFunction function) const override;
    bool collection_valid(const void *value) const noexcept override;
    void copy(const TimeSeriesInputData &input, OutputState &output) const override;
    void copy_tick(const TimeSeriesInputData &input, OutputState &output) const override;
    FrameReadStorage input_storage(const void *value) const noexcept override;
    void construct_initial_value(void *destination) const noexcept override;
    void destroy_value(void *value, allocator &memory) const noexcept override;
    void invalidate_output(const OutputState &output) const override;

  private:
    const NativeFrameLayout *layout_;
    std::vector<ItemLayout> fields_;
};

} // namespace hg::frame::details
