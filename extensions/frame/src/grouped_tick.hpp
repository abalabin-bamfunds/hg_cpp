#pragma once

#include "literal_helpers.hpp"
#include "tick_codec.hpp"

#include <hg/time_series/tsd/tsd_runtime_type.hpp>

namespace hg::frame::details {

inline bool grouped_schema(const Schema &schema) {
    return std::ranges::any_of(native_frame_layout(schema).fields,
        [](const auto &field) { return field.structure != nullptr; });
}

// Native diagnostic capture owns the keys and scalar cells of one grouped frame delta.
struct GroupedFieldTick {
    const ScalarType *type{};
    std::optional<ScalarValue<>> key;
    std::vector<GroupedFieldTick> children;
    std::size_t leaf{std::numeric_limits<std::size_t>::max()};
    bool added{};
    bool removed{};

    bool structural_change() const {
        return added || removed || std::ranges::any_of(children, &GroupedFieldTick::structural_change);
    }
};

struct GroupedFrameTick {
    const Schema *schema{};
    std::vector<GroupedFieldTick> fields;
    std::vector<tick_codec::FrameChange> rows;
    std::vector<RowIdRemapping> remappings;
    std::vector<const ScalarType *> leaves;

    static GroupedFrameTick capture(const FrameReadStorage &storage, EvaluationTime time, allocator memory) {
        auto result = GroupedFrameTick{};
        result.schema = storage.schema;
        const auto &layout = native_frame_layout(*storage.schema);
        const auto current = storage.change_time == time;
        if (current && storage.row_identity != nullptr)
            result.remappings.assign(storage.row_identity->remappings.begin(), storage.row_identity->remappings.end());
        auto columns = std::vector<FrameFieldView>{};
        const auto capture_field = [&](auto &&self, FrameFieldView field, const ScalarType &type,
                                       bool parent_added) -> GroupedFieldTick {
            auto value = GroupedFieldTick{.type = &type};
            if (const auto *bundle = type_cast<HierarchicalScalarType>(&type)) {
                const auto &schema = static_cast<const Schema &>(bundle->schema_type());
                for (auto index = std::size_t{}; index != schema.field_count(); ++index)
                    value.children.push_back(self(self, field.field(index),
                        static_cast<const ScalarType &>(*schema.field(index).type), parent_added));
            } else if (const auto *dictionary = type_cast<DictScalarType>(&type)) {
                const auto &runtime = static_cast<const hg::details::TimeSeriesDictionaryRuntimeType &>(field.runtime_type());
                const auto field_current = current && field.last_updated().valid() && field.last_updated().time() == time;
                field.for_each_key([&](const ScalarData &key) {
                    const auto added = parent_added || (field_current &&
                        runtime.find_added(field.last_updated(), field.data(), key) != util::occupancy_index::npos);
                    auto child = self(self, field.at(key), dictionary->mapped_type(), added);
                    child.key.emplace(Scalar<>::from(key), memory);
                    child.added = added;
                    value.children.push_back(std::move(child));
                });
                if (field_current) {
                    auto removed = std::vector<item_id_t>{};
                    runtime.for_each_removed(field.last_updated(), field.data(), &removed,
                        [](void *context, item_id_t id) { static_cast<std::vector<item_id_t> *>(context)->push_back(id); });
                    for (const auto id : removed) {
                        auto child = GroupedFieldTick{.type = &dictionary->mapped_type(), .removed = true};
                        child.key.emplace(Scalar<>::from(runtime.key_data(field.data(), id)), memory);
                        value.children.push_back(std::move(child));
                    }
                }
            } else {
                value.leaf = columns.size();
                columns.push_back(field);
                result.leaves.push_back(&type);
            }
            return value;
        };
        for (auto index = std::size_t{}; index != storage.schema->field_count(); ++index)
            result.fields.push_back(capture_field(capture_field, storage.field(index),
                static_cast<const ScalarType &>(*storage.schema->field(index).type), false));
        if (!current)
            return result;
        if (storage.removed != nullptr)
            for (const auto id : *storage.removed)
                result.rows.push_back({hg::details::TickOperation::remove, id, {}, {}, {}});
        const auto append = [&](row_id_t id, bool added) {
            auto change = tick_codec::FrameChange{added ? hg::details::TickOperation::add : hg::details::TickOperation::tick,
                id, {}, std::vector<tick_codec::Cell>(columns.size()), {}};
            for (auto index = std::size_t{}; index != columns.size(); ++index) {
                const auto &field = columns[index];
                visit_cell_type(*result.leaves[index], [&]<typename Cell>(std::type_identity<Cell>) {
                    const auto view = static_cast<const ColumnSeriesRuntimeType<Cell> &>(field.runtime_type()).input_view(field.data());
                    if (!added && (view.change_time() != time || !view.modified().contains(id)))
                        return;
                    auto cell = view.cell(id);
                    if constexpr (std::same_as<Cell, string>) {
                        if (cell) {
                            change.owners.emplace_back(ScalarValue<string>{*cell, memory});
                            cell = Scalar<string>::from(change.owners.back()).value();
                        }
                    }
                    change.cells[index] = cell;
                });
            }
            for (const auto key : layout.key_fields) {
                const auto field = storage.field(key);
                visit_cell_type(*layout.fields[key].cell_type, [&]<typename Cell>(std::type_identity<Cell>) {
                    const auto column = static_cast<const ColumnSeriesRuntimeType<Cell> &>(field.runtime_type())
                                            .input_view(field.data());
                    const auto cell = column.cell(id);
                    if (!cell)
                        change.key.emplace_back();
                    else if constexpr (std::same_as<Cell, string>)
                        change.key.emplace_back(ScalarValue<string>{*cell, memory});
                    else if constexpr (std::same_as<Cell, i64> || std::same_as<Cell, date_t> ||
                                       std::same_as<Cell, date_time_t> || std::same_as<Cell, symbol>)
                        change.key.emplace_back(*cell);
                });
            }
            result.rows.push_back(std::move(change));
        };
        if (storage.added != nullptr)
            for (const auto id : *storage.added)
                append(id, true);
        if (storage.changed != nullptr)
            for (const auto id : *storage.changed)
                if ((storage.added == nullptr || !storage.added->contains(id)) &&
                    (storage.rows.identity != storage.cycle_start_domain || storage.removed == nullptr ||
                     !storage.removed->contains(id)))
                    append(id, false);
        return result;
    }
};

} // namespace hg::frame::details
