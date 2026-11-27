#pragma once

#include <hg/scalar/scalar.hpp>
#include <hg/time_series/cpp_runtime_type.hpp>
#include <hg/time_series/output_state.hpp>
#include <hg/time_series/time_series_runtime_type.hpp>
#include <hg/time_series/tsd/tsd_storage.hpp>
#include <hg/time_series/tsl/tsl_runtime_type.hpp>
#include <hg/time_series/tss/tss_runtime_type.hpp>
#include <hg/type/time_series_dict_type.hpp>
#include <hg/util/occupancy_index.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <stdexcept>
#include <utility>

namespace hg::details {

class TimeSeriesDictionaryRuntimeType;

// Identifies the dictionary storage that owns this key retention.
struct RetainedDictionaryKey {
    const TimeSeriesDictionaryRuntimeType *runtime_type{};
    void *value{};
    item_id_t id{util::occupancy_index::npos};
};

class TimeSeriesDictionaryRuntimeType : public TimeSeriesRuntimeType {
  public:
    using TimeSeriesRuntimeType::all_valid;

    using ItemRange = SparseTimeSeriesListRuntimeType::ItemRange;

    TimeSeriesDictionaryRuntimeType(const TimeSeriesDictionaryType &type, const ScalarRuntimeType &key,
                                    const TimeSeriesRuntimeType &item);
    ~TimeSeriesDictionaryRuntimeType() override;

  protected:
    TimeSeriesDictionaryRuntimeType(const TimeSeriesDictionaryType &type, const ScalarRuntimeType &key,
                                    const TimeSeriesRuntimeType &item, std::size_t value_size,
                                    std::size_t value_alignment, bool uses_variable_memory,
                                    bool requires_finalization, bool supports_byte_copy_initialization);

  public:
    const ScalarRuntimeType &key_runtime_type() const noexcept { return *key_; }
    const TimeSeriesRuntimeType &key_set_runtime_type() const noexcept { return *keys_; }
    const TimeSeriesRuntimeType &item_runtime_type() const noexcept { return *item_; }
    const SparseTimeSeriesListRuntimeType &values_runtime_type() const noexcept { return *values_runtime_type_; }
    ConstItem values_item(const TimeSeriesState &last_updated, const void *value) const;
    ItemLayout values_item_layout() const;
    ReferenceSampleFactory reference_sample_factory() const noexcept override;

    // Engine operations for storage owned by this native dictionary output.
    time_series_set_storage::InsertResult insert_item(const OutputState &output, const ScalarData &key,
                                                       allocator &memory) const {
        auto &storage = *static_cast<time_series_dict_storage *>(output.mutable_data());
        const auto evaluation_time = output.evaluation_time();
        reset_change_tracking(storage, evaluation_time, memory);
        return insert_item_prepared(output, storage, key, evaluation_time, memory);
    }

    time_series_set_storage::EraseResult erase_item(const OutputState &output, const ScalarData &key,
                                                    allocator &memory) const {
        auto &storage = *static_cast<time_series_dict_storage *>(output.mutable_data());
        const auto evaluation_time = output.evaluation_time();
        reset_change_tracking(storage, evaluation_time, memory);
        return erase_item_prepared(output, storage, key, memory);
    }

    void clear(time_series_dict_storage &storage, EvaluationTime evaluation_time, allocator &memory) const {
        reset_change_tracking(storage, evaluation_time, memory);
        storage.clear(*key_, key_layout_, *item_, item_layout_, item_value_offset_, memory);
    }

    template <typename Entries, typename ConvertKey, typename IsRemove, typename ApplyValue>
    void apply_entries(const OutputState &output, Entries &&entries, allocator &memory, ConvertKey &&convert_key,
                       IsRemove &&is_remove, ApplyValue &&apply_value) const {
        auto &storage = *static_cast<time_series_dict_storage *>(output.mutable_data());
        const auto evaluation_time = output.evaluation_time();
        reset_change_tracking(storage, evaluation_time, memory);

        for (auto &&entry : entries) {
            auto key = std::invoke(convert_key, entry);
            const auto remove = std::invoke(is_remove, entry);
            const auto &key_data = scalar_data(key);
            if (remove) {
                (void)erase_item_prepared(output, storage, key_data, memory);
                continue;
            }

            const auto result = insert_item_prepared(output, storage, key_data, evaluation_time, memory);
            const auto item = native_item(storage, result.position);
            output.with_item_output(item.runtime_type, result.position, item.last_updated, item.value,
                                    [&](OutputState &item_output) {
                std::invoke(apply_value, entry, item_output);
            });
        }
    }

    virtual RetainedDictionaryKey retain_key(void *value, const ScalarData &key, allocator &memory) const {
        auto &keys = static_cast<time_series_dict_storage *>(value)->key_storage().value;
        return {this, value, keys.retain(key, *key_, key_layout_, memory)};
    }

    virtual void release_key(void *value, item_id_t id, allocator &memory) const noexcept {
        auto &keys = static_cast<time_series_dict_storage *>(value)->key_storage().value;
        keys.release_retention(id, *key_, key_layout_, memory);
    }

    virtual item_id_t find_key(const void *value, const ScalarData &key) const {
        const auto &keys = static_cast<const time_series_dict_storage *>(value)->key_storage().value;
        return keys.find_position(key, *key_, key_layout_);
    }

    virtual bool key_live(const void *value, item_id_t id) const noexcept {
        const auto &keys = static_cast<const time_series_dict_storage *>(value)->key_storage().value;
        return keys.live().contains(id);
    }

    virtual item_id_t find_item(const void *value, const ScalarData &key) const {
        const auto id = find_key(value, key);
        return id != util::occupancy_index::npos && key_live(value, id) ? id : util::occupancy_index::npos;
    }

    virtual item_id_t find_added(const TimeSeriesState &last_updated, const void *value, const ScalarData &key) const {
        return find_changed(last_updated, value, key, ItemRange::added);
    }

    virtual item_id_t find_removed(const TimeSeriesState &last_updated, const void *value,
                                   const ScalarData &key) const {
        return find_changed(last_updated, value, key, ItemRange::removed);
    }

    virtual item_id_t find_updated(const TimeSeriesState &last_updated, const void *value,
                                   const ScalarData &key) const {
        return find_changed(last_updated, value, key, ItemRange::updated);
    }

    virtual item_id_t find_modified(const TimeSeriesState &last_updated, const void *value,
                                    const ScalarData &key) const {
        return find_changed(last_updated, value, key, ItemRange::modified);
    }

    virtual const void *key(const void *value, item_id_t id) const noexcept {
        return static_cast<const time_series_dict_storage *>(value)->key_storage().value.key(id, key_layout_);
    }

    // The returned runtime type describes the key bytes. For sampled dictionaries, it may differ from
    // key_runtime_type().
    virtual ScalarData key_data(const void *value, item_id_t id) const noexcept {
        return {key_runtime_type(), key(value, id)};
    }

    virtual void for_each_added(const TimeSeriesState &last_updated, const void *value, void *context,
                                ItemIdFunction function) const {
        const auto &storage = *static_cast<const time_series_dict_storage *>(value);
        if (!last_updated.valid() || storage.change_time() != last_updated.time()) {
            return;
        }
        for (const auto id : storage.key_storage().value.added()) {
            function(context, id);
        }
    }

    virtual void for_each_removed(const TimeSeriesState &last_updated, const void *value, void *context,
                                  ItemIdFunction function) const {
        const auto &storage = *static_cast<const time_series_dict_storage *>(value);
        if (storage.change_time() != last_updated.time()) {
            return;
        }
        for (const auto id : storage.key_storage().value.removed()) {
            function(context, id);
        }
    }

    virtual void for_each_removed_physical_id(const TimeSeriesState &last_updated, const void *value, void *context,
                                              ItemIdFunction function) const {
        for_each_removed(last_updated, value, context, function);
    }

    virtual void for_each_updated(const TimeSeriesState &last_updated, const void *value, void *context,
                                  ItemIdFunction function) const {
        const auto &storage = *static_cast<const time_series_dict_storage *>(value);
        if (!last_updated.valid() || storage.change_time() != last_updated.time()) {
            return;
        }
        const auto &keys = storage.key_storage().value;
        for (const auto id : storage.modified()) {
            if (!keys.added().contains(id)) {
                function(context, id);
            }
        }
    }

    virtual void for_each_modified(const TimeSeriesState &last_updated, const void *value, void *context,
                                   ItemIdFunction function) const {
        const auto &storage = *static_cast<const time_series_dict_storage *>(value);
        if (!last_updated.valid() || storage.change_time() != last_updated.time()) {
            return;
        }

        const auto &keys = storage.key_storage().value;
        const auto &added = keys.added();
        const auto &updated = storage.modified();
        const auto end = std::max(added.size(), updated.size());
        for (auto id = added.first_set_union(updated); id != end; id = added.first_set_union(updated, id + 1)) {
            function(context, id);
        }
    }

    // Returns the first item ID at or after start. A sampled removed item retains
    // its existing previous-item flag so that key() and item() select its source.
    virtual item_id_t next_item_id(const TimeSeriesState &last_updated, const void *value, ItemRange range,
                                   item_id_t start) const {
        if (value == nullptr) {
            return util::occupancy_index::npos;
        }

        const auto &storage = *static_cast<const time_series_dict_storage *>(value);
        const auto &keys = storage.key_storage().value;
        const auto next = [&](const util::index<> &ids) {
            const auto id = ids.first_set(start);
            return id == ids.size() ? util::occupancy_index::npos : id;
        };

        if (range == ItemRange::current) {
            return next(keys.live());
        }
        if ((!last_updated.valid() && range != ItemRange::removed) ||
            storage.change_time() != last_updated.time()) {
            return util::occupancy_index::npos;
        }
        if (range == ItemRange::added) {
            return next(keys.added());
        }
        if (range == ItemRange::removed) {
            return next(keys.removed());
        }
        if (range == ItemRange::updated) {
            auto id = next(storage.modified());
            while (id != util::occupancy_index::npos && keys.added().contains(id)) {
                const auto next_id = storage.modified().first_set(id + 1);
                id = next_id == storage.modified().size() ? util::occupancy_index::npos : next_id;
            }
            return id;
        }
        const auto &added = keys.added();
        const auto &updated = storage.modified();
        const auto id = added.first_set_union(updated, start);
        return id == std::max(added.size(), updated.size()) ? util::occupancy_index::npos : id;
    }

    virtual bool has_item_id_remapping(const void *) const { return false; }
    virtual void for_each_item_id_remapping(const void *, void *, ItemIdRemappingFunction) const {}

    virtual bool item_modified(const TimeSeriesState &last_updated, const void *value, item_id_t id) const {
        const auto &storage = *static_cast<const time_series_dict_storage *>(value);
        return last_updated.valid() && storage.change_time() == last_updated.time() &&
               (storage.modified().contains(id) || storage.key_storage().value.added().contains(id));
    }

    virtual bool item_was_valid(const TimeSeriesState &last_updated, const void *value, item_id_t id) const {
        const auto &item_state = item(last_updated, value, id).last_updated;
        if (item_state.time() == last_updated.time()) {
            if (item_state.became_valid()) {
                return false;
            }
            if (item_state.became_invalid()) {
                return true;
            }
        }
        return item_state.valid();
    }

    std::optional<ItemLayout> try_item_layout(item_id_t id) const override {
        if (id == values_item_id) {
            return values_item_layout();
        }
        if (id != key_set_item_id) {
            return std::nullopt;
        }
        return ItemLayout{*keys_, time_series_dict_storage::key_last_updated_offset(),
                          time_series_dict_storage::key_value_offset()};
    }

    std::size_t item_count(const void *value) const override {
        return static_cast<const time_series_dict_storage *>(value)->key_storage().value.size();
    }

    ConstItem item(const TimeSeriesState &last_updated, const void *value, item_id_t id) const override {
        if (id == values_item_id) {
            return values_item(last_updated, value);
        }
        const auto &storage = *static_cast<const time_series_dict_storage *>(value);
        if (id == key_set_item_id) {
            return {*keys_, storage.key_storage().last_updated, &storage.key_storage().value};
        }
        return {*item_, storage.item_last_updated(id, item_layout_),
                storage.item_value(id, item_layout_, item_value_offset_)};
    }

    MutableItem item(void *value, item_id_t id) const override {
        if (id == values_item_id) {
            throw std::out_of_range{"time series dictionary values are read-only"};
        }
        auto &storage = *static_cast<time_series_dict_storage *>(value);
        if (id == key_set_item_id) {
            return {*keys_, storage.key_storage().last_updated, &storage.key_storage().value};
        }
        return {*item_, storage.item_last_updated(id, item_layout_),
                storage.item_value(id, item_layout_, item_value_offset_)};
    }

    MutableItem native_item(time_series_dict_storage &storage, item_id_t id) const noexcept {
        return {*item_, storage.item_last_updated(id, item_layout_),
                storage.item_value(id, item_layout_, item_value_offset_)};
    }

    MutableItem prepare_item_output(const OutputState &output, item_id_t id, allocator &memory) const {
        auto &storage = *static_cast<time_series_dict_storage *>(output.mutable_data());
        reset_change_tracking(storage, output.evaluation_time(), memory);
        if (!key_live(&storage, id)) {
            throw std::out_of_range{"time series dictionary item id was not found"};
        }
        return native_item(storage, id);
    }

    void for_each_item_id(const void *value, void *context, ItemIdFunction function) const override {
        const auto &keys = static_cast<const time_series_dict_storage *>(value)->key_storage().value;
        for (const auto id : keys.live()) {
            function(context, id);
        }
    }

    bool all_valid(const TimeSeriesState &last_updated, const void *value) const noexcept override {
        if (!last_updated.valid() || value == nullptr) {
            return false;
        }

        auto id = next_item_id(last_updated, value, ItemRange::current, 0);
        while (id != util::occupancy_index::npos) {
            if (!item(last_updated, value, id).last_updated.valid()) {
                return false;
            }
            id = next_item_id(last_updated, value, ItemRange::current, id + 1);
        }

        return true;
    }

    bool all_valid(const TimeSeriesInputData &input) const noexcept override;
    bool all_valid(const TimeSeriesInputData &input, const TimeSeriesType &declared_type) const noexcept override;

    bool item_updated(const TimeSeriesState &last_updated, const void *value, item_id_t id) const override {
        const auto &storage = *static_cast<const time_series_dict_storage *>(value);
        if (!last_updated.valid() || storage.change_time() != last_updated.time()) {
            return false;
        }
        if (id == values_item_id) {
            return true;
        }
        if (id == key_set_item_id) {
            return storage.key_storage().last_updated.time() == last_updated.time();
        }
        const auto &keys = storage.key_storage().value;
        return keys.added().contains(id) || keys.removed().contains(id) || storage.modified().contains(id);
    }

    void for_each_updated_item(const TimeSeriesState &last_updated, const void *value, void *context,
                               ItemIdFunction function) const override {
        const auto &storage = *static_cast<const time_series_dict_storage *>(value);
        if (!last_updated.valid() || storage.change_time() != last_updated.time()) {
            return;
        }

        const auto &keys = storage.key_storage().value;
        function(context, values_item_id);
        if (storage.key_storage().last_updated.time() == last_updated.time()) {
            function(context, key_set_item_id);
        }
        for (const auto id : keys.added()) {
            function(context, id);
        }
        for (const auto id : storage.modified()) {
            if (!keys.added().contains(id)) {
                function(context, id);
            }
        }
        for (const auto id : keys.removed()) {
            function(context, id);
        }
    }

    [[nodiscard]] bool mark_item_modified(void *value, item_id_t id, EvaluationTime evaluation_time,
                                          bool, allocator &memory) const noexcept override {
        if (id == key_set_item_id) {
            return true;
        }
        return static_cast<time_series_dict_storage *>(value)->mark_item_modified(id, evaluation_time, memory);
    }

    bool collection_valid(const void *value) const noexcept override {
        return static_cast<const time_series_dict_storage *>(value)->key_storage().last_updated.valid();
    }

    void invalidate_output(const OutputState &output) const override;
    void copy_tick(const TimeSeriesInputData &input, OutputState &output) const override;
    void copy(const TimeSeriesInputData &input, OutputState &output) const override;

    void for_each_modified_item(const TimeSeriesState &last_updated, const void *value, EvaluationTime evaluation_time,
                                void *context, ModifiedItemFunction function) const override {
        const auto &storage = *static_cast<const time_series_dict_storage *>(value);
        const auto &keys = storage.key_storage().value;
        const auto publish_item = [&](std::uint32_t position, const TimeSeriesState &item_last_updated) {
            function(context, {position, item_, &item_last_updated,
                               storage.item_value(position, item_layout_, item_value_offset_)});
        };

        if (!last_updated.valid()) {
            function(context, {key_set_item_id, keys_, &last_updated, &storage.key_storage().value});
            function(context, {values_item_id, &values_runtime_type(), &last_updated, value});
            for (const auto position : keys.live()) {
                publish_item(position, last_updated);
            }
            for (const auto position : keys.removed()) {
                publish_item(position, last_updated);
            }
            return;
        }
        if (storage.change_time() != evaluation_time) {
            return;
        }

        function(context, {values_item_id, &values_runtime_type(), &last_updated, value});

        if (storage.key_storage().last_updated.time() == evaluation_time) {
            function(context,
                     {key_set_item_id, keys_, &storage.key_storage().last_updated, &storage.key_storage().value});
        }
        for (const auto position : keys.added()) {
            publish_item(position, storage.item_last_updated(position, item_layout_));
        }
        for (const auto position : storage.modified()) {
            if (!keys.added().contains(position)) {
                publish_item(position, storage.item_last_updated(position, item_layout_));
            }
        }
        for (const auto position : keys.removed()) {
            publish_item(position, initial_time_series_state);
        }
    }

    void construct_initial_value(void *destination) const noexcept override {
        std::construct_at(static_cast<time_series_dict_storage *>(destination));
    }

    void destroy_value(void *value, allocator &memory) const noexcept override {
        auto *storage = static_cast<time_series_dict_storage *>(value);
        storage->release(*key_, key_layout_, *item_, item_layout_, item_value_offset_, memory);
        std::destroy_at(storage);
    }

    const ReferenceRepresentationFactory *reference_representation_factory() const noexcept override;

    virtual bool item_in_range(const TimeSeriesState &last_updated, const void *value, ItemRange range,
                               item_id_t id) const {
        const auto &storage = *static_cast<const time_series_dict_storage *>(value);
        if ((!last_updated.valid() && range != ItemRange::removed) ||
            storage.change_time() != last_updated.time()) {
            return false;
        }

        const auto &keys = storage.key_storage().value;
        if (range == ItemRange::added) {
            return keys.added().contains(id);
        }
        if (range == ItemRange::removed) {
            return keys.removed().contains(id);
        }
        if (range == ItemRange::updated) {
            return storage.modified().contains(id) && !keys.added().contains(id);
        }
        return storage.modified().contains(id) || keys.added().contains(id);
    }

  private:
    time_series_set_storage::InsertResult insert_item_prepared(const OutputState &output,
                                                                time_series_dict_storage &storage,
                                                                const ScalarData &key, EvaluationTime evaluation_time,
                                                                allocator &memory) const {
        const auto result = storage.item(key, *key_, key_layout_, *item_, item_layout_, item_value_offset_, memory);
        if (result.change == time_series_set_change::added) {
            output.publish_item(key_set_item_id, storage.key_storage().last_updated);
        } else if (result.change == time_series_set_change::restored) {
            storage.mark_item_resurrected(result.position, evaluation_time, memory);
            output.publish();
        }
        return result;
    }

    time_series_set_storage::EraseResult erase_item_prepared(const OutputState &output,
                                                              time_series_dict_storage &storage,
                                                              const ScalarData &key, allocator &memory) const {
        const auto result = storage.erase(key, *key_, key_layout_, *item_, item_layout_, item_value_offset_, memory);
        if (result.change == time_series_set_change::removed) {
            output.publish_item(key_set_item_id, storage.key_storage().last_updated);
        }
        return result;
    }

    void reset_change_tracking(time_series_dict_storage &storage, EvaluationTime evaluation_time,
                               allocator &memory) const {
        if (storage.change_time() == evaluation_time) {
            return;
        }
        storage.reset_change_tracking(evaluation_time, *key_, key_layout_, *item_, item_layout_, item_value_offset_,
                                      memory);
    }

    item_id_t find_changed(const TimeSeriesState &last_updated, const void *value, const ScalarData &key,
                           ItemRange range) const {
        if (value == nullptr) {
            return util::occupancy_index::npos;
        }

        const auto id = find_key(value, key);
        return id != util::occupancy_index::npos && item_in_range(last_updated, value, range, id)
                   ? id
                   : util::occupancy_index::npos;
    }

    const ScalarRuntimeType *key_;
    const TimeSeriesRuntimeType *keys_;
    const TimeSeriesRuntimeType *item_;
    util::runtime_item_layout key_layout_;
    util::runtime_item_layout item_layout_;
    std::size_t item_value_offset_;
    std::unique_ptr<SparseTimeSeriesListRuntimeType> values_runtime_type_;
};

const TimeSeriesRuntimeType &time_series_dictionary_runtime_type(const TimeSeriesDictionaryType &type,
                                                                 const ScalarRuntimeType &key,
                                                                 const TimeSeriesRuntimeType &item);

template <typename K, typename Item, auto... Properties> struct CppTimeSeriesRuntimeType<TSD<K, Item, Properties...>> {
    static const TimeSeriesRuntimeType &get(const TimeSeriesType &type) {
        const auto &dictionary = static_cast<const TimeSeriesDictionaryType &>(type);
        return time_series_dictionary_runtime_type(dictionary, cpp_scalar_runtime_type<K>(),
                                                   ::hg::cpp_time_series_runtime_type<Item>(dictionary.value_type()));
    }
};

} // namespace hg::details
