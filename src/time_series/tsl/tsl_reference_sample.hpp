#pragma once

#include <hg/time_series/ref/ref_input_sample.hpp>
#include <hg/time_series/tsl/tsl_runtime_type.hpp>
#include <hg/util/index.hpp>

#include <memory_resource>
#include <vector>

namespace hg::details {

struct SampledSparseTimeSeriesList final : ReferenceSample {
    struct Child {
        item_id_t id;
        SampledReferenceChange sample;
    };

    SampledSparseTimeSeriesList(const TimeSeriesListType &type, ResolvedTimeSeries previous,
                                ResolvedTimeSeries current, EvaluationTime evaluation_time, allocator &memory);
    ~SampledSparseTimeSeriesList() override;

    static SampledSparseTimeSeriesList *create(const TimeSeriesListType &type, ResolvedTimeSeries previous,
                                               ResolvedTimeSeries current, EvaluationTime evaluation_time,
                                               allocator &memory);

    void retain() noexcept override { ++reference_count; }
    void release() noexcept override;
    TimeSeriesRuntimeType::ConstItem input() const noexcept override;
    ResolvedTimeSeries previous() const noexcept override { return previous_source; }
    void populate_changes() const;

    const SparseTimeSeriesListRuntimeType *runtime_type;
    std::size_t reference_count{1};
    ResolvedTimeSeries previous_source;
    ResolvedTimeSeries current_source;
    TimeSeriesState sampled_last_updated;
    mutable util::index<> added;
    mutable util::index<> removed;
    mutable util::index<> updated;
    mutable std::pmr::vector<Child> children;
    allocator memory;
    mutable bool changes_populated{};
};

ReferenceSample *create_sampled_sparse_time_series_list(const TimeSeriesType &type, ResolvedTimeSeries previous,
                                                        ResolvedTimeSeries current, EvaluationTime evaluation_time,
                                                        allocator &memory);

} // namespace hg::details
