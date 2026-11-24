#include <hg/browser/browser_types.hpp>
#include <hg/browser/browser_values.hpp>

#include "browser_handles.hpp"

#include <hg/scalar/bundle/scalar_type.hpp>
#include <hg/scalar/bundle/runtime_type.hpp>
#include <hg/scalar/dict/scalar_type.hpp>
#include <hg/scalar/dict/runtime_type.hpp>
#include <hg/scalar/list/scalar_type.hpp>
#include <hg/scalar/list/runtime_type.hpp>
#include <hg/scalar/set/scalar_type.hpp>
#include <hg/scalar/set/runtime_type.hpp>
#include <hg/scalar/struct/scalar_type.hpp>
#include <hg/scalar/struct/runtime_type.hpp>
#include <hg/scalar/tuple/scalar_type.hpp>
#include <hg/scalar/tuple/runtime_type.hpp>
#include <hg/scalar/buffer_operations.hpp>
#include <hg/scalar/literal.hpp>
#include <hg/scalar/runtime_type.hpp>
#include <hg/queue.hpp>
#include <hg/time_series/time_series_runtime_type.hpp>
#include <hg/time_series/tick_operations.hpp>
#include <hg/time_series/tsd/tsd_runtime_type.hpp>
#include <hg/time_series/tss/tss_runtime_type.hpp>
#include <hg/type/time_series_bundle_type.hpp>
#include <hg/type/time_series_dict_type.hpp>
#include <hg/type/time_series_list_type.hpp>
#include <hg/type/time_series_reference_type.hpp>
#include <hg/type/time_series_set_type.hpp>
#include <hg/type/time_series_value_type.hpp>
#include <hg/util/scope_exit.hpp>

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <unordered_set>

namespace hg::browser {

ScalarDispatch<BrowserScalarOperations> &browser_scalar_dispatch() noexcept {
    static auto dispatch = ScalarDispatch<BrowserScalarOperations>{};
    return dispatch;
}

TimeSeriesDispatch<BrowserTimeSeriesOperations> &browser_time_series_dispatch() noexcept {
    static auto dispatch = TimeSeriesDispatch<BrowserTimeSeriesOperations>{};
    return dispatch;
}

namespace {

BrowserTypeKind scalar_kind(const ScalarType &type) noexcept {
    if (&type == &bool_type()) return BrowserTypeKind::boolean;
    if (&type == &byte_type()) return BrowserTypeKind::byte;
    if (&type == &int_type()) return BrowserTypeKind::integer;
    if (&type == &int64_type()) return BrowserTypeKind::integer64;
    if (&type == &float_type()) return BrowserTypeKind::float32;
    if (&type == &double_type()) return BrowserTypeKind::float64;
    if (&type == &evaluation_time_type()) return BrowserTypeKind::time;
    if (&type == &timedelta_type()) return BrowserTypeKind::duration;
    if (&type == &string_type()) return BrowserTypeKind::string;
    if (&type == &bytes_type()) return BrowserTypeKind::bytes;
    if (&type == &symbol_type()) return BrowserTypeKind::symbol;
    return BrowserTypeKind::opaque;
}

bool has_browser_scalar_operation(const BrowserScalarOperations &operations, BrowserScalarOperation operation) {
    switch (operation) {
    case BrowserScalarOperation::describe: return operations.has_describe();
    case BrowserScalarOperation::construct: return operations.has_construct();
    case BrowserScalarOperation::view: return operations.has_view();
    }
    return false;
}

bool has_browser_time_series_operation(const BrowserTimeSeriesOperations &operations,
                                       BrowserTimeSeriesOperation operation) {
    switch (operation) {
    case BrowserTimeSeriesOperation::describe: return operations.has_describe();
    case BrowserTimeSeriesOperation::construct: return operations.has_construct();
    case BrowserTimeSeriesOperation::read: return operations.has_read();
    }
    return false;
}

std::size_t combine_hash(std::size_t seed, std::size_t value) noexcept {
    return seed ^ (value + std::size_t{0x9e3779b9} + (seed << 6) + (seed >> 2));
}

bool is_scalar_composite(const ScalarType &type) noexcept {
    return type_cast<ListScalarType>(&type) != nullptr || type_cast<SetScalarType>(&type) != nullptr ||
           type_cast<DictScalarType>(&type) != nullptr || type_cast<TupleScalarType>(&type) != nullptr ||
           type_cast<StructScalarType>(&type) != nullptr || type_cast<HierarchicalScalarType>(&type) != nullptr;
}

} // namespace

std::size_t BrowserTypes::ScalarOperationHash::operator()(const ScalarOperationKey &key) const noexcept {
    auto result = std::hash<const ScalarRuntimeType *>{}(key.runtime_type);
    return combine_hash(result, std::hash<std::uint8_t>{}(static_cast<std::uint8_t>(key.browser_operation)));
}

std::size_t BrowserTypes::TimeSeriesOperationHash::operator()(const TimeSeriesOperationKey &key) const noexcept {
    auto result = std::hash<const TimeSeriesRuntimeType *>{}(key.runtime_type);
    return combine_hash(result, std::hash<std::uint8_t>{}(static_cast<std::uint8_t>(key.browser_operation)));
}

BrowserPreparedValue BrowserTypes::view_scalar(Scalar<> value, BrowserValues &values,
                                               std::vector<BrowserValueHandle> &handles,
                                               std::shared_ptr<const void> borrow_owner,
                                               bool apply_provider_view) {
    auto result = BrowserPreparedValue{};
    result.descriptor_id = describe(value.type()).id;
    const auto &type = value.type();
    const auto plan = apply_provider_view
                          ? resolve(value.runtime_type(), BrowserScalarOperation::view)
                          : nullptr;
    if (plan != nullptr) {
        result.kind = BrowserPreparedValue::Kind::handle;
        result.payload = internal::track_handle(handles, [&] { return plan->make_view(value, values); });
        return result;
    }
    if (&type == &bool_type()) {
        result.kind = BrowserPreparedValue::Kind::boolean;
        result.payload = scalar_cast<bool>(value).value();
        return result;
    }
    if (&type == &byte_type()) {
        result.kind = BrowserPreparedValue::Kind::byte;
        result.payload = static_cast<std::int64_t>(static_cast<std::uint8_t>(scalar_cast<byte>(value).value()));
        return result;
    }
    if (&type == &int_type()) {
        result.kind = BrowserPreparedValue::Kind::integer;
        result.payload = static_cast<std::int64_t>(scalar_cast<int>(value).value());
        return result;
    }
    if (&type == &int64_type()) {
        result.kind = BrowserPreparedValue::Kind::integer64;
        result.payload = static_cast<std::int64_t>(scalar_cast<i64>(value).value());
        return result;
    }
    if (&type == &float_type()) {
        result.kind = BrowserPreparedValue::Kind::float32;
        result.payload = static_cast<double>(scalar_cast<float>(value).value());
        return result;
    }
    if (&type == &double_type()) {
        result.kind = BrowserPreparedValue::Kind::float64;
        result.payload = scalar_cast<double>(value).value();
        return result;
    }
    if (&type == &evaluation_time_type()) {
        result.kind = BrowserPreparedValue::Kind::time;
        result.payload = static_cast<std::int64_t>(
            scalar_cast<EvaluationTime>(value).value().time_since_epoch().count());
        return result;
    }
    if (&type == &timedelta_type()) {
        result.kind = BrowserPreparedValue::Kind::duration;
        result.payload = static_cast<std::int64_t>(scalar_cast<std::chrono::microseconds>(value).value().count());
        return result;
    }
    if (&type == &string_type()) {
        result.kind = BrowserPreparedValue::Kind::string;
        const auto text = scalar_cast<string>(value).value();
        result.payload = std::string{text};
        return result;
    }
    if (&type == &bytes_type()) {
        if (borrow_owner != nullptr) {
            result.kind = BrowserPreparedValue::Kind::handle;
            result.payload = internal::track_handle(
                handles, [&] { return values.retain_borrowed(value, std::move(borrow_owner)); });
            return result;
        }
        result.kind = BrowserPreparedValue::Kind::handle;
        result.payload = internal::track_handle(handles, [&] { return values.retain(value); });
        return result;
    }
    if (&type == &symbol_type()) {
        result.kind = BrowserPreparedValue::Kind::symbol;
        result.payload = std::string{scalar_cast<util::symbol>(value).value().text()};
        return result;
    }
    if (type_cast<ListScalarType>(&type) != nullptr) {
        const auto &list = static_cast<const ScalarListRuntimeType &>(value.runtime_type());
        result.kind = BrowserPreparedValue::Kind::list;
        auto &items = result.payload.emplace<BrowserPreparedValueItems>();
        items.reserve(list.item_count(value.data()));
        for (auto index = std::size_t{}; index != list.item_count(value.data()); ++index) {
            items.push_back(view_scalar(
                Scalar<>::from(list.item_runtime_type(), list.item(value.data(), index)), values, handles,
                borrow_owner, true));
        }
        return result;
    }
    if (type_cast<SetScalarType>(&type) != nullptr) {
        const auto &set = static_cast<const ScalarSetRuntimeType &>(value.runtime_type());
        struct Context {
            BrowserTypes *types;
            BrowserValues *values;
            std::shared_ptr<const void> borrow_owner;
            std::vector<BrowserValueHandle> *handles;
            std::vector<BrowserPreparedValue> *items;
        };
        result.kind = BrowserPreparedValue::Kind::set;
        auto &items = result.payload.emplace<BrowserPreparedValueItems>();
        items.reserve(set.item_count(value.data()));
        auto context = Context{this, &values, borrow_owner, &handles, &items};
        set.for_each(value.data(), &context, [](void *opaque, ScalarSetRuntimeType::Item item) {
            auto &context = *static_cast<Context *>(opaque);
            context.items->push_back(context.types->view_scalar(
                Scalar<>::from(item.runtime_type, item.data), *context.values, *context.handles,
                context.borrow_owner, true));
        });
        return result;
    }
    if (type_cast<DictScalarType>(&type) != nullptr) {
        const auto &dictionary = static_cast<const ScalarDictRuntimeType &>(value.runtime_type());
        struct Context {
            BrowserTypes *types;
            BrowserValues *values;
            std::shared_ptr<const void> borrow_owner;
            std::vector<BrowserValueHandle> *handles;
            std::vector<BrowserPreparedValue> *items;
        };
        result.kind = BrowserPreparedValue::Kind::dictionary;
        auto &items = result.payload.emplace<BrowserPreparedValueItems>();
        items.reserve(dictionary.item_count(value.data()) * 2);
        auto context = Context{this, &values, borrow_owner, &handles, &items};
        dictionary.for_each(value.data(), &context, [](void *opaque, ScalarDictRuntimeType::Entry entry) {
            auto &context = *static_cast<Context *>(opaque);
            context.items->push_back(context.types->view_scalar(
                Scalar<>::from(entry.key.runtime_type, entry.key.data), *context.values, *context.handles,
                context.borrow_owner, true));
            context.items->push_back(context.types->view_scalar(
                Scalar<>::from(entry.value.runtime_type, entry.value.data), *context.values, *context.handles,
                context.borrow_owner, true));
        });
        return result;
    }
    if (type_cast<TupleScalarType>(&type) != nullptr) {
        const auto &tuple = static_cast<const ScalarTupleRuntimeType &>(value.runtime_type());
        result.kind = BrowserPreparedValue::Kind::tuple;
        auto &items = result.payload.emplace<BrowserPreparedValueItems>();
        items.reserve(tuple.type().size());
        for (auto index = std::size_t{}; index != tuple.type().size(); ++index) {
            items.push_back(view_scalar(
                Scalar<>::from(tuple.item(details::scalar_data(value), index)), values, handles, borrow_owner, true));
        }
        return result;
    }
    if (type_cast<StructScalarType>(&type) != nullptr) {
        const auto structure = Scalar<STRUCT>::from(value);
        result.kind = BrowserPreparedValue::Kind::structure;
        auto &fields = result.payload.emplace<BrowserPreparedValueItems>();
        fields.reserve(structure.field_count());
        for (auto index = std::size_t{}; index != structure.field_count(); ++index) {
            const auto field = structure[index];
            fields.push_back(view_scalar(Scalar<>::from(field), values, handles, borrow_owner, true));
        }
        return result;
    }
    if (type_cast<HierarchicalScalarType>(&type) != nullptr) {
        const auto record = Scalar<HIERARCHICAL>::from(value);
        result.kind = BrowserPreparedValue::Kind::record;
        auto &fields = result.payload.emplace<BrowserPreparedValueItems>();
        fields.reserve(record.field_count());
        for (auto index = std::size_t{}; index != record.field_count(); ++index) {
            if (record.present(index)) {
                const auto field = record[index];
                fields.push_back(view_scalar(Scalar<>::from(field), values, handles, borrow_owner, true));
            } else {
                auto missing = BrowserPreparedValue{};
                missing.kind = BrowserPreparedValue::Kind::missing;
                fields.push_back(std::move(missing));
            }
        }
        return result;
    }

    throw std::invalid_argument{"browser value type has no scalar view operation"};
}


const BrowserTypeDescriptor &BrowserTypes::describe(const Type &type) {
    if (const auto found = descriptor_ids_.find(&type); found != descriptor_ids_.end()) {
        return descriptors_[found->second];
    }
    return describe_new(type);
}

const BrowserTypeDescriptor &BrowserTypes::descriptor(std::uint32_t id) const {
    if (id >= descriptors_.size()) {
        throw std::out_of_range{"browser type descriptor ID is out of range"};
    }
    return descriptors_[id];
}

const Type &BrowserTypes::type(std::uint32_t id) const {
    if (id >= descriptor_types_.size()) {
        throw std::out_of_range{"browser type descriptor ID is out of range"};
    }
    return *descriptor_types_[id];
}

const BrowserTypeDescriptor &BrowserTypes::describe_new(const Type &type) {
    if (descriptors_.size() >= std::numeric_limits<std::uint32_t>::max()) {
        throw std::length_error{"browser type descriptor ID space was exhausted"};
    }
    const auto first_id = descriptors_.size();
    auto kind = BrowserTypeKind::opaque;
    if (const auto *scalar = type_cast<ScalarType>(&type)) {
        kind = scalar_kind(*scalar);
        if (kind == BrowserTypeKind::opaque) {
            if (type_cast<ListScalarType>(scalar)) kind = BrowserTypeKind::list;
            else if (type_cast<SetScalarType>(scalar)) kind = BrowserTypeKind::set;
            else if (type_cast<DictScalarType>(scalar)) kind = BrowserTypeKind::dictionary;
            else if (type_cast<TupleScalarType>(scalar)) kind = BrowserTypeKind::tuple;
            else if (type_cast<StructScalarType>(scalar)) kind = BrowserTypeKind::structure;
            else if (type_cast<HierarchicalScalarType>(scalar)) kind = BrowserTypeKind::record;
        }
    } else if (type_cast<TimeSeriesValueType>(&type)) {
        kind = BrowserTypeKind::time_series;
    } else if (type_cast<TimeSeriesBundleType>(&type)) {
        kind = BrowserTypeKind::time_series_bundle;
    } else if (type_cast<TimeSeriesListType>(&type)) {
        kind = BrowserTypeKind::time_series_list;
    } else if (type_cast<TimeSeriesSetType>(&type)) {
        kind = BrowserTypeKind::time_series_set;
    } else if (type_cast<TimeSeriesDictionaryType>(&type)) {
        kind = BrowserTypeKind::time_series_dictionary;
    } else if (type_cast<TimeSeriesReferenceType>(&type)) {
        kind = BrowserTypeKind::reference;
    }

    auto descriptor = BrowserTypeDescriptor{};
    descriptor.id = static_cast<std::uint32_t>(descriptors_.size());
    descriptor.kind = kind;
    descriptor.name = type.format_name();
    descriptors_.push_back(std::move(descriptor));
    descriptor_types_.push_back(std::addressof(type));
    try {
        descriptor_ids_.emplace(&type, static_cast<std::uint32_t>(descriptors_.size() - 1));
        auto &stored = descriptors_.back();
        describe_children(type, stored);

        if (const auto *scalar = type_cast<ScalarType>(&type)) {
            const auto *operations = browser_scalar_dispatch().find(
                *scalar, [](const auto &candidate) { return candidate.has_describe(); });
            if (operations != nullptr) {
                stored.encoding_version = operations->encoding_version;
                stored.codec_id = operations->codec_id;
                operations->describe_type(*scalar, stored, *this);
            }
        } else if (const auto *time_series = type_cast<TimeSeriesType>(&type)) {
            stored.time_series = true;
            const auto *operations = browser_time_series_dispatch().find(
                *time_series, [](const auto &candidate) { return candidate.has_describe(); });
            if (operations != nullptr) {
                stored.encoding_version = operations->encoding_version;
                stored.codec_id = operations->codec_id;
                operations->describe_type(*time_series, stored, *this);
            }
        }
    } catch (...) {
        rollback_descriptors(first_id);
        throw;
    }
    return descriptors_[first_id];
}

void BrowserTypes::rollback_descriptors(std::size_t first_id) noexcept {
    for (auto found = descriptor_ids_.begin(); found != descriptor_ids_.end();) {
        if (found->second >= first_id) {
            found = descriptor_ids_.erase(found);
        } else {
            ++found;
        }
    }
    while (descriptors_.size() > first_id) {
        descriptors_.pop_back();
    }
    descriptor_types_.resize(first_id);
}

void BrowserTypes::describe_children(const Type &type, BrowserTypeDescriptor &descriptor) {
    const auto add_child = [&](const Type &child) { descriptor.children.push_back(describe(child).id); };
    if (const auto *list = type_cast<ListScalarType>(&type)) {
        add_child(list->item_type());
        return;
    }
    if (const auto *set = type_cast<SetScalarType>(&type)) {
        add_child(set->item_type());
        return;
    }
    if (const auto *dictionary = type_cast<DictScalarType>(&type)) {
        add_child(dictionary->key_type());
        add_child(dictionary->mapped_type());
        return;
    }
    if (const auto *tuple = type_cast<TupleScalarType>(&type)) {
        for (const auto *item : tuple->item_types()) add_child(*item);
        return;
    }
    if (const auto *record = type_cast<HierarchicalScalarType>(&type)) {
        const auto &schema = static_cast<const Schema &>(record->schema_type());
        for (std::size_t index = 0; index != schema.field_count(); ++index) {
            const auto &field = schema.field(index);
            descriptor.fields.push_back({std::string{field.name.text()}, describe(*field.type).id, field.optional});
        }
        return;
    }
    if (const auto *structure = type_cast<StructScalarType>(&type)) {
        for (const auto &field : structure->fields()) {
            descriptor.fields.push_back({std::string{field.name.text()}, describe(*field.type).id, false});
        }
        return;
    }
    if (const auto *value = type_cast<TimeSeriesValueType>(&type)) {
        add_child(value->value_type());
        return;
    }
    if (const auto *bundle = type_cast<TimeSeriesBundleType>(&type)) {
        const auto &schema = static_cast<const Schema &>(bundle->schema_type());
        for (std::size_t index = 0; index != schema.field_count(); ++index) {
            const auto &field = schema.field(index);
            descriptor.fields.push_back({std::string{field.name.text()}, describe(*field.type).id, field.optional});
        }
        return;
    }
    if (const auto *list = type_cast<TimeSeriesListType>(&type)) {
        descriptor.extent = list->size().value();
        add_child(list->item_type());
        return;
    }
    if (const auto *set = type_cast<TimeSeriesSetType>(&type)) {
        add_child(set->item_type());
        return;
    }
    if (const auto *dictionary = type_cast<TimeSeriesDictionaryType>(&type)) {
        add_child(dictionary->key_type());
        add_child(dictionary->value_type());
        return;
    }
    if (const auto *reference = type_cast<TimeSeriesReferenceType>(&type)) {
        add_child(reference->target_type());
    }
}

const BrowserScalarOperations *BrowserTypes::resolve(const ScalarRuntimeType &runtime_type,
                                                     BrowserScalarOperation operation) const {
    const auto key = ScalarOperationKey{&runtime_type, operation};
    if (const auto cached = scalar_operations_.find(key); cached != scalar_operations_.end()) {
        return cached->second;
    }

    const auto *browser = browser_scalar_dispatch().find(
        runtime_type, [operation](const auto &candidate) { return has_browser_scalar_operation(candidate, operation); });

    scalar_operations_.emplace(key, browser);
    return browser;
}

const BrowserTimeSeriesOperations *BrowserTypes::resolve(const TimeSeriesRuntimeType &runtime_type,
                                                         BrowserTimeSeriesOperation browser_operation) const {
    const auto key = TimeSeriesOperationKey{&runtime_type, browser_operation};
    if (const auto cached = time_series_operations_.find(key); cached != time_series_operations_.end()) {
        return cached->second;
    }

    const auto *browser = browser_time_series_dispatch().find(runtime_type, [browser_operation](const auto &candidate) {
        return has_browser_time_series_operation(candidate, browser_operation);
    });

    time_series_operations_.emplace(key, browser);
    return browser;
}

ScalarValue<> BrowserTypes::construct_scalar(const ScalarRuntimeType &runtime_type,
                                             const BrowserPreparedValue &value, BrowserValues &values,
                                             allocator &memory) const {
    const auto *actual_type = type_cast<ScalarType>(&type(value.descriptor_id));
    if (actual_type == nullptr || !runtime_type.type().accepts(*actual_type)) {
        throw std::invalid_argument{"browser scalar descriptor does not match its input type"};
    }
    auto target = std::addressof(runtime_type);
    if (&runtime_type.type() != actual_type) {
        target = std::addressof(resolve_default_scalar_runtime_type(*actual_type));
    }

    const auto plan = resolve(*target, BrowserScalarOperation::construct);
    if (!is_scalar_composite(target->type()) || plan != nullptr) {
        return construct_scalar_leaf(*target, value, values, memory);
    }

    auto builder = BrowserLiteralBuilder{};
    const auto literal = construct_literal(*target, value, builder, values, memory);
    return ScalarValue<>::from_literal(*target, literal, memory);
}

literal::TimeSeriesLiteral BrowserTypes::construct_literal(const ScalarRuntimeType &runtime_type,
                                                           const BrowserPreparedValue &value,
                                                           BrowserLiteralBuilder &builder, BrowserValues &values,
                                                           allocator &memory) const {
    const auto *actual_type = type_cast<ScalarType>(&type(value.descriptor_id));
    if (actual_type == nullptr || !runtime_type.type().accepts(*actual_type)) {
        throw std::invalid_argument{"browser scalar descriptor does not match its input type"};
    }
    auto target = std::addressof(runtime_type);
    if (&runtime_type.type() != actual_type) {
        target = std::addressof(resolve_default_scalar_runtime_type(*actual_type));
        auto actual_value = construct_scalar(*target, value, values, memory);
        return builder.scalar(std::move(actual_value));
    }

    const auto plan = resolve(*target, BrowserScalarOperation::construct);
    if (!is_scalar_composite(target->type()) || plan != nullptr) {
        return builder.scalar(construct_scalar_leaf(*target, value, values, memory));
    }

    if (type_cast<ListScalarType>(&target->type()) != nullptr) {
        const auto &list = static_cast<const ScalarListRuntimeType &>(*target);
        if (value.kind != BrowserPreparedValue::Kind::list) {
            throw std::invalid_argument{"browser list value must be an array"};
        }
        const auto &prepared_items = std::get<BrowserPreparedValueItems>(value.payload);
        auto items = std::vector<literal::TimeSeriesLiteral>{};
        items.reserve(prepared_items.size());
        for (const auto &item : prepared_items) {
            items.push_back(construct_literal(list.item_runtime_type(), item, builder, values, memory));
        }
        return builder.sequence(std::move(items));
    }

    if (type_cast<SetScalarType>(&target->type()) != nullptr) {
        const auto &set = static_cast<const ScalarSetRuntimeType &>(*target);
        if (value.kind != BrowserPreparedValue::Kind::set) {
            throw std::invalid_argument{"browser set value must be a Set"};
        }
        const auto &prepared_items = std::get<BrowserPreparedValueItems>(value.payload);
        auto items = std::vector<literal::TimeSeriesLiteral>{};
        items.reserve(prepared_items.size());
        for (const auto &item : prepared_items) {
            items.push_back(construct_literal(set.item_runtime_type(), item, builder, values, memory));
        }
        return builder.sequence(std::move(items));
    }

    if (type_cast<DictScalarType>(&target->type()) != nullptr) {
        const auto &dictionary = static_cast<const ScalarDictRuntimeType &>(*target);
        if (value.kind != BrowserPreparedValue::Kind::dictionary) {
            throw std::invalid_argument{"browser dictionary value must contain key and value pairs"};
        }
        const auto &prepared_items = std::get<BrowserPreparedValueItems>(value.payload);
        if (prepared_items.size() % 2 != 0) {
            throw std::invalid_argument{"browser dictionary value must contain key and value pairs"};
        }
        auto entries = std::vector<literal::TimeSeriesLiteral>{};
        entries.reserve(prepared_items.size() / 2);
        for (auto index = std::size_t{}; index != prepared_items.size(); index += 2) {
            const auto key = construct_literal(dictionary.key_runtime_type(), prepared_items[index], builder, values,
                                               memory);
            const auto mapped = construct_literal(dictionary.mapped_runtime_type(), prepared_items[index + 1], builder,
                                                  values, memory);
            entries.push_back(builder.sequence({key, mapped}));
        }
        return builder.sequence(std::move(entries));
    }

    if (type_cast<TupleScalarType>(&target->type()) != nullptr) {
        const auto &tuple = static_cast<const ScalarTupleRuntimeType &>(*target);
        if (value.kind != BrowserPreparedValue::Kind::tuple) {
            throw std::invalid_argument{"browser tuple value does not match its type"};
        }
        const auto &prepared_items = std::get<BrowserPreparedValueItems>(value.payload);
        if (prepared_items.size() != tuple.type().size()) {
            throw std::invalid_argument{"browser tuple value does not match its type"};
        }
        auto items = std::vector<literal::TimeSeriesLiteral>{};
        items.reserve(prepared_items.size());
        for (auto index = std::size_t{}; index != prepared_items.size(); ++index) {
            items.push_back(construct_literal(tuple.item_runtime_type(index), prepared_items[index], builder, values,
                                              memory));
        }
        return builder.sequence(std::move(items));
    }

    const auto &descriptor = this->descriptor(value.descriptor_id);
    const auto expected_kind = type_cast<StructScalarType>(&target->type()) != nullptr
                                   ? BrowserPreparedValue::Kind::structure
                                   : BrowserPreparedValue::Kind::record;
    if (value.kind != expected_kind) {
        throw std::invalid_argument{"browser structure value does not match its type"};
    }
    const auto &fields = std::get<BrowserPreparedValueItems>(value.payload);
    if (fields.size() != descriptor.fields.size()) {
        throw std::invalid_argument{"browser structure value does not match its type"};
    }
    auto entries = std::vector<literal::TimeSeriesLiteral>{};
    entries.reserve(fields.size());
    for (auto index = std::size_t{}; index != fields.size(); ++index) {
        if (fields[index].kind == BrowserPreparedValue::Kind::missing) {
            if (!descriptor.fields[index].optional) {
                throw std::invalid_argument{"browser structure is missing a required field"};
            }
            continue;
        }
        const auto *field_type = type_cast<ScalarType>(&type(descriptor.fields[index].type_id));
        if (field_type == nullptr) {
            throw std::logic_error{"browser scalar field descriptor is not a scalar type"};
        }
        const auto &field_runtime_type = resolve_default_scalar_runtime_type(*field_type);
        auto name_value = ScalarValue<util::symbol>{util::symbol{descriptor.fields[index].name}, memory};
        const auto name = builder.scalar(ScalarValue<>{std::move(name_value)});
        const auto field = construct_literal(field_runtime_type, fields[index], builder, values, memory);
        entries.push_back(builder.sequence({name, field}));
    }
    return builder.sequence(std::move(entries));
}

ScalarValue<> BrowserTypes::construct_scalar_leaf(const ScalarRuntimeType &runtime_type,
                                                  const BrowserPreparedValue &value, BrowserValues &values,
                                                  allocator &memory) const {
    struct Context {
        const BrowserTypes *types;
        const BrowserPreparedValue *value;
        BrowserValues *values;
    } context{this, std::addressof(value), std::addressof(values)};
    const auto construct = [](void *opaque, const ScalarRuntimeType &type, void *destination,
                              allocator &resource) {
        auto &context = *static_cast<Context *>(opaque);
        context.types->construct_scalar_leaf_into(type, *context.value, *context.values, destination, resource);
    };
    return ScalarValue<>::from_construction(runtime_type, {&context, construct}, memory);
}

void BrowserTypes::construct_scalar_leaf_into(const ScalarRuntimeType &runtime_type,
                                              const BrowserPreparedValue &value, BrowserValues &values,
                                              void *destination, allocator &memory) const {
    const auto *actual_type = type_cast<ScalarType>(&type(value.descriptor_id));
    if (actual_type == nullptr || !runtime_type.type().accepts(*actual_type)) {
        throw std::invalid_argument{"browser scalar descriptor does not match its input type"};
    }

    const auto plan = resolve(runtime_type, BrowserScalarOperation::construct);
    if (plan != nullptr) {
        const auto &descriptor = this->descriptor(value.descriptor_id);
        if (descriptor.codec_id.empty() || descriptor.codec_id != plan->codec_id ||
            descriptor.encoding_version != plan->encoding_version) {
            throw std::invalid_argument{"browser scalar runtime codec does not match its descriptor"};
        }
        auto constructed = plan->construct_value(runtime_type, value, values, memory);
        runtime_type.construct_from_input(destination, constructed, memory);
        return;
    }

    if (value.kind == BrowserPreparedValue::Kind::handle) {
        const auto source = values.get(std::get<BrowserValueHandle>(value.payload));
        runtime_type.construct_from_input(destination, source, memory);
        return;
    }

    const auto construct_source = [&](auto source) {
        runtime_type.construct_from_input(destination, source, memory);
    };
    const auto kind = scalar_kind(runtime_type.type());
    if (kind == BrowserTypeKind::boolean && value.kind == BrowserPreparedValue::Kind::boolean) {
        construct_source(ScalarValue<bool>{std::get<bool>(value.payload)});
        return;
    }
    if (kind == BrowserTypeKind::byte && value.kind == BrowserPreparedValue::Kind::byte) {
        construct_source(ScalarValue<byte>{static_cast<byte>(std::get<std::int64_t>(value.payload))});
        return;
    }
    if (kind == BrowserTypeKind::integer && value.kind == BrowserPreparedValue::Kind::integer) {
        construct_source(ScalarValue<int>{static_cast<int>(std::get<std::int64_t>(value.payload))});
        return;
    }
    if (kind == BrowserTypeKind::integer64 && value.kind == BrowserPreparedValue::Kind::integer64) {
        construct_source(ScalarValue<i64>{std::get<std::int64_t>(value.payload)});
        return;
    }
    if (kind == BrowserTypeKind::float32 && value.kind == BrowserPreparedValue::Kind::float32) {
        construct_source(ScalarValue<float>{static_cast<float>(std::get<double>(value.payload))});
        return;
    }
    if (kind == BrowserTypeKind::float64 && value.kind == BrowserPreparedValue::Kind::float64) {
        construct_source(ScalarValue<double>{std::get<double>(value.payload)});
        return;
    }
    if (kind == BrowserTypeKind::time && value.kind == BrowserPreparedValue::Kind::time) {
        construct_source(ScalarValue<EvaluationTime>{EvaluationTime{
            std::chrono::microseconds{std::get<std::int64_t>(value.payload)}}});
        return;
    }
    if (kind == BrowserTypeKind::duration && value.kind == BrowserPreparedValue::Kind::duration) {
        construct_source(ScalarValue<std::chrono::microseconds>{
            std::chrono::microseconds{std::get<std::int64_t>(value.payload)}});
        return;
    }
    if (kind == BrowserTypeKind::string && value.kind == BrowserPreparedValue::Kind::string) {
        const auto source = std::string_view{std::get<std::string>(value.payload)};
        runtime_type.construct_from_value(destination, &source, memory);
        return;
    }
    if (kind == BrowserTypeKind::bytes && value.kind == BrowserPreparedValue::Kind::bytes) {
        const auto source = std::span<const std::byte>{std::get<std::vector<std::byte>>(value.payload)};
        runtime_type.construct_from_value(destination, &source, memory);
        return;
    }
    if (kind == BrowserTypeKind::symbol && value.kind == BrowserPreparedValue::Kind::symbol) {
        construct_source(ScalarValue<util::symbol>{util::symbol{std::get<std::string>(value.payload)}, memory});
        return;
    }
    throw std::invalid_argument{"browser scalar type has no JavaScript construct operation"};
}

void BrowserTypes::validate_scalar_browser(const ScalarRuntimeType &runtime_type,
                                           BrowserScalarOperation operation,
                                           std::unordered_set<const ScalarRuntimeType *> &visited) {
    if (!visited.insert(std::addressof(runtime_type)).second) return;
    const auto &type = runtime_type.type();
    const auto plan = resolve(runtime_type, operation);
    if (plan != nullptr) {
        const auto &descriptor = describe(type);
        if (descriptor.codec_id.empty() || descriptor.codec_id != plan->codec_id ||
            descriptor.encoding_version != plan->encoding_version) {
            throw std::invalid_argument{"browser provider scalar codec does not match its descriptor"};
        }
        return;
    }
    if (scalar_kind(type) == BrowserTypeKind::opaque && !is_scalar_composite(type)) {
        throw std::invalid_argument{"browser provider scalar is missing a required operation"};
    }

    if (type_cast<ListScalarType>(&type) != nullptr) {
        validate_scalar_browser(static_cast<const ScalarListRuntimeType &>(runtime_type).item_runtime_type(),
                                operation, visited);
        return;
    }
    if (type_cast<SetScalarType>(&type) != nullptr) {
        validate_scalar_browser(static_cast<const ScalarSetRuntimeType &>(runtime_type).item_runtime_type(),
                                operation, visited);
        return;
    }
    if (type_cast<DictScalarType>(&type) != nullptr) {
        const auto &dictionary = static_cast<const ScalarDictRuntimeType &>(runtime_type);
        validate_scalar_browser(dictionary.key_runtime_type(), operation, visited);
        validate_scalar_browser(dictionary.mapped_runtime_type(), operation, visited);
        return;
    }
    if (const auto *tuple_type = type_cast<TupleScalarType>(&type)) {
        const auto &tuple = static_cast<const ScalarTupleRuntimeType &>(runtime_type);
        for (auto index = std::size_t{}; index != tuple_type->size(); ++index) {
            validate_scalar_browser(tuple.item_runtime_type(index), operation, visited);
        }
        return;
    }
    if (const auto *structure = type_cast<StructScalarType>(&type)) {
        for (const auto &field : structure->fields()) {
            validate_scalar_browser(resolve_default_scalar_runtime_type(*field.type), operation, visited);
        }
        return;
    }
    if (const auto *record = type_cast<HierarchicalScalarType>(&type)) {
        const auto &schema = static_cast<const Schema &>(record->schema_type());
        for (std::size_t index = 0; index != schema.field_count(); ++index) {
            const auto *field_type = type_cast<ScalarType>(schema.field(index).type);
            if (field_type == nullptr) {
                throw std::invalid_argument{"browser record field is not a scalar type"};
            }
            validate_scalar_browser(resolve_default_scalar_runtime_type(*field_type), operation, visited);
        }
    }
}

void BrowserTypes::validate_scalar_queue(const ScalarRuntimeType &runtime_type) {
    const auto &type = runtime_type.type();
    const auto &dispatch = ScalarDispatch<ScalarBufferOperations>::instance();
    const auto *writer = dispatch.find(runtime_type, [](const auto &candidate) { return candidate.has_write(); });
    const auto *semantic_reader = dispatch.find(type, [](const auto &candidate) { return candidate.has_read(); });
    const auto *semantic_discard = dispatch.find(type, [](const auto &candidate) { return candidate.has_discard(); });
    if (writer != nullptr) {
        if (!writer->has_project() || semantic_reader == nullptr || semantic_discard == nullptr) {
            throw std::invalid_argument{"browser scalar is missing matching measurement, read, or discard"};
        }
        return;
    }
    if (semantic_reader != nullptr || semantic_discard != nullptr) {
        throw std::invalid_argument{"browser scalar fallback conflicts with semantic read or discard"};
    }
}

void BrowserTypes::validate_queue(const TimeSeriesRuntimeType &runtime_type, QueueMode mode) {
    if (mode != QueueMode::standard && mode != QueueMode::elide && mode != QueueMode::batch) {
        throw std::invalid_argument{"browser queue mode is unsupported"};
    }
    std::unordered_set<const TimeSeriesRuntimeType *> visited;
    auto validate_type = [&](auto &&self, const TimeSeriesRuntimeType &current) -> void {
        if (!visited.insert(std::addressof(current)).second) return;
        const auto &type = current.type();
        if (const auto *value = type_cast<TimeSeriesValueType>(&type)) {
            const auto &scalar = static_cast<const TimeSeriesValueRuntimeType &>(current).scalar_runtime_type();
            auto operation = BrowserScalarOperation::construct;
            if (mode == QueueMode::batch) {
                if (type_cast<ListScalarType>(&value->value_type()) == nullptr) {
                    throw std::invalid_argument{"batch queue leaves require a scalar list"};
                }
                operation = BrowserScalarOperation::construct;
                const auto &item = static_cast<const ScalarListRuntimeType &>(scalar).item_runtime_type();
                std::unordered_set<const ScalarRuntimeType *> scalar_visited;
                validate_scalar_browser(item, operation, scalar_visited);
                validate_scalar_queue(item);
                return;
            }
            std::unordered_set<const ScalarRuntimeType *> scalar_visited;
            validate_scalar_browser(scalar, operation, scalar_visited);
            validate_scalar_queue(scalar);
            return;
        }
        if (const auto *list = type_cast<TimeSeriesListType>(&type)) {
            if (list->item_count() == std::dynamic_extent) {
                throw std::invalid_argument{"browser queues require a fixed-size TSL"};
            }
            for (auto index = item_id_t{}; index < list->item_count(); ++index) {
                self(self, current.item_runtime_type(index));
            }
            return;
        }
        if (const auto *bundle = type_cast<TimeSeriesBundleType>(&type)) {
            for (auto index = item_id_t{}; index < bundle->item_count(); ++index) {
                self(self, current.item_runtime_type(index));
            }
            return;
        }
        if (type_cast<TimeSeriesSetType>(&type) != nullptr) {
            if (mode == QueueMode::batch) {
                throw std::invalid_argument{"batch queues do not support TSS outputs"};
            }
            const auto &set = static_cast<const details::TimeSeriesSetRuntimeType &>(current);
            std::unordered_set<const ScalarRuntimeType *> scalar_visited;
            validate_scalar_browser(set.key_runtime_type(), BrowserScalarOperation::construct, scalar_visited);
            validate_scalar_queue(set.key_runtime_type());
            return;
        }
        if (type_cast<TimeSeriesDictionaryType>(&type) != nullptr) {
            const auto &dictionary = static_cast<const details::TimeSeriesDictionaryRuntimeType &>(current);
            std::unordered_set<const ScalarRuntimeType *> scalar_visited;
            validate_scalar_browser(dictionary.key_runtime_type(), BrowserScalarOperation::construct, scalar_visited);
            validate_scalar_queue(dictionary.key_runtime_type());
            self(self, dictionary.item_runtime_type());
            return;
        }
        if (type_cast<TimeSeriesReferenceType>(&type) != nullptr) {
            throw std::invalid_argument{"browser queue does not support reference time series"};
        }

        const auto construct = resolve(current, BrowserTimeSeriesOperation::construct);
        const auto &descriptor = describe(type);
        const auto &queue_dispatch = TimeSeriesDispatch<TimeSeriesQueueOperations>::instance();
        const auto *writer = queue_dispatch.find(current, [](const auto &candidate) { return candidate.has_write(); });
        const auto *conflicts = queue_dispatch.find(current, [](const auto &candidate) {
            return candidate.has_conflicts();
        });
        const auto *apply = queue_dispatch.find(current, [](const auto &candidate) { return candidate.has_apply(); });
        const auto *semantic_operations = queue_dispatch.find(
            type, [](const auto &candidate) { return candidate.has_discard(); });
        if (construct == nullptr || construct->codec_id.empty() ||
            descriptor.codec_id != construct->codec_id ||
            descriptor.encoding_version != construct->encoding_version || writer == nullptr ||
            !writer->has_project() || conflicts == nullptr || apply == nullptr || semantic_operations == nullptr ||
            !semantic_operations->has_discard()) {
            throw std::invalid_argument{"browser queue type is missing a required provider conversion"};
        }
    };
    validate_type(validate_type, runtime_type);
}

void BrowserTypes::validate_sink(const TimeSeriesRuntimeType &runtime_type) {
    const auto validate_scalar_tick = [](const ScalarRuntimeType &scalar_runtime_type) {
        if (type_cast<BuiltinScalarType>(&scalar_runtime_type.type()) != nullptr) return;
        const auto &dispatch = ScalarDispatch<ScalarBufferOperations>::instance();
        const auto *writer = dispatch.find(scalar_runtime_type,
                                           [](const auto &candidate) { return candidate.has_write(); });
        const auto *semantic_reader = dispatch.find(scalar_runtime_type.type(),
                                                    [](const auto &candidate) { return candidate.has_read(); });
        const auto *semantic_discard = dispatch.find(scalar_runtime_type.type(),
                                                     [](const auto &candidate) { return candidate.has_discard(); });
        if (writer != nullptr && (semantic_reader == nullptr || semantic_discard == nullptr)) {
            throw std::invalid_argument{"browser sink scalar is missing semantic read or discard operations"};
        }
        if (writer == nullptr && (semantic_reader != nullptr || semantic_discard != nullptr)) {
            throw std::invalid_argument{"browser sink scalar fallback conflicts with semantic read or discard"};
        }
    };

    auto validate_type = [&](auto &&self, const TimeSeriesRuntimeType &current) -> void {
        const auto &type = current.type();
        if (const auto *value = type_cast<TimeSeriesValueType>(&type)) {
            const auto &scalar = static_cast<const TimeSeriesValueRuntimeType &>(current).scalar_runtime_type();
            std::unordered_set<const ScalarRuntimeType *> visited;
            validate_scalar_browser(scalar, BrowserScalarOperation::view, visited);
            validate_scalar_tick(scalar);
            return;
        }
        if (const auto *list = type_cast<TimeSeriesListType>(&type)) {
            if (list->item_count() == std::dynamic_extent) {
                throw std::invalid_argument{"browser sinks require a fixed-size TSL"};
            }
            for (auto index = item_id_t{}; index < list->item_count(); ++index) {
                self(self, current.item_runtime_type(index));
            }
            return;
        }
        if (const auto *bundle = type_cast<TimeSeriesBundleType>(&type)) {
            for (auto index = item_id_t{}; index < bundle->item_count(); ++index) {
                self(self, current.item_runtime_type(index));
            }
            return;
        }
        if (type_cast<TimeSeriesSetType>(&type) != nullptr) {
            const auto &set = static_cast<const details::TimeSeriesSetRuntimeType &>(current);
            std::unordered_set<const ScalarRuntimeType *> visited;
            validate_scalar_browser(set.key_runtime_type(), BrowserScalarOperation::view, visited);
            validate_scalar_tick(set.key_runtime_type());
            return;
        }
        if (type_cast<TimeSeriesDictionaryType>(&type) != nullptr) {
            const auto &dictionary = static_cast<const details::TimeSeriesDictionaryRuntimeType &>(current);
            std::unordered_set<const ScalarRuntimeType *> visited;
            validate_scalar_browser(dictionary.key_runtime_type(), BrowserScalarOperation::view, visited);
            validate_scalar_tick(dictionary.key_runtime_type());
            self(self, dictionary.item_runtime_type());
            return;
        }
        if (type_cast<TimeSeriesReferenceType>(&type) != nullptr) {
            throw std::invalid_argument{"browser sinks do not support reference time series"};
        }

        const auto read = resolve(current, BrowserTimeSeriesOperation::read);
        const auto &descriptor = describe(type);
        const auto &dispatch = TimeSeriesDispatch<TimeSeriesTickOperations>::instance();
        const auto *writer = dispatch.find(current, [](const auto &candidate) { return candidate.has_write(); });
        const auto *semantic = dispatch.find(type, [](const auto &candidate) {
            return candidate.has_discard();
        });
        if (read == nullptr || read->codec_id.empty() || semantic == nullptr ||
            !semantic->has_discard() || writer == nullptr) {
            throw std::invalid_argument{"browser sink type is missing a required native tick operation"};
        }
        if (descriptor.codec_id != read->codec_id ||
            descriptor.encoding_version != read->encoding_version) {
            throw std::invalid_argument{"browser sink runtime codec does not match its type descriptor"};
        }
    };
    validate_type(validate_type, runtime_type);
}

} // namespace hg::browser
