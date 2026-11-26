#include "tsl_reference_sample.hpp"

#include <hg/runtime_type_registry.hpp>
#include <hg/time_series/time_series_runtime_type.hpp>
#include <hg/util/scope_exit.hpp>

#include <algorithm>
#include <functional>
#include <memory>
#include <ranges>

namespace hg::details {
namespace {

const SparseTimeSeriesListRuntimeType *sparse_runtime_type(ResolvedTimeSeries source) noexcept {
    return source.runtime_type == nullptr
               ? nullptr
               : static_cast<const SparseTimeSeriesListRuntimeType *>(source.runtime_type);
}

class SampledSparseTimeSeriesListRuntimeType final : public SparseTimeSeriesListRuntimeType {
  public:
    explicit SampledSparseTimeSeriesListRuntimeType(const TimeSeriesListType &type)
        : SparseTimeSeriesListRuntimeType{type, 0, 1, false, false, false},
          item_{&resolve_time_series_runtime_type(type.item_type())} {}

    static const SampledSparseTimeSeriesListRuntimeType &for_type(const TimeSeriesListType &type) {
        return RuntimeTypeRegistry::instance().get_or_create<SampledSparseTimeSeriesListRuntimeType,
                                                              const TimeSeriesListType *,
                                                              std::hash<const TimeSeriesListType *>>(
            &type, [&] { return std::make_unique<SampledSparseTimeSeriesListRuntimeType>(type); });
    }

    const TimeSeriesRuntimeType &item_runtime_type(item_id_t id) const override {
        if (id == key_set_item_id) {
            throw std::out_of_range{"time series list item index is out of range"};
        }
        return *item_;
    }

    std::size_t item_count(const void *value) const override {
        if (value == nullptr) {
            return 0;
        }
        const auto &sample = *static_cast<const SampledSparseTimeSeriesList *>(value);
        const auto *source_type = sparse_runtime_type(sample.current_source);
        return sample.current_source.valid() && source_type != nullptr && sample.current_source.storage != nullptr
                   ? source_type->item_count(sample.current_source.storage)
                   : 0;
    }

    ConstItem item(const TimeSeriesState &, const void *value, item_id_t id) const override {
        const auto &sample = *static_cast<const SampledSparseTimeSeriesList *>(value);
        sample.populate_changes();
        const auto child = std::ranges::lower_bound(sample.children, id, {}, &SampledSparseTimeSeriesList::Child::id);
        if (child != sample.children.end() && child->id == id) {
            return child->sample.input();
        }

        if (sample.removed.contains(id)) {
            const auto *source_type = sparse_runtime_type(sample.previous_source);
            if (source_type == nullptr || sample.previous_source.storage == nullptr) {
                return {*item_, initial_time_series_state, nullptr};
            }
            const auto previous = source_type->item(sample.previous_source.last_updated,
                                                    sample.previous_source.storage, id);
            return {previous.runtime_type, initial_time_series_state, previous.value};
        }

        const auto *source_type = sparse_runtime_type(sample.current_source);
        if (source_type == nullptr || sample.current_source.storage == nullptr) {
            return {*item_, initial_time_series_state, nullptr};
        }
        const auto current = source_type->item(sample.current_source.last_updated, sample.current_source.storage, id);
        if (sample.added.contains(id) || sample.updated.contains(id)) {
            const auto *previous_type = sparse_runtime_type(sample.previous_source);
            auto previous_last_updated = initial_time_series_state;
            if (sample.updated.contains(id) && previous_type != nullptr && sample.previous_source.storage != nullptr) {
                previous_last_updated = previous_type
                                            ->item(sample.previous_source.last_updated, sample.previous_source.storage,
                                                   id)
                                            .last_updated;
            }
            const auto was_valid = previous_last_updated.valid_before(sample.sampled_last_updated.time());
            const auto is_valid = current.last_updated.valid();
            const auto last_updated =
                TimeSeriesState::from_validity_transition(sample.sampled_last_updated.time(), was_valid, is_valid);
            return {current.runtime_type, last_updated, current.value};
        }
        return {current.runtime_type, current.last_updated, current.value};
    }

    MutableItem item(void *, item_id_t) const override {
        throw std::logic_error{"a sampled sparse TSL is immutable"};
    }

    void for_each_item_id(const void *value, void *context, ItemIdFunction function) const override {
        const auto &sample = *static_cast<const SampledSparseTimeSeriesList *>(value);
        const auto *source_type = sparse_runtime_type(sample.current_source);
        if (sample.current_source.valid() && source_type != nullptr && sample.current_source.storage != nullptr) {
            source_type->for_each_item_id(sample.current_source.storage, context, function);
        }
    }

    bool item_updated(const TimeSeriesState &, const void *value, item_id_t id) const override {
        const auto &sample = *static_cast<const SampledSparseTimeSeriesList *>(value);
        sample.populate_changes();
        return sample.added.contains(id) || sample.updated.contains(id) || sample.removed.contains(id);
    }

    void for_each_updated_item(const TimeSeriesState &, const void *value, void *context,
                               ItemIdFunction function) const override {
        const auto &sample = *static_cast<const SampledSparseTimeSeriesList *>(value);
        sample.populate_changes();
        for (const auto id : sample.added) {
            function(context, id);
        }
        for (const auto id : sample.updated) {
            function(context, id);
        }
        for (const auto id : sample.removed) {
            function(context, id);
        }
    }

    bool all_valid(const TimeSeriesState &last_updated, const void *value) const noexcept override {
        static_cast<void>(last_updated);
        const auto &sample = *static_cast<const SampledSparseTimeSeriesList *>(value);
        const auto *source_type = sparse_runtime_type(sample.current_source);
        return source_type != nullptr && sample.current_source.storage != nullptr &&
               source_type->all_valid(sample.current_source.last_updated, sample.current_source.storage);
    }

    bool collection_valid(const void *value) const noexcept override {
        return static_cast<const SampledSparseTimeSeriesList *>(value)->current_source.valid();
    }

    void for_each_modified_item(const TimeSeriesState &last_updated, const void *value, EvaluationTime, void *context,
                                ModifiedItemFunction function) const override {
        const auto &sample = *static_cast<const SampledSparseTimeSeriesList *>(value);
        sample.populate_changes();
        for (const auto id : sample.added) {
            const auto current = item(last_updated, value, id);
            function(context, {id, &current.runtime_type, &current.last_updated, current.value});
        }
        for (const auto id : sample.updated) {
            const auto current = item(last_updated, value, id);
            function(context, {id, &current.runtime_type, &current.last_updated, current.value});
        }
        for (const auto id : sample.removed) {
            const auto previous = item(last_updated, value, id);
            function(context, {id, &previous.runtime_type, &initial_time_series_state, previous.value});
        }
    }

    void invalidate_output(const OutputState &) const override {
        throw std::logic_error{"a sampled sparse TSL is immutable"};
    }

    void copy_tick(const TimeSeriesInputData &, OutputState &) const override {
        throw std::logic_error{"a sampled sparse TSL cannot be an output"};
    }

    void copy(const TimeSeriesInputData &, OutputState &) const override {
        throw std::logic_error{"a sampled sparse TSL cannot be an output"};
    }

    void construct_initial_value(void *) const noexcept override { std::terminate(); }
    void destroy_value(void *, allocator &) const noexcept override { std::terminate(); }

    bool contains_item_id(const void *value, item_id_t id) const noexcept override {
        const auto &sample = *static_cast<const SampledSparseTimeSeriesList *>(value);
        const auto *source_type = sparse_runtime_type(sample.current_source);
        return sample.current_source.valid() && source_type != nullptr && sample.current_source.storage != nullptr &&
               source_type->contains_item_id(sample.current_source.storage, id);
    }

    bool item_in_range(const TimeSeriesState &, const void *value, ItemRange range,
                       item_id_t id) const override {
        const auto &sample = *static_cast<const SampledSparseTimeSeriesList *>(value);
        if (range == ItemRange::current) {
            return contains_item_id(value, id);
        }
        sample.populate_changes();
        if (range == ItemRange::added) {
            return sample.added.contains(id);
        }
        if (range == ItemRange::updated) {
            return sample.updated.contains(id);
        }
        if (range == ItemRange::removed) {
            return sample.removed.contains(id);
        }
        return sample.added.contains(id) || sample.updated.contains(id);
    }

    item_id_t next_item_id(const TimeSeriesState &last_updated, const void *value, ItemRange range,
                           item_id_t start) const override {
        if (value == nullptr) {
            return util::occupancy_index::npos;
        }
        const auto &sample = *static_cast<const SampledSparseTimeSeriesList *>(value);
        if (range == ItemRange::current) {
            const auto *source_type = sparse_runtime_type(sample.current_source);
            return sample.current_source.valid() && source_type != nullptr && sample.current_source.storage != nullptr
                       ? source_type->next_item_id(sample.current_source.last_updated, sample.current_source.storage,
                                                   range, start)
                       : util::occupancy_index::npos;
        }
        sample.populate_changes();
        const auto next = [&](const util::index<> &ids) {
            const auto id = ids.first_set(start);
            return id == ids.size() ? util::occupancy_index::npos : static_cast<item_id_t>(id);
        };
        if (range == ItemRange::added) {
            return next(sample.added);
        }
        if (range == ItemRange::updated) {
            return next(sample.updated);
        }
        if (range == ItemRange::removed) {
            return next(sample.removed);
        }
        const auto id = sample.added.first_set_union(sample.updated, start);
        const auto end = std::max(sample.added.size(), sample.updated.size());
        return id == end ? util::occupancy_index::npos : static_cast<item_id_t>(id);
    }

  private:
    const TimeSeriesRuntimeType *item_;
};

} // namespace

SampledSparseTimeSeriesList::SampledSparseTimeSeriesList(const TimeSeriesListType &type, ResolvedTimeSeries previous,
                                                         ResolvedTimeSeries current, EvaluationTime evaluation_time,
                                                         allocator &memory)
    : runtime_type{&SampledSparseTimeSeriesListRuntimeType::for_type(type)}, previous_source{previous},
      current_source{current},
      sampled_last_updated{TimeSeriesState::from_validity_transition(
          evaluation_time, previous.last_updated.valid_before(evaluation_time), current.last_updated.valid())},
      children{&memory.memory_resource()}, memory{memory} {
    populate_changes();
}

SampledSparseTimeSeriesList::~SampledSparseTimeSeriesList() {
    for (const auto child : children) {
        child.sample.release();
    }
    added.release(memory);
    removed.release(memory);
    updated.release(memory);
}

SampledSparseTimeSeriesList *SampledSparseTimeSeriesList::create(const TimeSeriesListType &type,
                                                                 ResolvedTimeSeries previous,
                                                                 ResolvedTimeSeries current,
                                                                 EvaluationTime evaluation_time, allocator &memory) {
    return memory.new_object<SampledSparseTimeSeriesList>(type, previous, current, evaluation_time, memory);
}

void SampledSparseTimeSeriesList::release() noexcept {
    if (--reference_count == 0) {
        memory.delete_object(this);
    }
}

TimeSeriesRuntimeType::ConstItem SampledSparseTimeSeriesList::input() const noexcept {
    return {*runtime_type, sampled_last_updated, this};
}

void SampledSparseTimeSeriesList::populate_changes() const {
    if (changes_populated) {
        return;
    }

    auto committed = false;
    auto rollback = util::scope_exit{[&]() noexcept {
        if (committed) {
            return;
        }
        for (const auto child : children) {
            child.sample.release();
        }
        children.clear();
        added.release(memory);
        removed.release(memory);
        updated.release(memory);
    }};

    const auto *previous_type = sparse_runtime_type(previous_source);
    const auto *current_type = sparse_runtime_type(current_source);
    const auto previous_was_valid = previous_source.last_updated.valid_before(sampled_last_updated.time());
    const auto previous_changed_this_cycle = previous_source.last_updated.time() == sampled_last_updated.time();

    if (current_source.valid() && current_type != nullptr && current_source.storage != nullptr) {
        struct Callback {
            const SampledSparseTimeSeriesList *sample;
            const SparseTimeSeriesListRuntimeType *previous_type;
        } callback{this, previous_type};
        current_type->for_each_item_id(current_source.storage, &callback, [](void *context, item_id_t id) {
            const auto &callback = *static_cast<Callback *>(context);
            const auto &sample = *callback.sample;
            const auto current = sparse_runtime_type(sample.current_source)
                                     ->item(sample.current_source.last_updated, sample.current_source.storage, id);
            auto has_previous_item = false;
            auto previous = ResolvedTimeSeries{};
            if (sample.previous_source.last_updated.valid_before(sample.sampled_last_updated.time()) &&
                callback.previous_type != nullptr &&
                sample.previous_source.storage != nullptr) {
                const auto live = callback.previous_type->contains_item_id(sample.previous_source.storage, id);
                const auto added_this_cycle = sample.previous_source.last_updated.time() ==
                                                  sample.sampled_last_updated.time() &&
                                              callback.previous_type->item_in_range(
                                                  sample.previous_source.last_updated, sample.previous_source.storage,
                                                  SparseTimeSeriesListRuntimeType::ItemRange::added, id);
                const auto removed_this_cycle = sample.previous_source.last_updated.time() ==
                                                    sample.sampled_last_updated.time() &&
                                                callback.previous_type->item_in_range(
                                                    sample.previous_source.last_updated, sample.previous_source.storage,
                                                    SparseTimeSeriesListRuntimeType::ItemRange::removed, id);
                if (!added_this_cycle && (live || removed_this_cycle)) {
                    const auto previous_item = callback.previous_type->item(
                        sample.previous_source.last_updated, sample.previous_source.storage, id);
                    previous = {previous_item.last_updated, previous_item.value, &previous_item.runtime_type};
                    has_previous_item = true;
                }
            }

            if (!has_previous_item) {
                sample.added.set(id, sample.memory);
            } else {
                sample.updated.set(id, sample.memory);
            }

            auto sample_memory = sample.memory;
            auto child_sample = SampledReferenceChange::create(sample.runtime_type->item_runtime_type(id),
                                                               previous,
                                                               {current.last_updated, current.value, &current.runtime_type},
                                                               sample.sampled_last_updated.time(), sample_memory);
            if (child_sample) {
                auto release_child = util::scope_exit{[&]() noexcept { child_sample.release(); }};
                sample.children.push_back({id, child_sample});
                release_child.release();
            }
        });
    }

    if (previous_was_valid && previous_type != nullptr && previous_source.storage != nullptr) {
        struct Callback {
            const SampledSparseTimeSeriesList *sample;
            const SparseTimeSeriesListRuntimeType *current_type;
            bool previous_changed_this_cycle;
        } callback{this, current_type, previous_changed_this_cycle};
        const auto record_removal = [](void *context, item_id_t id) {
            const auto &callback = *static_cast<Callback *>(context);
            const auto &sample = *callback.sample;
            if (callback.previous_changed_this_cycle &&
                sparse_runtime_type(sample.previous_source)->item_in_range(
                    sample.previous_source.last_updated, sample.previous_source.storage,
                    SparseTimeSeriesListRuntimeType::ItemRange::added, id)) {
                return;
            }
            if (sample.current_source.valid() && callback.current_type != nullptr &&
                sample.current_source.storage != nullptr &&
                callback.current_type->contains_item_id(sample.current_source.storage, id)) {
                return;
            }

            sample.removed.set(id, sample.memory);
            const auto previous = sparse_runtime_type(sample.previous_source)
                                      ->item(sample.previous_source.last_updated, sample.previous_source.storage, id);
            auto sample_memory = sample.memory;
            auto child_sample = SampledReferenceChange::create(
                sample.runtime_type->item_runtime_type(id),
                {previous.last_updated, previous.value, &previous.runtime_type}, {},
                sample.sampled_last_updated.time(), sample_memory);
            if (child_sample) {
                auto release_child = util::scope_exit{[&]() noexcept { child_sample.release(); }};
                sample.children.push_back({id, child_sample});
                release_child.release();
            }
        };
        if (previous_changed_this_cycle) {
            for (auto id = previous_type->next_item_id(
                     previous_source.last_updated, previous_source.storage,
                     SparseTimeSeriesListRuntimeType::ItemRange::removed, 0);
                 id != util::occupancy_index::npos;
                 id = previous_type->next_item_id(
                     previous_source.last_updated, previous_source.storage,
                     SparseTimeSeriesListRuntimeType::ItemRange::removed, id + 1)) {
                record_removal(&callback, id);
            }
        }
        previous_type->for_each_item_id(previous_source.storage, &callback, record_removal);
    }

    std::ranges::sort(children, {}, &Child::id);
    changes_populated = true;
    committed = true;
    rollback.release();
}

ReferenceSample *create_sampled_sparse_time_series_list(const TimeSeriesType &type, ResolvedTimeSeries previous,
                                                        ResolvedTimeSeries current, EvaluationTime evaluation_time,
                                                        allocator &memory) {
    if ((previous.runtime_type == nullptr && current.runtime_type == nullptr) ||
        (!previous.last_updated.valid_before(evaluation_time) && !current.valid())) {
        return nullptr;
    }
    return SampledSparseTimeSeriesList::create(static_cast<const TimeSeriesListType &>(type), previous, current,
                                               evaluation_time, memory);
}

} // namespace hg::details
