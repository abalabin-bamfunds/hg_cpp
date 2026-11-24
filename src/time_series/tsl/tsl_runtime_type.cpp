#include <hg/time_series/tsl/tsl_runtime_type.hpp>
#include <hg/time_series/details/contained_time_series_layout.hpp>

#include "../fixed/fixed_reference_representation.hpp"
#include <hg/util/static_storage.hpp>
#include <hg/time_series/tsl/tsl_free_runtime_type.hpp>
#include <hg/time_series/tsl/tsl_input.hpp>
#include <hg/time_series/tsl/tsl_output.hpp>
#include "tsl_reference_sample.hpp"
#include "tsl_reference_representation.hpp"

#include <memory>
#include <ranges>
#include <stdexcept>
#include <vector>

namespace hg::details {

OwnedSparseTimeSeriesListRuntimeType::OwnedSparseTimeSeriesListRuntimeType(const TimeSeriesListType &type,
                                                                         const TimeSeriesRuntimeType &item) noexcept
    : SparseTimeSeriesListRuntimeType{type, sizeof(sparse_time_series_list_storage),
                                      alignof(sparse_time_series_list_storage), true,
                                      item.requires_finalization(), true},
      item_{&item}, item_layout_{contained_time_series_layout(item)},
      item_value_offset_{contained_time_series_value_offset(item)} {}

sparse_time_series_list_storage &OwnedSparseTimeSeriesListRuntimeType::storage(void *value) const noexcept {
    return *static_cast<sparse_time_series_list_storage *>(value);
}

const sparse_time_series_list_storage &OwnedSparseTimeSeriesListRuntimeType::storage(const void *value) const noexcept {
    return *static_cast<const sparse_time_series_list_storage *>(value);
}

const TimeSeriesRuntimeType &OwnedSparseTimeSeriesListRuntimeType::item_runtime_type(item_id_t id) const {
    if (id == key_set_item_id) {
        throw std::out_of_range{"time series list item index is out of range"};
    }
    return *item_;
}

std::size_t OwnedSparseTimeSeriesListRuntimeType::item_count(const void *value) const {
    return value == nullptr ? 0 : storage(value).size();
}

TimeSeriesRuntimeType::ConstItem OwnedSparseTimeSeriesListRuntimeType::item(const void *value,
                                                                            item_id_t id) const {
    const auto &runtime_type = item_runtime_type(id);
    if (value == nullptr || !storage(value).has_storage(id)) {
        return {runtime_type, initial_time_series_state, nullptr};
    }
    const auto &items = storage(value);
    return {runtime_type, items.item_last_updated(id, item_layout_),
            items.item_value(id, item_layout_, item_value_offset_)};
}

TimeSeriesRuntimeType::MutableItem OwnedSparseTimeSeriesListRuntimeType::item(void *value, item_id_t id) const {
    const auto &runtime_type = item_runtime_type(id);
    auto &items = storage(value);
    if (!items.has_storage(id)) {
        throw std::out_of_range{"time series list item has no storage"};
    }
    return {runtime_type, items.item_last_updated(id, item_layout_),
            items.item_value(id, item_layout_, item_value_offset_)};
}

void OwnedSparseTimeSeriesListRuntimeType::for_each_item_id(const void *value, void *context,
                                                            ItemIdFunction function) const {
    if (value == nullptr) {
        return;
    }
    for (const auto id : storage(value).live) {
        function(context, id);
    }
}

bool OwnedSparseTimeSeriesListRuntimeType::item_updated(const TimeSeriesState &last_updated, const void *value,
                                                        item_id_t id) const {
    return item_in_range(last_updated, value, ItemRange::modified, id) ||
           item_in_range(last_updated, value, ItemRange::removed, id);
}

void OwnedSparseTimeSeriesListRuntimeType::for_each_updated_item(const TimeSeriesState &last_updated,
                                                                 const void *value, void *context,
                                                                 ItemIdFunction function) const {
    for (auto id = next_item_id(last_updated, value, ItemRange::modified, 0); id != util::occupancy_index::npos;
         id = next_item_id(last_updated, value, ItemRange::modified, id + 1)) {
        function(context, id);
    }
    for (auto id = next_item_id(last_updated, value, ItemRange::removed, 0); id != util::occupancy_index::npos;
         id = next_item_id(last_updated, value, ItemRange::removed, id + 1)) {
        function(context, id);
    }
}

bool OwnedSparseTimeSeriesListRuntimeType::all_valid(const TimeSeriesState &last_updated,
                                                     const void *value) const noexcept {
    if (!last_updated.valid() || value == nullptr) {
        return false;
    }
    const auto &items = storage(value);
    return items.valid_child_count == items.size();
}

bool OwnedSparseTimeSeriesListRuntimeType::collection_valid(const void *value) const noexcept {
    return value != nullptr && storage(value).valid;
}

bool OwnedSparseTimeSeriesListRuntimeType::mark_item_modified(void *value, item_id_t id,
                                                              EvaluationTime evaluation_time,
                                                              bool item_was_valid, allocator &memory) const noexcept {
    return storage(value).mark_item_modified(id, evaluation_time, item_was_valid, *item_, item_layout_,
                                             item_value_offset_, memory);
}

void OwnedSparseTimeSeriesListRuntimeType::for_each_modified_item(const TimeSeriesState &last_updated,
                                                                  const void *value,
                                                                  EvaluationTime evaluation_time,
                                                                  void *context,
                                                                  ModifiedItemFunction function) const {
    if (value == nullptr) {
        return;
    }
    const auto &items = storage(value);
    if (!last_updated.valid() && items.change_time != evaluation_time) {
        for (const auto id : items.live) {
            const auto item = this->item(value, id);
            function(context, {id, &item.runtime_type, &item.last_updated, item.value});
        }
        return;
    }
    if (items.change_time != evaluation_time) {
        return;
    }
    for (auto id = next_item_id(last_updated, value, ItemRange::modified, 0); id != util::occupancy_index::npos;
         id = next_item_id(last_updated, value, ItemRange::modified, id + 1)) {
        const auto item = this->item(value, id);
        if (item.value != nullptr) {
            function(context, {id, &item.runtime_type, &item.last_updated, item.value});
        }
    }
    for (auto id = next_item_id(last_updated, value, ItemRange::removed, 0); id != util::occupancy_index::npos;
         id = next_item_id(last_updated, value, ItemRange::removed, id + 1)) {
        function(context, {id, item_, &initial_time_series_state,
                           items.item_value(id, item_layout_, item_value_offset_)});
    }
}

void OwnedSparseTimeSeriesListRuntimeType::invalidate_output(const OutputState &output) const {
    if (!output.valid()) {
        return;
    }
    auto memory = current_scalar_allocator();
    storage(output.mutable_data()).invalidate(output.evaluation_time(), *item_, item_layout_, item_value_offset_,
                                              memory);
    output.invalidate_value();
}

void OwnedSparseTimeSeriesListRuntimeType::copy_tick(const TimeSeriesInputData &input, OutputState &output) const {
    auto source = In<TSL<TS_T>>{input};
    auto target = output_factory::make<Out<TSL<TS_T>>>(output);
    target.copy_tick(source);
}

void OwnedSparseTimeSeriesListRuntimeType::copy(const TimeSeriesInputData &input, OutputState &output) const {
    auto source = In<TSL<TS_T>>{input};
    auto target = output_factory::make<Out<TSL<TS_T>>>(output);
    target.copy(source);
}

void OwnedSparseTimeSeriesListRuntimeType::construct_initial_value(void *destination) const noexcept {
    std::construct_at(static_cast<sparse_time_series_list_storage *>(destination));
}

void OwnedSparseTimeSeriesListRuntimeType::destroy_value(void *value, allocator &memory) const noexcept {
    storage(value).release(*item_, item_layout_, item_value_offset_, memory);
}

bool OwnedSparseTimeSeriesListRuntimeType::contains_item_id(const void *value, item_id_t id) const noexcept {
    return value != nullptr && storage(value).contains(id);
}

bool OwnedSparseTimeSeriesListRuntimeType::item_in_range(const TimeSeriesState &last_updated, const void *value,
                                                         ItemRange range, item_id_t id) const noexcept {
    if (value == nullptr) {
        return false;
    }
    const auto &items = storage(value);
    if (range == ItemRange::current) {
        return items.live.contains(id);
    }
    if ((!last_updated.valid() && range != ItemRange::removed) || items.change_time != last_updated.time()) {
        return false;
    }
    if (range == ItemRange::added) {
        return items.added.contains(id);
    }
    if (range == ItemRange::removed) {
        return items.removed.contains(id);
    }
    if (range == ItemRange::updated) {
        return items.updated.contains(id) && !items.added.contains(id) && !items.removed.contains(id);
    }
    return items.added.contains(id) || (items.updated.contains(id) && !items.removed.contains(id));
}

item_id_t OwnedSparseTimeSeriesListRuntimeType::next_item_id(const TimeSeriesState &last_updated, const void *value,
                                                             ItemRange range, item_id_t start) const noexcept {
    if (value == nullptr) {
        return util::occupancy_index::npos;
    }
    const auto &items = storage(value);
    if (range == ItemRange::current) {
        return items.next_live(start);
    }
    if ((!last_updated.valid() && range != ItemRange::removed) || items.change_time != last_updated.time()) {
        return util::occupancy_index::npos;
    }
    const auto next = [](const util::index<> &indices, item_id_t position) {
        const auto id = indices.first_set(position);
        return id == indices.size() ? util::occupancy_index::npos : id;
    };
    if (range == ItemRange::added) {
        return next(items.added, start);
    }
    if (range == ItemRange::removed) {
        return next(items.removed, start);
    }
    if (range == ItemRange::updated) {
        for (auto id = next(items.updated, start); id != util::occupancy_index::npos;
             id = next(items.updated, id + 1)) {
            if (!items.added.contains(id) && !items.removed.contains(id)) {
                return id;
            }
        }
        return util::occupancy_index::npos;
    }
    const auto &added = items.added;
    const auto &updated = items.updated;
    const auto end = std::max(added.size(), updated.size());
    for (auto id = added.first_set_union(updated, start); id != end; id = added.first_set_union(updated, id + 1)) {
        if (!items.removed.contains(id)) {
            return id;
        }
    }
    return util::occupancy_index::npos;
}

const SparseTimeSeriesListRuntimeType &sparse_time_series_list_runtime_type(const TimeSeriesListType &type,
                                                                           const TimeSeriesRuntimeType &item) {
    struct Entry {
        const TimeSeriesListType *type;
        const TimeSeriesRuntimeType *item;
        std::unique_ptr<OwnedSparseTimeSeriesListRuntimeType> runtime_type;
    };

    static auto entries = util::static_storage<std::vector<Entry>>{};
    auto &cache = entries.get();
    const auto found = std::ranges::find_if(cache, [&](const auto &entry) {
        return entry.type == &type && entry.item == &item;
    });
    if (found != cache.end()) {
        return *found->runtime_type;
    }
    auto runtime_type = std::make_unique<OwnedSparseTimeSeriesListRuntimeType>(type, item);
    auto &result = *runtime_type;
    cache.push_back({&type, &item, std::move(runtime_type)});
    return result;
}

ReferenceSampleFactory OwnedSparseTimeSeriesListRuntimeType::reference_sample_factory() const noexcept {
    return &create_sampled_sparse_time_series_list;
}

const ReferenceRepresentationFactory *OwnedSparseTimeSeriesListRuntimeType::reference_representation_factory()
    const noexcept {
    return sparse_tsl_reference_representation_factory();
}

const ReferenceRepresentationFactory *FreeFixedTimeSeriesListRuntimeType::reference_representation_factory()
    const noexcept {
    return fixed_collection_reference_representation_factory();
}

const ReferenceRepresentationFactory *FixedTimeSeriesListRuntimeType::reference_representation_factory()
    const noexcept {
    return fixed_collection_reference_representation_factory();
}

void FixedTimeSeriesListRuntimeType::copy_tick(const TimeSeriesInputData &input,
                                              OutputState &output) const {
    if (input.valid()) {
        const auto *source_type = type_cast<TimeSeriesListType>(&input.runtime_type().type());
        if (source_type == nullptr || source_type->item_count() != item_count(output.data())) {
            throw std::invalid_argument{"time series list copy requires a matching item count"};
        }
    }

    auto source = In<TSL<TS_T>>{input};
    auto target = output_factory::make<Out<TSL<TS_T>>>(output);
    target.copy_tick(source);
}

void FixedTimeSeriesListRuntimeType::copy(const TimeSeriesInputData &input, OutputState &output) const {
    if (input.valid()) {
        const auto *source_type = type_cast<TimeSeriesListType>(&input.runtime_type().type());
        if (source_type == nullptr || source_type->item_count() != item_count(output.data())) {
            throw std::invalid_argument{"time series list copy requires a matching item count"};
        }
    }

    auto source = In<TSL<TS_T>>{input};
    auto target = output_factory::make<Out<TSL<TS_T>>>(output);
    target.copy(source);
}

Node free_list_node(const free_fixed_time_series_list_storage &storage) noexcept {
    return Node::from_output(*storage.node, const_cast<free_fixed_time_series_list_storage *>(&storage));
}

bool free_list_valid(const free_fixed_time_series_list_storage &storage) noexcept {
    if (storage.node == nullptr) {
        return false;
    }

    const auto node = free_list_node(storage);
    if (node.input_count() == 0) {
        return true;
    }

    for (auto index = std::size_t{}; index < node.input_count(); ++index) {
        if (node.input_last_updated(index).valid()) {
            return true;
        }
    }
    return false;
}

FreeFixedTimeSeriesListRuntimeType::FreeFixedTimeSeriesListRuntimeType(const TimeSeriesListType &type)
    : TimeSeriesRuntimeType{type,
                            sizeof(free_fixed_time_series_list_storage),
                            alignof(free_fixed_time_series_list_storage),
                            type.item_count() > util::index<>::inline_capacity,
                            false,
                            true},
      item_runtime_type_{&resolve_time_series_runtime_type(type.item_type())} {}

bool FreeFixedTimeSeriesListRuntimeType::collection_valid(const void *value) const noexcept {
    return free_list_valid(*static_cast<const free_fixed_time_series_list_storage *>(value));
}

std::size_t FreeFixedTimeSeriesListRuntimeType::item_count(const void *) const {
    return static_cast<const TimeSeriesListType &>(type()).item_count();
}

TimeSeriesRuntimeType::ConstItem FreeFixedTimeSeriesListRuntimeType::item(const void *value, item_id_t id) const {
    if (id >= item_count(value)) {
        throw std::out_of_range{"time series list item index is out of range"};
    }

    const auto &storage = *static_cast<const free_fixed_time_series_list_storage *>(value);
    const auto node = free_list_node(storage);
    if (storage.node->parameters()[id].mode() == ParameterBindingMode::reference) {
        if (const auto *sample = node.reference_input_sample(id); sample != nullptr && !sample->empty()) {
            return sample->input();
        }
        const auto *reference_input = node.reference_input(id);
        if (reference_input->reference()) {
            const auto target = ResolvedTimeSeries::resolve(reference_input->reference());
            return {*target.runtime_type, target.last_updated, target.storage};
        }
    }

    const auto input = node.time_series_input(id);
    return {input.runtime_type(), node.input_last_updated(id), input.data()};
}

void FreeFixedTimeSeriesListRuntimeType::for_each_item_id(const void *value, void *context,
                                                         ItemIdFunction function) const {
    for (auto id = item_id_t{}; id < item_count(value); ++id) {
        function(context, id);
    }
}

bool FreeFixedTimeSeriesListRuntimeType::item_updated(const TimeSeriesState &last_updated, const void *value,
                                                      item_id_t id) const noexcept {
    const auto &storage = *static_cast<const free_fixed_time_series_list_storage *>(value);
    return last_updated.valid() && storage.change_time == last_updated.time() && storage.updated.contains(id);
}

void FreeFixedTimeSeriesListRuntimeType::for_each_updated_item(const TimeSeriesState &last_updated,
                                                               const void *value, void *context,
                                                               ItemIdFunction function) const {
    const auto &storage = *static_cast<const free_fixed_time_series_list_storage *>(value);
    if (!last_updated.valid() || storage.change_time != last_updated.time()) {
        return;
    }
    for (const auto index : storage.updated) {
        function(context, index);
    }
}

void FreeFixedTimeSeriesListRuntimeType::for_each_modified_item(
    const TimeSeriesState &last_updated, const void *value, EvaluationTime evaluation_time, void *context,
    ModifiedItemFunction function) const {
    const auto &storage = *static_cast<const free_fixed_time_series_list_storage *>(value);
    if (storage.node == nullptr) {
        return;
    }

    const auto node = free_list_node(storage);
    if (!last_updated.valid()) {
        for (auto index = std::size_t{}; index < node.input_count(); ++index) {
            const auto input = node.time_series_input(index);
            function(context, {static_cast<item_id_t>(index), &input.runtime_type(), &last_updated, input.data()});
        }
        return;
    }
    if (storage.change_time != evaluation_time) {
        return;
    }
    for (const auto index : storage.updated) {
        const auto item = this->item(value, static_cast<item_id_t>(index));
        function(context, {static_cast<item_id_t>(index), &item.runtime_type, &item.last_updated, item.value});
    }
}

void FreeFixedTimeSeriesListRuntimeType::construct_initial_value(void *destination) const noexcept {
    std::construct_at(static_cast<free_fixed_time_series_list_storage *>(destination));
}

void FreeFixedTimeSeriesListRuntimeType::destroy_value(void *value, allocator &memory) const noexcept {
    auto *storage = static_cast<free_fixed_time_series_list_storage *>(value);
    storage->updated.release(memory);
    std::destroy_at(storage);
}

const TimeSeriesRuntimeType &free_fixed_time_series_list_runtime_type(const TimeSeriesListType &type) {
    static auto runtime_types =
        util::static_storage<std::vector<std::unique_ptr<FreeFixedTimeSeriesListRuntimeType>>>{};

    auto &cache = runtime_types.get();
    const auto existing = std::ranges::find_if(
        cache, [&](const auto &candidate) { return &candidate->type() == &type; });
    if (existing != cache.end()) {
        return **existing;
    }

    cache.push_back(std::make_unique<FreeFixedTimeSeriesListRuntimeType>(type));
    return *cache.back();
}

const TimeSeriesRuntimeType &
fixed_time_series_list_runtime_type(const TimeSeriesListType &type, const TimeSeriesRuntimeType &item) {
    struct Entry {
        const TimeSeriesListType *type;
        const TimeSeriesRuntimeType *item;
        std::unique_ptr<FixedTimeSeriesListRuntimeType> runtime_type;
    };

    static auto entries = util::static_storage<std::vector<Entry>>{};

    auto &cache = entries.get();
    const auto found =
        std::ranges::find_if(cache, [&](const auto &entry) { return entry.type == &type && entry.item == &item; });
    if (found != cache.end()) {
        return *found->runtime_type;
    }

    auto runtime_type = std::make_unique<FixedTimeSeriesListRuntimeType>(type, item);
    auto &result = *runtime_type;
    cache.push_back({&type, &item, std::move(runtime_type)});
    return result;
}

} // namespace hg::details
