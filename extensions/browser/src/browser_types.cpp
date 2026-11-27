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
#include <concepts>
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

BrowserTypeCategory scalar_category(const ScalarType &type) noexcept {
    if (&type == &bool_type()) return BrowserTypeCategory::boolean;
    if (&type == &byte_type()) return BrowserTypeCategory::byte;
    if (&type == &int_type()) return BrowserTypeCategory::integer;
    if (&type == &int64_type()) return BrowserTypeCategory::integer64;
    if (&type == &float_type()) return BrowserTypeCategory::float32;
    if (&type == &double_type()) return BrowserTypeCategory::float64;
    if (&type == &evaluation_time_type()) return BrowserTypeCategory::time;
    if (&type == &timedelta_type()) return BrowserTypeCategory::duration;
    if (&type == &string_type()) return BrowserTypeCategory::string;
    if (&type == &bytes_type()) return BrowserTypeCategory::bytes;
    if (&type == &symbol_type()) return BrowserTypeCategory::symbol;
    return BrowserTypeCategory::opaque;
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
    auto composite = false;
    type.visit(
        [&](const ListScalarType *) { composite = true; },
        [&](const SetScalarType *) { composite = true; },
        [&](const DictScalarType *) { composite = true; },
        [&](const TupleScalarType *) { composite = true; },
        [&](const StructScalarType *) { composite = true; },
        [&](const HierarchicalScalarType *) { composite = true; }, ddv::noop);
    return composite;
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

std::size_t BrowserTypes::DescriptorHash::operator()(const DescriptorKey &key) const noexcept {
    auto result = std::hash<const Type *>{}(key.type);
    return combine_hash(result, std::hash<bool>{}(key.batch_input));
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
        result.category = BrowserPreparedValue::Category::handle;
        result.payload = internal::track_handle(handles, [&] { return plan->make_view(value, values); });
        return result;
    }
    if (&type == &bool_type()) {
        result.category = BrowserPreparedValue::Category::boolean;
        result.payload = scalar_cast<bool>(value).value();
        return result;
    }
    if (&type == &byte_type()) {
        result.category = BrowserPreparedValue::Category::byte;
        result.payload = static_cast<std::int64_t>(static_cast<std::uint8_t>(scalar_cast<byte>(value).value()));
        return result;
    }
    if (&type == &int_type()) {
        result.category = BrowserPreparedValue::Category::integer;
        result.payload = static_cast<std::int64_t>(scalar_cast<int>(value).value());
        return result;
    }
    if (&type == &int64_type()) {
        result.category = BrowserPreparedValue::Category::integer64;
        result.payload = static_cast<std::int64_t>(scalar_cast<i64>(value).value());
        return result;
    }
    if (&type == &float_type()) {
        result.category = BrowserPreparedValue::Category::float32;
        result.payload = static_cast<double>(scalar_cast<float>(value).value());
        return result;
    }
    if (&type == &double_type()) {
        result.category = BrowserPreparedValue::Category::float64;
        result.payload = scalar_cast<double>(value).value();
        return result;
    }
    if (&type == &evaluation_time_type()) {
        result.category = BrowserPreparedValue::Category::time;
        result.payload = static_cast<std::int64_t>(
            scalar_cast<EvaluationTime>(value).value().time_since_epoch().count());
        return result;
    }
    if (&type == &timedelta_type()) {
        result.category = BrowserPreparedValue::Category::duration;
        result.payload = static_cast<std::int64_t>(scalar_cast<std::chrono::microseconds>(value).value().count());
        return result;
    }
    if (&type == &string_type()) {
        result.category = BrowserPreparedValue::Category::string;
        const auto text = scalar_cast<string>(value).value();
        result.payload = std::string{text};
        return result;
    }
    if (&type == &bytes_type()) {
        if (borrow_owner != nullptr) {
            result.category = BrowserPreparedValue::Category::handle;
            result.payload = internal::track_handle(
                handles, [&] { return values.retain_borrowed(value, std::move(borrow_owner)); });
            return result;
        }
        result.category = BrowserPreparedValue::Category::handle;
        result.payload = internal::track_handle(handles, [&] { return values.retain(value); });
        return result;
    }
    if (&type == &symbol_type()) {
        result.category = BrowserPreparedValue::Category::symbol;
        result.payload = std::string{scalar_cast<util::symbol>(value).value().text()};
        return result;
    }
    type.visit(
        [&](const ListScalarType *) {
            const auto &list = static_cast<const ScalarListRuntimeType &>(value.runtime_type());
            result.category = BrowserPreparedValue::Category::list;
            auto &items = result.payload.emplace<BrowserPreparedValueItems>();
            items.reserve(list.item_count(value.data()));
            for (auto index = std::size_t{}; index != list.item_count(value.data()); ++index) {
                items.push_back(view_scalar(
                    Scalar<>::from(list.item_runtime_type(), list.item(value.data(), index)), values, handles,
                    borrow_owner, true));
            }
        },
        [&](const SetScalarType *) {
            const auto &set = static_cast<const ScalarSetRuntimeType &>(value.runtime_type());
            struct Context {
                BrowserTypes *types;
                BrowserValues *values;
                std::shared_ptr<const void> borrow_owner;
                std::vector<BrowserValueHandle> *handles;
                std::vector<BrowserPreparedValue> *items;
            };
            result.category = BrowserPreparedValue::Category::set;
            auto &items = result.payload.emplace<BrowserPreparedValueItems>();
            items.reserve(set.item_count(value.data()));
            auto context = Context{this, &values, borrow_owner, &handles, &items};
            set.for_each(value.data(), &context, [](void *opaque, ScalarSetRuntimeType::Item item) {
                auto &context = *static_cast<Context *>(opaque);
                context.items->push_back(context.types->view_scalar(
                    Scalar<>::from(item.runtime_type, item.data), *context.values, *context.handles,
                    context.borrow_owner, true));
            });
        },
        [&](const DictScalarType *) {
            const auto &dictionary = static_cast<const ScalarDictRuntimeType &>(value.runtime_type());
            struct Context {
                BrowserTypes *types;
                BrowserValues *values;
                std::shared_ptr<const void> borrow_owner;
                std::vector<BrowserValueHandle> *handles;
                std::vector<BrowserPreparedValue> *items;
            };
            result.category = BrowserPreparedValue::Category::dictionary;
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
        },
        [&](const TupleScalarType *) {
            const auto &tuple = static_cast<const ScalarTupleRuntimeType &>(value.runtime_type());
            result.category = BrowserPreparedValue::Category::tuple;
            auto &items = result.payload.emplace<BrowserPreparedValueItems>();
            items.reserve(tuple.type().size());
            for (auto index = std::size_t{}; index != tuple.type().size(); ++index) {
                items.push_back(view_scalar(
                    Scalar<>::from(tuple.item(details::scalar_data(value), index)), values, handles, borrow_owner,
                    true));
            }
        },
        [&](const StructScalarType *) {
            const auto structure = Scalar<STRUCT>::from(value);
            result.category = BrowserPreparedValue::Category::structure;
            auto &fields = result.payload.emplace<BrowserPreparedValueItems>();
            fields.reserve(structure.field_count());
            for (auto index = std::size_t{}; index != structure.field_count(); ++index) {
                const auto field = structure[index];
                fields.push_back(view_scalar(Scalar<>::from(field), values, handles, borrow_owner, true));
            }
        },
        [&](const HierarchicalScalarType *) {
            const auto record = Scalar<HIERARCHICAL>::from(value);
            result.category = BrowserPreparedValue::Category::record;
            auto &fields = result.payload.emplace<BrowserPreparedValueItems>();
            fields.reserve(record.field_count());
            for (auto index = std::size_t{}; index != record.field_count(); ++index) {
                if (record.present(index)) {
                    const auto field = record[index];
                    fields.push_back(view_scalar(Scalar<>::from(field), values, handles, borrow_owner, true));
                } else {
                    auto missing = BrowserPreparedValue{};
                    missing.category = BrowserPreparedValue::Category::missing;
                    fields.push_back(std::move(missing));
                }
            }
        },
        [] {
            throw std::invalid_argument{"browser value type has no scalar view operation"};
        });
    return result;
}


const BrowserTypeDescriptor &BrowserTypes::describe(const Type &type) {
    return describe(type, false);
}

const BrowserTypeDescriptor &BrowserTypes::describe_queue_input(const Type &type, QueueMode mode) {
    return describe(type, mode == QueueMode::batch);
}

const BrowserTypeDescriptor &BrowserTypes::describe(const Type &type, bool batch_input) {
    batch_input = batch_input && type_cast<TimeSeriesType>(&type) != nullptr;
    const auto key = DescriptorKey{&type, batch_input};
    if (const auto found = descriptor_ids_.find(key); found != descriptor_ids_.end()) {
        return descriptors_[found->second];
    }
    return describe_new(type, batch_input);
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

const ScalarRuntimeType &BrowserTypes::source_scalar_runtime(std::uint32_t descriptor_id) const {
    auto &cached = scalar_runtimes_.at(descriptor_id);
    if (cached != nullptr) return *cached;
    const auto *scalar_type = type_cast<ScalarType>(&type(descriptor_id));
    if (scalar_type == nullptr) {
        throw std::invalid_argument{"browser prepared value descriptor is not a scalar type"};
    }
    const auto &runtime_type = resolve_default_scalar_runtime_type(*scalar_type);
    cached = std::addressof(runtime_type);
    return runtime_type;
}

const BrowserTypeDescriptor &BrowserTypes::describe_new(const Type &type, bool batch_input) {
    if (descriptors_.size() >= std::numeric_limits<std::uint32_t>::max()) {
        throw std::length_error{"browser type descriptor ID space was exhausted"};
    }
    const auto first_id = descriptors_.size();
    auto category = BrowserTypeCategory::opaque;
    if (const auto *scalar = type_cast<ScalarType>(&type)) {
        category = scalar_category(*scalar);
        if (category == BrowserTypeCategory::opaque) {
            if (type_cast<ListScalarType>(scalar)) category = BrowserTypeCategory::list;
            else if (type_cast<SetScalarType>(scalar)) category = BrowserTypeCategory::set;
            else if (type_cast<DictScalarType>(scalar)) category = BrowserTypeCategory::dictionary;
            else if (type_cast<TupleScalarType>(scalar)) category = BrowserTypeCategory::tuple;
            else if (type_cast<StructScalarType>(scalar)) category = BrowserTypeCategory::structure;
            else if (type_cast<HierarchicalScalarType>(scalar)) category = BrowserTypeCategory::record;
        }
    } else if (type_cast<TimeSeriesValueType>(&type)) {
        category = BrowserTypeCategory::time_series;
    } else if (type_cast<TimeSeriesBundleType>(&type)) {
        category = BrowserTypeCategory::time_series_bundle;
    } else if (type_cast<TimeSeriesListType>(&type)) {
        category = BrowserTypeCategory::time_series_list;
    } else if (type_cast<TimeSeriesSetType>(&type)) {
        category = BrowserTypeCategory::time_series_set;
    } else if (type_cast<TimeSeriesDictionaryType>(&type)) {
        category = BrowserTypeCategory::time_series_dictionary;
    } else if (type_cast<TimeSeriesReferenceType>(&type)) {
        category = BrowserTypeCategory::reference;
    }

    auto descriptor = BrowserTypeDescriptor{};
    descriptor.id = static_cast<std::uint32_t>(descriptors_.size());
    descriptor.category = category;
    descriptor.name = type.format_name();
    descriptors_.push_back(std::move(descriptor));
    try {
        descriptor_types_.push_back(std::addressof(type));
        scalar_runtimes_.push_back(nullptr);
        descriptor_ids_.emplace(DescriptorKey{&type, batch_input}, static_cast<std::uint32_t>(descriptors_.size() - 1));
        auto &stored = descriptors_.back();
        describe_children(type, stored, batch_input);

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
    scalar_runtimes_.resize(first_id);
}

void BrowserTypes::describe_children(const Type &type, BrowserTypeDescriptor &descriptor, bool batch_input) {
    const auto add_child = [&](const Type &child) { descriptor.children.push_back(describe(child, batch_input).id); };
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
        const auto *list = batch_input ? type_cast<ListScalarType>(&value->value_type()) : nullptr;
        add_child(list == nullptr ? value->value_type() : list->item_type());
        return;
    }
    if (const auto *bundle = type_cast<TimeSeriesBundleType>(&type)) {
        const auto &schema = static_cast<const Schema &>(bundle->schema_type());
        for (std::size_t index = 0; index != schema.field_count(); ++index) {
            const auto &field = schema.field(index);
            descriptor.fields.push_back({std::string{field.name.text()}, describe(*field.type, batch_input).id,
                                         field.optional});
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
        target = std::addressof(source_scalar_runtime(value.descriptor_id));
    }

    const auto plan = resolve(*target, BrowserScalarOperation::construct);
    if (!is_scalar_composite(target->type()) || plan != nullptr) {
        return construct_scalar_leaf(*target, value, plan, values, memory);
    }

    auto builder = BrowserLiteralBuilder{};
    const auto literal = construct_scalar_literal(*target, value, builder, values, memory);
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
        target = std::addressof(source_scalar_runtime(value.descriptor_id));
    }

    const auto plan = resolve(*target, BrowserScalarOperation::construct);
    if (!is_scalar_composite(target->type()) || plan != nullptr) {
        return builder.scalar(construct_scalar_leaf(*target, value, plan, values, memory));
    }

    if (target != std::addressof(runtime_type)) {
        auto actual_value = ScalarValue<>::from_literal(
            *target, construct_scalar_literal(*target, value, builder, values, memory), memory);
        return builder.scalar(std::move(actual_value));
    }

    return construct_scalar_literal(*target, value, builder, values, memory);
}

literal::TimeSeriesLiteral BrowserTypes::construct_scalar_literal(const ScalarRuntimeType &runtime_type,
                                                                  const BrowserPreparedValue &value,
                                                                  BrowserLiteralBuilder &builder,
                                                                  BrowserValues &values,
                                                                  allocator &memory) const {
    return runtime_type.type().visit(
        [&](const ListScalarType *) -> literal::TimeSeriesLiteral {
            const auto &list = static_cast<const ScalarListRuntimeType &>(runtime_type);
            if (value.category != BrowserPreparedValue::Category::list) {
                throw std::invalid_argument{"browser list value must be an array"};
            }
            const auto &prepared_items = std::get<BrowserPreparedValueItems>(value.payload);
            auto items = std::vector<literal::TimeSeriesLiteral>{};
            items.reserve(prepared_items.size());
            for (const auto &item : prepared_items) {
                items.push_back(construct_literal(list.item_runtime_type(), item, builder, values, memory));
            }
            return builder.sequence(std::move(items));
        },
        [&](const SetScalarType *) -> literal::TimeSeriesLiteral {
            const auto &set = static_cast<const ScalarSetRuntimeType &>(runtime_type);
            if (value.category != BrowserPreparedValue::Category::set) {
                throw std::invalid_argument{"browser set value must be a Set"};
            }
            const auto &prepared_items = std::get<BrowserPreparedValueItems>(value.payload);
            auto items = std::vector<literal::TimeSeriesLiteral>{};
            items.reserve(prepared_items.size());
            for (const auto &item : prepared_items) {
                items.push_back(construct_literal(set.item_runtime_type(), item, builder, values, memory));
            }
            return builder.sequence(std::move(items));
        },
        [&](const DictScalarType *) -> literal::TimeSeriesLiteral {
            const auto &dictionary = static_cast<const ScalarDictRuntimeType &>(runtime_type);
            if (value.category != BrowserPreparedValue::Category::dictionary) {
                throw std::invalid_argument{"browser dictionary value must contain key and value pairs"};
            }
            const auto &prepared_items = std::get<BrowserPreparedValueItems>(value.payload);
            if (prepared_items.size() % 2 != 0) {
                throw std::invalid_argument{"browser dictionary value must contain key and value pairs"};
            }
            auto entries = std::vector<literal::TimeSeriesLiteral>{};
            entries.reserve(prepared_items.size() / 2);
            for (auto index = std::size_t{}; index != prepared_items.size(); index += 2) {
                const auto key = construct_literal(dictionary.key_runtime_type(), prepared_items[index], builder,
                                                   values, memory);
                const auto mapped = construct_literal(dictionary.mapped_runtime_type(), prepared_items[index + 1],
                                                      builder, values, memory);
                entries.push_back(builder.pair(key, mapped));
            }
            return builder.sequence(std::move(entries));
        },
        [&](const TupleScalarType *) -> literal::TimeSeriesLiteral {
            const auto &tuple = static_cast<const ScalarTupleRuntimeType &>(runtime_type);
            if (value.category != BrowserPreparedValue::Category::tuple) {
                throw std::invalid_argument{"browser tuple value does not match its type"};
            }
            const auto &prepared_items = std::get<BrowserPreparedValueItems>(value.payload);
            if (prepared_items.size() != tuple.type().size()) {
                throw std::invalid_argument{"browser tuple value does not match its type"};
            }
            auto items = std::vector<literal::TimeSeriesLiteral>{};
            items.reserve(prepared_items.size());
            for (auto index = std::size_t{}; index != prepared_items.size(); ++index) {
                items.push_back(construct_literal(tuple.item_runtime_type(index), prepared_items[index], builder,
                                                  values, memory));
            }
            return builder.sequence(std::move(items));
        },
        [&]<typename Composite>(const Composite *) -> literal::TimeSeriesLiteral
            requires(std::same_as<Composite, StructScalarType> ||
                     std::same_as<Composite, HierarchicalScalarType>) {
            const auto &descriptor = this->descriptor(value.descriptor_id);
            constexpr auto is_structure = std::same_as<Composite, StructScalarType>;
            const auto expected_category = is_structure ? BrowserPreparedValue::Category::structure
                                                        : BrowserPreparedValue::Category::record;
            if (value.category != expected_category) {
                throw std::invalid_argument{"browser structure value does not match its type"};
            }
            const auto &fields = std::get<BrowserPreparedValueItems>(value.payload);
            if (fields.size() != descriptor.fields.size()) {
                throw std::invalid_argument{"browser structure value does not match its type"};
            }
            auto entries = std::vector<literal::TimeSeriesLiteral>{};
            entries.reserve(fields.size());
            for (auto index = std::size_t{}; index != fields.size(); ++index) {
                if (fields[index].category == BrowserPreparedValue::Category::missing) {
                    if (!descriptor.fields[index].optional) {
                        throw std::invalid_argument{"browser structure is missing a required field"};
                    }
                    continue;
                }
                const auto *field_type = type_cast<ScalarType>(&type(descriptor.fields[index].type_id));
                if (field_type == nullptr) {
                    throw std::logic_error{"browser scalar field descriptor is not a scalar type"};
                }
                const auto &field_runtime_type = source_scalar_runtime(descriptor.fields[index].type_id);
                auto name_value = ScalarValue<util::symbol>{util::symbol{descriptor.fields[index].name}, memory};
                const auto name = builder.scalar(ScalarValue<>{std::move(name_value)});
                const auto field = construct_literal(field_runtime_type, fields[index], builder, values, memory);
                entries.push_back(builder.pair(name, field));
            }
            return builder.sequence(std::move(entries));
        },
        []() -> literal::TimeSeriesLiteral {
            throw std::logic_error{"browser scalar literal has no composite type handler"};
        }).value();
}

literal::TimeSeriesLiteral BrowserTypes::construct_literal(const TimeSeriesRuntimeType &runtime_type,
                                                           const BrowserPreparedValue &value,
                                                           BrowserLiteralBuilder &builder, BrowserValues &values,
                                                           allocator &memory) const {
    if (value.category == BrowserPreparedValue::Category::null_value) {
        return literal::TimeSeriesLiteral(literal::INVALID);
    }

    return runtime_type.type().visit(
        [&](const TimeSeriesValueType *) -> literal::TimeSeriesLiteral {
            const auto &source_runtime = source_scalar_runtime(value.descriptor_id);
            return builder.scalar(construct_scalar(source_runtime, value, values, memory));
        },
        [&]<typename Collection>(const Collection *collection) -> literal::TimeSeriesLiteral
            requires(std::same_as<Collection, TimeSeriesListType> ||
                     std::same_as<Collection, TimeSeriesBundleType>) {
            constexpr auto is_list = std::same_as<Collection, TimeSeriesListType>;
            if constexpr (is_list) {
                if (value.category != BrowserPreparedValue::Category::time_series_list) {
                    throw std::invalid_argument{"browser TSL value must contain indexed changes"};
                }
            } else if (value.category != BrowserPreparedValue::Category::time_series_bundle) {
                throw std::invalid_argument{"browser TSB value must contain field changes"};
            }

            auto entries = std::vector<literal::TimeSeriesLiteral>{};
            const auto &prepared_entries = std::get<BrowserPreparedValueEntries>(value.payload);
            entries.reserve(prepared_entries.size());
            for (const auto &entry : prepared_entries) {
                if (entry.operation != BrowserPreparedValueEntry::Operation::tick ||
                    entry.index >= collection->item_count()) {
                    if constexpr (is_list) {
                        throw std::invalid_argument{"browser TSL entry has an invalid index or operation"};
                    } else {
                        throw std::invalid_argument{"browser TSB entry has an invalid field or operation"};
                    }
                }

                auto key = literal::TimeSeriesLiteral();
                if constexpr (is_list) {
                    auto index_value = ScalarValue<i64>{static_cast<i64>(entry.index), memory};
                    key = builder.scalar(ScalarValue<>{std::move(index_value)});
                } else {
                    auto name_value = ScalarValue<util::symbol>{collection->item_name(entry.index), memory};
                    key = builder.scalar(ScalarValue<>{std::move(name_value)});
                }
                const auto child = construct_literal(runtime_type.item_runtime_type(entry.index), entry.value, builder,
                                                     values, memory);
                entries.push_back(builder.pair(key, child));
            }
            return builder.sequence(std::move(entries));
        },
        [&](const TimeSeriesSetType *) -> literal::TimeSeriesLiteral {
            if (value.category != BrowserPreparedValue::Category::time_series_set) {
                throw std::invalid_argument{"browser TSS value must contain add and remove keys"};
            }
            const auto &set = static_cast<const details::TimeSeriesSetRuntimeType &>(runtime_type);
            auto entries = std::vector<literal::TimeSeriesLiteral>{};
            const auto &prepared_entries = std::get<BrowserPreparedValueEntries>(value.payload);
            entries.reserve(prepared_entries.size());
            for (const auto &entry : prepared_entries) {
                if (entry.operation != BrowserPreparedValueEntry::Operation::add &&
                    entry.operation != BrowserPreparedValueEntry::Operation::remove) {
                    throw std::invalid_argument{"browser TSS entries must add or remove keys"};
                }
                const auto key = construct_literal(set.key_runtime_type(), entry.key, builder, values, memory);
                entries.push_back(entry.operation == BrowserPreparedValueEntry::Operation::remove
                                      ? builder.removed(key)
                                      : key);
            }
            return builder.sequence(std::move(entries));
        },
        [&](const TimeSeriesDictionaryType *) -> literal::TimeSeriesLiteral {
            if (value.category != BrowserPreparedValue::Category::time_series_dictionary) {
                throw std::invalid_argument{"browser TSD value must contain add, update, and remove entries"};
            }
            const auto &dictionary = static_cast<const details::TimeSeriesDictionaryRuntimeType &>(runtime_type);
            auto entries = std::vector<literal::TimeSeriesLiteral>{};
            const auto &prepared_entries = std::get<BrowserPreparedValueEntries>(value.payload);
            entries.reserve(prepared_entries.size());
            for (const auto &entry : prepared_entries) {
                if (entry.operation != BrowserPreparedValueEntry::Operation::add &&
                    entry.operation != BrowserPreparedValueEntry::Operation::tick &&
                    entry.operation != BrowserPreparedValueEntry::Operation::remove) {
                    throw std::invalid_argument{"browser TSD entry has an invalid operation"};
                }
                const auto key = construct_literal(dictionary.key_runtime_type(), entry.key, builder, values, memory);
                const auto item = entry.operation == BrowserPreparedValueEntry::Operation::remove
                                      ? literal::TimeSeriesLiteral(literal::REMOVE)
                                      : construct_literal(dictionary.item_runtime_type(), entry.value, builder,
                                                          values, memory);
                entries.push_back(builder.pair(key, item));
            }
            return builder.sequence(std::move(entries));
        },
        [&](const TimeSeriesReferenceType *) -> literal::TimeSeriesLiteral {
            throw std::invalid_argument{"browser queues do not support reference time series"};
        },
        [&]() -> literal::TimeSeriesLiteral {
            const auto *plan = resolve(runtime_type, BrowserTimeSeriesOperation::construct);
            if (plan == nullptr) {
                throw std::invalid_argument{"browser queue type is missing a construct operation"};
            }
            return plan->construct(runtime_type.type(), value, builder, values, memory);
        }).value();
}

ScalarValue<> BrowserTypes::construct_scalar_leaf(const ScalarRuntimeType &runtime_type,
                                                  const BrowserPreparedValue &value,
                                                  const BrowserScalarOperations *operations,
                                                  BrowserValues &values, allocator &memory) const {
    struct Context {
        const BrowserTypes *types;
        const BrowserPreparedValue *value;
        const BrowserScalarOperations *operations;
        BrowserValues *values;
    } context{this, std::addressof(value), operations, std::addressof(values)};
    const auto construct = [](void *opaque, const ScalarRuntimeType &type, void *destination,
                              allocator &resource) {
        auto &context = *static_cast<Context *>(opaque);
        context.types->construct_scalar_leaf_into(type, *context.value, context.operations, *context.values,
                                                  destination, resource);
    };
    return ScalarValue<>::from_construction(runtime_type, {&context, construct}, memory);
}

void BrowserTypes::construct_scalar_leaf_into(const ScalarRuntimeType &runtime_type,
                                              const BrowserPreparedValue &value,
                                              const BrowserScalarOperations *operations, BrowserValues &values,
                                              void *destination, allocator &memory) const {
    if (operations != nullptr) {
        const auto &descriptor = this->descriptor(value.descriptor_id);
        if (descriptor.codec_id.empty() || descriptor.codec_id != operations->codec_id ||
            descriptor.encoding_version != operations->encoding_version) {
            throw std::invalid_argument{"browser scalar runtime codec does not match its descriptor"};
        }
        auto constructed = operations->construct_value(runtime_type, value, values, memory);
        runtime_type.construct_from_input(destination, constructed, memory);
        return;
    }

    if (value.category == BrowserPreparedValue::Category::handle) {
        const auto source = values.get(std::get<BrowserValueHandle>(value.payload));
        runtime_type.construct_from_input(destination, source, memory);
        return;
    }

    const auto construct_source = [&](auto source) {
        runtime_type.construct_from_input(destination, source, memory);
    };
    const auto category = scalar_category(runtime_type.type());
    if (category == BrowserTypeCategory::boolean && value.category == BrowserPreparedValue::Category::boolean) {
        construct_source(ScalarValue<bool>{std::get<bool>(value.payload)});
        return;
    }
    if (category == BrowserTypeCategory::byte && value.category == BrowserPreparedValue::Category::byte) {
        construct_source(ScalarValue<byte>{static_cast<byte>(std::get<std::int64_t>(value.payload))});
        return;
    }
    if (category == BrowserTypeCategory::integer && value.category == BrowserPreparedValue::Category::integer) {
        construct_source(ScalarValue<int>{static_cast<int>(std::get<std::int64_t>(value.payload))});
        return;
    }
    if (category == BrowserTypeCategory::integer64 && value.category == BrowserPreparedValue::Category::integer64) {
        construct_source(ScalarValue<i64>{std::get<std::int64_t>(value.payload)});
        return;
    }
    if (category == BrowserTypeCategory::float32 && value.category == BrowserPreparedValue::Category::float32) {
        construct_source(ScalarValue<float>{static_cast<float>(std::get<double>(value.payload))});
        return;
    }
    if (category == BrowserTypeCategory::float64 && value.category == BrowserPreparedValue::Category::float64) {
        construct_source(ScalarValue<double>{std::get<double>(value.payload)});
        return;
    }
    if (category == BrowserTypeCategory::time && value.category == BrowserPreparedValue::Category::time) {
        construct_source(ScalarValue<EvaluationTime>{EvaluationTime{
            std::chrono::microseconds{std::get<std::int64_t>(value.payload)}}});
        return;
    }
    if (category == BrowserTypeCategory::duration && value.category == BrowserPreparedValue::Category::duration) {
        construct_source(ScalarValue<std::chrono::microseconds>{
            std::chrono::microseconds{std::get<std::int64_t>(value.payload)}});
        return;
    }
    if (category == BrowserTypeCategory::string && value.category == BrowserPreparedValue::Category::string) {
        const auto source = std::string_view{std::get<std::string>(value.payload)};
        runtime_type.construct_from_value(destination, &source, memory);
        return;
    }
    if (category == BrowserTypeCategory::bytes && value.category == BrowserPreparedValue::Category::bytes) {
        const auto source = std::span<const std::byte>{std::get<std::vector<std::byte>>(value.payload)};
        runtime_type.construct_from_value(destination, &source, memory);
        return;
    }
    if (category == BrowserTypeCategory::symbol && value.category == BrowserPreparedValue::Category::symbol) {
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
    if (operation == BrowserScalarOperation::construct) {
        const auto &source_runtime = source_scalar_runtime(describe(type).id);
        if (std::addressof(source_runtime) != std::addressof(runtime_type)) {
            validate_scalar_queue(source_runtime);
            validate_scalar_browser(source_runtime, operation, visited);
        }
    }
    const auto plan = resolve(runtime_type, operation);
    if (plan != nullptr) {
        const auto &descriptor = describe(type);
        if (descriptor.codec_id.empty() || descriptor.codec_id != plan->codec_id ||
            descriptor.encoding_version != plan->encoding_version) {
            throw std::invalid_argument{"browser provider scalar codec does not match its descriptor"};
        }
        return;
    }
    if (scalar_category(type) == BrowserTypeCategory::opaque && !is_scalar_composite(type)) {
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
