#include <hg/frame/literal.hpp>

#include <hg/frame/column.hpp>
#include <hg/frame/frame.hpp>
#include <hg/frame/tsc.hpp>
#include <hg/scalar/data.hpp>
#include <hg/scalar/details/value_access.hpp>
#include <hg/time_series/details/scalar_literal.hpp>
#include "frame_runtime_type.hpp"
#include "literal_helpers.hpp"
#include "series_operations.hpp"

#include <algorithm>
#include <stdexcept>
#include <vector>

namespace hg::frame {

const literal::Sentinel NULL_VALUE{symbol{"frame.null"}};
const literal::Sentinel GROUPED{symbol{"frame.grouped"}};

namespace {

using details::GroupedLiteral;
using details::grouped_literal;

// Applies a recursive field literal through the frame owner. A missing row selects structure-only changes.
class GroupLiteralApplication {
  public:
    NativeFrameStorage &storage;
    std::size_t root;
    EvaluationTime time;
    allocator memory;
    std::vector<item_id_t> path;
    bool changed{};
    std::optional<std::span<const row_id_t>> column_rows;

    void apply(const ScalarType &type, const literal::ScalarLiteral &literal, std::optional<row_id_t> row) {
        if (const auto *bundle = type_cast<HierarchicalScalarType>(&type)) {
            const auto &schema = static_cast<const Schema &>(bundle->schema_type());
            auto seen = std::vector<bool>(schema.field_count());
            for (const auto &entry : hg::details::scalar_literal::sequence(literal)) {
                const auto pair = hg::details::scalar_literal::pair(entry, "a group Bundle requires named fields");
                const auto *field = schema.find(symbol{details::read_literal_field_name(*pair.first)});
                if (field == nullptr)
                    throw std::invalid_argument{"a group Bundle names an unknown field"};
                const auto index = static_cast<std::size_t>(field - schema.fields().data());
                if (seen[index])
                    throw std::invalid_argument{"a group Bundle repeats a field"};
                seen[index] = true;
                path.push_back(static_cast<item_id_t>(index));
                apply(static_cast<const ScalarType &>(*field->type), *pair.second, row);
                path.pop_back();
            }
            if (column_rows)
                for (auto index = std::size_t{}; index != seen.size(); ++index)
                    if (!seen[index] && !schema.field(index).optional)
                        throw std::invalid_argument{"a group Bundle omits a required field"};
            return;
        }
        if (const auto *dictionary = type_cast<DictScalarType>(&type)) {
            const auto &key_runtime = resolve_scalar_runtime_type(dictionary->key_type(), {});
            for (const auto &entry : hg::details::scalar_literal::sequence(literal)) {
                const auto pair = hg::details::scalar_literal::pair(entry, "a group Dict requires key and value pairs");
                const auto key = ScalarValue<>::from_literal(key_runtime, *pair.first, memory);
                const auto *sentinel = literal::Sentinel::from(*pair.second);
                if (sentinel != nullptr && *sentinel == literal::REMOVE) {
                    if (row)
                        throw std::invalid_argument{"group removals belong in the groups entry"};
                    changed = storage.erase_field_key(root, path, hg::details::scalar_data(key), time, memory) || changed;
                    continue;
                }
                const auto [id, inserted] = storage.insert_field_key(root, path, hg::details::scalar_data(key), time, memory);
                changed = changed || inserted;
                path.push_back(id);
                apply(dictionary->mapped_type(), *pair.second, row);
                path.pop_back();
            }
            return;
        }
        if (column_rows) {
            const auto cells = hg::details::scalar_literal::sequence(literal);
            if (cells.size() != column_rows->size())
                throw std::invalid_argument{"frame columns have different lengths"};
            for (auto index = std::size_t{}; index != cells.size(); ++index) {
                visit_cell_type(type, [&]<typename Cell>(std::type_identity<Cell>) {
                    const auto cell = details::read_literal_cell<Cell>(cells[index]);
                    const auto value = cell ? hg::details::make_scalar_source<Cell>(*cell) : ScalarData{};
                    storage.set_field(root, path, (*column_rows)[index], value, time, memory);
                });
            }
            return;
        }
        if (!row) {
            if (!hg::details::scalar_literal::sequence(literal).empty())
                throw std::invalid_argument{"a groups entry may change only group membership"};
            return;
        }
        visit_cell_type(type, [&]<typename Cell>(std::type_identity<Cell>) {
            const auto value = details::read_literal_cell<Cell>(literal);
            const auto scalar = value ? hg::details::make_scalar_source<Cell>(*value) : ScalarData{};
            storage.set_field(root, path, *row, scalar, time, memory);
        });
        changed = true;
    }
};

bool apply_group_fields(NativeFrameStorage &storage, const literal::ScalarLiteral &literal,
                        EvaluationTime time, allocator memory) {
    const auto &schema = *storage.layout().schema;
    const auto fields = details::read_named_frame_fields(literal, schema, storage.layout(), false, false);
    auto changed = false;
    for (auto index = std::size_t{}; index != fields.size(); ++index) {
        if (fields[index] == nullptr)
            continue;
        if (storage.layout().fields[index].structure == nullptr)
            throw std::invalid_argument{"the groups entry may contain only column groups"};
        auto application = GroupLiteralApplication{storage, index, time, memory};
        application.apply(static_cast<const ScalarType &>(*schema.field(index).type), *fields[index], std::nullopt);
        changed = changed || application.changed;
    }
    return changed;
}

template <cell_type T>
void construct_column_literal(const literal::ScalarLiteral &literal, const ScalarRuntimeType &runtime,
                              void *destination, allocator &memory) {
    if (std::addressof(runtime) != std::addressof(cpp_scalar_runtime_type<Column<T>>()))
        throw std::invalid_argument{"frame column runtime does not support native literal construction"};

    literal.visit(
        [](const literal::ScalarLiteralItem &) {
            throw std::invalid_argument{"column literal must be a sequence of cells"};
        },
        [&](std::span<const literal::ScalarLiteral> cells) {
            auto *snapshot = ColumnSnapshot<T>::create(memory, cells.size());
            auto rollback = util::scope_exit{[&]() noexcept { snapshot->release(); }};
            for (auto position = std::size_t{}; position != cells.size(); ++position) {
                if (auto cell = details::read_literal_cell<T>(cells[position])) {
                    snapshot->set_valid(static_cast<row_id_t>(position));
                    snapshot->set_value(position, *cell);
                }
            }
            std::construct_at(static_cast<ColumnStorage<T> *>(destination), snapshot);
            rollback.release();
        });
}

void construct_column_literal(const literal::ScalarLiteral &literal, const ScalarRuntimeType &runtime,
                              void *destination, allocator &memory) {
    const auto &column = static_cast<const ColumnType &>(runtime.type());
    visit_cell_type(column.cell_type(), [&]<typename Cell>(std::type_identity<Cell>) {
        construct_column_literal<Cell>(literal, runtime, destination, memory);
    });
}

void frame_literal_column_size(const ScalarType &type, const literal::ScalarLiteral &literal,
                                std::optional<std::size_t> &size) {
    const auto entries = hg::details::scalar_literal::sequence(literal);
    if (const auto *bundle = type_cast<HierarchicalScalarType>(&type)) {
        const auto &schema = static_cast<const Schema &>(bundle->schema_type());
        for (const auto &entry : entries) {
            const auto pair = hg::details::scalar_literal::pair(entry, "a group Bundle requires named fields");
            const auto *field = schema.find(symbol{details::read_literal_field_name(*pair.first)});
            if (field == nullptr)
                throw std::invalid_argument{"a group Bundle names an unknown field"};
            frame_literal_column_size(static_cast<const ScalarType &>(*field->type), *pair.second, size);
        }
        return;
    }
    if (const auto *dictionary = type_cast<DictScalarType>(&type)) {
        for (const auto &entry : entries) {
            const auto pair = hg::details::scalar_literal::pair(entry, "a group Dict requires key and value pairs");
            frame_literal_column_size(dictionary->mapped_type(), *pair.second, size);
        }
        return;
    }
    if (size && *size != entries.size())
        throw std::invalid_argument{"frame columns have different lengths"};
    size = entries.size();
}

void construct_grouped_frame_literal(const Schema &schema,
                                     std::span<const literal::ScalarLiteral *const> columns,
                                     const ScalarRuntimeType &runtime, void *destination, allocator memory) {
    auto count = std::optional<std::size_t>{};
    for (auto index = std::size_t{}; index != columns.size(); ++index)
        frame_literal_column_size(static_cast<const ScalarType &>(*schema.field(index).type), *columns[index], count);
    const auto &layout = details::native_frame_layout(schema);
    auto *allocation = memory.allocate_bytes(layout.size, layout.alignment);
    auto *storage = std::construct_at(static_cast<NativeFrameStorage *>(allocation));
    storage->initialize(layout);
    auto cleanup = util::scope_exit{[&]() noexcept {
        storage->release(memory);
        std::destroy_at(storage);
        memory.deallocate_bytes(allocation, layout.size, layout.alignment);
    }};
    const auto time = MIN_DT + EvaluationTime::duration{1};
    storage->clear(time, memory);
    auto cells = std::vector<details::FrameLiteralCell>{};
    details::initialize_frame_literal_cells(layout, cells);
    auto values = std::vector<const void *>(columns.size(), nullptr);
    for (auto index = std::size_t{}; index != columns.size(); ++index)
        if (layout.fields[index].structure == nullptr)
            values[index] = details::frame_literal_cell_pointer(cells[index]);
    auto ids = std::vector<row_id_t>{};
    for (auto index = std::size_t{}; index != count.value_or(0); ++index) {
        for (auto field = std::size_t{}; field != columns.size(); ++field) {
            if (layout.fields[field].structure != nullptr)
                continue;
            const auto entries = hg::details::scalar_literal::sequence(*columns[field]);
            details::read_frame_literal_cell(entries[index], *layout.fields[field].cell_type, cells[field]);
        }
        ids.push_back(storage->add(values, time, memory));
    }
    for (auto index = std::size_t{}; index != columns.size(); ++index) {
        if (layout.fields[index].structure == nullptr)
            continue;
        auto application = GroupLiteralApplication{*storage, index, time, memory};
        application.column_rows = ids;
        application.apply(static_cast<const ScalarType &>(*schema.field(index).type), *columns[index], std::nullopt);
    }
    const auto source = details::frame_read_storage(*storage, storage, nullptr, true);
    details::validate_frame_key_uniqueness(source);
    auto staged = FrameSnapshotStorage{};
    details::copy_frame_snapshot_storage(staged, layout, source, memory);
    auto release_staged = util::scope_exit{[&]() noexcept { staged.owner->release(); }};
    runtime.construct_from_input(destination, runtime.borrow(&staged), memory);
}

void construct_frame_literal(const literal::ScalarLiteral &literal, const ScalarRuntimeType &runtime,
                             void *destination, allocator &memory) {
    const auto &frame_type = static_cast<const FrameType &>(runtime.type());
    const auto &schema_type = frame_type.schema_type();
    if (!schema_type.is_resolved())
        throw std::invalid_argument{"frame literal requires a resolved schema"};
    const auto &schema = static_cast<const Schema &>(schema_type);

    const auto &native_runtime = frame_snapshot_runtime_type(frame_type);
    if (std::addressof(runtime) != std::addressof(native_runtime))
        throw std::invalid_argument{"frame runtime does not support native literal construction"};

    literal.visit(
        [](const literal::ScalarLiteralItem &) {
            throw std::invalid_argument{"frame literal must contain named columns"};
        },
        [&](std::span<const literal::ScalarLiteral> entries) {
            auto column_literals = std::vector<const literal::ScalarLiteral *>{schema.field_count(), nullptr};
            for (const auto &entry : entries) {
                const literal::ScalarLiteral *name{};
                const literal::ScalarLiteral *column{};
                entry.visit(
                    [](const literal::ScalarLiteralItem &) {
                        throw std::invalid_argument{"frame literal entries must contain a name and column"};
                    },
                    [&](std::span<const literal::ScalarLiteral> fields) {
                        if (fields.size() != 2)
                            throw std::invalid_argument{"frame literal entries must contain exactly two values"};
                        name = std::addressof(fields[0]);
                        column = std::addressof(fields[1]);
                    });

                const auto field_name = details::read_literal_field_name(*name);
                const auto *field = schema.find(symbol{field_name});
                if (field == nullptr)
                    throw std::invalid_argument{"frame literal contains an unknown column"};
                const auto field_index = static_cast<std::size_t>(field - schema.fields().data());
                if (column_literals[field_index] != nullptr)
                    throw std::invalid_argument{"frame literal contains a duplicate column"};
                column_literals[field_index] = column;
            }

            if (std::ranges::find(column_literals, nullptr) != column_literals.end())
                throw std::invalid_argument{"frame literal omits a required column"};

            if (std::ranges::any_of(details::native_frame_layout(schema).fields,
                                   [](const auto &field) { return field.structure != nullptr; })) {
                construct_grouped_frame_literal(schema, column_literals, runtime, destination, memory);
                return;
            }

            auto values = std::vector<ScalarValue<>>{};
            values.reserve(column_literals.size());
            for (auto index = std::size_t{}; index != column_literals.size(); ++index) {
                const auto &field = schema.field(index);
                const auto &column_runtime = visit_cell_type(*field.type, []<typename Cell>(std::type_identity<Cell>)
                                                                  -> const ScalarRuntimeType & {
                    return cpp_scalar_runtime_type<Column<Cell>>();
                });
                values.push_back(ScalarValue<>::from_literal(column_runtime, *column_literals[index], memory));
            }

            auto columns = std::vector<ColumnView<>>{};
            columns.reserve(values.size());
            for (const auto &value : values)
                columns.push_back(scalar_storage_traits<Column<SCALAR>>::read_value(
                    hg::details::scalar_data(value)));

            const auto row_count = columns.empty() ? 0 : columns.front().size();
            auto value = make_frame_value(memory, schema, row_count, columns);
            runtime.construct_from_input(destination, hg::details::scalar_data(value), memory);
        });
}

template <cell_type T>
void apply_native_column_series_literal(const literal::TimeSeriesLiteral &literal, OutputState &output) {
    auto typed_output = Out<TSC<T>>{TimeSeriesOutputBinding{output}};
    if (const auto *sentinel = literal::Sentinel::from(literal)) {
        if (*sentinel == literal::SKIP)
            return;
        if (*sentinel == literal::INVALID) {
            typed_output.invalidate();
            return;
        }
        throw std::invalid_argument{"TSC literal does not accept this sentinel"};
    }

    const auto values = hg::details::scalar_literal::sequence(literal);
    if (values.empty()) {
        if (!typed_output.valid())
            typed_output.clear();
        return;
    }

    for (const auto &value : values)
        typed_output.add(details::read_literal_cell<T>(value));
}

void apply_native_column_series_literal(const literal::TimeSeriesLiteral &literal, OutputState &output) {
    const auto &type = static_cast<const ColumnSeriesType &>(output.runtime_type().type());
    visit_cell_type(type.cell_type(), [&]<typename Cell>(std::type_identity<Cell>) {
        apply_native_column_series_literal<Cell>(literal, output);
    });
}

void apply_native_frame_series_literal(const literal::TimeSeriesLiteral &literal, OutputState &output) {
    if (const auto *sentinel = literal::Sentinel::from(literal)) {
        if (*sentinel == literal::SKIP)
            return;
        if (*sentinel == literal::INVALID) {
            output.invalidate();
            return;
        }
        throw std::invalid_argument{"TSF literal does not accept this sentinel"};
    }

    auto &storage = *static_cast<NativeFrameStorage *>(output.mutable_data());
    const auto &layout = storage.layout();
    const auto &schema = *layout.schema;
    const auto time = output.context().evaluation_time();
    auto &memory = output.allocator();
    const auto grouped = std::ranges::any_of(layout.fields, [](const auto &field) { return field.structure != nullptr; });
    auto envelope = GroupedLiteral{};
    if (grouped) {
        envelope = grouped_literal(literal);
        if (!output.valid()) {
            storage.clear(time, memory);
            output.publish();
        }
        if (envelope.groups != nullptr) {
            if (apply_group_fields(storage, *envelope.groups, time, memory))
                output.publish();
        }
        if (envelope.rows == nullptr)
            return;
    }
    const auto &rows = grouped ? *envelope.rows : literal;
    const auto entries = rows.visit(
        [](const literal::ScalarLiteralItem &) -> std::span<const literal::ScalarLiteral> {
            throw std::invalid_argument{"TSF literal must contain a sequence of row changes"};
        },
        [](std::span<const literal::ScalarLiteral> values) { return values; }).value();

    if (entries.empty()) {
        if (!output.valid()) {
            storage.clear(time, memory);
            output.publish();
        }
        return;
    }

    for (const auto &entry : entries) {
        if (const auto tagged = literal::TaggedLiteral::from(entry)) {
            if (tagged->sentinel != literal::REMOVE)
                throw std::invalid_argument{"TSF row change does not accept this tagged literal"};
            if (layout.key_fields.empty())
                throw std::invalid_argument{"cannot remove a row by key from an unkeyed frame"};
            const auto fields = details::read_named_frame_fields(tagged->argument, schema, layout, true);
            const auto key = details::read_literal_key(fields, layout);
            if (const auto id = storage.find_key(key); id && storage.erase(*id, time, memory))
                output.publish();
            continue;
        }

        const auto fields = details::read_named_frame_fields(entry, schema, layout, false);
        auto cells = std::vector<details::FrameLiteralCell>{};
        details::initialize_frame_literal_cells(layout, cells);
        for (auto index = std::size_t{}; index != fields.size(); ++index) {
            if (fields[index] != nullptr && layout.fields[index].structure == nullptr)
                details::read_frame_literal_cell(*fields[index], *layout.fields[index].cell_type, cells[index]);
        }
        const auto apply_row_groups = [&](row_id_t id) {
            for (auto index = std::size_t{}; index != fields.size(); ++index) {
                if (fields[index] == nullptr || layout.fields[index].structure == nullptr)
                    continue;
                auto application = GroupLiteralApplication{storage, index, time, memory};
                application.apply(static_cast<const ScalarType &>(*schema.field(index).type), *fields[index], id);
                if (application.changed)
                    output.publish();
            }
        };

        if (!layout.key_fields.empty()) {
            const auto key = details::read_frame_literal_key(cells, layout);
            if (const auto id = storage.find_key(key)) {
                auto patches = std::vector<details::NativeFrameCellPatch>(schema.field_count());
                for (auto index = std::size_t{}; index != fields.size(); ++index) {
                    if (fields[index] != nullptr && layout.fields[index].structure == nullptr &&
                        std::ranges::find(layout.key_fields, index) == layout.key_fields.end())
                        patches[index] = {true, details::frame_literal_cell_pointer(cells[index])};
                }
                if (storage.set(*id, patches, time, memory))
                    output.publish();
                apply_row_groups(*id);
                continue;
            }
        }

        auto values = std::vector<const void *>{};
        values.reserve(cells.size());
        for (auto index = std::size_t{}; index != cells.size(); ++index)
            values.push_back(layout.fields[index].structure == nullptr ?
                details::frame_literal_cell_pointer(cells[index]) : nullptr);
        const auto id = storage.add(values, time, memory);
        apply_row_groups(id);
        output.publish();
    }
}

const auto registered_literal_operations = [] {
    static_cast<void>(ScalarDispatch<ScalarLiteralOperations>::instance().add<ColumnType>(
        ScalarLiteralOperations{&construct_column_literal}));
    static_cast<void>(ScalarDispatch<ScalarLiteralOperations>::instance().add<FrameType>(
        ScalarLiteralOperations{&construct_frame_literal}));
    static_cast<void>(TimeSeriesDispatch<TimeSeriesLiteralOperations>::instance()
                         .add<details::NativeFrameSeriesRuntimeType>(
                             TimeSeriesLiteralOperations{&apply_native_frame_series_literal}));
    return true;
}();

} // namespace

namespace details {

void apply_series_literal(const literal::TimeSeriesLiteral &literal, OutputState &output) {
    const auto *operations = TimeSeriesDispatch<TimeSeriesLiteralOperations>::instance().find(
        output.runtime_type(), &TimeSeriesLiteralOperations::apply);
    if (operations == nullptr)
        throw std::invalid_argument{"output runtime does not support literal updates"};
    operations->apply(literal, output);
}

TimeSeriesLiteralOperations column_series_literal_operations() {
    return TimeSeriesLiteralOperations{&apply_native_column_series_literal};
}

} // namespace details
} // namespace hg::frame
