#include <hg/frame/frame.hpp>
#include <hg/runtime_type_registry.hpp>
#include <hg/util/static_storage.hpp>
#include <hg/frame/tsc.hpp>
#include <hg/time_series/ref/ref_input.hpp>
#include <hg/time_series/tsd/tsd_runtime_type.hpp>
#include <hg/frame/literal.hpp>
#include <hg/type/type_registry.hpp>
#include "frame_runtime_type.hpp"
#include "tick_codec.hpp"

#include <algorithm>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <typeindex>
#include <unordered_map>
#include <variant>

namespace hg::frame {
namespace {

const ScalarRuntimeType &default_frame_scalar_runtime_type(const ScalarType &type) {
    return frame_snapshot_runtime_type(static_cast<const FrameType &>(type));
}

const TimeSeriesRuntimeType &default_frame_series_runtime_type(const TimeSeriesType &type) {
    return details::canonical_frame_series_runtime_type(
        type, [](const TimeSeriesType &series_type) -> std::unique_ptr<TimeSeriesRuntimeType> {
            return std::make_unique<details::NativeFrameSeriesRuntimeType>(series_type);
        });
}

struct FrameSeriesKey {
    const SchemaType *schema;
    std::variant<TimeSeriesGuarantee, const GuaranteeVariable *> guarantee;

    bool operator==(const FrameSeriesKey &) const noexcept = default;
};

struct FrameSeriesKeyHash {
    std::size_t operator()(const FrameSeriesKey &key) const noexcept {
        auto result = std::hash<const SchemaType *>{}(key.schema);
        const auto guarantee_hash = std::visit(
            [](const auto &value) -> std::size_t {
                using Value = std::remove_cvref_t<decltype(value)>;
                if constexpr (std::same_as<Value, TimeSeriesGuarantee>)
                    return std::hash<std::underlying_type_t<TimeSeriesGuarantee>>{}(std::to_underlying(value));
                else
                    return std::hash<const GuaranteeVariable *>{}(value);
            },
            key.guarantee);
        return result ^ (guarantee_hash + 0x9e3779b9 + (result << 6) + (result >> 2));
    }
};

FrameSeriesKey frame_series_key(const SchemaType &schema, const GuaranteeParameter &guarantee) {
    if (const auto value = guarantee.value()) {
        if (*value != TimeSeriesGuarantee::ordinary)
            throw std::invalid_argument{"TSF requires ordinary"};
        return {std::addressof(schema), *value};
    }
    if (const auto *variable = guarantee.variable())
        return {std::addressof(schema), variable};
    throw std::invalid_argument{"a frame time series requires a guarantee"};
}

constexpr auto frame_key_metadata_name = std::string_view{"hg.frame.key"};

std::vector<std::size_t> frame_key_fields(const hg::Schema &schema) {
    const auto *metadata = schema.metadata().find(frame_key_metadata_name);
    if (metadata == nullptr)
        return {};
    if (std::addressof(metadata->type()) != std::addressof(cpp_scalar_type<hg::List<hg::string>>()))
        throw std::invalid_argument{"frame key metadata must be a List<string>"};

    const auto names = hg::Scalar<hg::List<hg::string>>::from(metadata->runtime_type(), metadata->data());
    if (names.empty())
        throw std::invalid_argument{"frame key metadata must name at least one column"};

    auto result = std::vector<std::size_t>{};
    result.reserve(names.size());
    for (auto index = std::size_t{}; index != names.size(); ++index) {
        const auto name = names[index].value();
        if (name.empty())
            throw std::invalid_argument{"frame key metadata contains an empty column name"};
        const auto *field = schema.find(util::symbol{name});
        if (field == nullptr)
            throw std::invalid_argument{"frame key metadata names a missing column"};
        if (field->type->is_resolved() && field->type != std::addressof(cpp_scalar_type<hg::i64>()) &&
            field->type != std::addressof(cpp_scalar_type<hg::date_t>()) &&
            field->type != std::addressof(cpp_scalar_type<hg::date_time_t>()) &&
            field->type != std::addressof(cpp_scalar_type<string>()) &&
            field->type != std::addressof(cpp_scalar_type<symbol>()))
            throw std::invalid_argument{"frame key columns must have i64, date_t, date_time_t, string, or symbol cell types"};

        const auto field_index = static_cast<std::size_t>(field - schema.fields().data());
        if (std::ranges::find(result, field_index) != result.end())
            throw std::invalid_argument{"frame key metadata names a column more than once"};
        result.push_back(field_index);
    }
    return result;
}

struct FrameRuntimeCache {
    std::mutex layout_mutex;
    std::unordered_map<const SchemaType *, std::unique_ptr<details::NativeFrameLayout>> layouts;
};

FrameRuntimeCache &frame_runtime_cache() {
    static util::static_storage<FrameRuntimeCache> cache;
    return cache.get();
}

void validate_frame_schema(const SchemaType &schema) {
    const auto *concrete = dynamic_cast<const Schema *>(std::addressof(schema));
    if (concrete == nullptr)
        return;
    for (auto current = concrete; current != nullptr; current = current->base()) {
        static_cast<void>(frame_key_fields(*current));
        if (current->base() == nullptr)
            continue;

        const auto *base_key = current->base()->metadata().find(frame_key_metadata_name);
        const auto *direct_key = current->direct_metadata().find(frame_key_metadata_name);
        if (base_key != nullptr && direct_key != nullptr && !base_key->equals(*direct_key))
            throw std::invalid_argument{"a derived frame schema cannot change its inherited key"};
    }
    for (const auto &field : concrete->fields()) {
        if (field.optional)
            throw std::invalid_argument{"frame schema columns must be present"};
        if (type_cast<ScalarType>(field.type) == nullptr)
            throw std::invalid_argument{"frame schema fields must have scalar types"};
    }
}

bool frame_schema_matches(const SchemaType &parameter, const SchemaType &argument, TypeMap &type_map) {
    auto trial = type_map.overlay();
    const auto *parameter_schema = dynamic_cast<const Schema *>(std::addressof(parameter));
    const auto *argument_schema = dynamic_cast<const Schema *>(std::addressof(argument));
    if (parameter_schema != nullptr && argument_schema != nullptr) {
        const auto *parameter_key = parameter_schema->metadata().find(frame_key_metadata_name);
        const auto *argument_key = argument_schema->metadata().find(frame_key_metadata_name);
        if (parameter_key != nullptr && (argument_key == nullptr || !parameter_key->equals(*argument_key)))
            return false;

        if (parameter_schema->named() && argument_schema->named() &&
            !argument_schema->derives_from(*parameter_schema) && !parameter_schema->match(*argument_schema, trial))
            return false;

        for (const auto &field : parameter_schema->fields()) {
            const auto *argument_field = argument_schema->find(field.name);
            if (argument_field == nullptr)
                return false;
            const auto &parameter_series = details::frame_field_series_type(
                static_cast<const ScalarType &>(*field.type), TimeSeriesGuarantee::ordinary);
            const auto &argument_series = details::frame_field_series_type(
                static_cast<const ScalarType &>(*argument_field->type), TimeSeriesGuarantee::ordinary);
            if (!parameter_series.match(argument_series, trial))
                return false;
        }
    } else if (!parameter.match(argument, trial)) {
        return false;
    }

    type_map.apply(std::move(trial));
    return true;
}

using FrameKeyCell = std::variant<std::monostate, i64, date_t, date_time_t, std::string_view, symbol>;

template <cell_type T> struct KeyColumnBatches {
    std::vector<typename ColumnView<T>::Batch> batches;
    std::vector<std::size_t> starts;
    std::size_t next_batch{};

    FrameKeyCell next_cell(std::size_t position) {
        while (position >= starts[next_batch] + batches[next_batch].size)
            ++next_batch;
        return cell(next_batch, position - starts[next_batch]);
    }

    FrameKeyCell cell_at(std::size_t position) const {
        const auto next = std::upper_bound(starts.begin(), starts.end(), position);
        const auto index = static_cast<std::size_t>(next - starts.begin() - 1);
        return cell(index, position - starts[index]);
    }

  private:
    FrameKeyCell cell(std::size_t batch_index, std::size_t offset) const {
        const auto &batch = batches[batch_index];
        return batch.is_valid(offset) ? FrameKeyCell{batch.value_at(offset)} : FrameKeyCell{std::monostate{}};
    }
};

using ErasedKeyColumnBatches = std::variant<KeyColumnBatches<i64>, KeyColumnBatches<date_t>,
                                            KeyColumnBatches<date_time_t>, KeyColumnBatches<string>,
                                            KeyColumnBatches<symbol>>;

template <cell_type T> KeyColumnBatches<T> key_column_batches(const FrameReadStorage &source, std::size_t index) {
    const auto binding = source.column(index);
    auto view = ColumnView<T>{};
    binding.bind_column_view(binding.payload, std::addressof(view));
    auto result = KeyColumnBatches<T>{};
    auto position = std::size_t{};
    view.batches([&](const ColumnView<T>::Batch &batch) {
        if (batch.size == 0)
            return;
        if (position > source.size || batch.size > source.size - position)
            throw std::invalid_argument{"frame key column batches exceed the frame row count"};
        result.starts.push_back(position);
        result.batches.push_back(batch);
        position += batch.size;
    });
    if (position != source.size)
        throw std::invalid_argument{"frame key column batches do not match the frame row count"};
    return result;
}

ErasedKeyColumnBatches key_column_batches(const FrameReadStorage &source, std::size_t index) {
    const auto binding = source.column(index);
    return visit_cell_type(*binding.cell_type, [&]<typename Cell>(std::type_identity<Cell>) -> ErasedKeyColumnBatches {
        if constexpr (std::same_as<Cell, i64> || std::same_as<Cell, date_t> ||
                      std::same_as<Cell, date_time_t> || std::same_as<Cell, string> ||
                      std::same_as<Cell, symbol>)
            return ErasedKeyColumnBatches{key_column_batches<Cell>(source, index)};
        else
            throw std::invalid_argument{"frame key has an unsupported cell type"};
    });
}

std::size_t frame_key_cell_hash(const FrameKeyCell &cell) {
    return std::visit(
        [](const auto &value) -> std::size_t {
            using Value = std::remove_cvref_t<decltype(value)>;
            if constexpr (std::same_as<Value, std::monostate>)
                return details::null_key_hash;
            else if constexpr (std::same_as<Value, std::string_view>)
                return scalar_storage_traits<string>::hash(value);
            else
                return scalar_storage_traits<Value>::hash(value);
        },
        cell);
}

std::size_t combine_frame_key_hash(std::size_t result, std::size_t value) noexcept {
    constexpr auto constant = std::size_t{0x9e3779b9};
    return result ^ (value + constant + (result << 6) + (result >> 2));
}

} // namespace

namespace details {
namespace {

template <cell_type Cell> NativeFrameFieldLayout make_native_frame_field_layout() {
    const auto &series_type = column_time_series_type<Cell>(TimeSeriesGuarantee::ordinary);
    auto result = NativeFrameFieldLayout{
        .cell_type = std::addressof(cpp_scalar_type<Cell>()),
        .column_runtime = std::addressof(column_view_time_series_runtime_type<Cell>(series_type)),
        .native_size = sizeof(NativeColumnData<Cell>),
        .native_alignment = alignof(NativeColumnData<Cell>),
        .child_state_size = sizeof(TimeSeriesState),
        .child_state_alignment = alignof(TimeSeriesState),
        .column_storage_size = sizeof(ColumnStorage<Cell>),
        .column_storage_alignment = alignof(ColumnStorage<Cell>),
        .add = [](void *field, NativeRows &rows, row_id_t id, const void *value, allocator memory) {
            static_cast<NativeColumnData<Cell> *>(field)->add(
                rows, id, *static_cast<const std::optional<cell_value_t<Cell>> *>(value), memory);
        },
        .add_batch = [](void *field, std::span<const row_id_t> slots, const void *batch,
                        allocator memory) {
            static_cast<NativeColumnData<Cell> *>(field)->add_batch(
                slots, *static_cast<const ColumnBatch<Cell> *>(batch), memory);
        },
        .set = [](void *field, NativeRows &rows, row_id_t id, const void *value, allocator memory) {
            static_cast<NativeColumnData<Cell> *>(field)->set(
                rows, id, *static_cast<const std::optional<cell_value_t<Cell>> *>(value), memory);
        },
        .erase = [](void *field, row_id_t slot, row_id_t id, allocator memory) {
            static_cast<NativeColumnData<Cell> *>(field)->erase_slot(slot, id, memory);
        },
        .prepare_relocation = [](void *field, row_id_t source, row_id_t destination, std::uint32_t count,
                                 allocator memory) {
            static_cast<NativeColumnData<Cell> *>(field)->prepare_relocation(source, destination, count, memory);
        },
        .relocate = [](void *field, row_id_t source, row_id_t destination, std::uint32_t count) noexcept {
            static_cast<NativeColumnData<Cell> *>(field)->relocate(source, destination, count);
        },
        .block_end = [](const void *storage, row_id_t slot) noexcept {
            return static_cast<const NativeColumnData<Cell> *>(storage)->block_containing_slot(slot).end;
        },
        .reset = [](void *field) { static_cast<NativeColumnData<Cell> *>(field)->reset_changes(); },
        .release = [](void *field, allocator memory) { static_cast<NativeColumnData<Cell> *>(field)->release(memory); },
        .modified = [](const void *field) noexcept -> const util::index<> * {
            return std::addressof(static_cast<const NativeColumnData<Cell> *>(field)->modified());
        },
        .bind_storage = [](void *destination, const void *field, const NativeRows &rows,
                           const RowIdentity &identity) noexcept {
            auto &column = *static_cast<ColumnStorage<Cell> *>(destination);
            column = ColumnStorage<Cell>{*static_cast<const NativeColumnData<Cell> *>(field), rows};
            column.row_identity = &identity;
        },
        .bind_identity = [](void *destination, const RowIdentity &identity) noexcept {
            static_cast<ColumnStorage<Cell> *>(destination)->row_identity = &identity;
        },
        .copy_column_storage = &copy_frame_column_storage<Cell>,
        .construct = [](void *field) noexcept { std::construct_at(static_cast<NativeColumnData<Cell> *>(field)); },
        .destroy = [](void *field) noexcept { std::destroy_at(static_cast<NativeColumnData<Cell> *>(field)); },
        .construct_storage = [](void *storage) noexcept {
            std::construct_at(static_cast<ColumnStorage<Cell> *>(storage));
        },
        .destroy_storage = [](void *storage) noexcept {
            std::destroy_at(static_cast<ColumnStorage<Cell> *>(storage));
        },
        .bind_column_view = &bind_frame_column_view<Cell>,
        .bind_column_series_view = &bind_frame_column_series_view<Cell>,
        .update_view_metadata = &update_frame_view_storage_metadata<Cell>,
        .invalidate_view_storage = &invalidate_frame_view_storage<Cell>,
        .set_slots = [](void *field, const NativeRowSlots &rows, const util::index<> &added, row_id_t id,
                        const void *value, allocator memory) {
            return static_cast<NativeColumnData<Cell> *>(field)->set(
                rows, added, id, *static_cast<const std::optional<cell_value_t<Cell>> *>(value), memory);
        },
        .set_batch_slots = [](void *field, const util::index<> &added,
                              std::span<const row_id_t> ids, std::span<const row_id_t> slots,
                              const void *batch, std::optional<std::span<const std::size_t>> positions,
                              std::size_t &completed, allocator memory) {
            return static_cast<NativeColumnData<Cell> *>(field)->set_batch(
                added, ids, slots, *static_cast<const ColumnBatch<Cell> *>(batch), positions, completed, memory);
        },
        .copy_reader_size = sizeof(typename FrameCopyReader<Cell>::Source),
        .copy_reader_alignment = alignof(typename FrameCopyReader<Cell>::Source),
        .initialize_copy_readers = [](void *readers, std::span<const FrameCopyRoute> sources,
                                      std::span<const FrameCopyOwner> owners) {
            using Source = typename FrameCopyReader<Cell>::Source;
            auto *bound_sources = static_cast<Source *>(readers);
            for (std::size_t index = 0; index != sources.size(); ++index) {
                const auto &route = sources[index];
                auto values = typename NativeColumnData<Cell>::const_accessor{};
                const auto *slots = static_cast<const row_id_t *>(nullptr);
                if (route.native != nullptr) {
                    values = static_cast<const NativeColumnData<Cell> *>(route.native)->accessor();
                    slots = owners[route.owner].slots.data();
                }
                std::construct_at(bound_sources + index, Source{std::move(values), slots});
            }
        },
        .add_copy_batch = [](void *field, std::span<const row_id_t> slots, const void *readers,
                             std::size_t source_count, allocator memory) {
            using Source = typename FrameCopyReader<Cell>::Source;
            const auto sources = std::span<const Source>{static_cast<const Source *>(readers), source_count};
            const auto reader = FrameCopyReader<Cell>{sources};
            static_cast<NativeColumnData<Cell> *>(field)->add_batch(slots, reader, memory);
        },
        .set_copy_batch = [](void *field, const util::index<> &added,
                             std::span<const row_id_t> ids, std::span<const row_id_t> slots,
                             const void *readers, std::size_t source_count,
                             std::optional<std::span<const std::size_t>> positions,
                             std::size_t &completed, allocator memory) {
            using Source = typename FrameCopyReader<Cell>::Source;
            const auto sources = std::span<const Source>{static_cast<const Source *>(readers), source_count};
            const auto reader = FrameCopyReader<Cell>{sources};
            return static_cast<NativeColumnData<Cell> *>(field)->set_batch(
                added, ids, slots, reader, positions, completed, memory);
        },
        .equal_copy_key_batch = [](const void *field, const NativeRows &rows,
                                   std::span<const row_id_t> ids, const void *readers, std::size_t source_count,
                                   std::optional<std::span<const std::size_t>> positions) {
            using Source = typename FrameCopyReader<Cell>::Source;
            const auto sources = std::span<const Source>{static_cast<const Source *>(readers), source_count};
            const auto reader = FrameCopyReader<Cell>{sources};
            const auto count = ids.size();
            const auto equal = [&](std::size_t position) {
                auto value = std::optional<cell_value_t<Cell>>{};
                if (reader.is_valid(position))
                    value = reader.value_at(position);
                return static_cast<const NativeColumnData<Cell> *>(field)->cell(rows, ids[position]) == value;
            };
            if (positions) {
                for (const auto position : *positions)
                    if (!equal(position))
                        return false;
                return true;
            }
            for (auto position = std::size_t{}; position != count; ++position)
                if (!equal(position))
                    return false;
            return true;
        },
        .bind_computed_storage = &bind_frame_computed_storage<Cell>,
        .read_binding = &frame_column_read_binding<Cell>,
        .copy_snapshot_column = &copy_frame_snapshot_column<Cell>,
        .release_snapshot_column = &release_frame_snapshot_column<Cell>,
        .release_snapshot_storage = &release_frame_snapshot_storage<Cell>,
        .install_snapshot_column = &install_frame_snapshot_column<Cell>,
    };

    if constexpr (std::same_as<Cell, i64> || std::same_as<Cell, date_t> ||
                  std::same_as<Cell, date_time_t> || std::same_as<Cell, string> ||
                  std::same_as<Cell, symbol>) {
        result.hash_key_value = [](const void *value) noexcept {
            const auto &cell = *static_cast<const std::optional<cell_value_t<Cell>> *>(value);
            return cell ? scalar_storage_traits<Cell>::hash(*cell) : null_key_hash;
        };
        result.hash_row_key = [](const void *field, const NativeRows &rows, row_id_t id) noexcept {
            const auto cell = static_cast<const NativeColumnData<Cell> *>(field)->cell(rows, id);
            return cell ? scalar_storage_traits<Cell>::hash(*cell) : null_key_hash;
        };
        result.equal_row_key = [](const void *field, const NativeRows &rows, row_id_t id,
                                  const void *value) noexcept {
            const auto cell = static_cast<const NativeColumnData<Cell> *>(field)->cell(rows, id);
            const auto &candidate = *static_cast<const std::optional<cell_value_t<Cell>> *>(value);
            return cell == candidate;
        };
        result.equal_rows = [](const void *field, const NativeRows &rows, row_id_t left, row_id_t right) {
            return static_cast<const NativeColumnData<Cell> *>(field)->equal_rows(rows, left, right);
        };
        result.append_row_key = [](const void *field, const NativeRows &rows, row_id_t id,
                                   std::pmr::vector<KeyValue> &key) {
            const auto &column = *static_cast<const NativeColumnData<Cell> *>(field);
            const auto cell = column.cell(rows, id);
            if (!cell) {
                key.emplace_back(std::monostate{});
                return;
            }
            if constexpr (std::same_as<Cell, string>) {
                const auto &stored = column.stored(rows.slots(), id);
                key.emplace_back(ScalarValue<string>{Scalar<string>::from(stored)});
            } else {
                key.emplace_back(*cell);
            }
        };
        result.hash_erased_key = [](const KeyValue &key) {
            return key_value_hash(key);
        };
        result.equal_erased_row_key = [](const void *field, const NativeRows &rows, row_id_t id,
                                         const KeyValue &key) {
            const auto cell = static_cast<const NativeColumnData<Cell> *>(field)->cell(rows, id);
            return std::visit(
                [&](const auto &value) {
                    using Value = std::remove_cvref_t<decltype(value)>;
                    if constexpr (std::same_as<Value, std::monostate>)
                        return !cell.has_value();
                    else if constexpr (std::same_as<Cell, string> &&
                                       std::same_as<Value, ScalarValue<string>>)
                        return cell && scalar_storage_traits<string>::equals(*cell, value.view().value());
                    else if constexpr (std::same_as<Value, cell_value_t<Cell>>)
                        return cell == value;
                    else
                        return false;
                },
                key);
        };
    }

    return result;
}

} // namespace

NativeFrameFieldLayout native_frame_field_layout(const ScalarType &cell_type) {
    return visit_cell_type(cell_type, []<typename Cell>(std::type_identity<Cell>) {
        return make_native_frame_field_layout<Cell>();
    });
}

NativeFrameSeriesRuntimeType::NativeFrameSeriesRuntimeType(const TimeSeriesType &type)
    : FrameSeriesRuntimeType{
          type,
          native_frame_layout(static_cast<const FrameSeriesType &>(type).schema_type()).size,
          native_frame_layout(static_cast<const FrameSeriesType &>(type).schema_type()).alignment, true, true, true},
      layout_{std::addressof(native_frame_layout(static_cast<const FrameSeriesType &>(type).schema_type()))} {
    fields_.reserve(layout_->fields.size());
    for (const auto &field : layout_->fields)
        fields_.emplace_back(*field.column_runtime, field.child_state_offset, field.column_storage_offset);
}

std::optional<NativeFrameSeriesRuntimeType::ItemLayout>
NativeFrameSeriesRuntimeType::try_item_layout(item_id_t id) const {
    return fields_.at(id);
}

std::size_t NativeFrameSeriesRuntimeType::item_count(const void *) const { return fields_.size(); }

NativeFrameSeriesRuntimeType::ConstItem NativeFrameSeriesRuntimeType::item(const TimeSeriesState &, const void *value,
                                                                            item_id_t id) const {
    const auto &field = fields_.at(id);
    const auto *bytes = static_cast<const std::byte *>(value);
    return {field.runtime_type, *reinterpret_cast<const TimeSeriesState *>(bytes + field.last_updated_offset),
            bytes + field.value_offset};
}

NativeFrameSeriesRuntimeType::MutableItem NativeFrameSeriesRuntimeType::item(void *value, item_id_t id) const {
    const auto &field = fields_.at(id);
    auto *bytes = static_cast<std::byte *>(value);
    return {field.runtime_type, *reinterpret_cast<TimeSeriesState *>(bytes + field.last_updated_offset),
            bytes + field.value_offset};
}

void NativeFrameSeriesRuntimeType::for_each_item_id(const void *, void *context, ItemIdFunction function) const {
    for (auto id = item_id_t{}; id < fields_.size(); ++id)
        function(context, id);
}

bool NativeFrameSeriesRuntimeType::item_updated(const TimeSeriesState &last_updated, const void *value,
                                                item_id_t id) const noexcept {
    const auto &frame = *static_cast<const NativeFrameStorage *>(value);
    return last_updated.valid() && frame.change_time() == last_updated.time() &&
           frame.changed_columns().contains(id);
}

void NativeFrameSeriesRuntimeType::for_each_updated_item(const TimeSeriesState &last_updated, const void *value,
                                                         void *context, ItemIdFunction function) const {
    const auto &frame = *static_cast<const NativeFrameStorage *>(value);
    if (!last_updated.valid() || frame.change_time() != last_updated.time())
        return;
    for (auto id : frame.changed_columns())
        function(context, id);
}

void NativeFrameSeriesRuntimeType::for_each_modified_item(const TimeSeriesState &last_updated, const void *value,
                                                          EvaluationTime evaluation_time, void *context,
                                                          ModifiedItemFunction function) const {
    const auto &frame = *static_cast<const NativeFrameStorage *>(value);
    const auto *bytes = static_cast<const std::byte *>(value);
    const auto publish = [&](item_id_t id) {
        const auto &field = fields_[id];
        function(context, {id, &field.runtime_type,
                           reinterpret_cast<const TimeSeriesState *>(bytes + field.last_updated_offset),
                           bytes + field.value_offset});
    };
    if (!last_updated.valid()) {
        for (auto id = item_id_t{}; id < fields_.size(); ++id)
            publish(id);
        return;
    }
    if (frame.change_time() != evaluation_time)
        return;
    for (auto id : frame.changed_columns()) {
        publish(id);
    }
}

bool NativeFrameSeriesRuntimeType::collection_valid(const void *value) const noexcept {
    return static_cast<const NativeFrameStorage *>(value)->valid();
}

void NativeFrameSeriesRuntimeType::copy(const TimeSeriesInputData &input, OutputState &output) const {
    if (!input.valid()) {
        output.invalidate();
        return;
    }
    const auto &source_runtime = static_cast<const FrameSeriesRuntimeType &>(input.runtime_type());
    auto &destination = *static_cast<NativeFrameStorage *>(output.mutable_data());
    auto source = source_runtime.input_storage(input.data());
    source.last_updated = input.last_updated();
    source.modified = input.modified();
    destination.copy_from(source, output.evaluation_time(), output.allocator(), output.context().scratch(), true);
    output.publish();
}

void NativeFrameSeriesRuntimeType::copy_tick(const TimeSeriesInputData &input, OutputState &output) const {
    if (!input.modified() || input.last_updated() != output.evaluation_time())
        return;
    if (!input.valid()) {
        output.invalidate();
        return;
    }
    const auto &source_runtime = static_cast<const FrameSeriesRuntimeType &>(input.runtime_type());
    auto &destination = *static_cast<NativeFrameStorage *>(output.mutable_data());
    auto source = source_runtime.input_storage(input.data());
    source.last_updated = input.last_updated();
    source.modified = input.modified();
    const auto full_copy = destination.needs_full_copy(source);
    if (!destination.copy_from(source, output.evaluation_time(), output.allocator(), output.context().scratch(),
                               full_copy))
        return;
    output.publish();
}

FrameReadStorage NativeFrameSeriesRuntimeType::input_storage(const void *value) const noexcept {
    return frame_read_storage(*static_cast<const NativeFrameStorage *>(value), value, this);
}

void NativeFrameSeriesRuntimeType::construct_initial_value(void *destination) const noexcept {
    auto *frame = std::construct_at(static_cast<NativeFrameStorage *>(destination));
    frame->initialize(*layout_);
}

void NativeFrameSeriesRuntimeType::destroy_value(void *value, allocator &memory) const noexcept {
    auto *frame = static_cast<NativeFrameStorage *>(value);
    frame->release(memory);
    std::destroy_at(frame);
}

void NativeFrameSeriesRuntimeType::invalidate_output(const OutputState &output) const {
    auto *frame = static_cast<NativeFrameStorage *>(output.mutable_data());
    frame->invalidate(output.context().evaluation_time(), output.allocator());
    this->invalidate_output_items(output);
    this->invalidate_output_value(output);
}

class RuntimeSchemaFrameViewSeriesRuntimeType final : public FrameSeriesRuntimeType {
  public:
    using Storage = RuntimeFrameViewOutputStorage;
    using ItemLayout = TimeSeriesRuntimeType::ItemLayout;
    using ConstItem = TimeSeriesRuntimeType::ConstItem;
    using MutableItem = TimeSeriesRuntimeType::MutableItem;
    using ItemIdFunction = TimeSeriesRuntimeType::ItemIdFunction;
    using ModifiedItemFunction = TimeSeriesRuntimeType::ModifiedItemFunction;

    explicit RuntimeSchemaFrameViewSeriesRuntimeType(const TimeSeriesType &type,
                                                     std::vector<std::size_t> computed_fields = {})
        : FrameSeriesRuntimeType{type, make_layout(type, computed_fields).size,
                                 make_layout(type, computed_fields).alignment, true, true, true},
          layout_{make_layout(type, computed_fields)}, computed_fields_{std::move(computed_fields)} {
        for (const auto &field : layout_.fields)
            fields_.emplace_back(*field.column.column_runtime, field.state_offset, field.column_storage_offset);
    }

    std::optional<ItemLayout> try_item_layout(item_id_t id) const override { return fields_.at(id); }
    std::size_t item_count(const void *) const override { return fields_.size(); }
    ConstItem item(const TimeSeriesState &, const void *value, item_id_t id) const override {
        const auto &field = fields_.at(id);
        const auto *bytes = static_cast<const std::byte *>(value);
        return {field.runtime_type, *reinterpret_cast<const TimeSeriesState *>(bytes + field.last_updated_offset),
                bytes + field.value_offset};
    }
    MutableItem item(void *value, item_id_t id) const override {
        const auto &field = fields_.at(id);
        auto *bytes = static_cast<std::byte *>(value);
        return {field.runtime_type, *reinterpret_cast<TimeSeriesState *>(bytes + field.last_updated_offset),
                bytes + field.value_offset};
    }
    void for_each_item_id(const void *, void *context, ItemIdFunction function) const override {
        for (auto id = item_id_t{}; id < fields_.size(); ++id)
            function(context, id);
    }
    bool item_updated(const TimeSeriesState &last_updated, const void *value, item_id_t id) const noexcept override {
        const auto &storage = *static_cast<const Storage *>(value);
        return last_updated.valid() && storage.delta_time == last_updated.time() &&
               storage.changed_columns.contains(id);
    }
    void for_each_updated_item(const TimeSeriesState &last_updated, const void *value, void *context,
                               ItemIdFunction function) const override {
        const auto &storage = *static_cast<const Storage *>(value);
        if (!last_updated.valid() || storage.delta_time != last_updated.time())
            return;
        for (auto id : storage.changed_columns)
            function(context, id);
    }
    void for_each_modified_item(const TimeSeriesState &last_updated, const void *value,
                                EvaluationTime evaluation_time, void *context,
                                ModifiedItemFunction function) const override {
        const auto &storage = *static_cast<const Storage *>(value);
        const auto *bytes = static_cast<const std::byte *>(value);
        const auto publish = [&](item_id_t id) {
            const auto &field = fields_[id];
            function(context, {id, &field.runtime_type,
                               reinterpret_cast<const TimeSeriesState *>(bytes + field.last_updated_offset),
                               bytes + field.value_offset});
        };
        if (!last_updated.valid()) {
            for (auto id = item_id_t{}; id < fields_.size(); ++id)
                publish(id);
            return;
        }
        if (storage.delta_time != evaluation_time)
            return;
        for (auto id : storage.changed_columns)
            publish(id);
    }
    bool collection_valid(const void *value) const noexcept override {
        return static_cast<const Storage *>(value)->valid;
    }
    FrameReadStorage input_storage(const void *value) const noexcept override {
        const auto &storage = *static_cast<const Storage *>(value);
        auto result = FrameReadStorage{};
        result.schema = layout_.schema;
        result.rows = storage.valid
                          ? (storage.filtering ? storage.filter_rows() : storage.source_rows)
                          : RowSet{};
        result.cycle_start_domain = storage.cycle_start_domain;
        result.row_identity = &storage.row_identity;
        result.valid = storage.valid;
        result.modified = storage.delta_time != MIN_DT && !storage.changed_columns.empty();
        result.size = result.rows.count();
        result.added = std::addressof(storage.added_rows);
        result.removed = std::addressof(storage.removed_rows);
        result.changed = std::addressof(storage.changed_rows);
        result.column_modified_context = std::addressof(storage);
        result.modified_column = &modified_column;
        result.change_time = storage.delta_time;
        result.last_updated = storage.delta_time;
        result.columns_context = value;
        result.column_binding = &column_binding;
        result.field_binding = &field_binding;
        result.changed_columns_context = std::addressof(storage.changed_columns);
        result.column_changed = &frame_column_changed;
        result.for_each_changed_column = &frame_for_each_changed_column;
        result.source_owner = value;
        result.source_runtime = this;
        return result;
    }
    void construct_initial_value(void *destination) const noexcept override {
        auto *storage = std::construct_at(static_cast<Storage *>(destination));
        storage->initialize(layout_);
        for (std::size_t index = 0; index != layout_.fields.size(); ++index) {
            const auto &field = layout_.fields[index].column;
            auto *bytes = static_cast<std::byte *>(destination);
            std::construct_at(reinterpret_cast<Storage::FieldState *>(bytes + layout_.fields[index].bookkeeping_offset));
            std::construct_at(reinterpret_cast<TimeSeriesState *>(bytes + layout_.fields[index].state_offset));
            if (field.structure != nullptr) {
                auto &group = *static_cast<FrameFieldStorage *>(storage->native_field(destination, index));
                if (storage->is_computed(index))
                    group.initialize(*field.structure, bytes + layout_.fields[index].column_storage_offset,
                                     *storage->computed_rows(destination), storage->row_identity);
                else {
                    field.column_runtime->construct_initial_value(bytes + layout_.fields[index].column_storage_offset);
                    group.initialize_view(*field.structure, bytes + layout_.fields[index].column_storage_offset);
                }
            } else {
                field.construct_storage(bytes + layout_.fields[index].column_storage_offset);
            }
        }
    }
    void destroy_value(void *value, allocator &memory) const noexcept override {
        auto &storage = *static_cast<Storage *>(value);
        storage.release(memory);
        auto *bytes = static_cast<std::byte *>(value);
        for (std::size_t index = layout_.fields.size(); index != 0; --index) {
            const auto &field = layout_.fields[index - 1];
            if (field.column.structure != nullptr) {
                field.column.column_runtime->destroy_value(bytes + field.column_storage_offset, memory);
                static_cast<FrameFieldStorage *>(storage.native_field(value, index - 1))->modified.release(
                    memory.memory_resource());
                field.column.destroy(storage.native_field(value, index - 1));
            } else {
                field.column.destroy_storage(bytes + field.column_storage_offset);
            }
            std::destroy_at(reinterpret_cast<TimeSeriesState *>(bytes + field.state_offset));
            std::destroy_at(reinterpret_cast<Storage::FieldState *>(bytes + field.bookkeeping_offset));
        }
        std::destroy_at(&storage);
    }
    void invalidate_output(const OutputState &output) const override {
        auto &storage = *static_cast<Storage *>(output.mutable_data());
        storage.invalidate(output.context().evaluation_time(), output.allocator());
        this->invalidate_output_items(output);
        this->invalidate_output_value(output);
    }

  private:
    static RuntimeFrameViewLayout make_layout(const TimeSeriesType &type,
                                              std::span<const std::size_t> computed_fields) {
        const auto *series = dynamic_cast<const FrameSeriesType *>(std::addressof(type));
        if (series == nullptr || !series->is_resolved() ||
            series->guarantee().value() != TimeSeriesGuarantee::ordinary)
            throw std::invalid_argument{"runtime-schema TSF view requires a resolved ordinary type"};
        const auto &native = native_frame_layout(series->schema_type());
        auto result = RuntimeFrameViewLayout{};
        result.schema = native.schema;
        result.key_layout = &native;
        result.key_fields = native.key_fields;
        result.alignment = alignof(Storage);
        auto offset = sizeof(Storage);
        result.has_computed_fields = !computed_fields.empty();
        if (result.has_computed_fields) {
            result.alignment = std::max(result.alignment, alignof(NativeRows));
            offset = (offset + alignof(NativeRows) - 1) / alignof(NativeRows) * alignof(NativeRows);
            result.computed_rows_offset = offset;
            offset += sizeof(NativeRows);
        }
        result.fields.reserve(native.fields.size());
        for (std::size_t index = 0; index != native.fields.size(); ++index) {
            const auto is_computed = std::ranges::find(computed_fields, index) != computed_fields.end();
            const auto column = is_computed || native.fields[index].structure == nullptr ? native.fields[index]
                : native_frame_group_view_layout(static_cast<const ScalarType &>(*native.schema->field(index).type));
            if (is_computed && std::ranges::find(native.key_fields, index) != native.key_fields.end())
                throw WiringError{"a computed TSF output cannot own a key field"};
            const auto align = [&](std::size_t alignment) {
                result.alignment = std::max(result.alignment, alignment);
                offset = (offset + alignment - 1) / alignment * alignment;
            };
            auto native_offset = std::size_t{};
            if (is_computed || column.structure != nullptr) {
                align(column.native_alignment);
                native_offset = offset;
                offset += column.native_size;
            }
            align(alignof(Storage::FieldState));
            const auto bookkeeping_offset = offset;
            offset += sizeof(Storage::FieldState);
            align(alignof(TimeSeriesState));
            const auto state_offset = offset;
            offset += sizeof(TimeSeriesState);
            align(column.column_storage_alignment);
            const auto column_storage_offset = offset;
            offset += column.column_storage_size;
            result.fields.push_back(
                {column, bookkeeping_offset, state_offset, column_storage_offset, native_offset, is_computed});
        }
        result.size = (offset + result.alignment - 1) / result.alignment * result.alignment;
        return result;
    }

    static const util::index<> *modified_column(const void *context, std::size_t index) noexcept {
        const auto &storage = *static_cast<const Storage *>(context);
        if (index >= storage.layout->fields.size())
            return nullptr;
        const auto &field = storage.layout->fields[index];
        if (field.column.structure != nullptr)
            return nullptr;
        if (field.computed)
            return field.column.modified(storage.native_field(context, index));
        return std::addressof(storage.field_state(context, index).modified_rows);
    }
    static FrameColumnReadBinding column_binding(const void *context, std::size_t index) {
        const auto &storage = *static_cast<const Storage *>(context);
        const auto &field = storage.layout->fields.at(index).column;
        const auto *bytes = static_cast<const std::byte *>(context);
        if (field.structure != nullptr)
            throw std::invalid_argument{"frame field is a column group"};
        return field.read_binding(storage.column_storage(bytes, index));
    }

    static FrameFieldView field_binding(const void *context, std::size_t index) {
        const auto &storage = *static_cast<const Storage *>(context);
        const auto &field = storage.layout->fields.at(index);
        return {*field.column.column_runtime, storage.column_storage(context, index), storage.child_state(context, index)};
    }

    RuntimeFrameViewLayout layout_;
    std::vector<std::size_t> computed_fields_;
    std::vector<ItemLayout> fields_;

  public:
    const std::vector<std::size_t> &computed_fields() const noexcept { return computed_fields_; }
};


class FrameSeriesScalarRuntimeType final : public FrameScalarRuntimeType {
  public:
    FrameSeriesScalarRuntimeType(const FrameSeriesRuntimeType &series_runtime, const FrameType &frame_type)
        : FrameScalarRuntimeType{frame_type, series_runtime.value_size(), series_runtime.value_alignment(), false,
                                 false, false},
          series_runtime_{std::addressof(series_runtime)} {}

    FrameReadStorage read_storage(const ScalarData &source) const override {
        return series_runtime_->input_storage(source.data());
    }
    void read_value(ScalarDataMode, std::uintptr_t, void *) const override { std::terminate(); }
    void construct_initial_value(void *) const noexcept override { std::terminate(); }
    void copy_construct(void *, const void *, allocator &) const override { std::terminate(); }
    std::size_t hash(const void *) const noexcept override { return 0; }
    void destroy(void *, allocator &) const noexcept override {}
    bool accepts_input(const ScalarRuntimeType &) const noexcept override { return false; }

  protected:
    void do_construct_from_input(void *, const ScalarData &, allocator &) const override { std::terminate(); }
    void do_assign_from_input(void *, const ScalarData &) const override { std::terminate(); }

  private:
    const FrameSeriesRuntimeType *series_runtime_;
};

class FrameSnapshotRuntimeType final : public FrameScalarRuntimeType {
  public:
    explicit FrameSnapshotRuntimeType(const FrameType &type)
        : FrameScalarRuntimeType{type, sizeof(FrameSnapshotStorage), alignof(FrameSnapshotStorage), false, true,
                                 true, shared_handle_flag} {}

    FrameReadStorage read_storage(const ScalarData &source) const override {
        const auto *owner = frame_snapshot_owner(source);
        if (owner == nullptr || owner->frame == nullptr)
            throw std::logic_error{"frame scalar snapshot has no value"};
        return frame_snapshot_read_storage(*owner->frame, owner->frame, owner->runtime, owner->size);
    }
    FrameSnapshotOwner *snapshot_owner(const ScalarData &source) const noexcept override {
        return frame_snapshot_owner(source);
    }
    void read_value(ScalarDataMode, std::uintptr_t, void *) const override { std::terminate(); }
    void construct_initial_value(void *destination) const noexcept override {
        std::construct_at(static_cast<FrameSnapshotStorage *>(destination));
    }
    void copy_construct(void *destination, const void *source, allocator &memory) const override {
        const auto input = ScalarData{*this, source};
        do_construct_from_input(destination, input, memory);
    }
    std::size_t hash(const void *) const noexcept override { return 0; }
    void destroy(void *value, allocator &memory) const noexcept override {
        static_cast<void>(memory);
        auto *storage = static_cast<FrameSnapshotStorage *>(value);
        if (auto *owner = std::exchange(storage->owner, nullptr))
            owner->release();
        std::destroy_at(storage);
    }
    const ScalarRuntimeType *retain_shared(const ScalarData &source, std::uintptr_t &data) const noexcept override {
        auto *owner = frame_snapshot_owner(source);
        if (owner == nullptr)
            return nullptr;
        owner->retain();
        data = reinterpret_cast<std::uintptr_t>(owner);
        return owner->runtime;
    }
    void release_shared(std::uintptr_t data) const noexcept override {
        if (auto *owner = reinterpret_cast<FrameSnapshotOwner *>(data))
            owner->release();
    }
    bool accepts_input(const ScalarRuntimeType &source) const noexcept override {
        return type().accepts(source.type());
    }

  protected:
    void do_construct_from_input(void *destination, const ScalarData &source, allocator &memory) const override {
        auto *storage = std::construct_at(static_cast<FrameSnapshotStorage *>(destination));
        try {
            copy_frame_snapshot_value(*storage, source, memory);
        } catch (...) {
            if (auto *owner = std::exchange(storage->owner, nullptr))
                owner->release();
            std::destroy_at(storage);
            throw;
        }
    }
    void do_assign_from_input(void *destination, const ScalarData &source) const override {
        copy_frame_snapshot_value(*static_cast<FrameSnapshotStorage *>(destination), source,
                                  hg::details::current_scalar_allocator());
    }

    ScalarData borrow_shared(const void *value) const noexcept override {
        auto *owner = static_cast<const FrameSnapshotStorage *>(value)->owner;
        if (owner == nullptr)
            return ScalarData{*this, value};
        return ScalarData{*owner->runtime, reinterpret_cast<std::uintptr_t>(owner), ScalarDataMode::shared_view};
    }
};

} // namespace details

bool NativeFrameStorage::copy_from(const FrameReadStorage &input, EvaluationTime time, allocator memory,
                                   ScratchPad &scratch, bool full_copy) {
    if (!input.valid)
        throw std::invalid_argument{"cannot copy an invalid frame input"};
    if (!full_copy && input.change_time != input.last_updated)
        return false;

    if (input.schema != layout_->schema) {
        if (!input.schema->derives_from(*layout_->schema))
            throw std::invalid_argument{"frame copy requires the same schema or a derived schema"};

        const auto source_fields = input.schema->fields();
        const auto destination_fields = layout_->schema->fields();
        for (auto index = std::size_t{}; index != destination_fields.size(); ++index) {
            if (source_fields[index].name != destination_fields[index].name ||
                source_fields[index].type != destination_fields[index].type)
                throw std::invalid_argument{"frame copy requires matching inherited field types"};
        }
    }

    if (layout_->has_groups)
        return copy_structured(input, time, memory, full_copy);

    const auto add_rows = [&](const details::FrameCopyPlan &copy, auto &&visit_source_ids) {
        std::array<row_id_t, 256> source_ids;
        std::array<row_id_t, 256> destination_ids;
        auto source_rows = std::array<std::span<const row_id_t>, 1>{};
        auto block = FrameCopyBlock{source_rows, {}};
        auto count = std::size_t{};
        auto added = false;
        const auto flush = [&]() {
            if (count == 0)
                return;
            source_rows[0] = std::span<const row_id_t>{source_ids}.first(count);
            const auto ids = std::span<row_id_t>{destination_ids}.first(count);
            add_copy_batch(copy, block, ids, time, memory);
            for (auto position = std::size_t{}; position != count; ++position)
                map_source_row(source_ids[position], destination_ids[position], memory);
            added = true;
            count = 0;
        };
        std::invoke(std::forward<decltype(visit_source_ids)>(visit_source_ids), [&](row_id_t source_id) {
            source_ids[count++] = source_id;
            if (count == source_ids.size())
                flush();
        });
        flush();
        return added;
    };

    if (full_copy) {
        auto copy = details::prepare_frame_copy_plan(scratch, input, *layout_);
        clear(time, memory);
        copy_source_domain_ = input.rows.identity;
        if (!add_rows(copy, [&](auto &&visit) { input.rows.each(std::forward<decltype(visit)>(visit)); })) {
            publish_all_columns(time, memory);
        }
        return true;
    }

    auto add_copy = std::optional<details::FrameCopyPlan>{};
    if (input.added != nullptr && !input.added->empty())
        add_copy.emplace(details::prepare_frame_copy_plan(scratch, input, *layout_));

    const auto has_complete_changed_column_metadata = input.changed_columns_context != nullptr &&
                                                      input.column_changed != nullptr &&
                                                      input.for_each_changed_column != nullptr;
    const auto complete_source_schema = input.schema->field_count() == layout_->fields.size();
    const auto has_complete_changed_rows = complete_source_schema && input.changed != nullptr;
    const auto each_modified_column = [&](auto &&visit) {
        const auto visit_column = [&](std::size_t index, const util::index<> *modified) {
            if (modified != nullptr)
                std::invoke(visit, index, modified);
        };
        if (has_complete_changed_column_metadata) {
            auto visit_index = [&](std::size_t index) {
                if (index < layout_->fields.size())
                    visit_column(index, input.modified_at(index));
            };
            using Visitor = decltype(visit_index);
            input.each_changed_column(std::addressof(visit_index), [](void *context, std::size_t index) {
                std::invoke(*static_cast<Visitor *>(context), index);
            });
            return;
        }
        for (auto index = std::size_t{}; index != layout_->fields.size(); ++index) {
            const auto *modified = input.modified_at(index);
            if (modified != nullptr && !modified->empty())
                visit_column(index, modified);
        }
    };
    auto active_count = std::size_t{};
    each_modified_column([&](std::size_t, const util::index<> *) { ++active_count; });

    auto copy = std::optional<details::FrameCopyPlan>{};
    auto modified_columns = std::span<const util::index<> *const>{};
    auto selections = std::span<BatchSelection>{};
    auto selection_words = std::span<std::uint64_t>{};
    if (active_count != 0) {
        auto *sources = static_cast<FrameColumnSource *>(
            scratch.allocate(active_count * sizeof(FrameColumnSource), alignof(FrameColumnSource)));
        auto *column_specs = static_cast<FrameColumnCopy *>(
            scratch.allocate(active_count * sizeof(FrameColumnCopy), alignof(FrameColumnCopy)));
        auto *modified = static_cast<const util::index<> **>(
            scratch.allocate(active_count * sizeof(const util::index<> *), alignof(const util::index<> *)));
        auto active = std::size_t{};
        each_modified_column([&](std::size_t index, const util::index<> *column_modified) {
            auto *source = sources + active;
            std::construct_at(source, FrameColumnSource{0, static_cast<std::uint32_t>(index)});
            std::construct_at(column_specs + active,
                              FrameColumnCopy{static_cast<std::uint32_t>(index),
                                              std::span<const FrameColumnSource>{source, 1}});
            modified[active++] = column_modified;
        });
        assert(active == active_count);
        modified_columns = {modified, active};
        auto *batch_selections = static_cast<BatchSelection *>(
            scratch.allocate(active * sizeof(BatchSelection), alignof(BatchSelection)));
        auto *words = static_cast<std::uint64_t *>(
            scratch.allocate(active * 4 * sizeof(std::uint64_t), alignof(std::uint64_t)));
        for (auto column = std::size_t{}; column != active; ++column)
            std::construct_at(batch_selections + column, BatchSelection{words + column * 4, 0});
        selections = {batch_selections, active};
        selection_words = {words, active * 4};
        copy.emplace(details::make_frame_copy_plan(
            scratch, false, std::span<const FrameReadStorage>{std::addressof(input), 1},
            std::span<const FrameColumnCopy>{column_specs, active},
            layout_->fields.size(),
            [&](std::size_t field) -> const details::NativeFrameFieldLayout & { return layout_->fields[field]; },
            [](std::size_t) { return true; }));
    }

    reserve_changed_columns(memory);
    begin_cycle(time, memory);

    if (input.removed != nullptr) {
        for (auto source_id : *input.removed) {
            const auto *destination_id = copied_rows_.find(source_id);
            if (destination_id == nullptr)
                continue;
            const auto output_id = *destination_id;
            copied_rows_.erase(source_id, memory.memory_resource());
            erase(output_id, time, memory);
        }
    }
    if (add_copy) {
        static_cast<void>(add_rows(*add_copy, [&](auto &&visit) {
            for (const auto source_id : *input.added) {
                if (input.rows.has(source_id) && !copied_rows_.contains(source_id))
                    std::invoke(visit, source_id);
            }
        }));
    }

    if (copy) {
        std::array<row_id_t, 256> source_ids;
        std::array<row_id_t, 256> destination_ids;
        auto source_rows = std::array<std::span<const row_id_t>, 1>{};
        auto block = FrameCopyBlock{source_rows, selections};
        auto count = std::size_t{};
        const auto flush = [&]() {
            if (count == 0)
                return;

            std::fill(selection_words.begin(), selection_words.end(), std::uint64_t{});
            for (auto column = std::size_t{}; column != modified_columns.size(); ++column) {
                auto *words = selection_words.data() + column * 4;
                for (auto position = std::size_t{}; position != count; ++position) {
                    if (!modified_columns[column]->contains(source_ids[position]))
                        continue;
                    words[position / 64] |= std::uint64_t{1} << (position % 64);
                }
            }
            source_rows[0] = std::span<const row_id_t>{source_ids}.first(count);
            set_copy_batch(*copy, block, std::span<const row_id_t>{destination_ids}.first(count), time, memory);
            count = 0;
        };
        const auto add_modified_row = [&](row_id_t source_id) {
            if (!input.rows.has(source_id) || (input.added != nullptr && input.added->contains(source_id)))
                return;
            const auto *destination_id = copied_rows_.find(source_id);
            if (destination_id == nullptr)
                throw std::logic_error{"frame copy row mapping is missing; a full copy is required"};
            source_ids[count] = source_id;
            destination_ids[count] = *destination_id;
            ++count;
            if (count == source_ids.size())
                flush();
        };
        auto changed_rows = modified_columns;
        if (has_complete_changed_rows)
            changed_rows = std::span<const util::index<> *const>{std::addressof(input.changed), 1};
        util::index<>::for_each_set_union(changed_rows, [&](util::index<>::size_type source_position) {
            add_modified_row(static_cast<row_id_t>(source_position));
        });
        flush();
    }

    if (has_complete_changed_column_metadata) {
        auto publish = [&](std::size_t index) {
            if (index < layout_->fields.size())
                publish_column(index, time, memory);
        };
        using Visitor = decltype(publish);
        input.each_changed_column(std::addressof(publish), [](void *context, std::size_t index) {
            std::invoke(*static_cast<Visitor *>(context), index);
        });
    } else if (input.changed_columns_context != nullptr && input.column_changed != nullptr) {
        for (auto index = std::size_t{}; index != layout_->fields.size(); ++index)
            if (input.has_changed_column(index))
                publish_column(index, time, memory);
    }
    return true;
}

template <typename Encoding, typename Context>
void NativeFrameStorage::replay_copy_tick_impl(Context &reader, EvaluationTime time, allocator memory) {
    layout_->require_flat("TSF tick decoding");
    auto source_domain = static_cast<const void *>(nullptr);
    if constexpr (std::same_as<Context, NativeTickReadContext>) {
        const hg::Schema *schema{};
        reader.read_bytes(std::as_writable_bytes(std::span{&schema, std::size_t{1}}));
        if (schema != layout_->schema)
            throw std::invalid_argument{"frame tick replay requires a matching schema"};
        std::uintptr_t source_domain_id{};
        reader.read_bytes(std::as_writable_bytes(std::span{&source_domain_id, std::size_t{1}}));
        source_domain = reinterpret_cast<const void *>(source_domain_id);
    }

    auto remappings = std::vector<RowIdRemapping>{};
    const auto remapping_count = details::tick_codec::read_integer<Context, std::uint32_t>(reader);
    remappings.reserve(remapping_count);
    for (auto index = std::uint32_t{}; index != remapping_count; ++index) {
        remappings.push_back({details::tick_codec::read_integer<Context, row_id_t>(reader),
                              details::tick_codec::read_integer<Context, row_id_t>(reader)});
    }
    auto changed_columns = std::vector<std::size_t>{};
    const auto changed_column_count = details::tick_codec::read_integer<Context, std::uint32_t>(reader);
    changed_columns.reserve(changed_column_count);
    for (auto index = std::uint32_t{}; index != changed_column_count; ++index) {
        const auto column = details::tick_codec::read_integer<Context, std::uint32_t>(reader);
        if (column >= layout_->fields.size())
            throw std::invalid_argument{"frame tick names an unknown changed column"};
        changed_columns.push_back(column);
    }

    copy_source_domain_ = source_domain;
    reserve_changed_columns(memory);
    begin_cycle(time, memory);

    const auto cell_value = [](const details::tick_codec::Cell &cell) -> const void * {
        return std::visit(
            [](const auto &value) -> const void * {
                using Cell = std::remove_cvref_t<decltype(value)>;
                if constexpr (std::same_as<Cell, std::monostate>)
                    throw std::invalid_argument{"frame add tick is missing a cell value"};
                else
                    return std::addressof(value);
            },
            cell);
    };

    for (;;) {
        const auto header = Encoding::read_header(reader);
        if (header.operation != hg::details::TickOperation::remove && !remappings.empty()) {
            details::tick_codec::remap_copied_rows(copied_rows_, remappings, memory);
            remappings.clear();
        }
        if (header.operation == hg::details::TickOperation::end)
            break;
        if (header.operation != hg::details::TickOperation::add &&
            header.operation != hg::details::TickOperation::tick &&
            header.operation != hg::details::TickOperation::remove)
            throw std::invalid_argument{"invalid frame tick operation"};

        auto change = details::tick_codec::read_encoded_change(reader, *layout_->schema, *layout_, header);
        if (header.operation == hg::details::TickOperation::remove) {
            const auto *destination_id = copied_rows_.find(change.id);
            if (destination_id == nullptr)
                continue;
            const auto output_id = *destination_id;
            copied_rows_.erase(change.id, memory.memory_resource());
            erase(output_id, time, memory);
            continue;
        }

        if (header.operation == hg::details::TickOperation::add) {
            if (copied_rows_.contains(change.id))
                throw std::logic_error{"frame tick added an active row ID"};
            auto values = std::vector<const void *>{};
            values.reserve(change.cells.size());
            for (const auto &cell : change.cells)
                values.push_back(cell_value(cell));
            const auto destination_id = add(values, time, memory);
            map_source_row(change.id, destination_id, memory);
            continue;
        }

        const auto *destination_id = copied_rows_.find(change.id);
        if (destination_id == nullptr)
            throw std::logic_error{"frame tick row mapping is missing; a full copy is required"};
        auto patches = std::vector<details::NativeFrameCellPatch>(change.cells.size());
        for (auto index = std::size_t{}; index != change.cells.size(); ++index) {
            if (std::holds_alternative<std::monostate>(change.cells[index]))
                continue;
            patches[index] = {true, cell_value(change.cells[index])};
        }
        static_cast<void>(set(*destination_id, patches, time, memory));
    }

    for (const auto index : changed_columns)
        publish_column(index, time, memory);
    mark_valid();
}

void NativeFrameStorage::replay_copy_tick(NativeTickReadContext &reader, EvaluationTime time, allocator memory) {
    replay_copy_tick_impl<hg::details::NativeTickEncoding>(reader, time, memory);
}

void NativeFrameStorage::replay_copy_tick(WireTickReadContext &reader, EvaluationTime time, allocator memory) {
    replay_copy_tick_impl<hg::details::WireTickEncoding>(reader, time, memory);
}

const details::NativeFrameLayout &details::native_frame_layout(const SchemaType &schema) {
    auto &cache = frame_runtime_cache();
    const auto lock = std::lock_guard{cache.layout_mutex};
    if (const auto found = cache.layouts.find(std::addressof(schema)); found != cache.layouts.end())
        return *found->second;

    validate_frame_schema(schema);
    const auto *concrete = dynamic_cast<const hg::Schema *>(std::addressof(schema));
    if (concrete == nullptr || !concrete->is_resolved())
        throw std::invalid_argument{"TSF native storage requires a resolved HG schema"};

    auto layout = std::make_unique<NativeFrameLayout>();
    layout->schema = concrete;
    layout->alignment = alignof(NativeFrameStorage);
    auto offset = sizeof(NativeFrameStorage);
    layout->key_fields = frame_key_fields(*concrete);
    for (const auto &schema_field : concrete->fields()) {
        if (schema_field.optional)
            throw std::invalid_argument{"frame schema columns must be present"};
        const auto *cell_type = type_cast<ScalarType>(schema_field.type);
        if (cell_type == nullptr)
            throw std::invalid_argument{"frame schema fields must have scalar types"};
        auto field = (type_cast<DictScalarType>(cell_type) != nullptr ||
                      type_cast<HierarchicalScalarType>(cell_type) != nullptr)
                         ? native_frame_group_layout(*cell_type)
                         : native_frame_field_layout(*cell_type);
        const auto align = [&](std::size_t alignment) {
            layout->alignment = std::max(layout->alignment, alignment);
            offset = (offset + alignment - 1) / alignment * alignment;
        };
        align(field.native_alignment);
        field.native_offset = offset;
        offset += field.native_size;
        align(field.child_state_alignment);
        field.child_state_offset = offset;
        offset += field.child_state_size;
        align(field.column_storage_alignment);
        field.column_storage_offset = offset;
        offset += field.column_storage_size;
        layout->has_groups = layout->has_groups || field.structure != nullptr;
        layout->fields.push_back(field);
    }
    if (!layout->key_fields.empty()) {
        const auto alignment = alignof(NativeFrameKeyState);
        layout->alignment = std::max(layout->alignment, alignment);
        offset = (offset + alignment - 1) / alignment * alignment;
        layout->key_state_offset = offset;
        offset += sizeof(NativeFrameKeyState);
    }
    layout->size = (offset + layout->alignment - 1) / layout->alignment * layout->alignment;
    const auto *result = layout.get();
    cache.layouts.emplace(std::addressof(schema), std::move(layout));
    return *result;
}

void details::validate_frame_key_uniqueness(const FrameReadStorage &source) {
    const auto &layout = native_frame_layout(*source.schema);
    if (layout.key_fields.empty() || source.size == 0)
        return;

    auto columns = std::vector<ErasedKeyColumnBatches>{};
    columns.reserve(layout.key_fields.size());
    for (auto index : layout.key_fields)
        columns.push_back(key_column_batches(source, index));

    constexpr auto no_position = std::numeric_limits<std::size_t>::max();
    auto next_rows = std::vector<std::size_t>(source.size, no_position);
    auto rows_by_hash = std::unordered_map<std::size_t, std::size_t>{};
    rows_by_hash.reserve(source.size);
    auto key = std::vector<FrameKeyCell>(columns.size());

    for (auto position = std::size_t{}; position != source.size; ++position) {
        auto hash = std::size_t{};
        for (auto index = std::size_t{}; index != columns.size(); ++index) {
            key[index] = std::visit([&](auto &column) { return column.next_cell(position); }, columns[index]);
            hash = combine_frame_key_hash(hash, frame_key_cell_hash(key[index]));
        }

        const auto [entry, inserted] = rows_by_hash.try_emplace(hash, position);
        if (inserted)
            continue;

        for (auto previous = entry->second; previous != no_position; previous = next_rows[previous]) {
            auto equal = true;
            for (auto index = std::size_t{}; index != columns.size(); ++index) {
                if (std::visit([&](const auto &column) { return column.cell_at(previous); }, columns[index]) !=
                    key[index]) {
                    equal = false;
                    break;
                }
            }
            if (equal)
                throw std::invalid_argument{"frame key is not unique"};
        }

        next_rows[position] = entry->second;
        entry->second = position;
    }
}

const FrameType &frame_type(const SchemaType &schema) {
    validate_frame_schema(schema);
    const auto &type = TypeRegistry::instance().get_or_create<FrameType, std::hash<const SchemaType *>>(
        std::addressof(schema), [&] { return std::make_unique<FrameType>(schema); });
    type.set_default_runtime_type_factory(&default_frame_scalar_runtime_type);
    if (type.is_resolved()) {
        static_cast<void>(details::native_frame_layout(schema));
        static_cast<void>(frame_snapshot_runtime_type(type));
    }
    return type;
}

const FrameSeriesType &frame_series_type(const SchemaType &schema, GuaranteeParameter guarantee) {
    validate_frame_schema(schema);
    const auto key = frame_series_key(schema, guarantee);
    const auto &type = TypeRegistry::instance().get_or_create<FrameSeriesType, FrameSeriesKeyHash>(
        key, [&] { return std::make_unique<FrameSeriesType>(schema, std::move(guarantee)); });
    if (type.is_resolved()) {
        type.set_default_runtime_type_factory(&default_frame_series_runtime_type);
        const auto &runtime = details::canonical_frame_series_runtime_type(
            type, [](const TimeSeriesType &series_type) -> std::unique_ptr<TimeSeriesRuntimeType> {
                return std::make_unique<details::NativeFrameSeriesRuntimeType>(series_type);
            });
        register_time_series_runtime_type(runtime);
        frame_series_scalar_runtime_type(static_cast<const FrameSeriesRuntimeType &>(runtime));
    }
    return type;
}

void FrameType::append_name(std::string &result) const {
    result += "Frame<";
    result += schema_type().format_name();
    result += '>';
}

FrameSeriesType::FrameSeriesType(const SchemaType &schema, GuaranteeParameter guarantee)
    : FixedItemTimeSeriesType{guarantee}, schema_{std::addressof(schema)} {
    const auto *concrete_schema = dynamic_cast<const Schema *>(std::addressof(schema));
    if (concrete_schema == nullptr)
        return;

    item_types_.reserve(concrete_schema->field_count());
    for (const auto &field : concrete_schema->fields()) {
        const auto *cell_type = type_cast<ScalarType>(field.type);
        if (cell_type == nullptr)
            throw std::invalid_argument{"frame schema fields must have scalar cell types"};
        item_types_.push_back(std::addressof(details::frame_field_series_type(*cell_type, this->guarantee())));
    }
}

void FrameSeriesType::append_name(std::string &result) const {
    result += "TSF<";
    result += schema_type().format_name();
    append_guarantee(result);
    result += '>';
}

const Type &FrameType::resolve(const TypeMap &type_map) const {
    return frame_type(dynamic_cast<const SchemaType &>(schema_->resolve(type_map)));
}

bool FrameType::do_match(const Type &supplied, TypeMap &type_map) const {
    const auto *frame = dynamic_cast<const FrameType *>(&supplied);
    if (frame == nullptr)
        return false;

    return frame_schema_matches(*schema_, frame->schema_type(), type_map);
}

const TimeSeriesType &FrameSeriesType::item_type(std::size_t index) const {
    return *item_types_.at(index);
}

const TimeSeriesType &FrameSeriesType::with_guarantee(GuaranteeParameter guarantee) const {
    return frame_series_type(*schema_, guarantee);
}

const TimeSeriesType &FrameSeriesType::with_guarantee_limit(TimeSeriesGuarantee limit) const {
    return TimeSeriesType::with_guarantee_limit(limit);
}

const Type &FrameSeriesType::resolve(const TypeMap &type_map) const {
    return frame_series_type(dynamic_cast<const SchemaType &>(schema_->resolve(type_map)),
                             guarantee().resolve(type_map));
}

bool FrameSeriesType::do_match(const Type &supplied, TypeMap &type_map) const {
    const auto *frame = dynamic_cast<const FrameSeriesType *>(&supplied);
    if (frame == nullptr || !frame->is_resolved())
        return false;

    auto trial = type_map.overlay();
    if (!frame_schema_matches(*schema_, frame->schema_type(), trial))
        return false;

    if (!guarantee().match(*frame->guarantee().value(), trial))
        return false;

    type_map.apply(std::move(trial));
    return true;
}

namespace details {

const TimeSeriesRuntimeType &canonical_frame_series_runtime_type(const TimeSeriesType &type,
                                                                 frame_series_runtime_factory factory) {
    const auto &runtime = RuntimeTypeRegistry::instance()
                              .get_or_create<TimeSeriesRuntimeType, const TimeSeriesType *,
                                             std::hash<const TimeSeriesType *>>(
                                  std::addressof(type), [&] { return factory(type); });
    if (std::addressof(runtime.type()) != std::addressof(type))
        throw std::logic_error{"frame runtime requested for a non-canonical schema type"};
    return runtime;
}

} // namespace details

const ScalarRuntimeType &frame_series_scalar_runtime_type(const FrameSeriesRuntimeType &runtime) {
    const auto &schema = static_cast<const FrameSeriesType &>(runtime.type()).schema_type();
    const auto &snapshot_type = frame_type(schema);
    frame_snapshot_runtime_type(snapshot_type);

    if (const auto *cached = runtime.cached_scalar_runtime_type(); cached != nullptr)
        return *cached;
    return RuntimeTypeRegistry::instance()
        .get_or_create<ScalarRuntimeType, const FrameSeriesRuntimeType *, std::hash<const FrameSeriesRuntimeType *>>(
            std::addressof(runtime),
            [&] { return std::make_unique<details::FrameSeriesScalarRuntimeType>(runtime, snapshot_type); },
            [&](ScalarRuntimeType &scalar_runtime) { runtime.cache_scalar_runtime_type(scalar_runtime); });
}

const ScalarRuntimeType &frame_snapshot_runtime_type(const FrameType &type) {
    if (!type.is_resolved())
        throw std::invalid_argument{"frame snapshot runtime requires a resolved frame scalar type"};
    return RuntimeTypeRegistry::instance()
        .get_or_create<ScalarRuntimeType, const ScalarType *, std::hash<const ScalarType *>>(
            std::addressof(type), [&] { return std::make_unique<details::FrameSnapshotRuntimeType>(type); },
            [](ScalarRuntimeType &runtime_type) { register_scalar_runtime_type(runtime_type); });
}

namespace details {

const TimeSeriesRuntimeType &canonical_frame_view_runtime_type(const TimeSeriesType &type,
                                                               std::vector<std::size_t> computed_fields) {
    struct Key {
        const TimeSeriesType *type;
        std::vector<std::size_t> computed_fields;

        bool operator==(const Key &) const = default;
    };
    struct Hash {
        std::size_t operator()(const Key &key) const noexcept {
            auto result = std::hash<const TimeSeriesType *>{}(key.type);
            for (const auto field : key.computed_fields) {
                result ^= std::hash<std::size_t>{}(field) + 0x9e3779b9 + (result << 6) + (result >> 2);
            }
            return result;
        }
    };

    auto key = Key{std::addressof(type), std::move(computed_fields)};
    const auto &runtime = RuntimeTypeRegistry::instance().get_or_create<RuntimeSchemaFrameViewSeriesRuntimeType, Key,
                                                                        Hash>(
        std::move(key),
        [&] { return std::make_unique<RuntimeSchemaFrameViewSeriesRuntimeType>(type, key.computed_fields); });
    frame_series_scalar_runtime_type(runtime);
    return runtime;
}

} // namespace details

const TimeSeriesRuntimeType &frame_time_series_runtime_type(const TimeSeriesType &type) {
    const auto *frame_type = dynamic_cast<const FrameSeriesType *>(std::addressof(type));
    if (frame_type == nullptr || !frame_type->is_resolved() ||
        frame_type->guarantee().value() != TimeSeriesGuarantee::ordinary)
        throw std::invalid_argument{"TSF runtime requires a resolved ordinary frame series type"};
    const auto &runtime = details::canonical_frame_series_runtime_type(
        type, [](const TimeSeriesType &series_type) -> std::unique_ptr<TimeSeriesRuntimeType> {
            return std::make_unique<details::NativeFrameSeriesRuntimeType>(series_type);
        });
    register_time_series_runtime_type(runtime);
    const auto &frame_runtime = static_cast<const FrameSeriesRuntimeType &>(runtime);
    frame_series_scalar_runtime_type(frame_runtime);
    return runtime;
}

const TimeSeriesRuntimeType &frame_view_time_series_runtime_type(const TimeSeriesType &type) {
    const auto *series = dynamic_cast<const FrameSeriesType *>(std::addressof(type));
    if (series == nullptr || !series->is_resolved() ||
        series->guarantee().value() != TimeSeriesGuarantee::ordinary)
        throw std::invalid_argument{"TSF view runtime requires a resolved ordinary type"};
    return details::canonical_frame_view_runtime_type(type, {});
}

const TimeSeriesRuntimeType &frame_computed_time_series_runtime_type(
    const TimeSeriesType &type, std::span<const util::symbol> names) {
    const auto *series = dynamic_cast<const FrameSeriesType *>(std::addressof(type));
    if (series == nullptr || !series->is_resolved() ||
        series->guarantee().value() != TimeSeriesGuarantee::ordinary)
        throw std::invalid_argument{"computed TSF runtime requires a resolved ordinary type"};
    const auto &schema = static_cast<const hg::Schema &>(series->schema_type());
    auto indices = std::vector<std::size_t>{};
    indices.reserve(names.size());
    for (const auto name : names) {
        auto index = std::size_t{};
        while (index != schema.field_count() && schema.field(index).name != name)
            ++index;
        if (index == schema.field_count())
            throw std::invalid_argument{"computed frame field name '" + std::string{name.text()} +
                                        "' is absent from its resolved schema"};
        if (std::ranges::find(indices, index) != indices.end())
            throw std::invalid_argument{"computed frame field name '" + std::string{name.text()} + "' is duplicated"};
        indices.push_back(index);
    }
    std::ranges::sort(indices);
    return details::canonical_frame_view_runtime_type(type, std::move(indices));
}

const ScalarRuntimeType &FrameScalarRuntimeType::runtime_type_for_copy(const ScalarData &source) const {
    const auto storage = read_storage(source);
    if (storage.schema == nullptr)
        throw std::invalid_argument{"frame scalar source has no schema"};
    return frame_snapshot_runtime_type(frame_type(*storage.schema));
}

bool FrameScalarRuntimeType::equals(const void *value, const ScalarData &other) const {
    return equals(ScalarDataMode::stored_view, reinterpret_cast<std::uintptr_t>(value), other);
}

namespace {
bool frame_fields_equal(FrameFieldView left, FrameFieldView right) {
    if (type_cast<TimeSeriesDictionaryType>(&left.type()) != nullptr) {
        if (left.size() != right.size())
            return false;
        const auto &runtime = static_cast<const hg::details::TimeSeriesDictionaryRuntimeType &>(right.runtime_type());
        auto equal = true;
        left.for_each_key([&](const ScalarData &key) {
            if (!equal)
                return;
            equal = runtime.find_item(right.data(), key) != util::occupancy_index::npos &&
                    frame_fields_equal(left.at(key), right.at(key));
        });
        return equal;
    }
    if (type_cast<TimeSeriesBundleType>(&left.type()) != nullptr) {
        for (auto index = std::size_t{}; index != left.size(); ++index)
            if (!frame_fields_equal(left.field(index), right.field(index)))
                return false;
        return true;
    }
    return visit_cell_type(static_cast<const ColumnSeriesType &>(left.type()).cell_type(),
        [&]<typename T>(std::type_identity<T>) {
            return column_values_equal(ColumnView<>{left.column<T>()}, ColumnView<>{right.column<T>()});
        });
}
}

bool FrameScalarRuntimeType::equals(ScalarDataMode mode, std::uintptr_t data, const ScalarData &other) const {
    if (typeid(other.type()) != typeid(FrameType))
        return false;

    const auto left_data = ScalarData{*this, data, mode};
    const auto &right_runtime = static_cast<const FrameScalarRuntimeType &>(other.runtime_type());
    const auto left = read_storage(left_data);
    const auto right = right_runtime.read_storage(other);
    if (left.schema != right.schema || left.size != right.size)
        return false;

    for (auto index = std::size_t{}; index != left.schema->field_count(); ++index) {
        const auto *scalar = type_cast<ScalarType>(left.schema->field(index).type);
        if ((type_cast<DictScalarType>(scalar) != nullptr || type_cast<HierarchicalScalarType>(scalar) != nullptr)
                ? !frame_fields_equal(left.field(index), right.field(index))
                : !column_values_equal(left.generic_column(index), right.generic_column(index)))
            return false;
    }
    return true;
}

bool FrameScalarRuntimeType::equals_same_type(const void *value, const ScalarData &other) const {
    return equals(ScalarDataMode::stored_view, reinterpret_cast<std::uintptr_t>(value), other);
}

} // namespace hg::frame

namespace hg::frame::details {
namespace {

struct FrameColumnReference {
    In<REF<TSF<SCHEMA>>, optional> source;
    i64 index;
    In<REF<TS_T>, dynamic_binding, optional> selected;
    Out<REF<TS_T>> output;

    static const Type *resolve(TS_T, const WiringArguments &arguments) {
        const auto &frame = static_cast<const FrameSeriesType &>(
            type_cast<TimeSeriesType>(arguments.resolved_type("source")).dereferenced_type());
        const auto field = scalar_cast<i64>(arguments.scalar("index").value()).value();
        return &frame.item_type(static_cast<std::size_t>(field));
    }

    void evaluate() const {
        if (!source.valid()) {
            selected.unbind();
            output.invalidate();
            return;
        }
        const auto item = hg::details::fixed_item_reference_input(source.value(), static_cast<item_id_t>(index));
        const auto input = In<REF<TS_T>>{*item.last_updated, item.binding, *item.runtime_type, item.modified};
        selected.bind(input);
        output.copy(selected);
    }
};

} // namespace

WiringPoint select_frame_column_reference(WiringPoint source, std::size_t index) {
    static const auto select = node<FrameColumnReference>();
    return select(source, static_cast<i64>(index));
}

} // namespace hg::frame::details
