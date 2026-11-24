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
