#include <hg/frame/frame.hpp>

namespace hg::frame::details {

std::optional<row_id_t> FrameOutput::find_key(std::span<const KeyValue> key) const {
    return native_storage().find_key(key);
}

FrameCopy FrameOutput::prepare_copy(std::span<const FrameReadStorage> inputs,
                                    std::span<const FrameColumnCopy> columns) const {
    return prepare_frame_copy(binding_.get(), inputs, columns, native_storage().layout());
}

void FrameOutput::add_batch(FrameCopy &copy, FrameCopyBlock block, std::span<row_id_t> ids) const {
    assert(copy.bound_to(binding_.get()));
    if (native_storage().add_copy_batch(copy, block, ids, binding_->context().evaluation_time(),
                                        binding_->allocator()))
        binding_->publish();
}

void FrameOutput::set_batch(const FrameCopy &copy, FrameCopyBlock block, std::span<const row_id_t> ids) const {
    assert(copy.bound_to(binding_.get()));
    try {
        if (native_storage().set_copy_batch(copy, block, ids, binding_->context().evaluation_time(),
                                            binding_->allocator()))
            binding_->publish();
    } catch (...) {
        if (copy.has_completed_write())
            binding_->publish();
        throw;
    }
}

row_id_t FrameOutput::add(std::span<const std::optional<Scalar<>>> row) const {
    const auto &fields = schema();
    if (row.size() != fields.field_count())
        throw std::invalid_argument{"frame row field count does not match its schema"};

    auto cell_values = std::vector<CellValue>(row.size());
    auto values = std::vector<const void *>(row.size());
    for (auto index = std::size_t{}; index != row.size(); ++index)
        values[index] = decode_cell(row[index], *fields.field(index).type, cell_values[index]);

    const auto id = native_storage().add(values, binding_->context().evaluation_time(), binding_->allocator());
    binding_->publish();
    return id;
}

void FrameOutput::add_batch(std::span<const ColumnBatch<>> batches, std::span<row_id_t> ids) const {
    if (native_storage().add_batch(batches, ids, binding_->context().evaluation_time(), binding_->allocator()))
        binding_->publish();
}

void FrameOutput::add_batch(std::span<const FrameColumnBatch> batches, std::span<row_id_t> ids) const {
    if (native_storage().add_batch(batches, ids, binding_->context().evaluation_time(), binding_->allocator()))
        binding_->publish();
}

} // namespace hg::frame::details

namespace hg::frame {

bool NativeFrameStorage::replace_from_snapshot(const FrameReadStorage &input, EvaluationTime time, allocator memory,
                                              std::pmr::memory_resource &scratch) {
    if (!input.valid || input.schema == nullptr)
        throw std::invalid_argument{"frame snapshot import requires a valid source"};
    if (input.schema != layout_->schema)
        throw std::invalid_argument{"frame snapshot import requires the same schema"};
    if (layout_->has_groups)
        throw std::invalid_argument{"frame snapshot import requires a flat schema"};

    auto scratch_memory = allocator{scratch};
    auto columns = std::pmr::vector<ColumnView<>>{&scratch};
    columns.reserve(layout_->fields.size());
    for (std::size_t index = 0; index != layout_->fields.size(); ++index)
        columns.push_back(input.generic_column(index));

    auto source_batches = std::pmr::vector<FrameColumnBatch>{&scratch};
    auto batch_offsets = std::pmr::vector<std::size_t>{&scratch};
    auto batch_counts = std::pmr::vector<std::size_t>{&scratch};
    batch_offsets.reserve(layout_->fields.size());
    batch_counts.reserve(layout_->fields.size());
    for (std::size_t index = 0; index != layout_->fields.size(); ++index) {
        batch_offsets.push_back(source_batches.size());
        visit_cell_type(*layout_->fields[index].cell_type, [&](auto identity) {
            using Cell = typename decltype(identity)::type;
            columns[index].template batches<Cell>([&](const ColumnBatch<Cell> &batch) {
                if (batch.size == 0)
                    return;
                source_batches.push_back({index, batch, std::nullopt});
            });
        });
        auto count = std::size_t{};
        for (auto batch = batch_offsets.back(); batch != source_batches.size(); ++batch)
            std::visit([&](const auto &column) { count += column.size; }, source_batches[batch].values);
        if (count != input.size)
            throw std::invalid_argument{"frame snapshot columns must contain every row"};
        batch_counts.push_back(source_batches.size() - batch_offsets.back());
    }

    auto destination_ids = std::pmr::vector<row_id_t>{&scratch};
    destination_ids.resize(input.size, no_row);

    auto batches = std::pmr::vector<FrameColumnBatch>(layout_->fields.size(), &scratch);
    auto add_batches = std::pmr::vector<FrameColumnBatch>(layout_->fields.size(), &scratch);

    if (layout_->key_fields.empty()) {
        auto changed = !valid_ || size() != 0 || input.size != 0;
        clear(time, memory);
        auto batch_indexes = std::pmr::vector<std::size_t>(layout_->fields.size(), 0, &scratch);
        auto batch_positions = std::pmr::vector<std::size_t>(layout_->fields.size(), 0, &scratch);
        for (auto first = std::size_t{}; first != input.size;) {
            auto count = input.size - first;
            for (auto field = std::size_t{}; field != layout_->fields.size(); ++field) {
                if (batch_indexes[field] == batch_counts[field])
                    throw std::invalid_argument{"frame snapshot columns end before the final row"};
                const auto &batch = source_batches[batch_offsets[field] + batch_indexes[field]];
                std::visit([&](const auto &column) { count = std::min(count, column.size - batch_positions[field]); },
                           batch.values);
            }

            for (auto field = std::size_t{}; field != layout_->fields.size(); ++field) {
                const auto &batch = source_batches[batch_offsets[field] + batch_indexes[field]];
                add_batches[field].field_index = field;
                add_batches[field].values = std::visit(
                    [&](const auto &column) -> decltype(add_batches[field].values) {
                        return column.subspan(batch_positions[field], count);
                    },
                    batch.values);
            }

            auto ids = std::span<row_id_t>{destination_ids}.subspan(first, count);
            changed = add_batch(add_batches, ids, time, memory) || changed;
            for (auto field = std::size_t{}; field != layout_->fields.size(); ++field) {
                const auto &batch = source_batches[batch_offsets[field] + batch_indexes[field]];
                std::visit([&](const auto &column) {
                    batch_positions[field] += count;
                    if (batch_positions[field] == column.size) {
                        ++batch_indexes[field];
                        batch_positions[field] = 0;
                    }
                }, batch.values);
            }
            first += count;
        }
        return changed;
    }

    auto previous_rows = std::pmr::vector<row_id_t>{&scratch};
    previous_rows.reserve(size());
    for (auto position = std::size_t{}; position != size(); ++position)
        previous_rows.push_back(id_at(position));

    auto retained_rows = util::index<>{};
    auto release_retained_rows = util::scope_exit{[&]() noexcept { retained_rows.release(scratch); }};
    auto key = std::pmr::vector<KeyValue>{&scratch};
    key.reserve(layout_->key_fields.size());
    for (auto position = std::size_t{}; position != input.size; ++position) {
        key.clear();
        for (const auto index : layout_->key_fields) {
            key.push_back(visit_cell_type(*layout_->fields[index].cell_type, [&](auto identity) -> KeyValue {
                using Cell = typename decltype(identity)::type;
                const auto value = columns[index].template cell<Cell>(position);
                if (!value)
                    return std::monostate{};
                if constexpr (std::same_as<Cell, string>)
                    return ScalarValue<string>{*value, scratch_memory};
                else if constexpr (std::same_as<Cell, i64> || std::same_as<Cell, date_t> ||
                                   std::same_as<Cell, date_time_t> || std::same_as<Cell, symbol>)
                    return KeyValue{*value};
                else
                    throw std::invalid_argument{"frame key has an unsupported cell type"};
            }));
        }

        if (const auto id = find_key(key)) {
            retained_rows.set(*id, scratch);
            destination_ids[position] = *id;
        }
    }

    auto changed = false;
    auto batch_indexes = std::pmr::vector<std::size_t>(layout_->fields.size(), 0, &scratch);
    auto batch_positions = std::pmr::vector<std::size_t>(layout_->fields.size(), 0, &scratch);
    auto update_batches = std::pmr::vector<FrameColumnBatch>{&scratch};
    update_batches.reserve(layout_->fields.size() - layout_->key_fields.size());
    for (std::size_t index = 0; index != layout_->fields.size(); ++index)
        if (std::ranges::find(layout_->key_fields, index) == layout_->key_fields.end())
            update_batches.push_back({index, ColumnBatch<bool>{}, std::nullopt});

    for (auto first = std::size_t{}; first != input.size;) {
        auto count = input.size - first;
        for (auto field = std::size_t{}; field != layout_->fields.size(); ++field) {
            if (batch_indexes[field] == batch_counts[field])
                throw std::invalid_argument{"frame snapshot columns end before the final row"};
            const auto &batch = source_batches[batch_offsets[field] + batch_indexes[field]];
            std::visit([&](const auto &column) {
                count = std::min(count, column.size - batch_positions[field]);
            }, batch.values);
        }

        for (auto field = std::size_t{}; field != layout_->fields.size(); ++field) {
            const auto &batch = source_batches[batch_offsets[field] + batch_indexes[field]];
            batches[field].field_index = field;
            batches[field].values = std::visit(
                [&](const auto &column) -> decltype(batches[field].values) {
                    return column.subspan(batch_positions[field], count);
                },
                batch.values);
            batches[field].positions = std::nullopt;
        }

        for (auto position = std::size_t{}; position != count;) {
            const auto adding = destination_ids[first + position] == no_row;
            auto end = position + 1;
            while (end != count && (destination_ids[first + end] == no_row) == adding)
                ++end;
            const auto run_size = end - position;

            if (adding) {
                for (std::size_t index = 0; index != batches.size(); ++index) {
                    add_batches[index].field_index = index;
                    add_batches[index].values = std::visit(
                        [&](const auto &batch) -> decltype(add_batches[index].values) {
                            return batch.subspan(position, run_size);
                        },
                        batches[index].values);
                    add_batches[index].positions = std::nullopt;
                }
                auto ids = std::span<row_id_t>{destination_ids}.subspan(first + position, run_size);
                changed = add_batch(add_batches, ids, time, memory) || changed;
                for (const auto id : ids)
                    retained_rows.set(id, scratch);
            } else if (!update_batches.empty()) {
                auto index = std::size_t{};
                for (std::size_t field = 0; field != batches.size(); ++field) {
                    if (std::ranges::find(layout_->key_fields, field) != layout_->key_fields.end())
                        continue;
                    update_batches[index].values = std::visit(
                        [&](const auto &batch) -> decltype(update_batches[index].values) {
                            return batch.subspan(position, run_size);
                        },
                        batches[field].values);
                    update_batches[index].field_index = field;
                    update_batches[index].positions = std::nullopt;
                    ++index;
                }
                const auto ids = std::span<const row_id_t>{destination_ids}.subspan(first + position, run_size);
                changed = set_batch(update_batches, ids, time, memory) || changed;
            }

            position = end;
        }

        for (auto field = std::size_t{}; field != layout_->fields.size(); ++field) {
            batch_positions[field] += count;
            const auto &batch = source_batches[batch_offsets[field] + batch_indexes[field]];
            std::visit([&](const auto &column) {
                if (batch_positions[field] == column.size) {
                    ++batch_indexes[field];
                    batch_positions[field] = 0;
                }
            }, batch.values);
        }
        first += count;
    }

    auto removed_rows = std::pmr::vector<row_id_t>{&scratch};
    removed_rows.reserve(previous_rows.size());
    for (const auto id : previous_rows)
        if (!retained_rows.contains(id))
            removed_rows.push_back(id);
    changed = erase_batch(removed_rows, time, memory) || changed;

    if (!valid_) {
        clear(time, memory);
        changed = true;
    }
    return changed;
}

} // namespace hg::frame

namespace hg::frame::details {

void FrameOutput::set(row_id_t id, std::span<const std::pair<util::symbol, std::optional<Scalar<>>>> patch) const {
    const auto &fields = schema();
    auto cell_values = std::vector<CellValue>(fields.field_count());
    auto patches = std::vector<NativeFrameCellPatch>(fields.field_count());
    for (const auto &[name, value] : patch) {
        const auto index = schema_field_index(fields, name);
        if (patches[index].changed)
            throw std::invalid_argument{"frame patch contains a duplicate field name"};
        patches[index] = {true, decode_cell(value, *fields.field(index).type, cell_values[index])};
    }

    if (native_storage().set(id, patches, binding_->context().evaluation_time(), binding_->allocator()))
        binding_->publish();
}

void FrameOutput::set_batch(std::span<const FrameColumnBatch> batches, std::span<const row_id_t> ids) const {
    if (native_storage().set_batch(batches, ids, binding_->context().evaluation_time(), binding_->allocator()))
        binding_->publish();
}

void FrameOutput::set(std::size_t index, row_id_t id, const std::optional<Scalar<>> &value) const {
    const auto &fields = schema();
    if (index >= fields.field_count())
        throw std::out_of_range{"frame column index"};

    auto cell_value = CellValue{};
    const auto *decoded = decode_cell(value, *fields.field(index).type, cell_value);
    native_storage().set_cell(index, id, decoded, binding_->context().evaluation_time(), binding_->allocator());
    binding_->publish();
}

bool FrameOutput::erase(row_id_t id) const {
    const auto erased = native_storage().erase(id, binding_->context().evaluation_time(), binding_->allocator());
    if (erased)
        binding_->publish();
    return erased;
}

bool FrameOutput::erase_batch(std::span<const row_id_t> ids) const {
    const auto erased = native_storage().erase_batch(ids, binding_->context().evaluation_time(), binding_->allocator());
    if (erased)
        binding_->publish();
    return erased;
}

void FrameOutput::clear() const {
    if (!binding_->valid() || native_storage().size() != 0) {
        native_storage().clear(binding_->context().evaluation_time(), binding_->allocator());
        binding_->publish();
    }
}

const void *FrameOutput::decode_cell(const std::optional<Scalar<>> &source, const Type &cell_type,
                                    CellValue &destination) {
    if (type_cast<DictScalarType>(&cell_type) != nullptr ||
        type_cast<HierarchicalScalarType>(&cell_type) != nullptr) {
        if (source && &source->type() != &cell_type)
            throw std::invalid_argument{"frame group value type does not match its schema"};
        return &destination.emplace<ScalarData>(source ? hg::details::scalar_data(*source) : ScalarData{});
    }
    return visit_cell_type(cell_type, [&]<typename Cell>(std::type_identity<Cell>) -> const void * {
        auto &value = destination.emplace<std::optional<cell_value_t<Cell>>>();
        if (source) {
            if (std::addressof(source->type()) != std::addressof(cpp_scalar_type<Cell>()))
                throw std::invalid_argument{"frame cell type does not match its schema"};
            value = Scalar<Cell>::from(*source).value();
        }
        return std::addressof(value);
    });
}

std::size_t FrameOutput::schema_field_index(const hg::Schema &fields, util::symbol name) {
    for (auto index = std::size_t{}; index != fields.field_count(); ++index)
        if (fields.field(index).name == name)
            return index;
    throw std::out_of_range{"unknown frame field name"};
}

} // namespace hg::frame::details
