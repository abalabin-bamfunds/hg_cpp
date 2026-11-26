#include <hg/time_series/tsd/tsd_runtime_type.hpp>
#include <hg/runtime_type_registry.hpp>
#include <hg/time_series/tsd/tsd_input.hpp>
#include <hg/time_series/tsd/tsd_output.hpp>
#include <hg/time_series/tsl/tsl_runtime_type.hpp>
#include <hg/type/time_series_list_type.hpp>
#include "../tsl/tsl_reference_representation.hpp"
#include "../tsl/tsl_reference_sample.hpp"

#include <memory>
#include <exception>
#include <stdexcept>

namespace hg::details {

namespace {

class DictionaryValuesRuntimeType final : public SparseTimeSeriesListRuntimeType {
  public:
    DictionaryValuesRuntimeType(const TimeSeriesListType &type, const TimeSeriesDictionaryRuntimeType &dictionary)
        : SparseTimeSeriesListRuntimeType{type, 0, 1, false, false, false}, dictionary_{&dictionary},
          item_{&dictionary.item_runtime_type()} {}

    const TimeSeriesRuntimeType &item_runtime_type(item_id_t) const override {
        return *item_;
    }

    std::size_t item_count(const void *value) const override {
        return value == nullptr ? 0 : dictionary_->item_count(value);
    }

    ConstItem item(const TimeSeriesState &last_updated, const void *value, item_id_t id) const override {
        if (id > max_dictionary_item_id || value == nullptr) {
            return {*item_, initial_time_series_state, nullptr};
        }
        return dictionary_->item(last_updated, value, id);
    }

    MutableItem item(void *, item_id_t) const override {
        throw std::logic_error{"time series dictionary values are read-only"};
    }

    void for_each_item_id(const void *value, void *context, ItemIdFunction function) const override {
        if (value != nullptr) {
            dictionary_->for_each_item_id(value, context, function);
        }
    }

    bool item_updated(const TimeSeriesState &last_updated, const void *value, item_id_t id) const override {
        return id <= max_dictionary_item_id && value != nullptr &&
               dictionary_->item_updated(last_updated, value, id);
    }

    void for_each_updated_item(const TimeSeriesState &last_updated, const void *value, void *context,
                               ItemIdFunction function) const override {
        if (value == nullptr) {
            return;
        }
        struct Callback {
            void *context;
            ItemIdFunction function;
        } callback{context, function};
        dictionary_->for_each_updated_item(last_updated, value, &callback, [](void *value, item_id_t id) {
            auto &callback = *static_cast<Callback *>(value);
            if (id != key_set_item_id && id != values_item_id) {
                callback.function(callback.context, id);
            }
        });
    }

    bool all_valid(const TimeSeriesState &last_updated, const void *value) const noexcept override {
        return value != nullptr && dictionary_->all_valid(last_updated, value);
    }

    bool collection_valid(const void *value) const noexcept override {
        return value != nullptr && dictionary_->collection_valid(value);
    }

    void for_each_modified_item(const TimeSeriesState &last_updated, const void *value,
                                EvaluationTime evaluation_time, void *context,
                                ModifiedItemFunction function) const override {
        if (value == nullptr) {
            return;
        }
        struct Callback {
            void *context;
            ModifiedItemFunction function;
        } callback{context, function};
        dictionary_->for_each_modified_item(last_updated, value, evaluation_time, &callback,
                                             [](void *value, ModifiedItem item) {
            auto &callback = *static_cast<Callback *>(value);
            if (item.id != key_set_item_id && item.id != values_item_id) {
                callback.function(callback.context, item);
            }
        });
    }

    void invalidate_output(const OutputState &) const override {
        throw std::logic_error{"time series dictionary values are read-only"};
    }

    void copy_tick(const TimeSeriesInputData &, OutputState &) const override {
        throw std::logic_error{"time series dictionary values are read-only"};
    }

    void copy(const TimeSeriesInputData &, OutputState &) const override {
        throw std::logic_error{"time series dictionary values are read-only"};
    }

    void construct_initial_value(void *) const noexcept override { std::terminate(); }
    void destroy_value(void *, allocator &) const noexcept override { std::terminate(); }

    bool contains_item_id(const void *value, item_id_t id) const noexcept override {
        return id <= max_dictionary_item_id && value != nullptr && dictionary_->key_live(value, id);
    }

    bool item_in_range(const TimeSeriesState &last_updated, const void *value, ItemRange range,
                       item_id_t id) const override {
        if (id > max_dictionary_item_id || value == nullptr) {
            return false;
        }
        return dictionary_->next_item_id(last_updated, value, range, id) == id;
    }

    item_id_t next_item_id(const TimeSeriesState &last_updated, const void *value, ItemRange range,
                           item_id_t start) const override {
        if (value == nullptr || start > max_dictionary_item_id) {
            return util::occupancy_index::npos;
        }
        const auto id = dictionary_->next_item_id(last_updated, value, range, start);
        return id <= max_dictionary_item_id ? id : util::occupancy_index::npos;
    }

    ReferenceSampleFactory reference_sample_factory() const noexcept override {
        return &create_sampled_sparse_time_series_list;
    }

    const ReferenceRepresentationFactory *reference_representation_factory() const noexcept override {
        return sparse_tsl_reference_representation_factory();
    }

  private:
    const TimeSeriesDictionaryRuntimeType *dictionary_;
    const TimeSeriesRuntimeType *item_;
};

} // namespace

TimeSeriesDictionaryRuntimeType::TimeSeriesDictionaryRuntimeType(const TimeSeriesDictionaryType &type,
                                                                 const ScalarRuntimeType &key,
                                                                 const TimeSeriesRuntimeType &item)
    : TimeSeriesDictionaryRuntimeType{type, key, item, sizeof(time_series_dict_storage),
                                      alignof(time_series_dict_storage), true,
                                      key.requires_finalization() || item.requires_finalization(), true} {}

TimeSeriesDictionaryRuntimeType::TimeSeriesDictionaryRuntimeType(
    const TimeSeriesDictionaryType &type, const ScalarRuntimeType &key, const TimeSeriesRuntimeType &item,
    std::size_t value_size, std::size_t value_alignment, bool uses_variable_memory, bool requires_finalization,
    bool supports_byte_copy_initialization)
    : TimeSeriesRuntimeType{type, value_size, value_alignment, uses_variable_memory, requires_finalization,
                            supports_byte_copy_initialization},
      key_{&key},
      keys_{&time_series_set_runtime_type(static_cast<const TimeSeriesSetType &>(type.key_set_type()), key)},
      item_{&item}, key_layout_{key.size(), key.alignment()}, item_layout_{contained_time_series_layout(item)},
      item_value_offset_{contained_time_series_value_offset(item)} {
    values_runtime_type_ = std::make_unique<DictionaryValuesRuntimeType>(type.values_type(), *this);
}

TimeSeriesDictionaryRuntimeType::~TimeSeriesDictionaryRuntimeType() = default;

TimeSeriesRuntimeType::ConstItem TimeSeriesDictionaryRuntimeType::values_item(
    const TimeSeriesState &last_updated, const void *value) const {
    return {values_runtime_type(), last_updated, value};
}

TimeSeriesRuntimeType::ItemLayout TimeSeriesDictionaryRuntimeType::values_item_layout() const {
    return {values_runtime_type(), ItemLayout::parent_last_updated, 0};
}

void TimeSeriesDictionaryRuntimeType::invalidate_output(const OutputState &output) const {
    if (!output.valid()) {
        return;
    }

    auto memory = current_scalar_allocator();
    auto &storage = *static_cast<time_series_dict_storage *>(output.mutable_data());
    const auto evaluation_time = output.evaluation_time();
    clear(storage, evaluation_time, memory);
    storage.key_storage().last_updated.invalidate(evaluation_time);
    output.invalidate_value();
}

bool TimeSeriesDictionaryRuntimeType::all_valid(const TimeSeriesInputData &input) const noexcept {
    return input.valid_items() ? input.valid() : all_valid(input.last_updated_ref(), input.data());
}

bool TimeSeriesDictionaryRuntimeType::all_valid(const TimeSeriesInputData &input,
                                                const TimeSeriesType &declared_type) const noexcept {
    return input.valid_items() ? input.valid() : all_valid(input.last_updated_ref(), input.data(), declared_type);
}

void TimeSeriesDictionaryRuntimeType::copy_tick(const TimeSeriesInputData &input,
                                                OutputState &output) const {
    if (input.valid() && type_cast<TimeSeriesDictionaryType>(&input.runtime_type().type()) == nullptr) {
        throw std::invalid_argument{"time series dictionary copy requires a dictionary input"};
    }

    auto source = In<TSD<SCALAR, TS_T>>{input};
    auto target = output_factory::make<Out<TSD<SCALAR, TS_T>>>(output);
    target.copy_tick(source);
}

void TimeSeriesDictionaryRuntimeType::copy(const TimeSeriesInputData &input, OutputState &output) const {
    if (input.valid() && type_cast<TimeSeriesDictionaryType>(&input.runtime_type().type()) == nullptr) {
        throw std::invalid_argument{"time series dictionary copy requires a dictionary input"};
    }

    auto source = In<TSD<SCALAR, TS_T>>{input};
    auto target = output_factory::make<Out<TSD<SCALAR, TS_T>>>(output);
    target.copy(source);
}

const TimeSeriesRuntimeType &
time_series_dictionary_runtime_type(const TimeSeriesDictionaryType &type, const ScalarRuntimeType &key,
                                    const TimeSeriesRuntimeType &item) {
    struct Key {
        const TimeSeriesDictionaryType *type;
        const ScalarRuntimeType *key;
        const TimeSeriesRuntimeType *item;
        bool operator==(const Key &) const = default;
    };
    struct Hash {
        std::size_t operator()(const Key &value) const noexcept {
            return std::hash<const TimeSeriesDictionaryType *>{}(value.type) ^
                   (std::hash<const ScalarRuntimeType *>{}(value.key) << 1) ^
                   (std::hash<const TimeSeriesRuntimeType *>{}(value.item) << 2);
        }
    };

    return RuntimeTypeRegistry::instance().get_or_create<TimeSeriesDictionaryRuntimeType, Key, Hash>(
        Key{&type, &key, &item}, [&] { return std::make_unique<TimeSeriesDictionaryRuntimeType>(type, key, item); });
}

} // namespace hg::details
