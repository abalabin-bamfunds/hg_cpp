#include <hg/frame/frame.hpp>
#include <hg/scalar/bundle/runtime_type.hpp>
#include <hg/scalar/dict/runtime_type.hpp>
#include <hg/time_series/tsb/tsb_runtime_type.hpp>
#include <hg/time_series/tsd/tsd_runtime_type.hpp>

namespace hg::frame::details {

void require_flat_frame_schema(const SchemaType &schema, std::string_view operation) {
    if (!schema.is_resolved())
        throw std::invalid_argument{std::string{operation} + " requires a resolved frame schema"};
    for (const auto &field : static_cast<const Schema &>(schema).fields()) {
        const auto *scalar = type_cast<ScalarType>(field.type);
        if (type_cast<DictScalarType>(scalar) != nullptr || type_cast<HierarchicalScalarType>(scalar) != nullptr)
            throw std::invalid_argument{std::string{operation} + " does not support frame column groups"};
    }
}

struct FrameCopyRow {
    row_id_t id;
    row_id_t slot;
};

using FrameCopyRows = util::hash_dictionary<row_id_t, FrameCopyRow>;

template <cell_type T> struct FrameSnapshotReader {
    ColumnView<T> column;
    std::span<const row_id_t> positions;
    bool is_valid(std::size_t position) const { return column.cell(positions[position]).has_value(); }
    cell_value_t<T> value_at(std::size_t position) const { return *column.cell(positions[position]); }
    void construct_at(cell_stored_t<T> *destination, std::size_t position, allocator &memory) const {
        scalar_storage_traits<T>::construct(destination, value_at(position), memory);
    }
    void assign_at(cell_stored_t<T> &destination, std::size_t position, allocator &memory) const {
        scalar_storage_traits<T>::assign(destination, value_at(position), memory);
    }
};

void copy_frame_leaf_batch(const NativeFrameFieldLayout &layout, void *value, FrameFieldView source,
                           std::span<const row_id_t> source_ids, std::span<const row_id_t> destination_ids,
                           std::span<const row_id_t> slots, const util::index<> &added, bool adding,
                           std::size_t &completed, allocator memory) {
    visit_cell_type(*layout.cell_type, [&]<typename T>(std::type_identity<T>) {
        const auto input = static_cast<const ColumnSeriesRuntimeType<T> &>(source.runtime_type())
                               .input_view(source.data());
        const auto &storage = input.scalar_storage();
        const auto copy = [&](const auto &reader) {
            auto &destination = *static_cast<NativeColumnData<T> *>(value);
            if (adding) {
                destination.add_batch(slots, reader, memory);
                completed = slots.size();
            } else {
                destination.set_batch(added, destination_ids, slots, reader, {}, completed, memory);
            }
        };
        if (storage.native == nullptr) {
            copy(FrameSnapshotReader<T>{scalar_storage_traits<Column<T>>::read(storage), source_ids});
            return;
        }
        auto source_slots = std::array<row_id_t, 256>{};
        for (auto position = std::size_t{}; position != source_ids.size(); ++position)
            source_slots[position] = storage.physical_rows->slot_of(source_ids[position]);
        const auto reader = typename FrameCopyReader<T>::Source{storage.native->accessor(), source_slots.data()};
        copy(FrameCopyReader<T>{std::span{&reader, 1}});
    });
}

template <typename Record>
bool copy_frame_leaf_changes(const NativeFrameFieldLayout &layout, void *value, FrameFieldView source,
                             const FrameCopyRows &mapping, const util::index<> &added,
                             Record &&record, allocator memory) {
    return visit_cell_type(*layout.cell_type, [&]<typename T>(std::type_identity<T>) {
        const auto input = static_cast<const ColumnSeriesRuntimeType<T> &>(source.runtime_type())
                               .input_view(source.data());
        auto source_ids = std::array<row_id_t, 256>{};
        auto destination_ids = std::array<row_id_t, 256>{};
        auto slots = std::array<row_id_t, 256>{};
        auto count = std::size_t{};
        auto changed = false;
        const auto flush = [&]() {
            if (count == 0)
                return;
            auto completed = std::size_t{};
            auto publish = util::scope_exit{[&]() noexcept {
                for (auto position = std::size_t{}; position != completed; ++position)
                    record(destination_ids[position]);
                changed = changed || completed != 0;
            }};
            copy_frame_leaf_batch(layout, value, source, std::span{source_ids}.first(count),
                std::span{destination_ids}.first(count), std::span{slots}.first(count), added, false,
                completed, memory);
            count = 0;
        };
        for (const auto source_id : input.modified()) {
            const auto *found = mapping.find(source_id);
            if (found == nullptr)
                continue;
            source_ids[count] = source_id;
            destination_ids[count] = found->id;
            slots[count] = found->slot;
            if (++count == source_ids.size())
                flush();
        }
        flush();
        return changed;
    });
}

template <cell_type T> struct FrameLeafStorage {
    NativeColumnData<T> cells;
    ColumnStorage<T> column;
};

template <cell_type T> struct FrameViewLeafStorage {
    ColumnStorage<T> column;
    RuntimeFrameViewOutputStorage::FieldState state;
};

template <cell_type T, bool Borrowed = false> class FrameLeafRuntimeType final : public ColumnSeriesRuntimeType<T> {
    using Storage = std::conditional_t<Borrowed, FrameViewLeafStorage<T>, FrameLeafStorage<T>>;

  public:
    explicit FrameLeafRuntimeType(const TimeSeriesType &type)
        : ColumnSeriesRuntimeType<T>{type, sizeof(Storage), alignof(Storage), true, true, true} {}

    ColumnSeriesView<T> input_view(const void *value) const noexcept override {
        return ColumnSeriesView<T>{static_cast<const Storage *>(value)->column};
    }
    void construct_initial_value(void *destination) const noexcept override {
        std::construct_at(static_cast<Storage *>(destination));
    }
    void destroy_value(void *value, allocator &memory) const noexcept override {
        auto &leaf = *static_cast<Storage *>(value);
        if constexpr (Borrowed) {
            leaf.state.modified_rows.release(memory.memory_resource());
        } else {
            release_frame_snapshot_storage<T>(&leaf.column, memory);
            leaf.cells.release(memory);
        }
        std::destroy_at(&leaf);
    }
};

struct FrameFieldLayout {
    const ScalarType *scalar{};
    const TimeSeriesType *series{};
    std::unique_ptr<TimeSeriesRuntimeType> runtime;
    const DictScalarType *dictionary{};
    const HierarchicalScalarType *bundle{};
    NativeFrameFieldLayout leaf;
    std::size_t leaf_column_offset{};
    std::vector<std::unique_ptr<FrameFieldLayout>> children;
    bool borrowed{};

    static std::unique_ptr<FrameFieldLayout> create(const ScalarType &scalar, bool borrowed = false);
    bool is_column() const noexcept { return dictionary == nullptr && bundle == nullptr; }
    void bind(void *value, const NativeRows &rows, const RowIdentity &identity) const noexcept;
    void bind_computed(void *value, RuntimeFrameViewOutputStorage &output) const noexcept;
    void reset(void *value, const TimeSeriesState &state, EvaluationTime time, allocator memory) const;
    void write(void *value, NativeRows &rows, row_id_t id, const ScalarData &source,
               bool adding, allocator memory, const RowIdentity *identity = nullptr) const;
    std::pair<item_id_t, bool> insert(void *value, const ScalarData &key, EvaluationTime time, allocator memory) const;
    void validate_view(void *, FrameFieldView, const FrameReadStorage &, RuntimeFrameViewOutputStorage &, bool) const;
    bool bind_view(void *, FrameFieldView, const FrameReadStorage &, RuntimeFrameViewOutputStorage &,
                   const FrameViewBinding &, util::index<> &, bool, bool, EvaluationTime, allocator) const;
    void invalidate_view(void *, RuntimeFrameViewOutputStorage &, EvaluationTime, allocator) const;

    void initialize_valid(void *value, EvaluationTime time, allocator memory) const {
        if (is_column())
            return;
        if (dictionary != nullptr)
            prepare_dictionary(value, time, memory);
        each_child(value, [&](item_id_t id) {
            const auto item = runtime->item(value, id);
            children[dictionary == nullptr ? id : 0]->initialize_valid(item.value, time, memory);
            publish_child(value, id, time, memory);
        });
    }

    template <typename Function> void each_child(void *value, Function &&function) const {
        runtime->for_each_item_id(value, &function, [](void *context, item_id_t id) {
            (*static_cast<std::remove_reference_t<Function> *>(context))(id);
        });
    }
    template <typename Function> void each_leaf(void *value, Function &&function) const {
        if (is_column()) {
            function(*this, value);
            return;
        }
        auto visit = [&](item_id_t id) {
            const auto child = runtime->item(value, id);
            children[dictionary == nullptr ? id : 0]->each_leaf(child.value, function);
        };
        each_child(value, visit);
        if (dictionary != nullptr) {
            const auto &keys = static_cast<const hg::details::time_series_dict_storage *>(value)->key_storage();
            for (const auto id : keys.value.removed())
                visit(id);
        }
    }
    void publish_child(void *value, item_id_t id, EvaluationTime time, allocator memory) const {
        const auto item = runtime->item(value, id);
        const auto was_valid = item.last_updated.valid();
        item.last_updated.publish(time);
        static_cast<void>(runtime->mark_item_modified(value, id, time, was_valid, memory));
    }
    void prepare_dictionary(void *value, EvaluationTime time, allocator memory) const {
        const auto &dict = static_cast<const hg::details::TimeSeriesDictionaryRuntimeType &>(*runtime);
        const auto &key = dict.key_runtime_type();
        const auto &item = dict.item_runtime_type();
        static_cast<hg::details::time_series_dict_storage *>(value)->reset_change_tracking(
            time, key, {key.size(), key.alignment()}, item, hg::details::contained_time_series_layout(item),
            hg::details::contained_time_series_value_offset(item), memory);
        auto &keys = static_cast<hg::details::time_series_dict_storage *>(value)->key_storage();
        if (!keys.last_updated.valid())
            keys.last_updated.publish(time);
    }
    struct Bound {
        const FrameFieldLayout &layout;
        void *value;
    };
    Bound resolve(void *value, std::span<const item_id_t> path) const {
        if (path.empty())
            return {*this, value};
        if (is_column() || (dictionary == nullptr && path.front() >= children.size()))
            throw std::out_of_range{"frame group child index"};
        if (dictionary != nullptr &&
            !static_cast<const hg::details::TimeSeriesDictionaryRuntimeType &>(*runtime).key_live(value, path.front()))
            throw std::out_of_range{"frame dictionary group item"};
        const auto item = runtime->item(value, path.front());
        return children[dictionary == nullptr ? path.front() : 0]->resolve(item.value, path.subspan(1));
    }
    void publish_path(void *value, std::span<const item_id_t> path, EvaluationTime time, allocator memory) const {
        if (path.empty())
            return;
        if (dictionary != nullptr)
            prepare_dictionary(value, time, memory);
        const auto item = runtime->item(value, path.front());
        children[dictionary == nullptr ? path.front() : 0]->publish_path(item.value, path.subspan(1), time, memory);
        publish_child(value, path.front(), time, memory);
    }
    void snapshot(void *value, FrameFieldView source, std::size_t size, allocator memory) const {
        const auto time = MIN_DT + EvaluationTime::duration{1};
        if (is_column()) {
            visit_cell_type(*scalar, [&]<typename T>(std::type_identity<T>) {
                const auto input = static_cast<const ColumnSeriesRuntimeType<T> &>(source.runtime_type())
                                       .input_view(source.data());
                const auto binding = frame_column_read_binding<T>(&input.scalar_storage());
                auto *column = static_cast<std::byte *>(value) + leaf_column_offset;
                auto *copy = leaf.copy_snapshot_column(binding, size, memory);
                leaf.release_snapshot_storage(column, memory);
                leaf.install_snapshot_column(column, copy);
            });
            return;
        }
        if (dictionary != nullptr) {
            source.for_each_key([&](const ScalarData &key) {
                const auto [id, inserted] = insert(value, key, time, memory);
                const auto item = runtime->item(value, id);
                children.front()->snapshot(item.value, source.at(key), size, memory);
                publish_child(value, id, time, memory);
            });
            return;
        }
        for (auto index = item_id_t{}; index != children.size(); ++index) {
            const auto item = runtime->item(value, index);
            children[index]->snapshot(item.value, source.field(index), size, memory);
            publish_child(value, index, time, memory);
        }
    }
    void erase_row(void *value, row_id_t slot, row_id_t id, EvaluationTime time, allocator memory) const {
        if (is_column()) {
            leaf.erase(value, slot, id, memory);
            return;
        }
        if (dictionary != nullptr)
            prepare_dictionary(value, time, memory);
        each_child(value, [&](item_id_t index) {
            const auto item = runtime->item(value, index);
            children[dictionary == nullptr ? index : 0]->erase_row(item.value, slot, id, time, memory);
            publish_child(value, index, time, memory);
        });
        if (dictionary != nullptr) {
            const auto &keys = static_cast<const hg::details::time_series_dict_storage *>(value)->key_storage();
            for (const auto index : keys.value.removed()) {
                const auto item = runtime->item(value, index);
                children.front()->each_leaf(item.value, [&](const FrameFieldLayout &layout, void *leaf) {
                    layout.leaf.erase(leaf, slot, id, memory);
                });
            }
        }
    }
    bool erase_key(void *value, const ScalarData &key, EvaluationTime time, allocator memory) const {
        const auto &dict = static_cast<const hg::details::TimeSeriesDictionaryRuntimeType &>(*runtime);
        if (dict.find_item(value, key) == util::occupancy_index::npos)
            return false;
        prepare_dictionary(value, time, memory);
        const auto &key_runtime = dict.key_runtime_type();
        const auto &item = dict.item_runtime_type();
        auto &storage = *static_cast<hg::details::time_series_dict_storage *>(value);
        const auto result = storage.erase(key, key_runtime, {key_runtime.size(), key_runtime.alignment()}, item,
                                           hg::details::contained_time_series_layout(item),
                                           hg::details::contained_time_series_value_offset(item), memory);
        storage.key_storage().last_updated.publish(time);
        return result.position != util::occupancy_index::npos;
    }
    void synchronize(void *value, FrameFieldView source, EvaluationTime time, allocator memory) const {
        if (is_column())
            return;
        if (dictionary == nullptr) {
            for (auto index = item_id_t{}; index != children.size(); ++index) {
                const auto item = runtime->item(value, index);
                children[index]->synchronize(item.value, source.field(index), time, memory);
            }
            return;
        }
        prepare_dictionary(value, time, memory);
        const auto &input = static_cast<const hg::details::TimeSeriesDictionaryRuntimeType &>(source.runtime_type());
        const auto &output = static_cast<const hg::details::TimeSeriesDictionaryRuntimeType &>(*runtime);
        auto removed = std::vector<item_id_t>{};
        each_child(value, [&](item_id_t id) {
            if (input.find_item(source.data(), output.key_data(value, id)) == util::occupancy_index::npos)
                removed.push_back(id);
        });
        for (const auto id : removed)
            static_cast<void>(erase_key(value, output.key_data(value, id), time, memory));
        source.for_each_key([&](const ScalarData &key) {
            const auto [id, inserted] = insert(value, key, time, memory);
            const auto item = runtime->item(value, id);
            children.front()->synchronize(item.value, source.at(key), time, memory);
        });
    }
    void add_copy(void *value, FrameFieldView source, std::span<const row_id_t> source_ids,
                  std::span<const row_id_t> slots, const NativeRows &rows, const RowIdentity &identity,
                  EvaluationTime time, allocator memory) const {
        if (is_column()) {
            auto completed = std::size_t{};
            copy_frame_leaf_batch(leaf, value, source, source_ids, {}, slots, rows.added(), true,
                                   completed, memory);
            bind(value, rows, identity);
            return;
        }
        each_child(value, [&](item_id_t index) {
            const auto item = runtime->item(value, index);
            const auto input = dictionary == nullptr ? source.field(index) :
                source.at(static_cast<const hg::details::TimeSeriesDictionaryRuntimeType &>(*runtime)
                              .key_data(value, index));
            children[dictionary == nullptr ? index : 0]->add_copy(item.value, input, source_ids, slots,
                                                                  rows, identity, time, memory);
            publish_child(value, index, time, memory);
        });
    }
    template <typename Record>
    bool copy_changes(void *value, FrameFieldView source, const FrameCopyRows &mapping,
                       const NativeRows &rows, const RowIdentity &identity, EvaluationTime time,
                       Record &&record, allocator memory) const {
        if (is_column()) {
            const auto changed = copy_frame_leaf_changes(leaf, value, source, mapping, rows.added(), record, memory);
            if (changed)
                bind(value, rows, identity);
            return changed;
        }
        auto changed = false;
        if (dictionary != nullptr) {
            const auto &input = static_cast<const hg::details::TimeSeriesDictionaryRuntimeType &>(source.runtime_type());
            auto remove = [&](item_id_t id) {
                changed = erase_key(value, input.key_data(source.data(), id), time, memory) || changed;
            };
            input.for_each_removed(source.last_updated(), source.data(), &remove, [](void *context, item_id_t id) {
                (*static_cast<decltype(remove) *>(context))(id);
            });
        }
        auto copy_child = [&](TimeSeriesRuntimeType::ModifiedItem input) {
            auto id = input.id;
            auto inserted = false;
            if (dictionary != nullptr) {
                const auto &dict = static_cast<const hg::details::TimeSeriesDictionaryRuntimeType &>(source.runtime_type());
                if (id == hg::key_set_item_id ||
                    !dict.key_live(source.data(), id))
                    return;
                const auto key = dict.key_data(source.data(), id);
                const auto &output = static_cast<const hg::details::TimeSeriesDictionaryRuntimeType &>(*runtime);
                inserted = output.find_item(value, key) == util::occupancy_index::npos;
                id = insert(value, key, time, memory).first;
            }
            const auto item = runtime->item(value, id);
            const auto &child = *children[dictionary == nullptr ? id : 0];
            if (inserted)
                child.bind(item.value, rows, identity);
            if (child.copy_changes(item.value, {*input.runtime_type, input.value, *input.last_updated}, mapping,
                                    rows, identity, time, record, memory) || inserted) {
                publish_child(value, id, time, memory);
                changed = true;
            }
        };
        source.runtime_type().for_each_modified_item(source.last_updated(), source.data(), source.last_updated().time(),
            &copy_child, [](void *context, TimeSeriesRuntimeType::ModifiedItem item) {
                (*static_cast<decltype(copy_child) *>(context))(item);
            });
        return changed;
    }
};

const TimeSeriesType &frame_field_series_type(const ScalarType &scalar, GuaranteeParameter guarantee) {
    static thread_local auto path = std::vector<const ScalarType *>{};
    if (std::ranges::contains(path, &scalar))
        throw std::invalid_argument{"frame column groups require a finite schema"};
    path.push_back(&scalar);
    auto restore_path = util::scope_exit{[&]() noexcept { path.pop_back(); }};
    if (const auto *dict = type_cast<DictScalarType>(&scalar))
        return time_series_dictionary_type(dict->key_type(), frame_field_series_type(dict->mapped_type(), guarantee),
                                            guarantee);
    if (const auto *bundle = type_cast<HierarchicalScalarType>(&scalar)) {
        const auto *schema = dynamic_cast<const hg::Schema *>(&bundle->schema_type());
        if (schema == nullptr)
            throw std::invalid_argument{"frame bundle groups require a concrete schema"};
        auto fields = std::vector<SchemaField>{};
        for (const auto &field : schema->direct_fields()) {
            const auto *child = type_cast<ScalarType>(field.type);
            if (field.optional || child == nullptr)
                throw std::invalid_argument{"frame group fields must be present scalar declarations"};
            fields.push_back({field.name, &frame_field_series_type(*child, guarantee)});
        }
        const auto *base = schema->base() == nullptr ? nullptr :
            &static_cast<const TimeSeriesBundleType &>(frame_field_series_type(
                hg::details::canonical_hierarchical_scalar_type(*schema->base()), guarantee)).schema();
        const auto &projected = hg::schema(schema->name(), schema->identity(), base, fields,
                                            schema->direct_metadata(), schema->declaration_qualified_name(),
                                            std::vector<const Variable *>{schema->declared_variables().begin(),
                                                                         schema->declared_variables().end()},
                                            schema->bindings(), schema->is_local_cpp_type());
        return time_series_bundle_type(projected, guarantee);
    }
    return column_series_type(scalar, guarantee);
}

std::unique_ptr<FrameFieldLayout> FrameFieldLayout::create(const ScalarType &scalar, bool borrowed) {
    auto result = std::make_unique<FrameFieldLayout>();
    result->borrowed = borrowed;
    result->scalar = &scalar;
    result->series = &frame_field_series_type(scalar, TimeSeriesGuarantee::ordinary);
    result->dictionary = type_cast<DictScalarType>(&scalar);
    result->bundle = type_cast<HierarchicalScalarType>(&scalar);
    if (result->dictionary != nullptr) {
        result->children.push_back(create(result->dictionary->mapped_type(), borrowed));
        result->runtime = std::make_unique<hg::details::TimeSeriesDictionaryRuntimeType>(
            static_cast<const TimeSeriesDictionaryType &>(*result->series),
            resolve_default_scalar_runtime_type(result->dictionary->key_type()), *result->children.front()->runtime);
    } else if (result->bundle != nullptr) {
        const auto &schema = static_cast<const hg::Schema &>(result->bundle->schema_type());
        auto runtimes = std::vector<const TimeSeriesRuntimeType *>{};
        for (const auto &field : schema.fields()) {
            result->children.push_back(create(static_cast<const ScalarType &>(*field.type), borrowed));
            runtimes.push_back(result->children.back()->runtime.get());
        }
        result->runtime = std::make_unique<hg::details::RuntimeTimeSeriesBundleRuntimeType>(
            static_cast<const TimeSeriesBundleType &>(*result->series), runtimes);
    } else {
        result->leaf = native_frame_field_layout(scalar);
        visit_cell_type(scalar, [&]<typename T>(std::type_identity<T>) {
            if (borrowed) {
                result->runtime = std::make_unique<FrameLeafRuntimeType<T, true>>(*result->series);
                result->leaf_column_offset = offsetof(FrameViewLeafStorage<T>, column);
            } else {
                result->runtime = std::make_unique<FrameLeafRuntimeType<T>>(*result->series);
                result->leaf_column_offset = offsetof(FrameLeafStorage<T>, column);
            }
        });
    }
    return result;
}

void FrameFieldLayout::bind(void *value, const NativeRows &rows, const RowIdentity &identity) const noexcept {
    each_leaf(value, [&](const FrameFieldLayout &field, void *leaf) {
        field.leaf.bind_storage(static_cast<std::byte *>(leaf) + field.leaf_column_offset, leaf, rows, identity);
    });
}

void FrameFieldLayout::reset(void *value, const TimeSeriesState &state, EvaluationTime time, allocator memory) const {
    if (is_column()) {
        if (borrowed)
            visit_cell_type(*scalar, [&]<typename T>(std::type_identity<T>) {
                static_cast<FrameViewLeafStorage<T> *>(value)->state.modified_rows.clear();
            });
        else
            leaf.reset(value);
        return;
    }
    auto reset_child = [&](const TimeSeriesRuntimeType::ModifiedItem &item) {
        if (dictionary != nullptr && (item.id == hg::key_set_item_id ||
            !static_cast<const hg::details::TimeSeriesDictionaryRuntimeType &>(*runtime).key_live(value, item.id)))
            return;
        children[dictionary == nullptr ? item.id : 0]->reset(
            const_cast<void *>(item.value), *item.last_updated, time, memory);
    };
    runtime->for_each_modified_item(state, value, state.time(), &reset_child,
        [](void *context, TimeSeriesRuntimeType::ModifiedItem item) {
        (*static_cast<decltype(reset_child) *>(context))(item);
    });
    if (dictionary != nullptr)
        prepare_dictionary(value, time, memory);
}

std::pair<item_id_t, bool> FrameFieldLayout::insert(void *value, const ScalarData &key, EvaluationTime time,
                                    allocator memory) const {
    const auto &dict = static_cast<const hg::details::TimeSeriesDictionaryRuntimeType &>(*runtime);
    const auto &key_runtime = dict.key_runtime_type();
    const auto &item = dict.item_runtime_type();
    prepare_dictionary(value, time, memory);
    auto &storage = *static_cast<hg::details::time_series_dict_storage *>(value);
    const auto result = storage.item(key, key_runtime, {key_runtime.size(), key_runtime.alignment()}, item,
                                     hg::details::contained_time_series_layout(item),
                                     hg::details::contained_time_series_value_offset(item), memory);
    if (result.change == hg::details::time_series_set_change::added) {
        storage.key_storage().last_updated.publish(time);
    } else if (result.change == hg::details::time_series_set_change::restored) {
        storage.mark_item_resurrected(result.position, time, memory);
    }
    const auto inserted = result.change == hg::details::time_series_set_change::added ||
                          result.change == hg::details::time_series_set_change::restored;
    if (inserted) {
        const auto child = runtime->item(value, result.position);
        children.front()->initialize_valid(child.value, time, memory);
    }
    return {result.position, inserted};
}

void FrameFieldLayout::write(void *value, NativeRows &rows, row_id_t id, const ScalarData &source,
                            bool adding, allocator memory, const RowIdentity *identity) const {
    const auto time = rows.change_time();
    if (is_column()) {
        visit_cell_type(*scalar, [&]<typename T>(std::type_identity<T>) {
            auto cell = std::optional<cell_value_t<T>>{};
            if (!source.empty())
                cell = hg::details::scalar_data_value<T>(source);
            if (adding)
                leaf.add(value, rows, id, &cell, memory);
            else
                leaf.set(value, rows, id, &cell, memory);
        });
        if (identity != nullptr)
            bind(value, rows, *identity);
        return;
    }
    if (dictionary == nullptr) {
        const auto *input = source.empty() ? nullptr :
            &static_cast<const HierarchicalScalarRuntimeType &>(source.runtime_type());
        for (auto index = item_id_t{}; index != children.size(); ++index) {
            const auto present = input != nullptr && input->field_present(source, index);
            if (!adding && input != nullptr && !present)
                continue;
            const auto item = runtime->item(value, index);
            children[index]->write(item.value, rows, id,
                                    present ? input->field(source, index) : ScalarData{}, adding, memory, identity);
            publish_child(value, index, time, memory);
        }
        return;
    }
    prepare_dictionary(value, time, memory);
    if (adding || source.empty()) {
        each_child(value, [&](item_id_t index) {
            const auto item = runtime->item(value, index);
            children.front()->write(item.value, rows, id, {}, adding, memory, identity);
            publish_child(value, index, time, memory);
        });
    }
    if (source.empty())
        return;
    const auto &input = static_cast<const ScalarDictRuntimeType &>(source.runtime_type());
    struct Entries {
        const FrameFieldLayout &layout;
        void *value;
        NativeRows &rows;
        row_id_t id;
        allocator memory;
        const RowIdentity *identity;
    } entries{*this, value, rows, id, memory, identity};
    input.for_each(source.data(), &entries, [](void *context, ScalarDictRuntimeType::Entry entry) {
        const auto &work = *static_cast<Entries *>(context);
        const auto [position, inserted] = work.layout.insert(work.value, entry.key.runtime_type.borrow(entry.key.data),
                                                 work.rows.change_time(), work.memory);
        const auto item = work.layout.runtime->item(work.value, position);
        work.layout.children.front()->write(item.value, work.rows, work.id,
                                              entry.value.runtime_type.borrow(entry.value.data), false, work.memory, work.identity);
        work.layout.publish_child(work.value, position, work.rows.change_time(), work.memory);
    });
}

void FrameFieldStorage::initialize(const FrameFieldLayout &layout, void *value, const NativeRows &rows,
                                   const RowIdentity &identity) noexcept {
    this->layout = &layout;
    value_offset = static_cast<std::byte *>(value) - reinterpret_cast<std::byte *>(this);
    rows_offset = reinterpret_cast<const std::byte *>(&rows) - reinterpret_cast<const std::byte *>(this);
    identity_offset = reinterpret_cast<const std::byte *>(&identity) - reinterpret_cast<const std::byte *>(this);
    layout.runtime->construct_initial_value(value);
}

void FrameFieldLayout::bind_computed(void *value, RuntimeFrameViewOutputStorage &output) const noexcept {
    each_leaf(value, [&](const FrameFieldLayout &field, void *leaf) {
        auto *column = static_cast<std::byte *>(leaf) + field.leaf_column_offset;
        field.leaf.bind_computed_storage(column, leaf, output.computed_rows(&output)->slots(), output.output_rows(),
            &output.added_rows, field.leaf.modified(leaf), &output.removed_rows, output.delta_time,
            output.cycle_start_domain);
        field.leaf.bind_identity(column, output.row_identity);
    });
}

void FrameFieldStorage::bind_computed(RuntimeFrameViewOutputStorage &output) const noexcept {
    layout->bind_computed(value(), output);
}

void FrameFieldStorage::initialize_valid(EvaluationTime time, allocator memory) {
    layout->initialize_valid(value(), time, memory);
}

void FrameFieldStorage::reset(const TimeSeriesState &state, EvaluationTime time, allocator memory) {
    modified.clear();
    layout->reset(value(), state, time, memory);
}

void FrameFieldStorage::copy_snapshot(FrameFieldView source, std::size_t size, allocator memory) {
    layout->snapshot(value(), source, size, memory);
}

void FrameFieldStorage::initialize_view(const FrameFieldLayout &field_layout, void *field_value) noexcept {
    layout = &field_layout;
    value_offset = static_cast<std::byte *>(field_value) - reinterpret_cast<std::byte *>(this);
}

void FrameFieldStorage::validate_view(FrameFieldView source, const FrameReadStorage &input,
                                     RuntimeFrameViewOutputStorage &output, bool refresh_all) const {
    layout->validate_view(value(), source, input, output, refresh_all);
}

bool FrameFieldStorage::bind_view(FrameFieldView source, const FrameReadStorage &input,
                                 RuntimeFrameViewOutputStorage &output, const FrameViewBinding &binding,
                                 util::index<> &modified, bool refresh_all, bool rows_changed,
                                 EvaluationTime time, allocator memory) {
    return layout->bind_view(value(), source, input, output, binding, modified, refresh_all, rows_changed,
                             time, memory);
}

void FrameFieldStorage::invalidate_view(RuntimeFrameViewOutputStorage &output, EvaluationTime time, allocator memory) {
    layout->invalidate_view(value(), output, time, memory);
}

void FrameFieldLayout::validate_view(void *value, FrameFieldView source, const FrameReadStorage &input,
                                     RuntimeFrameViewOutputStorage &output, bool refresh_all) const {
    const auto source_modified = input.modified && source.last_updated().time() == input.last_updated;
    if (!series->accepts(source.type()))
        throw std::invalid_argument{"frame group view does not match its resolved schema"};
    if (is_column()) {
        visit_cell_type(*scalar, [&]<typename T>(std::type_identity<T>) {
            const auto view = static_cast<const ColumnSeriesRuntimeType<T> &>(source.runtime_type()).input_view(source.data());
            const auto binding = frame_column_read_binding<T>(&view.scalar_storage());
            const auto empty = RuntimeFrameViewOutputStorage::FieldState{};
            const auto &state = value == nullptr ? empty : static_cast<FrameViewLeafStorage<T> *>(value)->state;
            output.validate_column_binding(leaf, state, binding, input, false, refresh_all);
        });
        return;
    }
    if (dictionary == nullptr) {
        for (auto id = item_id_t{}; id != children.size(); ++id)
            if (refresh_all || value == nullptr ||
                (source_modified &&
                 source.runtime_type().item_updated(source.last_updated(), source.data(), id)))
                children[id]->validate_view(value == nullptr ? nullptr : runtime->item(value, id).value,
                                            source.field(id), input, output, refresh_all);
        return;
    }
    const auto &dict = static_cast<const hg::details::TimeSeriesDictionaryRuntimeType &>(*runtime);
    const auto &source_dict = static_cast<const hg::details::TimeSeriesDictionaryRuntimeType &>(source.runtime_type());
    refresh_all |= source_modified && source_dict.has_item_id_remapping(source.data());
    const auto validate_key = [&](const ScalarData &key, FrameFieldView child) {
        const auto id = value == nullptr ? util::occupancy_index::npos : dict.find_item(value, key);
        children.front()->validate_view(id == util::occupancy_index::npos ? nullptr : runtime->item(value, id).value,
                                         child, input, output, refresh_all);
    };
    if (refresh_all || value == nullptr) {
        source.for_each_key([&](const ScalarData &key) { validate_key(key, source.at(key)); });
    } else if (source_modified) {
        auto validate = [&](TimeSeriesRuntimeType::ModifiedItem item) {
            if (item.id != hg::key_set_item_id && source_dict.key_live(source.data(), item.id))
                validate_key(source_dict.key_data(source.data(), item.id),
                             {*item.runtime_type, item.value, *item.last_updated});
        };
        source_dict.for_each_modified_item(source.last_updated(), source.data(), input.last_updated,
            &validate, [](void *context, TimeSeriesRuntimeType::ModifiedItem item) {
                (*static_cast<decltype(validate) *>(context))(item);
            });
    }
}

bool FrameFieldLayout::bind_view(void *value, FrameFieldView source, const FrameReadStorage &input,
                                RuntimeFrameViewOutputStorage &output, const FrameViewBinding &row_binding,
                                util::index<> &modified, bool refresh_all, bool rows_changed,
                                EvaluationTime time, allocator memory) const {
    const auto source_modified = input.modified && source.last_updated().time() == input.last_updated;
    if (is_column()) {
        return visit_cell_type(*scalar, [&]<typename T>(std::type_identity<T>) {
            auto &destination = *static_cast<FrameViewLeafStorage<T> *>(value);
            const auto view = static_cast<const ColumnSeriesRuntimeType<T> &>(source.runtime_type()).input_view(source.data());
            const auto binding = FrameViewColumnSource{
                .binding = frame_column_read_binding<T>(&view.scalar_storage()),
                .modified_rows = &view.modified(),
                .modified = source_modified,
                .last_updated = source.last_updated().time(), .change_time = view.change_time()};
            return output.bind_column_view<true>(leaf, destination.state, &destination.column, &binding, row_binding,
                                            refresh_all, memory, &modified);
        });
    }
    auto changed = refresh_all;
    const auto bind_child = [&](item_id_t output_id, FrameFieldView child_source, bool inserted) {
        const auto child = runtime->item(value, output_id);
        const auto &child_layout = *children[dictionary == nullptr ? output_id : 0];
        if (child_layout.bind_view(child.value, child_source, input, output, row_binding, modified,
                                    refresh_all || inserted, rows_changed, time, memory) || inserted) {
            publish_child(value, output_id, time, memory);
            changed = true;
        }
    };
    if (dictionary == nullptr) {
        for (auto id = item_id_t{}; id != children.size(); ++id)
            if (refresh_all || rows_changed ||
                (source_modified &&
                 source.runtime_type().item_updated(source.last_updated(), source.data(), id)))
                bind_child(id, source.field(id), false);
        return changed;
    }

    prepare_dictionary(value, time, memory);
    const auto &dict = static_cast<const hg::details::TimeSeriesDictionaryRuntimeType &>(*runtime);
    const auto &source_dict = static_cast<const hg::details::TimeSeriesDictionaryRuntimeType &>(source.runtime_type());
    refresh_all |= source_modified && source_dict.has_item_id_remapping(source.data());
    auto &storage = *static_cast<hg::details::time_series_dict_storage *>(value);
    const auto erase_key = [&](const ScalarData &key) {
        const auto &key_runtime = dict.key_runtime_type();
        const auto &item_runtime = dict.item_runtime_type();
        const auto result = storage.erase(key, key_runtime, {key_runtime.size(), key_runtime.alignment()},
                                          item_runtime, hg::details::contained_time_series_layout(item_runtime),
                                          hg::details::contained_time_series_value_offset(item_runtime), memory);
        if (result.change != hg::details::time_series_set_change::none) {
            storage.key_storage().last_updated.publish(time);
            changed = true;
        }
    };
    if (refresh_all) {
        auto id = dict.next_item_id({}, value, hg::details::TimeSeriesDictionaryRuntimeType::ItemRange::current, 0);
        while (id != util::occupancy_index::npos) {
            const auto next = dict.next_item_id({}, value, hg::details::TimeSeriesDictionaryRuntimeType::ItemRange::current, id + 1);
            const auto key = dict.key_data(value, id);
            if (source_dict.find_item(source.data(), key) == util::occupancy_index::npos)
                erase_key(key);
            id = next;
        }
    } else if (source_modified) {
        auto remove = [&](item_id_t id) { erase_key(source_dict.key_data(source.data(), id)); };
        source_dict.for_each_removed(source.last_updated(), source.data(), &remove, [](void *context, item_id_t id) {
            (*static_cast<decltype(remove) *>(context))(id);
        });
    }
    const auto bind_key = [&](const ScalarData &key, FrameFieldView child) {
        const auto [id, inserted] = insert(value, key, time, memory);
        bind_child(id, child, inserted);
        changed |= inserted;
    };
    if (refresh_all || rows_changed) {
        source.for_each_key([&](const ScalarData &key) { bind_key(key, source.at(key)); });
    } else if (source_modified) {
        auto update = [&](TimeSeriesRuntimeType::ModifiedItem item) {
            if (item.id == hg::key_set_item_id || !source_dict.key_live(source.data(), item.id))
                return;
            bind_key(source_dict.key_data(source.data(), item.id), {*item.runtime_type, item.value, *item.last_updated});
        };
        source_dict.for_each_modified_item(source.last_updated(), source.data(), input.last_updated,
            &update, [](void *context, TimeSeriesRuntimeType::ModifiedItem item) {
                (*static_cast<decltype(update) *>(context))(item);
            });
    }
    return changed;
}

void FrameFieldLayout::invalidate_view(void *value, RuntimeFrameViewOutputStorage &output,
                                       EvaluationTime time, allocator memory) const {
    if (is_column()) {
        visit_cell_type(*scalar, [&]<typename T>(std::type_identity<T>) {
            auto &destination = *static_cast<FrameViewLeafStorage<T> *>(value);
            destination.state.modified_rows.clear();
            destination.state.mapping = {};
            leaf.invalidate_view_storage(&destination.column, &output.added_rows, &destination.state.modified_rows,
                                          &output.removed_rows, time, output.cycle_start_domain);
        });
        return;
    }
    if (dictionary != nullptr)
        prepare_dictionary(value, time, memory);
    each_child(value, [&](item_id_t id) {
        const auto child = runtime->item(value, id);
        children[dictionary == nullptr ? id : 0]->invalidate_view(child.value, output, time, memory);
    });
}

NativeFrameFieldLayout native_frame_group_view_layout(const ScalarType &scalar) {
    static util::static_storage<std::unordered_map<const ScalarType *, std::unique_ptr<FrameFieldLayout>>> cache;
    auto &owned = cache.get()[&scalar];
    if (owned == nullptr)
        owned = FrameFieldLayout::create(scalar, true);
    auto result = native_frame_group_layout(scalar);
    result.structure = owned.get();
    result.column_runtime = owned->runtime.get();
    result.column_storage_size = owned->runtime->value_size();
    result.column_storage_alignment = owned->runtime->value_alignment();
    return result;
}

NativeFrameFieldLayout native_frame_group_layout(const ScalarType &scalar) {
    static util::static_storage<std::unordered_map<const ScalarType *, std::unique_ptr<FrameFieldLayout>>> cache;
    auto &owned = cache.get()[&scalar];
    if (owned == nullptr)
        owned = FrameFieldLayout::create(scalar);
    const auto &layout = *owned;
    auto result = NativeFrameFieldLayout{};
    result.cell_type = &scalar;
    result.column_runtime = layout.runtime.get();
    result.native_size = sizeof(FrameFieldStorage);
    result.native_alignment = alignof(FrameFieldStorage);
    result.child_state_size = sizeof(TimeSeriesState);
    result.child_state_alignment = alignof(TimeSeriesState);
    result.column_storage_size = layout.runtime->value_size();
    result.column_storage_alignment = layout.runtime->value_alignment();
    result.structure = &layout;
    result.construct = [](void *value) noexcept { std::construct_at(static_cast<FrameFieldStorage *>(value)); };
    result.destroy = [](void *value) noexcept { std::destroy_at(static_cast<FrameFieldStorage *>(value)); };
    result.destroy_storage = [](void *) noexcept {};
    result.release = [](void *value, allocator memory) {
        auto &group = *static_cast<FrameFieldStorage *>(value);
        group.layout->runtime->destroy_value(group.value(), memory);
        group.modified.release(memory.memory_resource());
    };
    result.bind_storage = [](void *value, const void *field, const NativeRows &rows,
                              const RowIdentity &identity) noexcept {
        const auto &group = *static_cast<const FrameFieldStorage *>(field);
        group.layout->bind(value, rows, identity);
    };
    result.add_batch = [](void *field, std::span<const row_id_t> slots, const ColumnBatch<> &, allocator memory) {
        const auto &group = *static_cast<FrameFieldStorage *>(field);
        group.layout->each_leaf(group.value(), [&](const FrameFieldLayout &layout, void *leaf) {
            const auto width = visit_cell_type(*layout.scalar, []<typename Cell>(std::type_identity<Cell>) {
                return packed_column_value<Cell> ? std::size_t{1} : sizeof(cell_stored_t<Cell>) * 8;
            });
            const auto batch = ColumnBatch<>{0, slots.size(), nullptr, 0, width,
                                            ColumnBatchValidity::all_invalid()};
            layout.leaf.add_batch(leaf, slots, batch, memory);
        });
    };
    result.add = [](void *field, NativeRows &rows, row_id_t id, const void *value, allocator memory) {
        auto &group = *static_cast<FrameFieldStorage *>(field);
        auto rollback = util::scope_exit{[&]() noexcept {
            group.layout->each_leaf(group.value(), [&](const FrameFieldLayout &layout, void *leaf) {
                layout.leaf.erase(leaf, rows.slot_of(id), id, memory);
            });
            group.modified.reset(id);
        }};
        group.modified.set(id, memory.memory_resource());
        const auto source = value == nullptr ? ScalarData{} : *static_cast<const ScalarData *>(value);
        group.layout->write(group.value(), rows, id, source, true, memory,
                            &group.identity());
        rollback.release();
    };
    result.set = [](void *field, NativeRows &rows, row_id_t id, const void *value, allocator memory) {
        auto &group = *static_cast<FrameFieldStorage *>(field);
        group.modified.set(id, memory.memory_resource());
        group.layout->write(group.value(), rows, id, *static_cast<const ScalarData *>(value), false, memory,
                            &group.identity());
    };
    result.erase = [](void *field, row_id_t slot, row_id_t id, allocator memory) {
        auto &group = *static_cast<FrameFieldStorage *>(field);
        group.modified.reset(id);
        group.layout->erase_row(group.value(), slot, id, group.rows().change_time(), memory);
    };
    result.prepare_relocation = [](void *field, row_id_t source, row_id_t destination, std::uint32_t count,
                                    allocator memory) {
        const auto &group = *static_cast<FrameFieldStorage *>(field);
        group.layout->each_leaf(group.value(), [&](const FrameFieldLayout &layout, void *leaf) {
            layout.leaf.prepare_relocation(leaf, source, destination, count, memory);
        });
    };
    result.relocate = [](void *field, row_id_t source, row_id_t destination, std::uint32_t count) noexcept {
        const auto &group = *static_cast<FrameFieldStorage *>(field);
        group.layout->each_leaf(group.value(), [&](const FrameFieldLayout &layout, void *leaf) {
            layout.leaf.relocate(leaf, source, destination, count);
        });
    };
    result.block_end = [](const void *field, row_id_t slot) noexcept {
        const auto &group = *static_cast<const FrameFieldStorage *>(field);
        auto end = std::numeric_limits<std::uint64_t>::max();
        group.layout->each_leaf(group.value(), [&](const FrameFieldLayout &layout, void *leaf) {
            end = std::min(end, layout.leaf.block_end(leaf, slot));
        });
        return end;
    };
    result.modified = [](const void *value) noexcept -> const util::index<> * {
        return &static_cast<const FrameFieldStorage *>(value)->modified;
    };
    return result;
}

} // namespace hg::frame::details

namespace hg::frame {

bool NativeFrameStorage::copy_structured(const FrameReadStorage &input, EvaluationTime time, allocator memory,
                                          bool full_copy) {
    reserve_changed_columns(memory);
    begin_cycle(time, memory);
    if (full_copy) {
        clear(time, memory);
        copy_source_domain_ = input.rows.identity;
        for (auto index = std::size_t{}; index != layout_->fields.size(); ++index) {
            const auto &field = layout_->fields[index];
            if (field.structure == nullptr)
                continue;
            auto &group = *static_cast<details::FrameFieldStorage *>(native_field(index));
            field.structure->synchronize(group.value(), input.field(index), time, memory);
            field.structure->bind(group.value(), rows_, row_identity_);
        }
    } else if (input.removed != nullptr) {
        for (const auto source_id : *input.removed) {
            const auto *mapped = copied_rows_.find(source_id);
            if (mapped == nullptr)
                continue;
            const auto id = *mapped;
            copied_rows_.erase(source_id, memory.memory_resource());
            erase(id, time, memory);
        }
    }

    const auto add_rows = [&](auto &&visit) {
        auto source_ids = std::array<row_id_t, 256>{};
        auto destination_ids = std::array<row_id_t, 256>{};
        auto count = std::size_t{};
        const auto flush = [&]() {
            if (count == 0)
                return;
            const auto sources = std::span{source_ids}.first(count);
            const auto ids = std::span{destination_ids}.first(count);
            add_batch_impl(ids, time, memory, [&](std::size_t first, std::span<const row_id_t> slots,
                                                  std::size_t size) {
                for (auto index = std::size_t{}; index != layout_->fields.size(); ++index) {
                    const auto &field = layout_->fields[index];
                    if (field.structure != nullptr) {
                        auto &group = *static_cast<details::FrameFieldStorage *>(native_field(index));
                        field.structure->add_copy(group.value(), input.field(index), sources.subspan(first, size),
                                                  slots, rows_, row_identity_, time, memory);
                    } else {
                        auto completed = std::size_t{};
                        details::copy_frame_leaf_batch(field, native_field(index), input.field(index),
                            sources.subspan(first, size), {}, slots, rows_.added(), true, completed, memory);
                    }
                }
            });
            for (auto position = std::size_t{}; position != count; ++position)
                map_source_row(source_ids[position], destination_ids[position], memory);
            count = 0;
        };
        visit([&](row_id_t id) {
            source_ids[count++] = id;
            if (count == source_ids.size())
                flush();
        });
        flush();
    };
    if (full_copy) {
        add_rows([&](auto &&visit) {
            if (input.rows.identity == nullptr) {
                for (auto position = std::size_t{}; position != input.size; ++position)
                    visit(static_cast<row_id_t>(position));
            } else {
                input.rows.each(visit);
            }
        });
        publish_all_columns(time, memory);
        mark_valid();
        return true;
    }

    auto mapping = details::FrameCopyRows{};
    auto release_mapping = util::scope_exit{[&]() noexcept { mapping.release(memory.memory_resource()); }};
    const auto map_modified = [&](row_id_t source_id) {
        if (!input.rows.has(source_id) || (input.added != nullptr && input.added->contains(source_id)))
            return;
        const auto *id = copied_rows_.find(source_id);
        if (id == nullptr)
            throw std::logic_error{"frame copy row mapping is missing; a full copy is required"};
        mapping.try_emplace(source_id, memory.memory_resource(), details::FrameCopyRow{*id, rows_.slot_of(*id)});
    };
    if (input.changed != nullptr) {
        for (const auto id : *input.changed)
            map_modified(id);
    } else {
        for (auto index = std::size_t{}; index != layout_->fields.size(); ++index)
            if (const auto *modified = input.modified_at(index))
                for (const auto id : *modified)
                    if (!mapping.contains(id))
                        map_modified(id);
    }
    for (auto index = std::size_t{}; index != layout_->fields.size(); ++index) {
        if (!input.has_changed_column(index))
            continue;
        const auto &field = layout_->fields[index];
        auto record = [&](row_id_t id) {
            changed_.set(id, memory.memory_resource());
            if (field.structure != nullptr)
                static_cast<details::FrameFieldStorage *>(native_field(index))->modified.set(id, memory.memory_resource());
        };
        if (field.structure != nullptr) {
            auto &group = *static_cast<details::FrameFieldStorage *>(native_field(index));
            field.structure->copy_changes(group.value(), input.field(index), mapping, rows_, row_identity_,
                                           time, record, memory);
        } else {
            details::copy_frame_leaf_changes(field, native_field(index), input.field(index), mapping,
                                              rows_.added(), record, memory);
        }
        publish_column(index, time, memory);
    }
    if (input.added != nullptr && !input.added->empty()) {
        add_rows([&](auto &&visit) {
            for (const auto id : *input.added)
                if (input.rows.has(id) && !copied_rows_.contains(id))
                    visit(id);
        });
    }
    mark_valid();
    return true;
}

std::size_t NativeFrameStorage::field_index(std::size_t root, std::span<const item_id_t> path,
                                            util::symbol name) const {
    const auto &field = layout_->fields.at(root);
    if (field.structure == nullptr)
        throw std::invalid_argument{"frame field is a leaf column"};
    const auto &storage = *static_cast<const details::FrameFieldStorage *>(native_field(root));
    const auto bound = field.structure->resolve(storage.value(), path);
    const auto *bundle = type_cast<TimeSeriesBundleType>(bound.layout.series);
    const auto index = bundle == nullptr ? std::optional<std::size_t>{} : bundle->find_item_index(name);
    if (!index)
        throw std::invalid_argument{"frame group has no child with the requested name"};
    return *index;
}

void NativeFrameStorage::set_field_batch(std::size_t root, std::span<const item_id_t> path,
                                        std::span<const row_id_t> ids, const ScalarType &cell_type,
                                        const void *batch, EvaluationTime time, allocator memory) {
    const auto &field = layout_->fields.at(root);
    if (field.structure == nullptr) {
        if (!path.empty())
            throw std::invalid_argument{"frame field is a leaf column"};
        visit_cell_type(cell_type, [&]<typename T>(std::type_identity<T>) {
            const auto column = FrameColumnBatch{root, *static_cast<const ColumnBatch<T> *>(batch)};
            set_batch(std::span{&column, 1}, ids, time, memory);
        });
        return;
    }
    auto &group = *static_cast<details::FrameFieldStorage *>(native_field(root));
    const auto bound = field.structure->resolve(group.value(), path);
    if (!bound.layout.is_column() || bound.layout.scalar != &cell_type)
        throw std::invalid_argument{"frame leaf batch type does not match its schema"};
    for (const auto id : ids)
        if (!rows_.contains(id))
            throw std::out_of_range{"frame row ID"};
    visit_cell_type(cell_type, [&]<typename T>(std::type_identity<T>) {
        const auto &input = *static_cast<const ColumnBatch<T> *>(batch);
        if (ids.size() != input.size)
            throw std::invalid_argument{"frame leaf batch length does not match its row IDs"};
        if (!input.has_values())
            for (auto position = std::size_t{}; position != input.size; ++position)
                if (input.is_valid(position))
                    throw std::invalid_argument{"frame batch has valid cells but no values"};
        if (ids.empty())
            return;
        reserve_changed_columns(memory);
        begin_cycle(time, memory);
        auto extent = row_id_t{};
        for (const auto id : ids)
            extent = std::max(extent, static_cast<row_id_t>(id + 1));
        changed_.grow(extent, memory.memory_resource());
        group.modified.grow(extent, memory.memory_resource());
        auto wrote = false;
        auto publish = util::scope_exit{[&]() noexcept {
            if (!wrote)
                return;
            bound.layout.bind(bound.value, rows_, row_identity_);
            field.structure->publish_path(group.value(), path, time, memory);
            publish_column(root, time, memory);
            mark_valid();
        }};
        auto slots = std::array<row_id_t, 256>{};
        for (auto first = std::size_t{}; first != ids.size();) {
            const auto count = std::min(slots.size(), ids.size() - first);
            const auto selected = ids.subspan(first, count);
            for (auto position = std::size_t{}; position != count; ++position)
                slots[position] = rows_.slot_of(selected[position]);
            const auto values = input.subspan(first, count);
            auto completed = std::size_t{};
            auto record = util::scope_exit{[&]() noexcept {
                for (auto position = std::size_t{}; position != completed; ++position) {
                    changed_.set(selected[position], memory.memory_resource());
                    group.modified.set(selected[position], memory.memory_resource());
                }
                wrote = wrote || completed != 0;
            }};
            bound.layout.leaf.set_batch_slots(bound.value, rows_.added(), selected,
                std::span{slots}.first(count), &values, {}, completed, memory);
            first += count;
        }
    });
}

void NativeFrameStorage::set_field(std::size_t root, std::span<const item_id_t> path, row_id_t id,
                                   const ScalarData &value, EvaluationTime time, allocator memory) {
    const auto &field = layout_->fields.at(root);
    if (!contains(id))
        throw std::out_of_range{"frame row ID"};
    if (field.structure == nullptr) {
        if (!path.empty())
            throw std::invalid_argument{"frame field is a leaf column"};
        visit_cell_type(*field.cell_type, [&]<typename T>(std::type_identity<T>) {
            if (!value.empty() && &value.type() != &cpp_scalar_type<T>())
                throw std::invalid_argument{"frame cell type does not match its schema"};
            auto cell = std::optional<cell_value_t<T>>{};
            if (!value.empty())
                cell = hg::details::scalar_data_value<T>(value);
            set_cell(root, id, &cell, time, memory);
        });
        return;
    }
    auto &storage = *static_cast<details::FrameFieldStorage *>(native_field(root));
    const auto bound = field.structure->resolve(storage.value(), path);
    if (!bound.layout.is_column())
        throw std::invalid_argument{"frame leaf writes require a column"};
    if (!value.empty() && &value.type() != bound.layout.scalar)
        throw std::invalid_argument{"frame cell type does not match its schema"};
    reserve_changed_columns(memory);
    begin_cycle(time, memory);
    changed_.set(id, memory.memory_resource());
    storage.modified.set(id, memory.memory_resource());
    bound.layout.write(bound.value, rows_, id, value, false, memory, &row_identity_);
    field.structure->publish_path(storage.value(), path, time, memory);
    publish_column(root, time, memory);
    mark_valid();
}

std::pair<item_id_t, bool> NativeFrameStorage::insert_field_key(std::size_t root, std::span<const item_id_t> path,
                                               const ScalarData &key, EvaluationTime time, allocator memory) {
    const auto &field = layout_->fields.at(root);
    if (field.structure == nullptr)
        throw std::invalid_argument{"frame field is a leaf column"};
    auto &storage = *static_cast<details::FrameFieldStorage *>(native_field(root));
    const auto bound = field.structure->resolve(storage.value(), path);
    if (bound.layout.dictionary == nullptr || &bound.layout.dictionary->key_type() != &key.type())
        throw std::invalid_argument{"frame dictionary key type does not match its schema"};
    reserve_changed_columns(memory);
    begin_cycle(time, memory);
    const auto [id, inserted] = bound.layout.insert(bound.value, key, time, memory);
    if (!inserted)
        return {id, false};
    bound.layout.publish_child(bound.value, id, time, memory);
    const auto child = bound.layout.runtime->item(bound.value, id);
    bound.layout.children.front()->bind(child.value, rows_, row_identity_);
    field.structure->publish_path(storage.value(), path, time, memory);
    if (!valid_)
        publish_all_columns(time, memory);
    else
        publish_column(root, time, memory);
    mark_valid();
    return {id, true};
}

bool NativeFrameStorage::erase_field_key(std::size_t root, std::span<const item_id_t> path,
                                         const ScalarData &key, EvaluationTime time, allocator memory) {
    const auto &field = layout_->fields.at(root);
    if (field.structure == nullptr)
        throw std::invalid_argument{"frame field is a leaf column"};
    auto &group = *static_cast<details::FrameFieldStorage *>(native_field(root));
    const auto bound = field.structure->resolve(group.value(), path);
    if (bound.layout.dictionary == nullptr || &bound.layout.dictionary->key_type() != &key.type())
        throw std::invalid_argument{"frame dictionary key type does not match its schema"};
    const auto &dictionary = static_cast<const hg::details::TimeSeriesDictionaryRuntimeType &>(*bound.layout.runtime);
    if (dictionary.find_item(bound.value, key) == util::occupancy_index::npos)
        return false;
    reserve_changed_columns(memory);
    begin_cycle(time, memory);
    const auto erased = bound.layout.erase_key(bound.value, key, time, memory);
    field.structure->publish_path(group.value(), path, time, memory);
    publish_column(root, time, memory);
    mark_valid();
    return erased;
}

std::size_t RuntimeFrameViewOutputStorage::field_index(std::size_t root, std::span<const item_id_t> path,
                                                       util::symbol name) const {
    const auto &field = layout->fields.at(root);
    if (field.column.structure == nullptr)
        throw std::invalid_argument{"frame field is a leaf column"};
    const auto &group = *static_cast<const details::FrameFieldStorage *>(native_field(this, root));
    const auto bound = field.column.structure->resolve(group.value(), path);
    const auto *bundle = type_cast<TimeSeriesBundleType>(bound.layout.series);
    const auto index = bundle == nullptr ? std::optional<std::size_t>{} : bundle->find_item_index(name);
    if (!index)
        throw std::invalid_argument{"frame group has no child with the requested name"};
    return *index;
}

void RuntimeFrameViewOutputStorage::set_field_batch(std::size_t root, std::span<const item_id_t> path,
    std::span<const row_id_t> ids, const ScalarType &cell_type, const void *batch,
    EvaluationTime time, allocator memory) {
    const auto &field = layout->fields.at(root);
    if (!field.computed)
        throw std::invalid_argument{"frame output field is not computed"};
    if (field.column.structure == nullptr) {
        if (!path.empty())
            throw std::invalid_argument{"frame field is a leaf column"};
        visit_cell_type(cell_type, [&]<typename T>(std::type_identity<T>) {
            set_computed_batch(root, ids, *static_cast<const ColumnBatch<T> *>(batch), time, memory);
        });
        return;
    }
    auto &group = *static_cast<details::FrameFieldStorage *>(native_field(this, root));
    const auto bound = field.column.structure->resolve(group.value(), path);
    if (!bound.layout.is_column() || bound.layout.scalar != &cell_type)
        throw std::invalid_argument{"frame leaf batch type does not match its schema"};
    for (const auto id : ids)
        if (!valid || !output_rows().has(id))
            throw std::out_of_range{"computed frame cell row ID"};
    visit_cell_type(cell_type, [&]<typename T>(std::type_identity<T>) {
        const auto &input = *static_cast<const ColumnBatch<T> *>(batch);
        if (input.size != ids.size())
            throw std::invalid_argument{"frame leaf batch length does not match its row IDs"};
        if (ids.empty())
            return;
        begin_cycle(time, memory);
        auto wrote = false;
        auto publish = util::scope_exit{[&]() noexcept {
            if (!wrote)
                return;
            bound.layout.bind_computed(bound.value, *this);
            field.column.structure->publish_path(group.value(), path, time, memory);
            publish_field(root, time, memory);
        }};
        auto slots = std::array<row_id_t, 256>{};
        for (auto first = std::size_t{}; first != ids.size();) {
            const auto count = std::min(slots.size(), ids.size() - first);
            const auto selected = ids.subspan(first, count);
            for (auto position = std::size_t{}; position != count; ++position)
                slots[position] = computed_rows(this)->slot_of(selected[position]);
            const auto values = input.subspan(first, count);
            auto completed = std::size_t{};
            auto record = util::scope_exit{[&]() noexcept {
                for (auto position = std::size_t{}; position != completed; ++position) {
                    changed_rows.set(selected[position], memory.memory_resource());
                    group.modified.set(selected[position], memory.memory_resource());
                }
                wrote = wrote || completed != 0;
            }};
            bound.layout.leaf.set_batch_slots(bound.value, added_rows, selected,
                std::span{slots}.first(count), &values, {}, completed, memory);
            first += count;
        }
    });
}

void RuntimeFrameViewOutputStorage::set_field(std::size_t root, std::span<const item_id_t> path, row_id_t id,
    const ScalarData &value, EvaluationTime time, allocator memory) {
    const auto &field = layout->fields.at(root);
    const auto *cell = field.column.structure == nullptr ? field.column.cell_type :
        field.column.structure->resolve(
            static_cast<details::FrameFieldStorage *>(native_field(this, root))->value(), path).layout.scalar;
    if (!value.empty() && &value.type() != cell)
        throw std::invalid_argument{"frame cell type does not match its schema"};
    visit_cell_type(*cell, [&]<typename T>(std::type_identity<T>) {
        auto stored = cell_stored_t<T>{};
        auto cleanup = util::scope_exit{[&]() noexcept { scalar_storage_traits<T>::destroy(&stored, memory); }};
        if (!value.empty())
            scalar_storage_traits<T>::assign(stored, hg::details::scalar_data_value<T>(value), memory);
        const auto validity = value.empty() ? ColumnBatchValidity::all_invalid() : ColumnBatchValidity::all_valid();
        if constexpr (std::same_as<T, bool>) {
            const auto byte = static_cast<std::uint8_t>(stored);
            const auto batch = ColumnBatch<bool>{0, 1, &byte, validity};
            set_field_batch(root, path, std::span{&id, 1}, *cell, &batch, time, memory);
        } else {
            const auto batch = ColumnBatch<T>{0, 1, &stored, validity};
            set_field_batch(root, path, std::span{&id, 1}, *cell, &batch, time, memory);
        }
    });
}

std::pair<item_id_t, bool> RuntimeFrameViewOutputStorage::insert_field_key(std::size_t root,
    std::span<const item_id_t> path, const ScalarData &key, EvaluationTime time, allocator memory) {
    const auto &field = layout->fields.at(root);
    if (!field.computed || field.column.structure == nullptr)
        throw std::invalid_argument{"frame output field is not a computed group"};
    auto &group = *static_cast<details::FrameFieldStorage *>(native_field(this, root));
    const auto bound = field.column.structure->resolve(group.value(), path);
    if (bound.layout.dictionary == nullptr || &bound.layout.dictionary->key_type() != &key.type())
        throw std::invalid_argument{"frame dictionary key type does not match its schema"};
    begin_cycle(time, memory);
    const auto [id, inserted] = bound.layout.insert(bound.value, key, time, memory);
    if (inserted) {
        bound.layout.publish_child(bound.value, id, time, memory);
        const auto child = bound.layout.runtime->item(bound.value, id);
        bound.layout.children.front()->bind_computed(child.value, *this);
        field.column.structure->publish_path(group.value(), path, time, memory);
        publish_field(root, time, memory);
    }
    return {id, inserted};
}

bool RuntimeFrameViewOutputStorage::erase_field_key(std::size_t root, std::span<const item_id_t> path,
    const ScalarData &key, EvaluationTime time, allocator memory) {
    const auto &field = layout->fields.at(root);
    if (!field.computed || field.column.structure == nullptr)
        throw std::invalid_argument{"frame output field is not a computed group"};
    auto &group = *static_cast<details::FrameFieldStorage *>(native_field(this, root));
    const auto bound = field.column.structure->resolve(group.value(), path);
    if (bound.layout.dictionary == nullptr || &bound.layout.dictionary->key_type() != &key.type())
        throw std::invalid_argument{"frame dictionary key type does not match its schema"};
    begin_cycle(time, memory);
    if (!bound.layout.erase_key(bound.value, key, time, memory))
        return false;
    field.column.structure->publish_path(group.value(), path, time, memory);
    publish_field(root, time, memory);
    return true;
}

FrameFieldView FrameFieldView::field(std::size_t index) const {
    const auto *bundle = type_cast<TimeSeriesBundleType>(&type());
    if (bundle == nullptr || index >= bundle->item_count())
        throw std::invalid_argument{"frame field is not a bundle group with the requested child"};
    const auto item = runtime_->item(state_, value_, static_cast<item_id_t>(index));
    return {item.runtime_type, item.value, item.last_updated};
}

FrameFieldView FrameFieldView::field(util::symbol name) const {
    const auto *bundle = type_cast<TimeSeriesBundleType>(&type());
    const auto index = bundle == nullptr ? std::optional<std::size_t>{} : bundle->find_item_index(name);
    if (!index)
        throw std::invalid_argument{"frame bundle group has no child with the requested name"};
    return field(*index);
}

FrameFieldView FrameFieldView::at(const ScalarData &key) const {
    const auto *type = type_cast<TimeSeriesDictionaryType>(&this->type());
    if (type == nullptr)
        throw std::invalid_argument{"frame field is not a dictionary group"};
    if (&type->key_type() != &key.type())
        throw std::invalid_argument{"frame dictionary group key type mismatch"};
    const auto &dictionary = static_cast<const hg::details::TimeSeriesDictionaryRuntimeType &>(*runtime_);
    const auto id = dictionary.find_item(value_, key);
    if (id == util::occupancy_index::npos)
        throw std::out_of_range{"frame dictionary group key"};
    const auto item = dictionary.item(state_, value_, id);
    return {item.runtime_type, item.value, item.last_updated};
}

std::vector<Scalar<>> FrameFieldView::keys() const {
    auto result = std::vector<Scalar<>>{};
    for_each_key([&](const ScalarData &key) { result.push_back(Scalar<>::from(key)); });
    return result;
}

void FrameFieldView::each_key(void *context, void (*visit)(void *, const ScalarData &)) const {
    if (type_cast<TimeSeriesDictionaryType>(&type()) == nullptr)
        throw std::invalid_argument{"frame field is not a dictionary group"};
    const auto &dictionary = static_cast<const hg::details::TimeSeriesDictionaryRuntimeType &>(*runtime_);
    struct Keys {
        const hg::details::TimeSeriesDictionaryRuntimeType &runtime;
        const void *value;
        void *context;
        void (*visit)(void *, const ScalarData &);
    } keys{dictionary, value_, context, visit};
    dictionary.for_each_item_id(value_, &keys, [](void *context, item_id_t id) {
        auto &keys = *static_cast<Keys *>(context);
        const auto key = keys.runtime.key_data(keys.value, id);
        keys.visit(keys.context, key);
    });
}

} // namespace hg::frame
