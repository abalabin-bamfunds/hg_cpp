#include <hg/frame/frame.hpp>
#include <hg/frame/literal.hpp>
#include <hg/frame/tsc.hpp>

#include <hg/testing/time_series_tick_comparison.hpp>
#include <hg/time_series/tick_operations.hpp>
#include <hg/time_series/tick_serializer.hpp>
#include <hg/time_series/details/scalar_literal.hpp>
#include "frame_runtime_type.hpp"
#include "literal_helpers.hpp"
#include "tick_codec.hpp"
#include "series_operations.hpp"
#include "grouped_tick.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

namespace hg::frame::details {
namespace {

using tick_codec::Cell;
using tick_codec::FrameChange;
using tick_codec::discard_cell;
using tick_codec::read_cell;
using tick_codec::read_change;
using tick_codec::read_schema;

struct ExpectedFrameChange {
    bool removal{};
    std::vector<KeyValue> key;
    std::vector<Cell> cells;
};

enum class RowEventKind : std::uint8_t { add, modify, remove, invalidate };

struct RowEvent {
    std::size_t tick{};
    RowEventKind kind{};
    std::vector<Cell> cells;

    bool operator==(const RowEvent &) const = default;
};

struct RowHistory {
    std::vector<RowEvent> events;
};

class RowHistoryMatcher {
  public:
    bool expected_seen(std::string_view name) const {
        return expected_by_name_.contains(name);
    }

    bool expected_active(std::string_view name) const {
        const auto found = expected_by_name_.find(name);
        return found != expected_by_name_.end() && expected_[found->second].active;
    }

    void expect_add(std::string name, std::vector<Cell> cells, std::size_t tick) {
        if (expected_seen(name))
            throw std::invalid_argument{"named row expectation reused a name"};
        expected_.push_back({std::move(name), {}, true});
        const auto index = expected_.size() - 1;
        expected_by_name_.emplace(expected_.back().name, index);
        append(expected_[index].history, RowEventKind::add, std::move(cells), tick);
        ++expected_counts_[0];
    }

    void expect_modify(std::string_view name, std::vector<Cell> cells, std::size_t tick) {
        auto &history = active_expected(name);
        append(history.history, RowEventKind::modify, std::move(cells), tick);
        ++expected_counts_[1];
    }

    void expect_remove(std::string_view name, std::size_t tick) {
        auto &history = active_expected(name);
        append(history.history, RowEventKind::remove, {}, tick);
        history.active = false;
        ++expected_counts_[2];
    }

    void add_actual(row_id_t id, std::vector<Cell> cells, std::size_t tick) {
        if (actual_by_id_.contains(id))
            throw std::invalid_argument{"frame tick added an active row ID"};
        actual_.push_back({});
        const auto index = actual_.size() - 1;
        actual_by_id_.emplace(id, index);
        append(actual_.back(), RowEventKind::add, std::move(cells), tick);
        ++actual_counts_[0];
    }

    void modify_actual(row_id_t id, std::vector<Cell> cells, std::size_t tick) {
        append(active_actual_history(id), RowEventKind::modify, std::move(cells), tick);
        ++actual_counts_[1];
    }

    void remap_actual(std::span<const RowIdRemapping> mappings) {
        auto rows = std::vector<decltype(actual_by_id_)::node_type>{};
        rows.reserve(mappings.size());
        for (const auto [old_id, new_id] : mappings) {
            auto row = actual_by_id_.extract(old_id);
            row.key() = new_id;
            rows.push_back(std::move(row));
        }
        for (auto &row : rows)
            actual_by_id_.insert(std::move(row));
    }

    void remove_actual(row_id_t id, std::size_t tick) {
        append(active_actual_history(id), RowEventKind::remove, {}, tick);
        actual_by_id_.erase(id);
        ++actual_counts_[2];
    }

    bool finish_tick() {
        const auto matches = expected_counts_ == actual_counts_;
        expected_counts_ = {};
        actual_counts_ = {};
        return matches;
    }

    void invalidate(std::size_t tick) {
        for (auto &history : expected_) {
            if (!history.active)
                continue;
            append(history.history, RowEventKind::invalidate, {}, tick);
            history.active = false;
        }
        for (const auto &[id, index] : actual_by_id_) {
            static_cast<void>(id);
            append(actual_[index], RowEventKind::invalidate, {}, tick);
        }
        actual_by_id_.clear();
    }

    bool finish() const {
        if (expected_.size() != actual_.size())
            return false;

        auto matched = std::vector<bool>(actual_.size());
        for (const auto &expected : expected_) {
            auto found = false;
            for (auto index = std::size_t{}; index != actual_.size(); ++index) {
                if (matched[index] || expected.history.events != actual_[index].events)
                    continue;
                matched[index] = true;
                found = true;
                break;
            }
            if (!found)
                return false;
        }
        return true;
    }

  private:
    struct ExpectedHistory {
        std::string name;
        RowHistory history;
        bool active{};
    };

    static void append(RowHistory &history, RowEventKind kind, std::vector<Cell> cells, std::size_t tick) {
        history.events.push_back({tick, kind, std::move(cells)});
    }

    ExpectedHistory &active_expected(std::string_view name) {
        const auto found = expected_by_name_.find(name);
        if (found == expected_by_name_.end() || !expected_[found->second].active)
            throw std::invalid_argument{"named row expectation does not name an active row"};
        return expected_[found->second];
    }

    RowHistory &active_actual_history(row_id_t id) {
        const auto found = actual_by_id_.find(id);
        if (found == actual_by_id_.end())
            throw std::invalid_argument{"frame tick changed or removed an inactive row ID"};
        return actual_[found->second];
    }

    struct NameHash {
        using is_transparent = void;

        std::size_t operator()(std::string_view value) const noexcept {
            return std::hash<std::string_view>{}(value);
        }
    };

    std::vector<ExpectedHistory> expected_;
    std::vector<RowHistory> actual_;
    std::unordered_map<std::string, std::size_t, NameHash, std::equal_to<>> expected_by_name_;
    std::unordered_map<row_id_t, std::size_t> actual_by_id_;
    std::array<std::size_t, 3> expected_counts_{};
    std::array<std::size_t, 3> actual_counts_{};
};

using FrameColumnView = std::variant<ColumnSeriesView<bool>, ColumnSeriesView<i64>, ColumnSeriesView<double>,
                                     ColumnSeriesView<date_t>, ColumnSeriesView<date_time_t>,
                                     ColumnSeriesView<string>, ColumnSeriesView<symbol>>;

std::vector<FrameColumnView> bind_frame_columns(const FrameReadStorage &storage) {
    auto columns = std::vector<FrameColumnView>{};
    columns.reserve(storage.schema->field_count());
    for (auto index = std::size_t{}; index != storage.schema->field_count(); ++index) {
        const auto binding = storage.column(index);
        columns.push_back(visit_cell_type(*binding.cell_type, [&]<typename Cell>(std::type_identity<Cell>) {
            auto view = std::optional<ColumnSeriesView<Cell>>{};
            binding.bind_column_series_view(binding.payload, std::addressof(view));
            return FrameColumnView{*view};
        }));
    }
    return columns;
}

template <typename Encoding, typename Context, typename T>
void write_column_cell(Context &writer, const ColumnSeriesView<T> &column, row_id_t id) {
    const auto value = column.cell(id);
    writer.template write_integer<std::uint8_t>(static_cast<std::uint8_t>(value.has_value()));
    if (!value)
        return;

    if constexpr (std::same_as<T, string>) {
        const auto &storage = column.scalar_storage();
        const auto &stored = storage.native->stored(*storage.physical_rows, id);
        Encoding::write_scalar(writer, Scalar<string>::from(stored));
    } else {
        Encoding::write_scalar(writer, Scalar<T>::from(*value));
    }
}

template <typename Encoding, typename Context>
void write_column_cell(Context &writer, const std::vector<FrameColumnView> &columns, std::size_t index, row_id_t id) {
    std::visit(
        [&](const auto &column) {
            write_column_cell<Encoding>(writer, column, id);
        },
        columns[index]);
}

template <typename Encoding, typename Context>
void write_live_key(Context &writer, const std::vector<FrameColumnView> &columns, const NativeFrameLayout &layout,
                    row_id_t id) {
    for (const auto index : layout.key_fields)
        write_column_cell<Encoding>(writer, columns, index, id);
}

template <typename Encoding, typename Context>
void write_frame_tick(const hg::details::TimeSeriesInputData &input, Context &writer, allocator memory) {
    const auto &runtime = static_cast<const FrameSeriesRuntimeType &>(input.runtime_type());
    auto storage = runtime.input_storage(input.data());
    storage.last_updated = input.last_updated();
    storage.modified = input.modified();
    const auto &layout = native_frame_layout(*storage.schema);
    if (grouped_schema(*storage.schema)) {
        if constexpr (std::same_as<Encoding, hg::details::NativeTickEncoding>) {
            auto value = std::make_shared<GroupedFrameTick>(
                GroupedFrameTick::capture(storage, input.last_updated(), memory));
            writer.template write_scalar<Opaque<std::shared_ptr<GroupedFrameTick>>>(std::move(value));
            return;
        } else {
            throw std::invalid_argument{"TSF wire encoding does not support frame column groups"};
        }
    }
    const auto current = storage.change_time == input.last_updated();

    if constexpr (std::same_as<Encoding, hg::details::NativeTickEncoding>) {
        writer.write_bytes(std::as_bytes(std::span{std::addressof(storage.schema), std::size_t{1}}));
        const auto source_domain = reinterpret_cast<std::uintptr_t>(storage.rows.identity);
        writer.write_bytes(std::as_bytes(std::span{&source_domain, std::size_t{1}}));
    }

    auto remappings = current && storage.row_identity != nullptr
                          ? storage.row_identity->remappings
                          : std::span<const RowIdRemapping>{};
    writer.template write_integer<std::uint32_t>(static_cast<std::uint32_t>(remappings.size()));
    for (const auto [old_id, new_id] : remappings) {
        writer.write_integer(old_id);
        writer.write_integer(new_id);
    }
    auto changed_columns = std::vector<std::size_t>{};
    if (current) {
        storage.each_changed_column(std::addressof(changed_columns), [](void *context, std::size_t index) {
            static_cast<std::vector<std::size_t> *>(context)->push_back(index);
        });
    }
    if (changed_columns.size() > std::numeric_limits<std::uint32_t>::max())
        throw std::length_error{"frame tick has too many changed columns"};
    writer.template write_integer<std::uint32_t>(static_cast<std::uint32_t>(changed_columns.size()));
    for (const auto index : changed_columns)
        writer.write_integer(static_cast<std::uint32_t>(index));

    if (!current) {
        Encoding::write_header(writer, hg::details::TickHeader{hg::details::TickOperation::end});
        return;
    }
    const auto columns = bind_frame_columns(storage);

    if (storage.removed != nullptr)
        for (const auto id : *storage.removed) {
            Encoding::write_header(writer, hg::details::TickHeader{hg::details::TickOperation::remove});
            writer.write_integer(id);
        }

    if (storage.added != nullptr) {
        for (const auto id : *storage.added) {
            Encoding::write_header(writer, hg::details::TickHeader{hg::details::TickOperation::add});
            writer.write_integer(id);
            write_live_key<Encoding>(writer, columns, layout, id);
            for (auto index = std::size_t{}; index != layout.fields.size(); ++index) {
                if (std::ranges::find(layout.key_fields, index) == layout.key_fields.end())
                    write_column_cell<Encoding>(writer, columns, index, id);
            }
        }
    }

    if (storage.changed != nullptr) {
        for (const auto id : *storage.changed) {
            if ((storage.added != nullptr && storage.added->contains(id)) ||
                (storage.rows.identity == storage.cycle_start_domain &&
                 storage.removed != nullptr && storage.removed->contains(id)))
                continue;
            Encoding::write_header(writer, hg::details::TickHeader{hg::details::TickOperation::tick});
            writer.write_integer(id);
            write_live_key<Encoding>(writer, columns, layout, id);

            auto modified_count = std::uint32_t{};
            for (const auto index : changed_columns) {
                const auto *modified = storage.modified_at(index);
                if (modified != nullptr && modified->contains(id))
                    ++modified_count;
            }
            writer.write_integer(modified_count);
            for (const auto index : changed_columns) {
                const auto *modified = storage.modified_at(index);
                if (modified == nullptr || !modified->contains(id))
                    continue;
                writer.write_integer(static_cast<std::uint32_t>(index));
                write_column_cell<Encoding>(writer, columns, index, id);
            }
        }
    }
    Encoding::write_header(writer, hg::details::TickHeader{hg::details::TickOperation::end});
}

template <typename Encoding, typename Context, cell_type T>
void write_column_tick(const In<TSC<T>> &input, Context &writer) {
    const auto descriptor = input.extension_descriptor();
    const auto storage = ColumnSeriesView<T>{descriptor.storage};
    if constexpr (std::same_as<Encoding, hg::details::NativeTickEncoding>) {
        const auto source_domain = reinterpret_cast<std::uintptr_t>(storage.row_domain());
        writer.write_bytes(std::as_bytes(std::span{&source_domain, std::size_t{1}}));
    }
    const auto remappings = input.row_id_remappings();
    writer.template write_integer<std::uint32_t>(static_cast<std::uint32_t>(remappings.size()));
    for (const auto [old_id, new_id] : remappings) {
        writer.write_integer(old_id);
        writer.write_integer(new_id);
    }
    if (storage.change_time() != input.last_updated()) {
        Encoding::write_header(writer, hg::details::TickHeader{hg::details::TickOperation::end});
        return;
    }

    for (const auto id : storage.removed()) {
        Encoding::write_header(writer, hg::details::TickHeader{hg::details::TickOperation::remove});
        writer.write_integer(id);
    }

    for (const auto id : storage.added()) {
        Encoding::write_header(writer, hg::details::TickHeader{hg::details::TickOperation::add});
        writer.write_integer(id);
        write_column_cell<Encoding>(writer, storage, id);
    }
    for (const auto id : storage.modified()) {
        if (storage.added().contains(id))
            continue;
        Encoding::write_header(writer, hg::details::TickHeader{hg::details::TickOperation::tick});
        writer.write_integer(id);
        write_column_cell<Encoding>(writer, storage, id);
    }
    Encoding::write_header(writer, hg::details::TickHeader{hg::details::TickOperation::end});
}

void discard_frame_tick(util::buffer_reader &reader) {
    const auto &schema = read_schema(reader);
    static_cast<void>(reader.read_raw<std::uintptr_t>());
    tick_codec::skip_row_id_remappings(reader);
    tick_codec::skip_changed_columns(reader);
    const auto &layout = native_frame_layout(schema);
    for (;;) {
        const auto header = hg::details::TickHeader::read(reader);
        if (header.operation == hg::details::TickOperation::end)
            return;

        static_cast<void>(reader.read_raw<row_id_t>());
        if (header.operation == hg::details::TickOperation::remove)
            continue;
        for (auto index : layout.key_fields)
            discard_cell(reader, *layout.fields[index].cell_type);
        if (header.operation == hg::details::TickOperation::add) {
            for (auto index = std::size_t{}; index != schema.field_count(); ++index)
                if (std::ranges::find(layout.key_fields, index) == layout.key_fields.end())
                    discard_cell(reader, *layout.fields[index].cell_type);
            continue;
        }
        if (header.operation != hg::details::TickOperation::tick)
            throw std::invalid_argument{"invalid frame tick operation"};

        const auto field_count = reader.read_raw<std::uint32_t>();
        for (auto count = std::uint32_t{}; count != field_count; ++count) {
            const auto index = reader.read_raw<std::uint32_t>();
            discard_cell(reader, *layout.fields[index].cell_type);
        }
    }
}

std::vector<ExpectedFrameChange> read_expected_changes(const literal::TimeSeriesLiteral &expected,
                                                       const hg::Schema &schema,
                                                       const NativeFrameLayout &layout) {
    const auto entries = expected.visit(
        [](const literal::ScalarLiteralItem &) -> std::span<const literal::ScalarLiteral> {
            throw std::invalid_argument{"TSF delta literal must contain a sequence of row changes"};
        },
        [](std::span<const literal::ScalarLiteral> values) { return values; }).value();

    auto changes = std::vector<ExpectedFrameChange>{};
    changes.reserve(entries.size());
    for (const auto &entry : entries) {
        const auto tagged = literal::TaggedLiteral::from(entry);
        if (tagged && tagged->sentinel != literal::REMOVE)
            throw std::invalid_argument{"TSF delta literal does not accept this tagged literal"};
        const auto removal = tagged.has_value();
        const auto &row = removal ? tagged->argument : entry;
        const auto fields = read_named_frame_fields(row, schema, layout, removal);
        auto change = ExpectedFrameChange{.removal = removal,
                                          .key = read_literal_key(fields, layout),
                                          .cells = std::vector<Cell>(schema.field_count())};
        if (!removal) {
            for (auto index = std::size_t{}; index != fields.size(); ++index) {
                if (fields[index] == nullptr || std::ranges::find(layout.key_fields, index) != layout.key_fields.end())
                    continue;
                visit_cell_type(*layout.fields[index].cell_type, [&]<typename Cell>(std::type_identity<Cell>) {
                    change.cells[index] = read_literal_cell<Cell>(*fields[index]);
                });
            }
        }
        changes.push_back(std::move(change));
    }

    for (auto index = std::size_t{}; index != changes.size(); ++index) {
        for (auto candidate = index + 1; candidate != changes.size(); ++candidate) {
            if (changes[index].removal == changes[candidate].removal &&
                key_values_equal(changes[index].key, changes[candidate].key))
                throw std::invalid_argument{"TSF delta literal contains duplicate row keys"};
        }
    }
    return changes;
}

bool matches_expected(const FrameChange &actual, const ExpectedFrameChange &expected,
                      const NativeFrameLayout &layout) {
    const auto is_removal = actual.operation == hg::details::TickOperation::remove;
    if (is_removal != expected.removal || !key_values_equal(actual.key, expected.key))
        return false;
    if (is_removal)
        return true;

    const auto actual_addition = actual.operation == hg::details::TickOperation::add;
    for (auto index = std::size_t{}; index != expected.cells.size(); ++index) {
        if (std::ranges::find(layout.key_fields, index) != layout.key_fields.end())
            continue;

        if (actual_addition && std::holds_alternative<std::monostate>(expected.cells[index])) {
            const auto actual_is_valid = std::visit([](const auto &cell) {
                using Cell = std::remove_cvref_t<decltype(cell)>;
                if constexpr (std::same_as<Cell, std::monostate>)
                    return false;
                else
                    return cell.has_value();
            }, actual.cells[index]);
            if (actual_is_valid)
                return false;
            continue;
        }
        if (actual.cells[index] != expected.cells[index])
            return false;
    }
    return true;
}

Cell read_named_frame_cell(const literal::ScalarLiteral *value, const ScalarType &type,
                           bool omitted_is_null) {
    if (value == nullptr) {
        if (!omitted_is_null)
            return std::monostate{};
        return visit_cell_type(type, []<typename CellType>(std::type_identity<CellType>) -> Cell {
            return std::optional<cell_value_t<CellType>>{};
        });
    }
    return visit_cell_type(type, [&]<typename CellType>(std::type_identity<CellType>) -> Cell {
        return read_literal_cell<CellType>(*value);
    });
}

void read_named_frame_expectations(const literal::TimeSeriesLiteral &expected, const hg::Schema &schema,
                                   const NativeFrameLayout &layout, RowHistoryMatcher &history,
                                   std::size_t tick) {
    const auto entries = expected.visit(
        [](const literal::ScalarLiteralItem &) -> std::span<const literal::ScalarLiteral> {
            throw std::invalid_argument{"unkeyed TSF expectation must contain named row changes"};
        },
        [](std::span<const literal::ScalarLiteral> values) { return values; }).value();

    for (const auto &entry : entries) {
        const auto pair = hg::details::scalar_literal::pair(
            entry, "unkeyed TSF row changes must contain a name and row value");
        const auto name = std::string{read_literal_field_name(*pair.first)};
        const auto *sentinel = literal::Sentinel::from(*pair.second);
        if (sentinel != nullptr) {
            if (*sentinel != literal::REMOVED)
                throw std::invalid_argument{"unkeyed TSF expectation uses an unsupported sentinel"};
            history.expect_remove(name, tick);
            continue;
        }

        if (history.expected_seen(name) && !history.expected_active(name))
            throw std::invalid_argument{"named row expectation reused a name"};
        const auto addition = !history.expected_seen(name);
        const auto fields = read_named_frame_fields(*pair.second, schema, layout, false);
        auto cells = std::vector<Cell>(schema.field_count());
        for (auto index = std::size_t{}; index != schema.field_count(); ++index) {
            cells[index] = read_named_frame_cell(fields[index], *layout.fields[index].cell_type, addition);
        }
        if (addition)
            history.expect_add(name, std::move(cells), tick);
        else
            history.expect_modify(name, std::move(cells), tick);
    }
}

class FrameHistoryComparison final : public testing::TickLiteralComparisonState {
  public:
    bool compare(util::buffer_reader &reader, const TimeSeriesType &,
                 const literal::TimeSeriesLiteral &expected, std::size_t tick) override {
        const auto &schema = read_schema(reader);
        static_cast<void>(reader.read_raw<std::uintptr_t>());
        auto remappings = tick_codec::read_row_id_remappings(reader);
        tick_codec::skip_changed_columns(reader);
        const auto &layout = native_frame_layout(schema);
        if (!layout.key_fields.empty())
            return compare_keyed_frame_payload(reader, schema, expected, remappings);

        read_named_frame_expectations(expected, schema, layout, history_, tick);
        for (;;) {
            const auto header = hg::details::TickHeader::read(reader);
            if (header.operation == hg::details::TickOperation::end)
                break;
            if (header.operation != hg::details::TickOperation::add &&
                header.operation != hg::details::TickOperation::tick &&
                header.operation != hg::details::TickOperation::remove)
                throw std::invalid_argument{"invalid unkeyed TSF tick operation"};

            auto change = read_change(reader, schema, layout, header);
            if (header.operation == hg::details::TickOperation::add)
                history_.add_actual(change.id, std::move(change.cells), tick);
            else if (header.operation == hg::details::TickOperation::tick)
                history_.modify_actual(change.id, std::move(change.cells), tick);
            else
                history_.remove_actual(change.id, tick);
        }
        return history_.finish_tick();
    }

    void invalidate(std::size_t tick) override {
        history_.invalidate(tick);
        keys_by_id_.clear();
    }

    bool finish() override { return history_.finish(); }

  private:
    bool compare_keyed_frame_payload(util::buffer_reader &reader, const hg::Schema &schema,
                                     const literal::TimeSeriesLiteral &expected,
                                     std::vector<RowIdRemapping> &remappings) {
        const auto &layout = native_frame_layout(schema);
        auto expected_changes = read_expected_changes(expected, schema, layout);
        auto matched = std::vector<bool>(expected_changes.size());

        for (;;) {
            const auto header = hg::details::TickHeader::read(reader);
            if (header.operation != hg::details::TickOperation::remove && !remappings.empty()) {
                auto rows = std::vector<decltype(keys_by_id_)::node_type>{};
                rows.reserve(remappings.size());
                for (const auto [old_id, new_id] : remappings) {
                    auto row = keys_by_id_.extract(old_id);
                    row.key() = new_id;
                    rows.push_back(std::move(row));
                }
                for (auto &row : rows)
                    keys_by_id_.insert(std::move(row));
                remappings.clear();
            }
            if (header.operation == hg::details::TickOperation::end)
                return std::ranges::all_of(matched, [](bool value) { return value; });
            if (header.operation != hg::details::TickOperation::add &&
                header.operation != hg::details::TickOperation::tick &&
                header.operation != hg::details::TickOperation::remove)
                return false;

            auto actual = read_change(reader, schema, layout, header);
            if (header.operation == hg::details::TickOperation::remove) {
                const auto found = keys_by_id_.find(actual.id);
                if (found == keys_by_id_.end())
                    return false;
                actual.key = std::move(found->second);
                keys_by_id_.erase(found);
            } else if (header.operation != hg::details::TickOperation::add) {
                const auto found = keys_by_id_.find(actual.id);
                if (found == keys_by_id_.end() || !key_values_equal(found->second, actual.key))
                    return false;
            }
            auto candidate = expected_changes.size();
            for (auto index = std::size_t{}; index != expected_changes.size(); ++index) {
                if (matched[index] || !matches_expected(actual, expected_changes[index], layout))
                    continue;
                candidate = index;
                break;
            }
            if (candidate == expected_changes.size())
                return false;
            if (header.operation == hg::details::TickOperation::add &&
                !keys_by_id_.emplace(actual.id, std::move(actual.key)).second)
                return false;
            matched[candidate] = true;
        }
    }

    RowHistoryMatcher history_;
    std::unordered_map<row_id_t, std::vector<KeyValue>> keys_by_id_;
};

template <cell_type T> class ColumnHistoryComparison final : public testing::TickLiteralComparisonState {
  public:
    bool compare(util::buffer_reader &reader, const TimeSeriesType &,
                 const literal::TimeSeriesLiteral &expected, std::size_t tick) override {
        static_cast<void>(reader.read_raw<std::uintptr_t>());
        auto remappings = tick_codec::read_row_id_remappings(reader);
        const auto entries = expected.visit(
            [](const literal::ScalarLiteralItem &) -> std::span<const literal::ScalarLiteral> {
                throw std::invalid_argument{"TSC expectation must contain named row changes"};
            },
            [](std::span<const literal::ScalarLiteral> values) { return values; }).value();

        for (const auto &entry : entries) {
            const auto pair = hg::details::scalar_literal::pair(
                entry, "TSC row changes must contain a name and cell value");
            const auto name = std::string{read_literal_field_name(*pair.first)};
            const auto *sentinel = literal::Sentinel::from(*pair.second);
            if (sentinel != nullptr && *sentinel == literal::REMOVED) {
                history_.expect_remove(name, tick);
                continue;
            }

            if (history_.expected_seen(name) && !history_.expected_active(name))
                throw std::invalid_argument{"named row expectation reused a name"};
            auto cells = std::vector<Cell>{read_literal_cell<T>(*pair.second)};
            if (history_.expected_seen(name))
                history_.expect_modify(name, std::move(cells), tick);
            else
                history_.expect_add(name, std::move(cells), tick);
        }

        for (;;) {
            const auto header = hg::details::TickHeader::read(reader);
            if (header.operation == hg::details::TickOperation::end)
                break;
            const auto id = reader.read_raw<row_id_t>();
            if (header.operation != hg::details::TickOperation::remove && !remappings.empty()) {
                history_.remap_actual(remappings);
                remappings.clear();
            }
            if (header.operation == hg::details::TickOperation::add)
                history_.add_actual(id, {read_cell<T>(reader)}, tick);
            else if (header.operation == hg::details::TickOperation::tick)
                history_.modify_actual(id, {read_cell<T>(reader)}, tick);
            else if (header.operation == hg::details::TickOperation::remove)
                history_.remove_actual(id, tick);
            else
                throw std::invalid_argument{"invalid TSC tick operation"};
        }
        return history_.finish_tick();
    }

    void invalidate(std::size_t tick) override { history_.invalidate(tick); }

    bool finish() override { return history_.finish(); }

  private:
    RowHistoryMatcher history_;
};

std::vector<const literal::ScalarLiteral *> group_bundle_fields(const literal::ScalarLiteral *literal,
                                                                const Schema &schema) {
    auto fields = std::vector<const literal::ScalarLiteral *>(schema.field_count());
    if (literal == nullptr)
        return fields;
    for (const auto &entry : hg::details::scalar_literal::sequence(*literal)) {
        const auto pair = hg::details::scalar_literal::pair(entry, "a group Bundle requires named fields");
        const auto *field = schema.find(symbol{read_literal_field_name(*pair.first)});
        if (field == nullptr)
            throw std::invalid_argument{"a group Bundle names an unknown field"};
        const auto index = static_cast<std::size_t>(field - schema.fields().data());
        if (fields[index] != nullptr)
            throw std::invalid_argument{"a group Bundle repeats a field"};
        fields[index] = pair.second;
    }
    return fields;
}

std::vector<const literal::ScalarLiteral *> group_dictionary_fields(const GroupedFieldTick &field,
                                                                    const literal::ScalarLiteral *literal) {
    auto fields = std::vector<const literal::ScalarLiteral *>(field.children.size());
    if (literal == nullptr)
        return fields;
    const auto &dictionary = static_cast<const DictScalarType &>(*field.type);
    const auto &runtime = resolve_scalar_runtime_type(dictionary.key_type(), {});
    auto memory = allocator{};
    for (const auto &entry : hg::details::scalar_literal::sequence(*literal)) {
        const auto pair = hg::details::scalar_literal::pair(entry, "a group Dict requires key and value pairs");
        const auto key = ScalarValue<>::from_literal(runtime, *pair.first, memory);
        auto found = false;
        for (auto index = std::size_t{}; index != field.children.size(); ++index) {
            if (!field.children[index].key->view().equals(key.view()))
                continue;
            if (fields[index] != nullptr)
                throw std::invalid_argument{"a group Dict repeats a key"};
            fields[index] = pair.second;
            found = true;
            break;
        }
        if (!found)
            throw std::invalid_argument{"a group expectation names an absent category"};
    }
    return fields;
}

bool compare_group_structure(const GroupedFieldTick &field, const literal::ScalarLiteral *literal) {
    if (field.removed) {
        const auto *sentinel = literal == nullptr ? nullptr : literal::Sentinel::from(*literal);
        return sentinel != nullptr && *sentinel == literal::REMOVED;
    }
    if (field.added && literal == nullptr)
        return false;
    if (const auto *bundle = type_cast<HierarchicalScalarType>(field.type)) {
        const auto fields = group_bundle_fields(literal, static_cast<const Schema &>(bundle->schema_type()));
        for (auto index = std::size_t{}; index != field.children.size(); ++index)
            if (!compare_group_structure(field.children[index], fields[index]))
                return false;
    } else if (type_cast<DictScalarType>(field.type) != nullptr) {
        const auto fields = group_dictionary_fields(field, literal);
        for (auto index = std::size_t{}; index != field.children.size(); ++index)
            if (!compare_group_structure(field.children[index], fields[index]))
                return false;
    } else if (literal != nullptr && !hg::details::scalar_literal::sequence(*literal).empty()) {
        throw std::invalid_argument{"a groups expectation may change only group membership"};
    }
    return true;
}

void read_group_row_cells(const GroupedFieldTick &field, const literal::ScalarLiteral *literal,
                          bool addition, std::vector<Cell> &cells) {
    if (field.removed) {
        if (literal != nullptr)
            throw std::invalid_argument{"a row expectation names a removed group"};
        return;
    }
    if (const auto *bundle = type_cast<HierarchicalScalarType>(field.type)) {
        const auto fields = group_bundle_fields(literal, static_cast<const Schema &>(bundle->schema_type()));
        for (auto index = std::size_t{}; index != field.children.size(); ++index)
            read_group_row_cells(field.children[index], fields[index], addition, cells);
    } else if (type_cast<DictScalarType>(field.type) != nullptr) {
        const auto fields = group_dictionary_fields(field, literal);
        for (auto index = std::size_t{}; index != field.children.size(); ++index)
            read_group_row_cells(field.children[index], fields[index], addition, cells);
    } else {
        cells[field.leaf] = read_named_frame_cell(literal, *field.type, addition);
    }
}

class GroupedFrameHistoryComparison final : public testing::TickLiteralComparisonState {
  public:
    bool compare(util::buffer_reader &reader, const TimeSeriesType &,
                 const literal::TimeSeriesLiteral &expected, std::size_t tick_index) override {
        const auto captured = Scalar<Opaque<std::shared_ptr<GroupedFrameTick>>>::from(reader.peek<ScalarValue<>>()).value();
        reader.consume<ScalarValue<>>();
        const auto &tick = *captured;
        const auto envelope = grouped_literal(expected);
        const auto &layout = native_frame_layout(*tick.schema);
        const auto groups = envelope.groups == nullptr ? std::vector<const literal::ScalarLiteral *>(tick.fields.size()) :
            read_named_frame_fields(*envelope.groups, *tick.schema, layout, false, false);
        for (auto index = std::size_t{}; index != tick.fields.size(); ++index)
            if (!compare_group_structure(tick.fields[index], groups[index]))
                return false;
        const auto rows = envelope.rows == nullptr ? std::span<const literal::ScalarLiteral>{} :
            hg::details::scalar_literal::sequence(*envelope.rows);
        if (!layout.key_fields.empty())
            return compare_keyed(tick, rows);
        for (const auto &entry : rows) {
            const auto pair = hg::details::scalar_literal::pair(entry, "unkeyed TSF changes require a row name and value");
            const auto name = std::string{read_literal_field_name(*pair.first)};
            if (const auto *sentinel = literal::Sentinel::from(*pair.second); sentinel != nullptr && *sentinel == literal::REMOVED) {
                history_.expect_remove(name, tick_index);
                continue;
            }
            const auto addition = !history_.expected_seen(name);
            auto cells = expected_cells(tick, *pair.second, addition);
            if (addition)
                history_.expect_add(name, std::move(cells), tick_index);
            else
                history_.expect_modify(name, std::move(cells), tick_index);
        }
        auto remapped = false;
        for (const auto &row : tick.rows) {
            if (row.operation != hg::details::TickOperation::remove && !remapped) {
                history_.remap_actual(tick.remappings);
                remapped = true;
            }
            if (row.operation == hg::details::TickOperation::add)
                history_.add_actual(row.id, row.cells, tick_index);
            else if (row.operation == hg::details::TickOperation::tick)
                history_.modify_actual(row.id, row.cells, tick_index);
            else
                history_.remove_actual(row.id, tick_index);
        }
        return history_.finish_tick();
    }
    void invalidate(std::size_t tick) override { history_.invalidate(tick); keys_.clear(); }
    bool finish() override { return history_.finish(); }

  private:
    static std::vector<Cell> expected_cells(const GroupedFrameTick &tick, const literal::ScalarLiteral &literal,
                                            bool addition) {
        const auto &layout = native_frame_layout(*tick.schema);
        const auto fields = read_named_frame_fields(literal, *tick.schema, layout, false);
        auto cells = std::vector<Cell>(tick.leaves.size());
        for (auto index = std::size_t{}; index != fields.size(); ++index)
            read_group_row_cells(tick.fields[index], fields[index], addition, cells);
        return cells;
    }
    bool compare_keyed(const GroupedFrameTick &tick, std::span<const literal::ScalarLiteral> rows) {
        const auto &layout = native_frame_layout(*tick.schema);
        auto expected = std::vector<ExpectedFrameChange>{};
        for (const auto &literal : rows) {
            if (const auto tagged = literal::TaggedLiteral::from(literal)) {
                if (tagged->sentinel != literal::REMOVE)
                    throw std::invalid_argument{"a keyed TSF removal expectation requires REMOVE"};
                const auto fields = read_named_frame_fields(tagged->argument, *tick.schema, layout, true);
                expected.push_back({true, read_literal_key(fields, layout), {}});
                continue;
            }
            const auto fields = read_named_frame_fields(literal, *tick.schema, layout, false);
            auto key = read_literal_key(fields, layout);
            const auto addition = std::ranges::any_of(tick.rows, [&](const auto &row) {
                return row.operation == hg::details::TickOperation::add && key_values_equal(row.key, key);
            });
            expected.push_back({false, std::move(key), expected_cells(tick, literal, addition)});
        }
        auto matched = std::vector<bool>(expected.size());
        auto remapped = false;
        for (const auto &row : tick.rows) {
            if (row.operation != hg::details::TickOperation::remove && !remapped) {
                auto extracted = std::vector<decltype(keys_)::node_type>{};
                for (const auto [old_id, new_id] : tick.remappings) {
                    auto node = keys_.extract(old_id);
                    node.key() = new_id;
                    extracted.push_back(std::move(node));
                }
                for (auto &node : extracted)
                    keys_.insert(std::move(node));
                remapped = true;
            }
            const auto removal = row.operation == hg::details::TickOperation::remove;
            const auto &key = removal ? keys_.at(row.id) : row.key;
            auto found = false;
            for (auto index = std::size_t{}; index != expected.size(); ++index) {
                if (matched[index] || expected[index].removal != removal || !key_values_equal(expected[index].key, key))
                    continue;
                if (!removal) {
                    auto actual = row.cells;
                    auto wanted = expected[index].cells;
                    for (const auto field : layout.key_fields) {
                        actual[tick.fields[field].leaf] = std::monostate{};
                        wanted[tick.fields[field].leaf] = std::monostate{};
                    }
                    if (actual != wanted)
                        continue;
                }
                matched[index] = true;
                found = true;
                break;
            }
            if (!found)
                return false;
            if (removal)
                keys_.erase(row.id);
            else {
                auto copied = std::vector<KeyValue>{};
                for (const auto &cell : row.key)
                    std::visit([&](const auto &value) {
                        if constexpr (std::same_as<std::remove_cvref_t<decltype(value)>, ScalarValue<string>>)
                            copied.emplace_back(ScalarValue<string>{value.view()});
                        else
                            copied.emplace_back(value);
                    }, cell);
                keys_.insert_or_assign(row.id, std::move(copied));
            }
        }
        return std::ranges::all_of(matched, [](bool value) { return value; });
    }
    RowHistoryMatcher history_;
    std::unordered_map<row_id_t, std::vector<KeyValue>> keys_;
};

template <cell_type T> void discard_column_tick(util::buffer_reader &reader) {
    static_cast<void>(reader.read_raw<std::uintptr_t>());
    tick_codec::skip_row_id_remappings(reader);
    for (;;) {
        const auto header = hg::details::TickHeader::read(reader);
        if (header.operation == hg::details::TickOperation::end)
            return;
        static_cast<void>(reader.read_raw<row_id_t>());
        if (header.operation == hg::details::TickOperation::add ||
            header.operation == hg::details::TickOperation::tick) {
            discard_cell(reader, cpp_scalar_type<T>());
        } else if (header.operation != hg::details::TickOperation::remove) {
            throw std::invalid_argument{"invalid TSC tick operation"};
        }
    }
}

const auto registered_tick_operations = [] {
    auto frame_operations = TimeSeriesTickOperations::for_discard(
        [](const TimeSeriesType &type, NativeTickReadContext &reader) {
            const auto &schema = static_cast<const Schema &>(static_cast<const FrameSeriesType &>(type).schema_type());
            if (grouped_schema(schema))
                reader.reader().skip<ScalarValue<>>();
            else
                discard_frame_tick(reader.reader());
        });
    static_cast<void>(frame_operations.set_write<TS_T>(
        [](const In<TS_T> &input, auto &writer, allocator &memory) {
            using Context = std::remove_cvref_t<decltype(writer)>;
            if constexpr (std::same_as<Context, NativeTickWriteContext>)
                write_frame_tick<hg::details::NativeTickEncoding>(input.input_data(), writer, memory);
            else
                write_frame_tick<hg::details::WireTickEncoding>(input.input_data(), writer, memory);
        }));
    static_cast<void>(TimeSeriesDispatch<TimeSeriesTickOperations>::instance().add<FrameSeriesType>(
        std::move(frame_operations)));
    static_cast<void>(TimeSeriesDispatch<testing::TickLiteralComparison>::instance().add<FrameSeriesType>(
        testing::TickLiteralComparison{.create_state = [](const TimeSeriesType &type)
                                            -> std::unique_ptr<testing::TickLiteralComparisonState> {
            const auto &schema = static_cast<const Schema &>(static_cast<const FrameSeriesType &>(type).schema_type());
            if (grouped_schema(schema))
                return std::make_unique<GroupedFrameHistoryComparison>();
            return std::make_unique<FrameHistoryComparison>();
        }}));

    auto frame_replay = TimeSeriesTickOperations::for_replay<Out<TS_T>>(
        [](auto &reader, const Out<TS_T> &output) {
            auto &state = output.output_state();
            auto &storage = *static_cast<NativeFrameStorage *>(state.mutable_data());
            storage.replay_copy_tick(reader, state.evaluation_time(), state.allocator());
            state.publish();
        });
    static_cast<void>(TimeSeriesDispatch<TimeSeriesTickOperations>::instance().add<NativeFrameSeriesRuntimeType>(
        std::move(frame_replay)));

    auto column_operations = TimeSeriesTickOperations::for_discard(
        [](const TimeSeriesType &type, NativeTickReadContext &reader) {
            const auto &column = static_cast<const ColumnSeriesType &>(type);
            visit_cell_type(column.cell_type(), [&]<typename Cell>(std::type_identity<Cell>) {
                discard_column_tick<Cell>(reader.reader());
            });
        });
    static_cast<void>(column_operations.set_write<TS_T>(
        [](const In<TS_T> &input, auto &writer, allocator &) {
            const auto &column = static_cast<const ColumnSeriesType &>(input.runtime_type().type());
            visit_cell_type(column.cell_type(), [&]<typename Cell>(std::type_identity<Cell>) {
                using Context = std::remove_cvref_t<decltype(writer)>;
                if constexpr (std::same_as<Context, NativeTickWriteContext>)
                    write_column_tick<hg::details::NativeTickEncoding>(input.template as<TSC<Cell>>(), writer);
                else
                    write_column_tick<hg::details::WireTickEncoding>(input.template as<TSC<Cell>>(), writer);
            });
        }));
    static_cast<void>(TimeSeriesDispatch<TimeSeriesTickOperations>::instance().add<ColumnSeriesType>(
        std::move(column_operations)));
    static_cast<void>(TimeSeriesDispatch<testing::TickLiteralComparison>::instance().add<ColumnSeriesType>(
        testing::TickLiteralComparison{.create_state = [](const TimeSeriesType &type) {
            const auto &column = static_cast<const ColumnSeriesType &>(type);
            return visit_cell_type(column.cell_type(), []<typename Cell>(std::type_identity<Cell>)
                                       -> std::unique_ptr<testing::TickLiteralComparisonState> {
                return std::make_unique<ColumnHistoryComparison<Cell>>();
            });
        }}));
    return true;
}();

} // namespace

TimeSeriesTickOperations column_series_tick_replay_operations() {
    return TimeSeriesTickOperations::for_replay<Out<TS_T>>(
        [](auto &reader, const Out<TS_T> &output) {
            auto &state = output.output_state();
            const auto &column = static_cast<const ColumnSeriesType &>(state.runtime_type().type());
            visit_cell_type(column.cell_type(), [&]<typename Cell>(std::type_identity<Cell>) {
                auto &storage = *static_cast<NativeColumn<Cell> *>(state.mutable_data());
                storage.replay_copy_tick(reader, state.evaluation_time(), state.allocator());
            });
            state.publish();
        });
}

} // namespace hg::frame::details
