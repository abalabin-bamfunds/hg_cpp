#pragma once

#include <hg/evaluation_time.hpp>
#include <hg/time_series/item_id.hpp>
#include <hg/time_series/time_series_state.hpp>
#include <hg/util/tagged_ptr.hpp>

#include <cstddef>

namespace hg {

class EvaluationContext;
class TimeSeriesRuntimeType;

namespace details {

class OutputPath {
  public:
    OutputPath(EvaluationContext &context, const TimeSeriesRuntimeType &runtime_type, TimeSeriesState &last_updated,
               void *value, item_id_t id, OutputPath *parent) noexcept;

    EvaluationContext &context() const noexcept;
    OutputPath *parent() const noexcept;

    const TimeSeriesRuntimeType *runtime_type;
    TimeSeriesState *last_updated;
    void *value;
    item_id_t id;

  private:
    util::variant_ptr_with_alignment<alignof(void *), OutputPath, EvaluationContext> owner;
};

[[nodiscard]] void *add_output_path(EvaluationContext &context, const TimeSeriesRuntimeType &runtime_type,
                                    TimeSeriesState &last_updated, void *value, item_id_t id, void *parent);
EvaluationContext &output_path_context(void *path) noexcept;
void publish_output_path(void *path, bool item_was_valid) noexcept;
void release_output_path(void *path) noexcept;

} // namespace details

} // namespace hg
