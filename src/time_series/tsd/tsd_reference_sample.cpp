#include "tsd_reference_sample.hpp"
#include "../tss/tss_reference_sample.hpp"

#include <hg/allocator.hpp>
#include <hg/runtime_type_registry.hpp>
#include <hg/time_series/ref/ref_input_sample.hpp>
#include <hg/time_series/ref/ref_runtime_type.hpp>
#include <hg/scalar/runtime_type.hpp>
#include <hg/time_series/time_series_runtime_type.hpp>
#include <hg/type/time_series_dict_type.hpp>
#include <hg/util/scope_exit.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <exception>
#include <functional>
#include <memory>
#include <ranges>
#include <stdexcept>
#include <vector>

namespace hg::details {

class SampledDictionaryRuntimeType final : public TimeSeriesDictionaryRuntimeType {
  public:
    explicit SampledDictionaryRuntimeType(const TimeSeriesDictionaryType &type)
        : TimeSeriesDictionaryRuntimeType{type, resolve_scalar_runtime_type(type.key_type(), {}),
                                          resolve_time_series_runtime_type(type.value_type()), 0, 1, false, false,
                                          false} {}
    static const SampledDictionaryRuntimeType &for_type(const TimeSeriesDictionaryType &type);
    std::optional<ItemLayout> try_item_layout(item_id_t) const override { return std::nullopt; }

    RetainedDictionaryKey retain_key(void *, const ScalarData &, allocator &) const override;
    void release_key(void *, item_id_t, allocator &) const noexcept override;
    item_id_t find_key(const void *value, const ScalarData &key) const override;
    bool key_live(const void *value, item_id_t id) const noexcept override;
    item_id_t find_item(const void *value, const ScalarData &key) const override;
    item_id_t find_removed(const TimeSeriesState &, const void *, const ScalarData &) const override;
    const void *key(const void *value, item_id_t id) const noexcept override;
    ScalarData key_data(const void *value, item_id_t id) const noexcept override;
    void for_each_added(const TimeSeriesState &, const void *, void *, ItemIdFunction) const override;
    void for_each_removed(const TimeSeriesState &, const void *, void *, ItemIdFunction) const override;
    void for_each_removed_physical_id(const TimeSeriesState &, const void *, void *, ItemIdFunction) const override;
    void for_each_updated(const TimeSeriesState &, const void *, void *, ItemIdFunction) const override;
    void for_each_modified(const TimeSeriesState &, const void *, void *, ItemIdFunction) const override;
    item_id_t next_item_id(const TimeSeriesState &, const void *, ItemRange, item_id_t) const override;
    bool item_modified(const TimeSeriesState &, const void *, item_id_t id) const override;
    bool item_was_valid(const TimeSeriesState &, const void *, item_id_t id) const override;
    std::size_t item_count(const void *value) const override;
    ConstItem item(const TimeSeriesState &, const void *value, item_id_t id) const override;
    MutableItem item(void *, item_id_t) const override;
    void for_each_item_id(const void *value, void *context, ItemIdFunction function) const override;
    bool item_updated(const TimeSeriesState &, const void *, item_id_t id) const override;
    bool has_item_id_remapping(const void *value) const override;
    void for_each_item_id_remapping(const void *value, void *context,
                                    ItemIdRemappingFunction function) const override;
    void for_each_updated_item(const TimeSeriesState &, const void *, void *, ItemIdFunction) const override;
    bool collection_valid(const void *value) const noexcept override;
    void for_each_modified_item(const TimeSeriesState &, const void *, EvaluationTime, void *,
                                ModifiedItemFunction) const override;
    bool mark_item_modified(void *, item_id_t, EvaluationTime, bool, allocator &) const
        noexcept override;
    void construct_initial_value(void *) const noexcept override;
    void destroy_value(void *, allocator &) const noexcept override;

  private:
    bool item_in_range(const TimeSeriesState &, const void *, ItemRange, item_id_t) const override;
};

constexpr auto previous_item_flag = item_id_t{1} << 31;

SampledDictionary::SampledDictionary(const TimeSeriesDictionaryType &type, ResolvedTimeSeries previous,
                                     ResolvedTimeSeries current, EvaluationTime evaluation_time, allocator &memory)
    : runtime_type{&SampledDictionaryRuntimeType::for_type(type)},
      previous_source{previous}, current_source{current}, children{&memory.memory_resource()},
      item_id_remappings{&memory.memory_resource()}, memory{memory} {
    sampled_last_updated = TimeSeriesState::from_validity_transition(
        evaluation_time, previous.last_updated.valid_before(evaluation_time), current.valid());
}

namespace {

const TimeSeriesDictionaryRuntimeType *dictionary_runtime_type(ResolvedTimeSeries time_series) noexcept {
    return time_series.runtime_type == nullptr
               ? nullptr
               : &static_cast<const TimeSeriesDictionaryRuntimeType &>(*time_series.runtime_type);
}

bool same_item(const TimeSeriesRuntimeType::ConstItem &left, const TimeSeriesRuntimeType::ConstItem &right) noexcept {
    if (left.runtime_type.is_reference() && right.runtime_type.is_reference() && left.value != nullptr &&
        right.value != nullptr) {
        return left.runtime_type.reference(left.value) == right.runtime_type.reference(right.value);
    }
    return &left.runtime_type == &right.runtime_type && left.value == right.value;
}

} // namespace

ResolvedTimeSeries SampledDictionary::key_set(Target target) const {
    const auto dictionary = target == Target::previous ? previous_source : current_source;
    const auto *runtime_type = dictionary_runtime_type(dictionary);
    if (runtime_type == nullptr) {
        return {};
    }
    if (!dictionary.valid() || dictionary.storage == nullptr) {
        return {initial_time_series_state, nullptr, &runtime_type->key_set_runtime_type()};
    }
    const auto item = runtime_type->item(dictionary.last_updated, dictionary.storage, key_set_item_id);
    return {item.last_updated, item.value, &item.runtime_type};
}

ResolvedTimeSeries SampledDictionary::values(Target target) const {
    const auto dictionary = target == Target::previous ? previous_source : current_source;
    const auto *runtime_type = dictionary_runtime_type(dictionary);
    if (runtime_type == nullptr) {
        return {};
    }
    if (dictionary.storage == nullptr) {
        return {dictionary.last_updated, nullptr, &runtime_type->values_runtime_type()};
    }
    const auto item = runtime_type->item(dictionary.last_updated, dictionary.storage, values_item_id);
    return {item.last_updated, item.value, &item.runtime_type};
}

TimeSeriesRuntimeType::ConstItem SampledDictionary::values() const {
    if (!values_sample) {
        auto sample_memory = memory;
        values_sample = SampledReferenceChange::create(runtime_type->values_runtime_type(), values(Target::previous),
                                                       values(Target::current), sampled_last_updated.time(),
                                                       sample_memory);
    }
    return values_sample ? values_sample.input()
                         : TimeSeriesRuntimeType::ConstItem{runtime_type->values_runtime_type(),
                                                           initial_time_series_state, nullptr};
}

const SampledDictionaryRuntimeType &SampledDictionaryRuntimeType::for_type(const TimeSeriesDictionaryType &type) {
    return RuntimeTypeRegistry::instance().get_or_create<SampledDictionaryRuntimeType,
                                                          const TimeSeriesDictionaryType *,
                                                          std::hash<const TimeSeriesDictionaryType *>>(
        &type, [&] { return std::make_unique<SampledDictionaryRuntimeType>(type); });
}

void SampledDictionary::append_child(item_id_t current_id, item_id_t previous_id,
                                     const TimeSeriesRuntimeType::ConstItem *previous_item,
                                     const TimeSeriesRuntimeType::ConstItem *current_item) const {
    const auto previous_time_series = previous_item == nullptr
                                          ? ResolvedTimeSeries{}
                                          : ResolvedTimeSeries{previous_item->last_updated, previous_item->value,
                                                               &previous_item->runtime_type};
    const auto current_time_series = current_item == nullptr
                                         ? ResolvedTimeSeries{}
                                         : ResolvedTimeSeries{current_item->last_updated, current_item->value,
                                                              &current_item->runtime_type};
    auto sample_memory = memory;
    auto sample = SampledReferenceChange::create(runtime_type->item_runtime_type(), previous_time_series,
                                                 current_time_series, sampled_last_updated.time(), sample_memory);
    if (sample) {
        auto release = util::scope_exit{[&]() noexcept { sample.release(); }};
        const auto id = current_id == util::occupancy_index::npos ? previous_id | previous_item_flag : current_id;
        children.push_back({id, sample});
        release.release();
    }
}

void SampledDictionary::populate_changes() const {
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
        item_id_remappings.clear();
        if (key_set_sample != nullptr) {
            key_set_sample->release();
            key_set_sample = nullptr;
        }
        added.release(memory.memory_resource());
        removed.release(memory.memory_resource());
        updated.release(memory.memory_resource());
    }};

    const auto *previous_type = dictionary_runtime_type(previous_source);
    const auto *current_type = dictionary_runtime_type(current_source);
    auto sample_memory = memory;
    key_set_sample = SampledSet::create(
        static_cast<const TimeSeriesSetType &>(runtime_type->key_set_runtime_type().type()), key_set(Target::previous),
        key_set(Target::current), sampled_last_updated.time(), sample_memory);
    const auto previous_changed_this_cycle =
        previous_source.valid() && previous_source.last_updated.time() == sampled_last_updated.time();

    if (current_source.valid()) {
        struct CurrentCallback {
            const SampledDictionary *sample;
            const TimeSeriesDictionaryRuntimeType *current_type;
            const TimeSeriesDictionaryRuntimeType *previous_type;
        } callback{this, current_type, previous_type};
        current_type->for_each_item_id(current_source.storage, &callback, [](void *value, item_id_t id) {
            auto &callback = *static_cast<CurrentCallback *>(value);
            const auto &sample = *callback.sample;
            const auto key = callback.current_type->key_data(sample.current_source.storage, id);
            const auto current_item = callback.current_type->item(sample.current_source.last_updated,
                                                                  sample.current_source.storage, id);
            const auto previous_id = sample.previous_item_id(key);
            if (previous_id == util::occupancy_index::npos) {
                sample.added.set(id, sample.memory);
                sample.append_child(id, util::occupancy_index::npos, nullptr, &current_item);
                return;
            }

            const auto previous_id_value = previous_id & ~previous_item_flag;
            if (previous_id_value != id) {
                sample.item_id_remappings.push_back({previous_id_value, id});
            }

            const auto previous_item = callback.previous_type->item(sample.previous_source.last_updated,
                                                                    sample.previous_source.storage, previous_id);
            if (same_item(current_item, previous_item)) {
                if (callback.current_type->item_in_range(
                        sample.current_source.last_updated, sample.current_source.storage,
                        TimeSeriesDictionaryRuntimeType::ItemRange::updated, id)) {
                    sample.updated.set(id, sample.memory);
                }
                return;
            }

            sample.updated.set(id, sample.memory);
            sample.append_child(id, previous_id, &previous_item, &current_item);
        });
    }

    if (previous_source.valid()) {
        struct PreviousCallback {
            const SampledDictionary *sample;
            const TimeSeriesDictionaryRuntimeType *current_type;
            const TimeSeriesDictionaryRuntimeType *previous_type;
            bool previous_changed_this_cycle;
        } callback{this, current_type, previous_type, previous_changed_this_cycle};
        const auto record_removal = [](void *value, item_id_t id) {
            auto &callback = *static_cast<PreviousCallback *>(value);
            const auto &sample = *callback.sample;
            const auto key = callback.previous_type->key_data(sample.previous_source.storage, id);
            if (callback.previous_changed_this_cycle &&
                callback.previous_type->item_in_range(sample.previous_source.last_updated,
                                                      sample.previous_source.storage,
                                                      TimeSeriesDictionaryRuntimeType::ItemRange::added, id)) {
                return;
            }
            if (sample.current_source.valid() && callback.current_type->find_item(sample.current_source.storage, key) !=
                                              util::occupancy_index::npos) {
                return;
            }
            sample.removed.set(id & ~previous_item_flag, sample.memory);
            const auto previous_item = callback.previous_type->item(sample.previous_source.last_updated,
                                                                    sample.previous_source.storage, id);
            sample.append_child(util::occupancy_index::npos, id, &previous_item, nullptr);
        };
        previous_type->for_each_item_id(previous_source.storage, &callback, record_removal);
        if (previous_changed_this_cycle) {
            previous_type->for_each_removed(previous_source.last_updated, previous_source.storage, &callback,
                                             record_removal);
        }
    }

    std::ranges::sort(children, {}, &Child::id);

    changes_populated = true;
    committed = true;
    rollback.release();
}

SampledDictionary *SampledDictionary::create(const TimeSeriesDictionaryType &type, ResolvedTimeSeries previous,
                                              ResolvedTimeSeries current, EvaluationTime evaluation_time,
                                              allocator &memory) {
    return memory.new_object<SampledDictionary>(type, previous, current, evaluation_time, memory);
}

bool SampledDictionaryRuntimeType::mark_item_modified(void *, item_id_t, EvaluationTime, bool,
                                                       allocator &) const noexcept {
    std::terminate();
}

void SampledDictionaryRuntimeType::construct_initial_value(void *) const noexcept { std::terminate(); }

void SampledDictionaryRuntimeType::destroy_value(void *, allocator &) const noexcept { std::terminate(); }

SampledDictionary::~SampledDictionary() {
    for (const auto child : children) {
        child.sample.release();
    }
    if (key_set_sample != nullptr) {
        key_set_sample->release();
    }
    values_sample.release();
    added.release(memory);
    removed.release(memory);
    updated.release(memory);
}

void SampledDictionary::release() noexcept {
    if (--reference_count == 0) {
        memory.delete_object(this);
    }
}

item_id_t SampledDictionary::previous_item_id(const ScalarData &key) const {
    if (!previous_source.valid()) {
        return util::occupancy_index::npos;
    }

    const auto *type = dictionary_runtime_type(previous_source);
    const auto changed_this_cycle = previous_source.last_updated.time() == sampled_last_updated.time();
    const auto id = type->find_item(previous_source.storage, key);
    if (id != util::occupancy_index::npos) {
        if (changed_this_cycle && type->item_in_range(previous_source.last_updated, previous_source.storage,
                                                       TimeSeriesDictionaryRuntimeType::ItemRange::added, id)) {
            return util::occupancy_index::npos;
        }
        return id;
    }
    return changed_this_cycle ? type->find_removed(previous_source.last_updated, previous_source.storage, key)
                              : util::occupancy_index::npos;
}

item_id_t SampledDictionaryRuntimeType::find_item(const void *value, const ScalarData &key) const {
    const auto &sample = *static_cast<const SampledDictionary *>(value);
    if (!sample.current_source.valid()) {
        return util::occupancy_index::npos;
    }
    return dictionary_runtime_type(sample.current_source)->find_item(sample.current_source.storage, key);
}

item_id_t SampledDictionaryRuntimeType::find_removed(const TimeSeriesState &, const void *value,
                                                     const ScalarData &key) const {
    if (value == nullptr) {
        return util::occupancy_index::npos;
    }

    const auto &sample = *static_cast<const SampledDictionary *>(value);
    const auto *runtime_type = dictionary_runtime_type(sample.previous_source);
    if (runtime_type == nullptr || sample.previous_source.storage == nullptr) {
        return util::occupancy_index::npos;
    }

    sample.populate_changes();
    const auto id = runtime_type->find_key(sample.previous_source.storage, key);
    return id != util::occupancy_index::npos && sample.removed.contains(id) ? id | previous_item_flag
                                                                            : util::occupancy_index::npos;
}

RetainedDictionaryKey SampledDictionaryRuntimeType::retain_key(void *value, const ScalarData &key,
                                                               allocator &memory) const {
    auto &sample = *static_cast<SampledDictionary *>(value);
    auto *runtime_type = dictionary_runtime_type(sample.current_source);
    if (runtime_type == nullptr || sample.current_source.storage == nullptr) {
        return {};
    }

    return runtime_type->retain_key(const_cast<void *>(sample.current_source.storage), key, memory);
}

void SampledDictionaryRuntimeType::release_key(void *, item_id_t, allocator &) const noexcept {
    assert(false && "sampled dictionary key retention must be released through its retained runtime type");
}

item_id_t SampledDictionaryRuntimeType::find_key(const void *value, const ScalarData &key) const {
    const auto &sample = *static_cast<const SampledDictionary *>(value);
    const auto *runtime_type = dictionary_runtime_type(sample.current_source);
    if (runtime_type == nullptr || sample.current_source.storage == nullptr) {
        return util::occupancy_index::npos;
    }

    return runtime_type->find_key(sample.current_source.storage, key);
}

bool SampledDictionaryRuntimeType::key_live(const void *value, item_id_t id) const noexcept {
    const auto &sample = *static_cast<const SampledDictionary *>(value);
    const auto *runtime_type = dictionary_runtime_type(sample.current_source);
    return runtime_type != nullptr && sample.current_source.storage != nullptr &&
           runtime_type->key_live(sample.current_source.storage, id);
}

const void *SampledDictionaryRuntimeType::key(const void *value, item_id_t id) const noexcept {
    const auto &sample = *static_cast<const SampledDictionary *>(value);
    if ((id & previous_item_flag) != 0) {
        return dictionary_runtime_type(sample.previous_source)->key(sample.previous_source.storage, id & ~previous_item_flag);
    }
    return dictionary_runtime_type(sample.current_source)->key(sample.current_source.storage, id);
}

ScalarData SampledDictionaryRuntimeType::key_data(const void *value, item_id_t id) const noexcept {
    const auto &sample = *static_cast<const SampledDictionary *>(value);
    if ((id & previous_item_flag) != 0) {
        return dictionary_runtime_type(sample.previous_source)->key_data(sample.previous_source.storage, id & ~previous_item_flag);
    }
    return dictionary_runtime_type(sample.current_source)->key_data(sample.current_source.storage, id);
}

void SampledDictionaryRuntimeType::for_each_added(const TimeSeriesState &, const void *value, void *context,
                                                  ItemIdFunction function) const {
    const auto &sample = *static_cast<const SampledDictionary *>(value);
    sample.populate_changes();
    for (const auto id : sample.added) {
        function(context, id);
    }
}

void SampledDictionaryRuntimeType::for_each_removed(const TimeSeriesState &, const void *value, void *context,
                                                    ItemIdFunction function) const {
    const auto &sample = *static_cast<const SampledDictionary *>(value);
    sample.populate_changes();
    for (const auto id : sample.removed) {
        function(context, id | previous_item_flag);
    }
}

void SampledDictionaryRuntimeType::for_each_removed_physical_id(const TimeSeriesState &, const void *value,
                                                                void *context,
                                                                ItemIdFunction function) const {
    if (value == nullptr) {
        return;
    }

    const auto &sample = *static_cast<const SampledDictionary *>(value);
    sample.populate_changes();
    for (const auto id : sample.removed) {
        function(context, id);
    }
}

void SampledDictionaryRuntimeType::for_each_updated(const TimeSeriesState &, const void *value, void *context,
                                                    ItemIdFunction function) const {
    const auto &sample = *static_cast<const SampledDictionary *>(value);
    sample.populate_changes();
    for (const auto id : sample.updated) {
        function(context, id);
    }
}

void SampledDictionaryRuntimeType::for_each_modified(const TimeSeriesState &, const void *value, void *context,
                                                     ItemIdFunction function) const {
    const auto &sample = *static_cast<const SampledDictionary *>(value);
    sample.populate_changes();
    const auto end = std::max(sample.added.size(), sample.updated.size());
    for (auto id = sample.added.first_set_union(sample.updated); id != end;
         id = sample.added.first_set_union(sample.updated, id + 1)) {
        function(context, id);
    }
}

item_id_t SampledDictionaryRuntimeType::next_item_id(const TimeSeriesState &, const void *value, ItemRange range,
                                                     item_id_t start) const {
    if (value == nullptr) {
        return util::occupancy_index::npos;
    }

    const auto &sample = *static_cast<const SampledDictionary *>(value);
    if (range != ItemRange::current) {
        sample.populate_changes();
    }
    const auto previous_start = (start & previous_item_flag) != 0;
    if (previous_start && range != ItemRange::removed) {
        return util::occupancy_index::npos;
    }
    const auto unflagged_start = range == ItemRange::removed && !previous_start ? item_id_t{}
                                                                                 : start & ~previous_item_flag;
    const auto next = [&](const util::index<> &ids) {
        const auto id = ids.first_set(unflagged_start);
        return id == ids.size() ? util::occupancy_index::npos : id;
    };
    if (range == ItemRange::current) {
        if (!sample.current_source.valid()) {
            return util::occupancy_index::npos;
        }
        return dictionary_runtime_type(sample.current_source)
            ->next_item_id(sample.current_source.last_updated, sample.current_source.storage, range, unflagged_start);
    }
    if (range == ItemRange::added) {
        return next(sample.added);
    }
    if (range == ItemRange::removed) {
        const auto id = next(sample.removed);
        return id == util::occupancy_index::npos ? id : id | previous_item_flag;
    }
    if (range == ItemRange::updated) {
        return next(sample.updated);
    }
    const auto id = sample.added.first_set_union(sample.updated, unflagged_start);
    const auto end = std::max(sample.added.size(), sample.updated.size());
    return id == end ? util::occupancy_index::npos : id;
}

bool SampledDictionaryRuntimeType::item_in_range(const TimeSeriesState &, const void *value, ItemRange range,
                                                 item_id_t id) const {
    const auto &sample = *static_cast<const SampledDictionary *>(value);
    sample.populate_changes();
    if (range == ItemRange::added) {
        return sample.added.contains(id);
    }
    if (range == ItemRange::removed) {
        return sample.removed.contains(id);
    }
    if (range == ItemRange::updated) {
        return sample.updated.contains(id);
    }
    return sample.added.contains(id) || sample.updated.contains(id);
}

bool SampledDictionaryRuntimeType::item_modified(const TimeSeriesState &, const void *value,
                                                 item_id_t id) const {
    const auto &sample = *static_cast<const SampledDictionary *>(value);
    sample.populate_changes();
    return sample.added.contains(id) || sample.updated.contains(id);
}

bool SampledDictionaryRuntimeType::item_was_valid(const TimeSeriesState &, const void *value, item_id_t id) const {
    const auto &sample = *static_cast<const SampledDictionary *>(value);
    sample.populate_changes();
    const auto *previous_type = dictionary_runtime_type(sample.previous_source);
    if (previous_type == nullptr || sample.previous_source.storage == nullptr) {
        return false;
    }

    auto previous_id = id & ~previous_item_flag;
    if ((id & previous_item_flag) == 0) {
        const auto *current_type = dictionary_runtime_type(sample.current_source);
        if (current_type == nullptr || sample.current_source.storage == nullptr) {
            return false;
        }
        const auto key = current_type->key_data(sample.current_source.storage, id);
        previous_id = sample.previous_item_id(key);
        if (previous_id == util::occupancy_index::npos) {
            return false;
        }
    }

    const auto item = previous_type->item(sample.previous_source.last_updated, sample.previous_source.storage,
                                          previous_id);
    auto last_updated = item.last_updated;
    if (item.runtime_type.is_reference()) {
        const auto previous = ResolvedTimeSeries::resolve(item.runtime_type.reference(item.value));
        if (previous.runtime_type == nullptr) {
            return false;
        }
        last_updated = previous.last_updated;
    }

    if (last_updated.time() == sample.sampled_last_updated.time()) {
        if (last_updated.became_valid()) {
            return false;
        }
        if (last_updated.became_invalid()) {
            return true;
        }
    }
    return last_updated.valid();
}

std::size_t SampledDictionaryRuntimeType::item_count(const void *value) const {
    const auto &sample = *static_cast<const SampledDictionary *>(value);
    return sample.current_source.valid()
               ? dictionary_runtime_type(sample.current_source)->item_count(sample.current_source.storage)
               : 0;
}

TimeSeriesRuntimeType::ConstItem SampledDictionaryRuntimeType::item(const TimeSeriesState &last_updated,
                                                                     const void *value, item_id_t id) const {
    if (id == values_item_id) {
        return static_cast<const SampledDictionary *>(value)->values();
    }
    const auto &sample = *static_cast<const SampledDictionary *>(value);
    sample.populate_changes();
    if (id == key_set_item_id) {
        return sample.key_set_sample->input();
    }
    const auto previous = (id & previous_item_flag) != 0;
    const auto position = id & ~previous_item_flag;
    const auto lookup = std::ranges::lower_bound(sample.children, id, {}, &SampledDictionary::Child::id);
    if (lookup != sample.children.end() && lookup->id == id) {
        return lookup->sample.input();
    }
    if (previous) {
        const auto item = dictionary_runtime_type(sample.previous_source)
                              ->item(sample.previous_source.last_updated, sample.previous_source.storage, position);
        return {item.runtime_type, initial_time_series_state, item.value};
    }

    const auto item = dictionary_runtime_type(sample.current_source)
                          ->item(sample.current_source.last_updated, sample.current_source.storage, id);
    if (sample.added.contains(id) || sample.updated.contains(id)) {
        const auto &last_updated = item.last_updated.valid() ? sample.sampled_last_updated : item.last_updated;
        return {item.runtime_type, last_updated, item.value};
    }
    return {item.runtime_type, item.last_updated, item.value};
}

TimeSeriesRuntimeType::MutableItem SampledDictionaryRuntimeType::item(void *, item_id_t) const {
    throw std::logic_error{"a sampled dictionary is immutable"};
}

void SampledDictionaryRuntimeType::for_each_item_id(const void *value, void *context, ItemIdFunction function) const {
    const auto &sample = *static_cast<const SampledDictionary *>(value);
    if (sample.current_source.valid()) {
        dictionary_runtime_type(sample.current_source)->for_each_item_id(sample.current_source.storage, context, function);
    }
}

bool SampledDictionaryRuntimeType::item_updated(const TimeSeriesState &last_updated, const void *value,
                                                item_id_t id) const {
    const auto &sample = *static_cast<const SampledDictionary *>(value);
    if (id == values_item_id) {
        return last_updated.valid() && sample.sampled_last_updated.time() == last_updated.time();
    }
    sample.populate_changes();
    if (id == key_set_item_id) {
        return sample.added.any() || sample.removed.any();
    }
    if ((id & previous_item_flag) != 0) {
        return sample.removed.contains(id & ~previous_item_flag);
    }
    return sample.added.contains(id) || sample.updated.contains(id);
}

bool SampledDictionaryRuntimeType::has_item_id_remapping(const void *value) const {
    if (value == nullptr) {
        return false;
    }
    const auto &sample = *static_cast<const SampledDictionary *>(value);
    sample.populate_changes();
    return !sample.item_id_remappings.empty();
}

void SampledDictionaryRuntimeType::for_each_item_id_remapping(const void *value, void *context,
                                                              ItemIdRemappingFunction function) const {
    if (value == nullptr) {
        return;
    }
    const auto &sample = *static_cast<const SampledDictionary *>(value);
    sample.populate_changes();
    for (const auto remapping : sample.item_id_remappings) {
        function(context, remapping.old_id, remapping.new_id);
    }
}

void SampledDictionaryRuntimeType::for_each_updated_item(const TimeSeriesState &last_updated, const void *value,
                                                         void *context,
                                                         ItemIdFunction function) const {
    const auto &sample = *static_cast<const SampledDictionary *>(value);
    sample.populate_changes();
    if (last_updated.valid() && sample.sampled_last_updated.time() == last_updated.time()) {
        function(context, values_item_id);
    }
    if (sample.added.any() || sample.removed.any()) {
        function(context, key_set_item_id);
    }
    const auto &state = sample.sampled_last_updated;
    for_each_added(state, value, context, function);
    for_each_updated(state, value, context, function);
    for_each_removed(state, value, context, function);
}

bool SampledDictionaryRuntimeType::collection_valid(const void *value) const noexcept {
    return static_cast<const SampledDictionary *>(value)->current_source.valid();
}

void SampledDictionaryRuntimeType::for_each_modified_item(const TimeSeriesState &last_updated, const void *value,
                                                          EvaluationTime,
                                                          void *context, ModifiedItemFunction function) const {
    const auto &sample = *static_cast<const SampledDictionary *>(value);
    sample.populate_changes();
    const auto values = sample.values();
    function(context, {values_item_id, &values.runtime_type, &values.last_updated, values.value});
    if (sample.added.any() || sample.removed.any()) {
        const auto keys = item(last_updated, value, key_set_item_id);
        function(context, {key_set_item_id, &keys.runtime_type, &keys.last_updated, keys.value});
    }
    for (const auto id : sample.added) {
        const auto current = item(last_updated, value, id);
        function(context, {id, &current.runtime_type, &current.last_updated, current.value});
    }
    for (const auto id : sample.updated) {
        const auto current = item(last_updated, value, id);
        function(context, {id, &current.runtime_type, &current.last_updated, current.value});
    }
    for (const auto id : sample.removed) {
        const auto previous = item(last_updated, value, id | previous_item_flag);
        function(context,
                 {id | previous_item_flag, &previous.runtime_type, &initial_time_series_state, previous.value});
    }
}

TimeSeriesRuntimeType::ConstItem SampledDictionary::input() const noexcept {
    return {*runtime_type, sampled_last_updated, this};
}

namespace {

ReferenceSample *create_sampled_dictionary(const TimeSeriesType &type, ResolvedTimeSeries previous,
                                           ResolvedTimeSeries current, EvaluationTime evaluation_time,
                                           allocator &memory) {
    if ((previous.runtime_type == nullptr && current.runtime_type == nullptr) ||
        (!previous.valid() && !current.valid())) {
        return nullptr;
    }

    return SampledDictionary::create(static_cast<const TimeSeriesDictionaryType &>(type), previous, current,
                                     evaluation_time, memory);
}

} // namespace

ReferenceSampleFactory TimeSeriesDictionaryRuntimeType::reference_sample_factory() const noexcept {
    return &create_sampled_dictionary;
}

} // namespace hg::details
