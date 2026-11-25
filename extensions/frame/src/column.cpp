#include <hg/frame/tsc.hpp>
#include <hg/frame/literal.hpp>
#include "tick_codec.hpp"
#include "series_operations.hpp"

#include <hg/type/type_map.hpp>
#include <hg/type/type_resolution_error.hpp>
#include <hg/type/type_registry.hpp>
#include <hg/util/static_storage.hpp>
#include <hg/util/symbol.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <stdexcept>
#include <type_traits>
#include <variant>

namespace {

const hg::ScalarRuntimeType &default_column_scalar_runtime_type(const hg::ScalarType &type) {
    const auto &column = static_cast<const hg::frame::ColumnType &>(type);
    return hg::frame::visit_cell_type(column.cell_type(), []<typename Cell>(std::type_identity<Cell>)
                                          -> const hg::ScalarRuntimeType & {
        return hg::cpp_scalar_runtime_type<hg::frame::Column<Cell>>();
    });
}

const hg::TimeSeriesRuntimeType &default_column_series_runtime_type(const hg::TimeSeriesType &type) {
    return hg::frame::column_time_series_runtime_type(type);
}

template <hg::frame::cell_type T>
class NativeColumnSeriesRuntimeType final : public hg::frame::ColumnSeriesRuntimeType<T> {
  public:
    explicit NativeColumnSeriesRuntimeType(const hg::TimeSeriesType &type)
        : hg::frame::ColumnSeriesRuntimeType<T>{type, sizeof(hg::frame::NativeColumn<T>),
                                                alignof(hg::frame::NativeColumn<T>), true, true, true} {}
    hg::frame::ColumnSeriesView<T> input_view(const void *value) const noexcept override {
        return static_cast<const hg::frame::NativeColumn<T> *>(value)->series_view();
    }
    void construct_initial_value(void *destination) const noexcept override {
        std::construct_at(static_cast<hg::frame::NativeColumn<T> *>(destination));
    }
    void destroy_value(void *value, hg::allocator &memory) const noexcept override {
        auto *column = static_cast<hg::frame::NativeColumn<T> *>(value);
        column->release(memory);
        std::destroy_at(column);
    }
    void copy(const hg::TimeSeriesInputData &input, hg::OutputState &output) const override {
        if (!input.valid()) {
            output.invalidate();
            return;
        }
        if (std::addressof(input.runtime_type().type()) != std::addressof(this->type()))
            throw std::invalid_argument{"TSC copy requires a matching cell type"};
        const auto &source_runtime =
            static_cast<const hg::frame::ColumnSeriesRuntimeType<T> &>(input.runtime_type());
        auto &destination = *static_cast<hg::frame::NativeColumn<T> *>(output.mutable_data());
        const auto source = source_runtime.input_view(input.data());
        destination.copy_from(source, output.evaluation_time(), output.allocator(), true);
        output.publish();
    }
    void copy_tick(const hg::TimeSeriesInputData &input, hg::OutputState &output) const override {
        if (!input.modified() || input.last_updated() != output.evaluation_time())
            return;
        if (!input.valid()) {
            output.invalidate();
            return;
        }
        if (std::addressof(input.runtime_type().type()) != std::addressof(this->type()))
            throw std::invalid_argument{"TSC copy requires a matching cell type"};
        const auto &source_runtime =
            static_cast<const hg::frame::ColumnSeriesRuntimeType<T> &>(input.runtime_type());
        auto &destination = *static_cast<hg::frame::NativeColumn<T> *>(output.mutable_data());
        const auto source = source_runtime.input_view(input.data());
        const auto full_copy = destination.needs_full_copy(source, output.valid());
        if (!destination.copy_from(source, output.evaluation_time(), output.allocator(), full_copy))
            return;
        output.publish();
    }
    void invalidate_output(const hg::OutputState &output) const override {
        auto *value = static_cast<hg::frame::NativeColumn<T> *>(output.mutable_data());
        value->clear(output.context().evaluation_time(), output.allocator());
        hg::TimeSeriesRuntimeType::invalidate_output_value(output);
    }
};

const auto registered_native_column_operations = []<typename... T>() {
    (static_cast<void>(hg::TimeSeriesDispatch<hg::TimeSeriesLiteralOperations>::instance()
                           .add<NativeColumnSeriesRuntimeType<T>>(
                               hg::frame::details::column_series_literal_operations())), ...);
    (static_cast<void>(hg::TimeSeriesDispatch<hg::TimeSeriesTickOperations>::instance()
                           .add<NativeColumnSeriesRuntimeType<T>>(
                               hg::frame::details::column_series_tick_replay_operations())), ...);
    (static_cast<void>(hg::TimeSeriesDispatch<hg::TimeSeriesQueueOperations>::instance()
                           .add<NativeColumnSeriesRuntimeType<T>>(
                               hg::frame::details::column_series_queue_operations())), ...);
    return true;
}.operator()<bool, hg::i64, double, hg::date_t, hg::date_time_t, hg::string, hg::symbol>();

template <hg::frame::cell_type T>
class ColumnViewSeriesRuntimeType final : public hg::frame::ColumnSeriesRuntimeType<T> {
  public:
    explicit ColumnViewSeriesRuntimeType(const hg::TimeSeriesType &type)
        : hg::frame::ColumnSeriesRuntimeType<T>{type, sizeof(hg::frame::ColumnStorage<T>),
                                                alignof(hg::frame::ColumnStorage<T>), false, false, true} {}
    hg::frame::ColumnSeriesView<T> input_view(const void *value) const noexcept override {
        return hg::frame::ColumnSeriesView<T>{*static_cast<const hg::frame::ColumnStorage<T> *>(value)};
    }
    void construct_initial_value(void *destination) const noexcept override {
        std::construct_at(static_cast<hg::frame::ColumnStorage<T> *>(destination));
    }
    void destroy_value(void *value, hg::allocator &) const noexcept override {
        std::destroy_at(static_cast<hg::frame::ColumnStorage<T> *>(value));
    }
};

template <hg::frame::cell_type T>
class ColumnBindingViewSeriesRuntimeType final : public hg::frame::ColumnSeriesRuntimeType<T> {
  public:
    explicit ColumnBindingViewSeriesRuntimeType(const hg::TimeSeriesType &type)
        : hg::frame::ColumnSeriesRuntimeType<T>{type, sizeof(hg::frame::ColumnViewOutputStorage<T>),
                                                alignof(hg::frame::ColumnViewOutputStorage<T>), true, true, true} {}
    hg::frame::ColumnSeriesView<T> input_view(const void *value) const noexcept override {
        return hg::frame::ColumnSeriesView<T>{static_cast<const hg::frame::ColumnViewOutputStorage<T> *>(value)->scalar};
    }
    void construct_initial_value(void *destination) const noexcept override {
        std::construct_at(static_cast<hg::frame::ColumnViewOutputStorage<T> *>(destination));
    }
    void destroy_value(void *value, hg::allocator &memory) const noexcept override {
        auto *storage = static_cast<hg::frame::ColumnViewOutputStorage<T> *>(value);
        storage->release(memory);
        std::destroy_at(storage);
    }
    void invalidate_output(const hg::OutputState &output) const override {
        auto *storage = static_cast<hg::frame::ColumnViewOutputStorage<T> *>(output.mutable_data());
        storage->invalidate(output.context().evaluation_time(), output.allocator());
        hg::TimeSeriesRuntimeType::invalidate_output_value(output);
    }
};

template <hg::frame::cell_type T>
class ComputedColumnSeriesRuntimeType final : public hg::frame::ColumnSeriesRuntimeType<T> {
  public:
    explicit ComputedColumnSeriesRuntimeType(const hg::TimeSeriesType &type)
        : hg::frame::ColumnSeriesRuntimeType<T>{type, sizeof(hg::frame::ColumnComputedOutputStorage<T>),
                                                alignof(hg::frame::ColumnComputedOutputStorage<T>), true, true, true} {}
    hg::frame::ColumnSeriesView<T> input_view(const void *value) const noexcept override {
        return static_cast<const hg::frame::ColumnComputedOutputStorage<T> *>(value)->series_view();
    }
    void construct_initial_value(void *destination) const noexcept override {
        std::construct_at(static_cast<hg::frame::ColumnComputedOutputStorage<T> *>(destination));
    }
    void destroy_value(void *value, hg::allocator &memory) const noexcept override {
        auto *storage = static_cast<hg::frame::ColumnComputedOutputStorage<T> *>(value);
        storage->release(memory);
        std::destroy_at(storage);
    }
    void invalidate_output(const hg::OutputState &output) const override {
        auto *storage = static_cast<hg::frame::ColumnComputedOutputStorage<T> *>(output.mutable_data());
        storage->invalidate(output.context().evaluation_time(), output.allocator());
        hg::TimeSeriesRuntimeType::invalidate_output_value(output);
    }
};

struct ColumnSeriesTypeKey {
    const hg::ScalarType *cell_type;
    std::variant<hg::TimeSeriesGuarantee, const hg::GuaranteeVariable *> guarantee;

    bool operator==(const ColumnSeriesTypeKey &) const = default;
};

struct ColumnSeriesTypeKeyHash {
    std::size_t operator()(const ColumnSeriesTypeKey &key) const noexcept {
        const auto guarantee_hash = std::visit(
            [](const auto &guarantee) {
                using Guarantee = std::remove_cvref_t<decltype(guarantee)>;
                if constexpr (std::same_as<Guarantee, hg::TimeSeriesGuarantee>)
                    return std::hash<int>{}(static_cast<int>(guarantee));
                else
                    return std::hash<const hg::GuaranteeVariable *>{}(guarantee);
            },
            key.guarantee);
        return std::hash<const hg::ScalarType *>{}(key.cell_type) ^ (guarantee_hash << 1U);
    }
};

ColumnSeriesTypeKey column_series_type_key(const hg::ScalarType &cell_type, hg::GuaranteeParameter guarantee) {
    if (const auto value = guarantee.value())
        return {&cell_type, *value};
    if (const auto *variable = guarantee.variable())
        return {&cell_type, variable};
    throw std::invalid_argument{"a frame column time series requires a guarantee"};
}

template <hg::frame::cell_type T>
const hg::frame::ColumnSeriesType &ordinary_column_series_type() {
    return hg::frame::column_series_type(hg::cpp_scalar_type<T>(), hg::TimeSeriesGuarantee::ordinary);
}

template <hg::frame::cell_type T>
const NativeColumnSeriesRuntimeType<T> &ordinary_column_series_runtime_type(const hg::TimeSeriesType &type) {
    static hg::util::static_storage<NativeColumnSeriesRuntimeType<T>> runtime{type};
    const auto &runtime_value = runtime.get();
    if (std::addressof(runtime_value.type()) != std::addressof(type))
        throw std::logic_error{"frame TSC runtime was requested for a non-canonical type"};
    return runtime_value;
}

template <hg::frame::cell_type T>
const NativeColumnSeriesRuntimeType<T> &ordinary_column_series_runtime_type() {
    return ordinary_column_series_runtime_type<T>(ordinary_column_series_type<T>());
}

template <hg::frame::cell_type T>
const ColumnViewSeriesRuntimeType<T> &column_view_series_runtime_type() {
    static hg::util::static_storage<ColumnViewSeriesRuntimeType<T>> runtime{ordinary_column_series_type<T>()};
    return runtime.get();
}

template <hg::frame::cell_type T>
const ColumnBindingViewSeriesRuntimeType<T> &column_binding_view_series_runtime_type() {
    static hg::util::static_storage<ColumnBindingViewSeriesRuntimeType<T>> runtime{ordinary_column_series_type<T>()};
    return runtime.get();
}

template <hg::frame::cell_type T>
const ComputedColumnSeriesRuntimeType<T> &computed_column_series_runtime_type(const hg::TimeSeriesType &type) {
    static hg::util::static_storage<ComputedColumnSeriesRuntimeType<T>> runtime{type};
    const auto &runtime_value = runtime.get();
    if (std::addressof(runtime_value.type()) != std::addressof(type))
        throw std::logic_error{"computed TSC runtime was requested for a non-canonical type"};
    return runtime_value;
}

void register_column_series_default_runtime(const hg::TimeSeriesType &type) {
    const auto *column_type = dynamic_cast<const hg::frame::ColumnSeriesType *>(std::addressof(type));
    if (column_type == nullptr || !column_type->is_resolved() || !column_type->guarantee().is_resolved() ||
        column_type->guarantee().value() != hg::TimeSeriesGuarantee::ordinary)
        return;
    hg::frame::visit_cell_type(column_type->cell_type(), [&]<typename Cell>(std::type_identity<Cell>) {
        hg::register_time_series_runtime_type(ordinary_column_series_runtime_type<Cell>(type));
    });
}

} // namespace

const hg::frame::ColumnType &hg::frame::column_type(const hg::ScalarType &cell_type) {
    const auto &type =
        hg::TypeRegistry::instance().get_or_create<hg::frame::ColumnType, std::hash<const hg::ScalarType *>>(
            &cell_type, [&] { return std::make_unique<hg::frame::ColumnType>(cell_type); });
    type.set_default_runtime_type_factory(&default_column_scalar_runtime_type);
    return type;
}

const hg::Type &hg::frame::ColumnType::resolve(const hg::TypeMap &type_map) const {
    const auto &resolved_cell_type = cell_type().resolve(type_map);
    const auto *scalar_type = hg::type_cast<hg::ScalarType>(&resolved_cell_type);
    if (scalar_type == nullptr) {
        throw hg::TypeResolutionError{hg::TypeResolutionErrorCode::invalid_type_map, hg::util::symbol{"Column"},
                                      "column cell type did not resolve to a scalar type"};
    }
    return hg::frame::column_type(*scalar_type);
}

bool hg::frame::ColumnType::do_match(const hg::Type &supplied, hg::TypeMap &type_map) const {
    const auto *column = dynamic_cast<const ColumnType *>(&supplied);
    if (column == nullptr || !column->is_resolved())
        return false;

    auto trial = type_map.overlay();
    if (!cell_type().match(column->cell_type(), trial))
        return false;
    type_map.apply(std::move(trial));
    return true;
}

const hg::frame::ColumnSeriesType &hg::frame::column_series_type(const hg::ScalarType &cell_type,
                                                                 hg::GuaranteeParameter guarantee) {
    const auto key = column_series_type_key(cell_type, guarantee);
    const auto &type =
        hg::TypeRegistry::instance().get_or_create<hg::frame::ColumnSeriesType, ColumnSeriesTypeKeyHash>(
            key, [&] { return std::make_unique<hg::frame::ColumnSeriesType>(cell_type, guarantee); });
    if (type.is_resolved()) {
        type.set_default_runtime_type_factory(&default_column_series_runtime_type);
        hg::frame::visit_cell_type(type.cell_type(), []<typename Cell>(std::type_identity<Cell>) {
            static_cast<void>(hg::cpp_scalar_runtime_type<hg::frame::Column<Cell>>());
        });
    }
    register_column_series_default_runtime(type);
    return type;
}

const hg::TimeSeriesType &hg::frame::ColumnSeriesType::with_guarantee(hg::GuaranteeParameter guarantee) const {
    if (guarantee.value() && *guarantee.value() != hg::TimeSeriesGuarantee::ordinary)
        throw std::invalid_argument{"frame TSC requires ordinary"};
    return column_series_type(cell_type(), guarantee);
}

const hg::Type &hg::frame::ColumnSeriesType::resolve(const hg::TypeMap &type_map) const {
    const auto &resolved_cell_type = cell_type().resolve(type_map);
    const auto *scalar_type = hg::type_cast<hg::ScalarType>(&resolved_cell_type);
    if (scalar_type == nullptr) {
        throw hg::TypeResolutionError{hg::TypeResolutionErrorCode::invalid_type_map, hg::util::symbol{"TSC"},
                                      "column time series cell type did not resolve to a scalar type"};
    }
    const auto resolved_guarantee = guarantee().resolve(type_map);
    if (resolved_guarantee.value() && *resolved_guarantee.value() != hg::TimeSeriesGuarantee::ordinary)
        throw std::invalid_argument{"frame TSC requires ordinary"};
    return column_series_type(*scalar_type, resolved_guarantee);
}

bool hg::frame::ColumnSeriesType::do_match(const hg::Type &supplied, hg::TypeMap &type_map) const {
    const auto *column = dynamic_cast<const ColumnSeriesType *>(&supplied);
    if (column == nullptr || !column->is_resolved())
        return false;

    auto trial = type_map.overlay();
    if (!cell_type().match(column->cell_type(), trial) || !guarantee().match(*column->guarantee().value(), trial))
        return false;

    type_map.apply(std::move(trial));
    return true;
}

namespace hg::frame::details {
void validate_aligned_column_rows(std::span<const ErasedColumnSeriesView> columns, const RowSet &requested_rows,
                                  std::pmr::memory_resource &memory) {
    auto row_descriptors = std::pmr::vector<const RowSet *>{&memory};
    auto physical_row_owners = std::pmr::vector<const NativeRowSlots *>{&memory};
    const auto add_row_descriptor = [&](const RowSet &rows) {
        if (std::ranges::none_of(row_descriptors, [&](const RowSet *descriptor) {
                return *descriptor == rows;
            }))
            row_descriptors.push_back(std::addressof(rows));
    };
    for (const auto &column : columns) {
        add_row_descriptor(column.visible_rows());
        add_row_descriptor(column.coverage());
        const auto *owner = column.physical_rows();
        if (std::ranges::find(physical_row_owners, owner) == physical_row_owners.end())
            physical_row_owners.push_back(owner);
    }
    requested_rows.each([&](row_id_t id) {
        for (const auto *rows : row_descriptors)
            if (!rows->has(id))
                throw std::invalid_argument{"aligned columns do not contain every requested row"};
        for (const auto *owner : physical_row_owners)
            if (!owner->contains(id))
                throw std::invalid_argument{"aligned columns do not contain every requested row"};
    });
}
} // namespace hg::frame::details

namespace hg {
template <typename T>
template <typename Encoding, typename Context>
void frame::NativeColumn<T>::replay_copy_tick_impl(Context &reader, EvaluationTime time, allocator memory) {
    auto source_domain = static_cast<const void *>(nullptr);
    if constexpr (std::same_as<Context, NativeTickReadContext>) {
        std::uintptr_t source_domain_id{};
        reader.read_bytes(std::as_writable_bytes(std::span{&source_domain_id, std::size_t{1}}));
        source_domain = reinterpret_cast<const void *>(source_domain_id);
    }
    auto remappings = std::vector<frame::RowIdRemapping>{};
    const auto remapping_count = frame::details::tick_codec::read_integer<Context, std::uint32_t>(reader);
    remappings.reserve(remapping_count);
    for (auto index = std::uint32_t{}; index != remapping_count; ++index) {
        remappings.push_back({frame::details::tick_codec::read_integer<Context, frame::row_id_t>(reader),
                              frame::details::tick_codec::read_integer<Context, frame::row_id_t>(reader)});
    }
    copy_source_domain_ = source_domain;
    if (rows_.reset_changes(time)) {
        cells_.reset_changes();
    }

    for (;;) {
        const auto header = Encoding::read_header(reader);
        if (header.operation != hg::details::TickOperation::remove && !remappings.empty()) {
            frame::details::tick_codec::remap_copied_rows(copied_rows_, remappings, memory);
            remappings.clear();
        }
        if (header.operation == hg::details::TickOperation::end)
            return;

        const auto source_id = frame::details::tick_codec::read_integer<Context, frame::row_id_t>(reader);
        if (header.operation == hg::details::TickOperation::remove) {
            const auto *destination_id = copied_rows_.find(source_id);
            if (destination_id == nullptr)
                continue;
            const auto output_id = *destination_id;
            copied_rows_.erase(source_id, memory.memory_resource());
            static_cast<void>(erase_for_copy(output_id, time, memory));
            continue;
        }
        if (header.operation != hg::details::TickOperation::add &&
            header.operation != hg::details::TickOperation::tick)
            throw std::invalid_argument{"invalid column tick operation"};

        auto owners = std::vector<ScalarValue<>>{};
        const auto value = frame::details::tick_codec::read_encoded_cell<Context, T>(reader, owners);
        if (header.operation == hg::details::TickOperation::add) {
            if (copied_rows_.contains(source_id))
                throw std::logic_error{"column tick added an active row ID"};
            map_source_row(source_id, add(value, time, memory), memory);
            continue;
        }

        const auto *destination_id = copied_rows_.find(source_id);
        if (destination_id == nullptr)
            throw std::logic_error{"column tick row mapping is missing; a full copy is required"};
        static_cast<void>(set(*destination_id, value, time, memory));
    }
}

template <typename T>
void frame::NativeColumn<T>::replay_copy_tick(NativeTickReadContext &reader, EvaluationTime time, allocator memory) {
    replay_copy_tick_impl<hg::details::NativeTickEncoding>(reader, time, memory);
}

template <typename T>
void frame::NativeColumn<T>::replay_copy_tick(WireTickReadContext &reader, EvaluationTime time, allocator memory) {
    replay_copy_tick_impl<hg::details::WireTickEncoding>(reader, time, memory);
}

template const ScalarRuntimeType &cpp_scalar_runtime_type<frame::Column<i64>>();
template const ScalarRuntimeType &cpp_scalar_runtime_type<frame::Column<double>>();
template const ScalarRuntimeType &cpp_scalar_runtime_type<frame::Column<bool>>();
template const ScalarRuntimeType &cpp_scalar_runtime_type<frame::Column<date_t>>();
template const ScalarRuntimeType &cpp_scalar_runtime_type<frame::Column<date_time_t>>();
template const ScalarRuntimeType &cpp_scalar_runtime_type<frame::Column<string>>();
template const ScalarRuntimeType &cpp_scalar_runtime_type<frame::Column<symbol>>();

template <frame::cell_type T> const TimeSeriesType &frame::column_time_series_type(TimeSeriesGuarantee guarantee) {
    if (guarantee != TimeSeriesGuarantee::ordinary)
        throw std::invalid_argument{"frame TSC requires ordinary"};
    static_cast<void>(cpp_scalar_runtime_type<frame::Column<T>>());
    const auto &type = ordinary_column_series_type<T>();
    register_time_series_runtime_type(ordinary_column_series_runtime_type<T>());
    return type;
}

template <frame::cell_type T>
const TimeSeriesRuntimeType &frame::column_time_series_runtime_type(const TimeSeriesType &type) {
    if (&type != &ordinary_column_series_type<T>())
        throw std::invalid_argument{"frame TSC runtime requires resolved ordinary type"};

    return ordinary_column_series_runtime_type<T>();
}

template <frame::cell_type T>
const TimeSeriesRuntimeType &frame::column_view_time_series_runtime_type(const TimeSeriesType &type) {
    if (&type != &ordinary_column_series_type<T>())
        throw std::invalid_argument{"frame TSC view runtime requires resolved ordinary type"};

    return column_view_series_runtime_type<T>();
}

template <frame::cell_type T>
const TimeSeriesRuntimeType &frame::column_binding_view_time_series_runtime_type(const TimeSeriesType &type) {
    if (&type != &ordinary_column_series_type<T>())
        throw std::invalid_argument{"frame TSC binding view runtime requires resolved ordinary type"};

    return column_binding_view_series_runtime_type<T>();
}

namespace {

template <typename RuntimeFunction>
const TimeSeriesRuntimeType &runtime_for_column_type(const TimeSeriesType &type, RuntimeFunction &&runtime) {
    const auto *column_type = dynamic_cast<const frame::ColumnSeriesType *>(std::addressof(type));
    if (column_type == nullptr)
        throw std::invalid_argument{"frame TSC runtime requires a column time series type"};
    if (!type.is_resolved() || !column_type->guarantee().is_resolved())
        throw std::invalid_argument{"frame TSC runtime requires a resolved ordinary type"};
    if (column_type->guarantee().value() != TimeSeriesGuarantee::ordinary)
        throw std::invalid_argument{"frame TSC requires ordinary"};
    return frame::visit_cell_type(column_type->cell_type(), std::forward<RuntimeFunction>(runtime));
}

} // namespace

template <frame::cell_type T>
const TimeSeriesRuntimeType &frame::column_computed_time_series_runtime_type(const TimeSeriesType &type) {
    if (std::addressof(type) != std::addressof(ordinary_column_series_type<T>()))
        throw std::invalid_argument{"computed TSC runtime requires resolved ordinary type"};
    static_cast<void>(column_time_series_type<T>(TimeSeriesGuarantee::ordinary));
    return computed_column_series_runtime_type<T>(type);
}

const TimeSeriesRuntimeType &frame::column_time_series_runtime_type(const TimeSeriesType &type) {
    return runtime_for_column_type(type, [&](auto cell) -> const TimeSeriesRuntimeType & {
        using Cell = typename decltype(cell)::type;
        static_cast<void>(column_time_series_type<Cell>(TimeSeriesGuarantee::ordinary));
        return column_time_series_runtime_type<Cell>(type);
    });
}

const TimeSeriesRuntimeType &frame::column_view_time_series_runtime_type(const TimeSeriesType &type) {
    return runtime_for_column_type(type, [&](auto cell) -> const TimeSeriesRuntimeType & {
        using Cell = typename decltype(cell)::type;
        static_cast<void>(column_time_series_type<Cell>(TimeSeriesGuarantee::ordinary));
        return column_view_time_series_runtime_type<Cell>(type);
    });
}

const TimeSeriesRuntimeType &frame::column_binding_view_time_series_runtime_type(const TimeSeriesType &type) {
    return runtime_for_column_type(type, [&](auto cell) -> const TimeSeriesRuntimeType & {
        using Cell = typename decltype(cell)::type;
        static_cast<void>(column_time_series_type<Cell>(TimeSeriesGuarantee::ordinary));
        return column_binding_view_time_series_runtime_type<Cell>(type);
    });
}

const TimeSeriesRuntimeType &frame::column_computed_time_series_runtime_type(const TimeSeriesType &type) {
    return runtime_for_column_type(type, [&](auto cell) -> const TimeSeriesRuntimeType & {
        using Cell = typename decltype(cell)::type;
        return column_computed_time_series_runtime_type<Cell>(type);
    });
}

template const TimeSeriesType &frame::column_time_series_type<i64>(TimeSeriesGuarantee);
template const TimeSeriesType &frame::column_time_series_type<double>(TimeSeriesGuarantee);
template const TimeSeriesType &frame::column_time_series_type<bool>(TimeSeriesGuarantee);
template const TimeSeriesType &frame::column_time_series_type<date_t>(TimeSeriesGuarantee);
template const TimeSeriesType &frame::column_time_series_type<date_time_t>(TimeSeriesGuarantee);
template const TimeSeriesType &frame::column_time_series_type<string>(TimeSeriesGuarantee);
template const TimeSeriesType &frame::column_time_series_type<symbol>(TimeSeriesGuarantee);
template const TimeSeriesRuntimeType &frame::column_time_series_runtime_type<i64>(const TimeSeriesType &);
template const TimeSeriesRuntimeType &frame::column_time_series_runtime_type<double>(const TimeSeriesType &);
template const TimeSeriesRuntimeType &frame::column_time_series_runtime_type<bool>(const TimeSeriesType &);
template const TimeSeriesRuntimeType &frame::column_time_series_runtime_type<date_t>(const TimeSeriesType &);
template const TimeSeriesRuntimeType &frame::column_time_series_runtime_type<date_time_t>(const TimeSeriesType &);
template const TimeSeriesRuntimeType &frame::column_time_series_runtime_type<string>(const TimeSeriesType &);
template const TimeSeriesRuntimeType &frame::column_time_series_runtime_type<symbol>(const TimeSeriesType &);
template const TimeSeriesRuntimeType &frame::column_view_time_series_runtime_type<i64>(const TimeSeriesType &);
template const TimeSeriesRuntimeType &frame::column_view_time_series_runtime_type<double>(const TimeSeriesType &);
template const TimeSeriesRuntimeType &frame::column_view_time_series_runtime_type<bool>(const TimeSeriesType &);
template const TimeSeriesRuntimeType &frame::column_view_time_series_runtime_type<date_t>(const TimeSeriesType &);
template const TimeSeriesRuntimeType &frame::column_view_time_series_runtime_type<date_time_t>(const TimeSeriesType &);
template const TimeSeriesRuntimeType &frame::column_view_time_series_runtime_type<string>(const TimeSeriesType &);
template const TimeSeriesRuntimeType &frame::column_view_time_series_runtime_type<symbol>(const TimeSeriesType &);
template const TimeSeriesRuntimeType &frame::column_binding_view_time_series_runtime_type<i64>(const TimeSeriesType &);
template const TimeSeriesRuntimeType &frame::column_binding_view_time_series_runtime_type<double>(const TimeSeriesType &);
template const TimeSeriesRuntimeType &frame::column_binding_view_time_series_runtime_type<bool>(const TimeSeriesType &);
template const TimeSeriesRuntimeType &frame::column_binding_view_time_series_runtime_type<date_t>(const TimeSeriesType &);
template const TimeSeriesRuntimeType &frame::column_binding_view_time_series_runtime_type<date_time_t>(const TimeSeriesType &);
template const TimeSeriesRuntimeType &frame::column_binding_view_time_series_runtime_type<string>(const TimeSeriesType &);
template const TimeSeriesRuntimeType &frame::column_binding_view_time_series_runtime_type<symbol>(const TimeSeriesType &);
template const TimeSeriesRuntimeType &frame::column_computed_time_series_runtime_type<i64>(const TimeSeriesType &);
template const TimeSeriesRuntimeType &frame::column_computed_time_series_runtime_type<double>(const TimeSeriesType &);
template const TimeSeriesRuntimeType &frame::column_computed_time_series_runtime_type<bool>(const TimeSeriesType &);
template const TimeSeriesRuntimeType &frame::column_computed_time_series_runtime_type<date_t>(const TimeSeriesType &);
template const TimeSeriesRuntimeType &frame::column_computed_time_series_runtime_type<date_time_t>(const TimeSeriesType &);
template const TimeSeriesRuntimeType &frame::column_computed_time_series_runtime_type<string>(const TimeSeriesType &);
template const TimeSeriesRuntimeType &frame::column_computed_time_series_runtime_type<symbol>(const TimeSeriesType &);
template void frame::NativeColumn<bool>::replay_copy_tick(NativeTickReadContext &, EvaluationTime, allocator);
template void frame::NativeColumn<date_t>::replay_copy_tick(NativeTickReadContext &, EvaluationTime, allocator);
template void frame::NativeColumn<date_time_t>::replay_copy_tick(NativeTickReadContext &, EvaluationTime, allocator);
template void frame::NativeColumn<i64>::replay_copy_tick(NativeTickReadContext &, EvaluationTime, allocator);
template void frame::NativeColumn<double>::replay_copy_tick(NativeTickReadContext &, EvaluationTime, allocator);
template void frame::NativeColumn<string>::replay_copy_tick(NativeTickReadContext &, EvaluationTime, allocator);
template void frame::NativeColumn<symbol>::replay_copy_tick(NativeTickReadContext &, EvaluationTime, allocator);
template void frame::NativeColumn<bool>::replay_copy_tick(WireTickReadContext &, EvaluationTime, allocator);
template void frame::NativeColumn<date_t>::replay_copy_tick(WireTickReadContext &, EvaluationTime, allocator);
template void frame::NativeColumn<date_time_t>::replay_copy_tick(WireTickReadContext &, EvaluationTime, allocator);
template void frame::NativeColumn<i64>::replay_copy_tick(WireTickReadContext &, EvaluationTime, allocator);
template void frame::NativeColumn<double>::replay_copy_tick(WireTickReadContext &, EvaluationTime, allocator);
template void frame::NativeColumn<string>::replay_copy_tick(WireTickReadContext &, EvaluationTime, allocator);
template void frame::NativeColumn<symbol>::replay_copy_tick(WireTickReadContext &, EvaluationTime, allocator);

} // namespace hg
