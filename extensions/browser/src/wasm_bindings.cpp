#include <hg/browser/graph_host.hpp>
#include <hg/browser/wasm.hpp>

#include "browser_handles.hpp"
#include <hg/scalar/value.hpp>
#include <hg/time_series/tick_serializer.hpp>
#include <hg/util/scope_exit.hpp>

#include <emscripten/bind.h>
#include <emscripten/val.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>

namespace hg::browser {

namespace {

using emscripten::val;
using BrowserDescriptorCache = std::unordered_map<std::uint32_t, val>;

val handle_value(BrowserValueHandle handle) {
    auto result = val::object();
    result.set("slot", handle.slot);
    return result;
}

class WasmBrowserValues;
val scalar_to_js(Scalar<> value, const WasmBrowserValues &values, bool apply_provider_view = true);

std::string_view type_category_name(BrowserTypeCategory category) {
    switch (category) {
    case BrowserTypeCategory::boolean: return "boolean";
    case BrowserTypeCategory::byte: return "byte";
    case BrowserTypeCategory::integer: return "integer";
    case BrowserTypeCategory::integer64: return "integer64";
    case BrowserTypeCategory::float32: return "float32";
    case BrowserTypeCategory::float64: return "float64";
    case BrowserTypeCategory::time: return "time";
    case BrowserTypeCategory::duration: return "duration";
    case BrowserTypeCategory::string: return "string";
    case BrowserTypeCategory::bytes: return "bytes";
    case BrowserTypeCategory::symbol: return "symbol";
    case BrowserTypeCategory::list: return "list";
    case BrowserTypeCategory::set: return "set";
    case BrowserTypeCategory::dictionary: return "dictionary";
    case BrowserTypeCategory::tuple: return "tuple";
    case BrowserTypeCategory::structure: return "structure";
    case BrowserTypeCategory::record: return "record";
    case BrowserTypeCategory::time_series: return "time_series";
    case BrowserTypeCategory::time_series_bundle: return "time_series_bundle";
    case BrowserTypeCategory::time_series_list: return "time_series_list";
    case BrowserTypeCategory::time_series_set: return "time_series_set";
    case BrowserTypeCategory::time_series_dictionary: return "time_series_dictionary";
    case BrowserTypeCategory::reference: return "reference";
    case BrowserTypeCategory::opaque: return "opaque";
    }
    throw std::logic_error{"browser type category is invalid"};
}

val descriptor_value(BrowserTypes &types, std::uint32_t id, BrowserDescriptorCache &cache,
                    std::unordered_set<std::uint32_t> &active) {
    if (const auto cached = cache.find(id); cached != cache.end()) {
        return cached->second;
    }
    if (!active.insert(id).second) {
        throw std::invalid_argument{"recursive browser type descriptors are unsupported"};
    }
    const auto &descriptor = types.descriptor(id);
    auto result = val::object();
    result.set("id", descriptor.id);
    result.set("category", std::string{type_category_name(descriptor.category)});
    result.set("timeSeries", descriptor.time_series);
    result.set("name", descriptor.name);
    result.set("codecId", descriptor.codec_id);
    result.set("encodingVersion", descriptor.encoding_version);
    if (descriptor.extent) {
        result.set("extent", *descriptor.extent);
    }

    auto children = val::array();
    for (auto index = std::size_t{}; index != descriptor.children.size(); ++index) {
        children.set(index, descriptor_value(types, descriptor.children[index], cache, active));
    }
    result.set("children", std::move(children));

    auto fields = val::array();
    for (auto index = std::size_t{}; index != descriptor.fields.size(); ++index) {
        const auto &field = descriptor.fields[index];
        auto item = val::object();
        item.set("name", field.name);
        item.set("optional", field.optional);
        item.set("type", descriptor_value(types, field.type_id, cache, active));
        fields.set(index, std::move(item));
    }
    result.set("fields", std::move(fields));
    auto key_fields = val::array();
    for (auto index = std::size_t{}; index != descriptor.key_fields.size(); ++index) {
        key_fields.set(index, descriptor.key_fields[index]);
    }
    result.set("keyFields", std::move(key_fields));
    active.erase(id);
    cache.emplace(id, result);
    return result;
}

val descriptor_value(BrowserTypes &types, std::uint32_t id, BrowserDescriptorCache &cache) {
    auto active = std::unordered_set<std::uint32_t>{};
    return descriptor_value(types, id, cache, active);
}

BrowserPreparedValue prepared_value(BrowserTypes &types, BrowserValues &values,
                                    std::vector<BrowserValueHandle> &owned_handles,
                                    std::uint32_t descriptor_id, const val &input) {
    auto prepared_input = input;
    const auto has_typed_value = !prepared_input.isNull() && !prepared_input.isUndefined() &&
        prepared_input.typeOf().as<std::string>() == "object" &&
        val::global("Object")["prototype"]["hasOwnProperty"].call<bool>(
            "call", prepared_input, std::string{"__hgBrowserTypedValue"}) &&
        prepared_input["__hgBrowserTypedValue"].isTrue();
    if (has_typed_value && type_cast<ScalarType>(&types.type(descriptor_id)) != nullptr) {
        const auto actual_id = prepared_input["typeId"].as<std::uint32_t>();
        const auto *expected_scalar = type_cast<ScalarType>(&types.type(descriptor_id));
        const auto *actual_scalar = type_cast<ScalarType>(&types.type(actual_id));
        if (expected_scalar == nullptr || actual_scalar == nullptr || !expected_scalar->accepts(*actual_scalar)) {
            throw std::invalid_argument{"browser typed value is not compatible with its declared type"};
        }
        descriptor_id = actual_id;
        prepared_input = prepared_input["value"];
    }
    const auto &descriptor = types.descriptor(descriptor_id);
    auto result = BrowserPreparedValue{};
    result.descriptor_id = descriptor_id;
    if (prepared_input.isNull() || prepared_input.isUndefined()) {
        if (!descriptor.time_series && descriptor.category != BrowserTypeCategory::time_series &&
            descriptor.category != BrowserTypeCategory::time_series_list &&
            descriptor.category != BrowserTypeCategory::time_series_bundle &&
            descriptor.category != BrowserTypeCategory::time_series_set &&
            descriptor.category != BrowserTypeCategory::time_series_dictionary) {
            throw std::invalid_argument{"null is only valid as a time-series invalidation"};
        }
        result.category = BrowserPreparedValue::Category::null_value;
        return result;
    }

    if (prepared_input.typeOf().as<std::string>() == "object" &&
        val::global("Object")["prototype"]["hasOwnProperty"].call<bool>(
            "call", prepared_input, std::string{"__hgBrowserValueHandle"}) &&
        prepared_input["__hgBrowserValueHandle"].isTrue()) {
        if (descriptor.category == BrowserTypeCategory::bytes || descriptor.category == BrowserTypeCategory::string) {
            result.category = BrowserPreparedValue::Category::handle;
            result.payload = BrowserValueHandle{prepared_input["slot"].as<std::uint32_t>()};
            return result;
        }
        if (type_cast<ScalarType>(&types.type(descriptor_id)) != nullptr) {
            throw std::invalid_argument{"browser value handle requires a bytes or string descriptor"};
        }
    }

    const auto array_length = [&](const val &array) {
        if (!array.isArray()) {
            throw std::invalid_argument{"browser collection value must be an array"};
        }
        return array["length"].as<std::size_t>();
    };
    const auto number = [&](const val &value) {
        if (!value.isNumber()) {
            throw std::invalid_argument{"browser numeric value must be a Number"};
        }
        return value.as<double>();
    };
    const auto operation = [&](const val &entry) {
        const auto value = entry["op"].as<std::string>();
        if (value == "add") return BrowserPreparedValueEntry::Operation::add;
        if (value == "tick") return BrowserPreparedValueEntry::Operation::tick;
        if (value == "remove") return BrowserPreparedValueEntry::Operation::remove;
        throw std::invalid_argument{"browser collection operation must be add, tick, or remove"};
    };
    const auto has_property = [](const val &object, const std::string &name) {
        return val::global("Object")["prototype"]["hasOwnProperty"].call<bool>("call", object,
                                                                                 name);
    };

    switch (descriptor.category) {
    case BrowserTypeCategory::boolean:
        if (!prepared_input.isTrue() && !prepared_input.isFalse()) {
            throw std::invalid_argument{"browser boolean value must be boolean"};
        }
        result.category = BrowserPreparedValue::Category::boolean;
        result.payload = prepared_input.as<bool>();
        break;
    case BrowserTypeCategory::byte:
    case BrowserTypeCategory::integer:
    case BrowserTypeCategory::integer64:
    case BrowserTypeCategory::time:
    case BrowserTypeCategory::duration: {
        if (descriptor.category == BrowserTypeCategory::byte || descriptor.category == BrowserTypeCategory::integer) {
            const auto numeric = number(prepared_input);
            if (std::trunc(numeric) != numeric) {
                throw std::invalid_argument{"browser integer value must be integral"};
            }
            if (descriptor.category == BrowserTypeCategory::byte && (numeric < 0 || numeric > 255)) {
                throw std::out_of_range{"browser byte value is outside its range"};
            }
            if (descriptor.category == BrowserTypeCategory::integer &&
                (numeric < std::numeric_limits<std::int32_t>::min() ||
                 numeric > std::numeric_limits<std::int32_t>::max())) {
                throw std::out_of_range{"browser integer value is outside its range"};
            }
            result.payload = static_cast<std::int64_t>(numeric);
        } else {
            result.payload = prepared_input.as<std::int64_t>();
        }
        result.category = descriptor.category == BrowserTypeCategory::byte ? BrowserPreparedValue::Category::byte
                      : descriptor.category == BrowserTypeCategory::integer ? BrowserPreparedValue::Category::integer
                      : descriptor.category == BrowserTypeCategory::integer64
                            ? BrowserPreparedValue::Category::integer64
                      : descriptor.category == BrowserTypeCategory::time ? BrowserPreparedValue::Category::time
                                                                  : BrowserPreparedValue::Category::duration;
        break;
    }
    case BrowserTypeCategory::float32:
    case BrowserTypeCategory::float64:
        result.payload = number(prepared_input);
        result.category = descriptor.category == BrowserTypeCategory::float32 ? BrowserPreparedValue::Category::float32
                                                                  : BrowserPreparedValue::Category::float64;
        break;
    case BrowserTypeCategory::string:
        result.category = BrowserPreparedValue::Category::string;
        result.payload = prepared_input.as<std::string>();
        break;
    case BrowserTypeCategory::symbol:
        result.category = BrowserPreparedValue::Category::symbol;
        result.payload = prepared_input.as<std::string>();
        break;
    case BrowserTypeCategory::bytes: {
        if (!prepared_input.instanceof(val::global("Uint8Array"))) {
            throw std::invalid_argument{"browser bytes value must be a Uint8Array"};
        }
        const auto length = prepared_input["byteLength"].as<std::size_t>();
        auto writable = BrowserWritableBytes{};
        writable.handle = internal::track_handle(owned_handles, [&] {
            writable = values.reserve_bytes(length);
            return writable.handle;
        });
        val::module_property("HEAPU8").call<void>("set", prepared_input,
                                                    reinterpret_cast<std::uintptr_t>(writable.bytes.data()));
        values.seal_bytes(writable.handle, length);
        result.category = BrowserPreparedValue::Category::handle;
        result.payload = writable.handle;
        break;
    }
    case BrowserTypeCategory::list:
    case BrowserTypeCategory::set:
    case BrowserTypeCategory::tuple: {
        const auto length = array_length(prepared_input);
        result.category = descriptor.category == BrowserTypeCategory::list ? BrowserPreparedValue::Category::list
                      : descriptor.category == BrowserTypeCategory::set ? BrowserPreparedValue::Category::set
                                                                : BrowserPreparedValue::Category::tuple;
        if (descriptor.category == BrowserTypeCategory::tuple && length != descriptor.children.size()) {
            throw std::invalid_argument{"browser tuple value has the wrong number of items"};
        }
        auto &items = result.payload.emplace<BrowserPreparedValueItems>();
        items.reserve(length);
        for (auto index = std::size_t{}; index != length; ++index) {
            const auto child_id = descriptor.category == BrowserTypeCategory::tuple ? descriptor.children[index]
                                                                            : descriptor.children.at(0);
            items.push_back(prepared_value(types, values, owned_handles, child_id, prepared_input[index]));
        }
        break;
    }
    case BrowserTypeCategory::dictionary: {
        const auto length = array_length(prepared_input);
        result.category = BrowserPreparedValue::Category::dictionary;
        auto &items = result.payload.emplace<BrowserPreparedValueItems>();
        items.reserve(length * 2);
        for (auto index = std::size_t{}; index != length; ++index) {
            const auto pair = prepared_input[index];
            if (!pair.isArray() || pair["length"].as<std::size_t>() != 2) {
                throw std::invalid_argument{"browser dictionary value must contain key and value pairs"};
            }
            items.push_back(prepared_value(types, values, owned_handles, descriptor.children.at(0), pair[0]));
            items.push_back(prepared_value(types, values, owned_handles, descriptor.children.at(1), pair[1]));
        }
        break;
    }
    case BrowserTypeCategory::structure:
    case BrowserTypeCategory::record: {
        if (prepared_input.isNull() || prepared_input.typeOf().as<std::string>() != "object" ||
            prepared_input.isArray()) {
            throw std::invalid_argument{"browser structure value must be an object"};
        }
        result.category = descriptor.category == BrowserTypeCategory::structure
                              ? BrowserPreparedValue::Category::structure
                              : BrowserPreparedValue::Category::record;
        auto &fields = result.payload.emplace<BrowserPreparedValueItems>();
        fields.reserve(descriptor.fields.size());
        const auto object_keys = val::global("Object").call<val>("keys", prepared_input);
        const auto supplied = array_length(object_keys);
        for (auto key_index = std::size_t{}; key_index != supplied; ++key_index) {
            const auto name = object_keys[key_index].as<std::string>();
            if (std::ranges::find(descriptor.fields, name, &BrowserTypeField::name) == descriptor.fields.end()) {
                throw std::invalid_argument{"browser structure has an unknown field"};
            }
        }
        for (const auto &field : descriptor.fields) {
            const auto has_field = has_property(prepared_input, field.name);
            if (!has_field) {
                if (!field.optional) {
                    throw std::invalid_argument{"browser structure is missing a required field"};
                }
                auto missing = BrowserPreparedValue{};
                missing.category = BrowserPreparedValue::Category::missing;
                missing.descriptor_id = field.type_id;
                fields.push_back(std::move(missing));
            } else {
                fields.push_back(prepared_value(types, values, owned_handles, field.type_id,
                                                prepared_input[field.name]));
            }
        }
        break;
    }
    case BrowserTypeCategory::time_series: {
        if (descriptor.children.empty()) throw std::logic_error{"browser time-series descriptor has no value type"};
        return prepared_value(types, values, owned_handles, descriptor.children.front(), prepared_input);
    }
    case BrowserTypeCategory::time_series_list:
    case BrowserTypeCategory::time_series_bundle: {
        result.category = descriptor.category == BrowserTypeCategory::time_series_list
                          ? BrowserPreparedValue::Category::time_series_list
                          : BrowserPreparedValue::Category::time_series_bundle;
        auto &entries = result.payload.emplace<BrowserPreparedValueEntries>();
        if (descriptor.category == BrowserTypeCategory::time_series_list) {
            const auto length = array_length(prepared_input);
            entries.reserve(length);
            for (auto index = std::size_t{}; index != length; ++index) {
                const auto entry = prepared_input[index];
                const auto item_id = entry["index"].as<std::uint32_t>();
                entries.push_back({.operation = BrowserPreparedValueEntry::Operation::tick,
                                   .index = item_id,
                                   .value = prepared_value(types, values, owned_handles,
                                                           descriptor.children.at(0), entry["value"])});
            }
        } else {
            if (prepared_input.isNull() || prepared_input.typeOf().as<std::string>() != "object" ||
                prepared_input.isArray()) {
                throw std::invalid_argument{"browser TSB value must be an object"};
            }
            for (auto index = std::size_t{}; index != descriptor.fields.size(); ++index) {
                const auto &field = descriptor.fields[index];
                const auto has_field = has_property(prepared_input, field.name);
                if (has_field) {
                    entries.push_back({BrowserPreparedValueEntry::Operation::tick,
                                       static_cast<std::uint32_t>(index), {},
                                       prepared_value(types, values, owned_handles, field.type_id,
                                                      prepared_input[field.name])});
                }
            }
        }
        break;
    }
    case BrowserTypeCategory::time_series_set:
    case BrowserTypeCategory::time_series_dictionary: {
        const auto length = array_length(prepared_input);
        result.category = descriptor.category == BrowserTypeCategory::time_series_set
                          ? BrowserPreparedValue::Category::time_series_set
                          : BrowserPreparedValue::Category::time_series_dictionary;
        auto &entries = result.payload.emplace<BrowserPreparedValueEntries>();
        entries.reserve(length);
        for (auto index = std::size_t{}; index != length; ++index) {
            const auto entry = prepared_input[index];
            const auto entry_operation = operation(entry);
            auto prepared = BrowserPreparedValueEntry{};
            prepared.operation = entry_operation;
            prepared.key = prepared_value(types, values, owned_handles, descriptor.children.at(0),
                                          entry["key"]);
            if (descriptor.category == BrowserTypeCategory::time_series_dictionary &&
                entry_operation != BrowserPreparedValueEntry::Operation::remove) {
                prepared.value = prepared_value(types, values, owned_handles, descriptor.children.at(1),
                                                entry["value"]);
            }
            entries.push_back(std::move(prepared));
        }
        break;
    }
    case BrowserTypeCategory::reference:
    case BrowserTypeCategory::opaque:
        throw std::invalid_argument{"browser type has no built-in JavaScript write codec"};
    }
    return result;
}

std::string direction_name(PortDirection direction) {
    return direction == PortDirection::queue ? "queue" : "sink";
}

std::string mode_name(QueueMode mode) {
    switch (mode) {
    case QueueMode::standard: return "standard";
    case QueueMode::elide: return "elide";
    case QueueMode::batch: return "batch";
    }
    throw std::logic_error{"browser queue mode is invalid"};
}

class WasmBrowserValues {
  public:
    WasmBrowserValues(std::shared_ptr<BrowserValues> values, BrowserTypes &types,
                      std::shared_ptr<BrowserDescriptorCache> descriptors)
        : values_{std::move(values)}, types_{&types}, descriptors_{std::move(descriptors)} {
        if (values_ == nullptr || descriptors_ == nullptr) {
            throw std::invalid_argument{"browser values binding requires a value table"};
        }
    }

    val reserve_bytes(std::size_t capacity) {
        const auto writable = values_->reserve_bytes(capacity);
        auto result = handle_value(writable.handle);
        result.set("pointer", reinterpret_cast<std::uintptr_t>(writable.bytes.data()));
        result.set("capacity", writable.bytes.size());
        return result;
    }

    val reserve_string(std::size_t capacity) {
        const auto writable = values_->reserve_string(capacity);
        auto result = handle_value(writable.handle);
        result.set("pointer", reinterpret_cast<std::uintptr_t>(writable.bytes.data()));
        result.set("capacity", writable.bytes.size());
        return result;
    }

    val seal_bytes(std::uint32_t slot, std::size_t length) {
        return handle_value(values_->seal_bytes(BrowserValueHandle{slot}, length));
    }

    val seal_string(std::uint32_t slot, std::size_t length) {
        return handle_value(values_->seal_string(BrowserValueHandle{slot}, length));
    }

    val read(std::uint32_t slot) const {
        const auto value = values_->get(BrowserValueHandle{slot});
        return scalar_to_js(value, *this);
    }

    val read_borrowed(std::uint32_t slot) const {
        const auto value = values_->get(BrowserValueHandle{slot});
        if (&value.type() == &bytes_type()) {
            const auto bytes = scalar_cast<hg::bytes>(value).value();
            return val{emscripten::typed_memory_view(
                bytes.size(), reinterpret_cast<const std::uint8_t *>(bytes.data()))};
        }
        return scalar_to_js(value, *this, false);
    }

    bool release(std::uint32_t slot) noexcept {
        return values_->release(BrowserValueHandle{slot});
    }

    std::shared_ptr<BrowserValues> native() const noexcept { return values_; }
    BrowserTypes &types() const noexcept { return *types_; }
    val descriptor(std::uint32_t id) const { return descriptor_value(*types_, id, *descriptors_); }

  private:
    std::shared_ptr<BrowserValues> values_;
    BrowserTypes *types_;
    std::shared_ptr<BrowserDescriptorCache> descriptors_;
};

class BrowserValueMaterializer {
  public:
    BrowserValueMaterializer(const WasmBrowserValues &values, std::vector<BrowserValueHandle> &handles,
                             std::shared_ptr<const void> borrow_owner, bool preserve_composite_type)
        : values_{values}, handles_{handles}, borrow_owner_{std::move(borrow_owner)},
          preserve_composite_type_{preserve_composite_type} {}

    val materialize(const BrowserPreparedValue &value) const {
        switch (value.category) {
        case BrowserPreparedValue::Category::null_value: return val::null();
        case BrowserPreparedValue::Category::missing:
            throw std::logic_error{"missing browser prepared value cannot be materialized"};
        case BrowserPreparedValue::Category::boolean: return val{std::get<bool>(value.payload)};
        case BrowserPreparedValue::Category::byte:
            return val{static_cast<std::uint8_t>(std::get<std::int64_t>(value.payload))};
        case BrowserPreparedValue::Category::integer:
            return val{static_cast<std::int32_t>(std::get<std::int64_t>(value.payload))};
        case BrowserPreparedValue::Category::integer64:
        case BrowserPreparedValue::Category::time:
        case BrowserPreparedValue::Category::duration: return val{std::get<std::int64_t>(value.payload)};
        case BrowserPreparedValue::Category::float32:
            return val{static_cast<float>(std::get<double>(value.payload))};
        case BrowserPreparedValue::Category::float64: return val{std::get<double>(value.payload)};
        case BrowserPreparedValue::Category::string:
        case BrowserPreparedValue::Category::symbol: return val{std::get<std::string>(value.payload)};
        case BrowserPreparedValue::Category::bytes:
            return byte_array(std::get<std::vector<std::byte>>(value.payload));
        case BrowserPreparedValue::Category::handle: return materialize_handle(value);
        case BrowserPreparedValue::Category::list:
        case BrowserPreparedValue::Category::tuple: {
            const auto &items = std::get<BrowserPreparedValueItems>(value.payload);
            auto result = val::array();
            for (auto index = std::size_t{}; index != items.size(); ++index) {
                result.set(index, materialize(items[index]));
            }
            return result;
        }
        case BrowserPreparedValue::Category::set: {
            const auto &items = std::get<BrowserPreparedValueItems>(value.payload);
            auto result = val::global("Set").new_();
            for (const auto &item : items) result.call<val>("add", materialize(item));
            return result;
        }
        case BrowserPreparedValue::Category::dictionary: {
            const auto &items = std::get<BrowserPreparedValueItems>(value.payload);
            if (items.size() % 2 != 0) {
                throw std::logic_error{"browser prepared dictionary has an incomplete entry"};
            }
            auto result = val::global("Map").new_();
            for (auto index = std::size_t{}; index < items.size(); index += 2) {
                result.call<val>("set", materialize(items[index]), materialize(items[index + 1]));
            }
            return result;
        }
        case BrowserPreparedValue::Category::structure:
        case BrowserPreparedValue::Category::record: {
            const auto &descriptor = values_.types().descriptor(value.descriptor_id);
            const auto &fields = std::get<BrowserPreparedValueItems>(value.payload);
            if (descriptor.fields.size() != fields.size()) {
                throw std::logic_error{"browser prepared record fields do not match its descriptor"};
            }
            auto result = val::global("Object").call<val>("create", val::null());
            for (auto index = std::size_t{}; index != fields.size(); ++index) {
                if (fields[index].category == BrowserPreparedValue::Category::missing) {
                    continue;
                }
                result.set(descriptor.fields[index].name, materialize(fields[index]));
            }
            if (!preserve_composite_type_ || value.category == BrowserPreparedValue::Category::structure) return result;
            auto typed = val::object();
            typed.set("__hgBrowserTypedValue", true);
            typed.set("type", values_.descriptor(value.descriptor_id));
            typed.set("value", std::move(result));
            return typed;
        }
        case BrowserPreparedValue::Category::time_series_list: {
            const auto &entries = std::get<BrowserPreparedValueEntries>(value.payload);
            auto result = val::global("Map").new_();
            for (const auto &entry : entries) result.call<val>("set", entry.index, materialize(entry.value));
            return result;
        }
        case BrowserPreparedValue::Category::time_series_bundle: {
            const auto &descriptor = values_.types().descriptor(value.descriptor_id);
            const auto &entries = std::get<BrowserPreparedValueEntries>(value.payload);
            auto result = val::global("Object").call<val>("create", val::null());
            for (const auto &entry : entries) {
                if (entry.index >= descriptor.fields.size()) {
                    throw std::logic_error{"browser TSB index is out of range"};
                }
                result.set(descriptor.fields[entry.index].name, materialize(entry.value));
            }
            return result;
        }
        case BrowserPreparedValue::Category::time_series_set: {
            const auto &entries = std::get<BrowserPreparedValueEntries>(value.payload);
            auto add = val::array();
            auto remove = val::array();
            auto add_index = std::size_t{};
            auto remove_index = std::size_t{};
            for (const auto &entry : entries) {
                if (entry.operation == BrowserPreparedValueEntry::Operation::add) {
                    add.set(add_index++, materialize(entry.key));
                } else {
                    remove.set(remove_index++, materialize(entry.key));
                }
            }
            auto result = val::object();
            result.set("add", std::move(add));
            result.set("remove", std::move(remove));
            return result;
        }
        case BrowserPreparedValue::Category::time_series_dictionary: {
            const auto &entries = std::get<BrowserPreparedValueEntries>(value.payload);
            auto add = val::global("Map").new_();
            auto update = val::global("Map").new_();
            auto remove = val::array();
            auto remove_index = std::size_t{};
            for (const auto &entry : entries) {
                const auto key = materialize(entry.key);
                if (entry.operation == BrowserPreparedValueEntry::Operation::remove) {
                    remove.set(remove_index++, key);
                    continue;
                }
                auto &destination = entry.operation == BrowserPreparedValueEntry::Operation::add ? add : update;
                destination.call<val>("set", key, materialize(entry.value));
            }
            auto result = val::object();
            result.set("add", std::move(add));
            result.set("update", std::move(update));
            result.set("remove", std::move(remove));
            return result;
        }
        }
        throw std::logic_error{"browser prepared value category is invalid"};
    }

  private:
    val byte_array(std::span<const std::byte> bytes) const {
        auto result = val::global("Uint8Array").new_(bytes.size());
        result.call<void>("set", emscripten::typed_memory_view(
                                     bytes.size(), reinterpret_cast<const std::uint8_t *>(bytes.data())));
        return result;
    }

    val materialize_handle(const BrowserPreparedValue &value) const {
        const auto handle = std::get<BrowserValueHandle>(value.payload);
        const auto scalar = values_.native()->get(handle);
        auto materialized = val{};
        if (&scalar.type() == &bytes_type()) {
            materialized = borrow_owner_ != nullptr ? values_.read_borrowed(handle.slot)
                                                    : byte_array(scalar_cast<hg::bytes>(scalar).value());
        } else {
            const auto representation = values_.types().view_scalar(scalar, *values_.native(), handles_, borrow_owner_,
                                                                    false);
            materialized = BrowserValueMaterializer{values_, handles_, borrow_owner_, false}.materialize(
                representation);
        }
        const auto &descriptor = values_.types().descriptor(value.descriptor_id);
        if (!preserve_composite_type_ || descriptor.category != BrowserTypeCategory::bytes ||
            descriptor.codec_id.empty()) {
            return materialized;
        }
        auto typed = val::object();
        typed.set("__hgBrowserTypedValue", true);
        typed.set("type", values_.descriptor(value.descriptor_id));
        typed.set("value", std::move(materialized));
        return typed;
    }

    const WasmBrowserValues &values_;
    std::vector<BrowserValueHandle> &handles_;
    std::shared_ptr<const void> borrow_owner_;
    bool preserve_composite_type_;
};

val scalar_to_js(Scalar<> value, const WasmBrowserValues &values, bool apply_provider_view) {
    auto handles = std::vector<BrowserValueHandle>{};
    auto release_handles = util::scope_exit{[&]() noexcept {
        for (const auto handle : handles) static_cast<void>(values.native()->release(handle));
    }};
    const auto prepared = values.types().view_scalar(value, *values.native(), handles, {}, apply_provider_view);
    return BrowserValueMaterializer{values, handles, {}, false}.materialize(prepared);
}

class WasmFrame {
  public:
    WasmFrame(std::shared_ptr<CycleOutputs> cycle_outputs, std::size_t index)
        : cycle_outputs_{std::move(cycle_outputs)}, index_{index} {
        if (cycle_outputs_ == nullptr || index_ >= cycle_outputs_->frames().size()) {
            throw std::out_of_range{"browser frame index is out of range"};
        }
    }

    std::uint32_t target() const { return frame().target(); }
    std::size_t size() const { return frame().size(); }

    val read(const std::shared_ptr<WasmBrowserValues> &values) const {
        if (values == nullptr) {
            throw std::invalid_argument{"browser frame read requires a value table"};
        }
        auto result = val::object();
        auto decoded = frame().read(values->native(), cycle_outputs_);
        if (!decoded) {
            result.set("valid", false);
            result.set("value", val::null());
            result.set("type", values->descriptor(frame().type_id()));
            return result;
        }
        auto release_on_failure = util::scope_exit{[&]() noexcept {
            for (const auto handle : decoded->handles) static_cast<void>(values->native()->release(handle));
        }};
        result.set("valid", true);
        result.set("type", values->descriptor(frame().type_id()));
        result.set("value", BrowserValueMaterializer{*values, decoded->handles, cycle_outputs_, true}
                                   .materialize(decoded->value));
        auto handle_values = val::array();
        for (auto index = std::size_t{}; index != decoded->handles.size(); ++index) {
            handle_values.set(index, handle_value(decoded->handles[index]));
        }
        result.set("handles", std::move(handle_values));
        release_on_failure.release();
        return result;
    }

    std::int64_t evaluation_time() const noexcept {
        return cycle_outputs_->evaluation_time().time_since_epoch().count();
    }

  private:
    const CycleOutputs::Frame &frame() const { return cycle_outputs_->frames()[index_]; }

    std::shared_ptr<CycleOutputs> cycle_outputs_;
    std::size_t index_;
};

class WasmCycleOutputs {
  public:
    explicit WasmCycleOutputs(std::shared_ptr<CycleOutputs> cycle_outputs) : cycle_outputs_{std::move(cycle_outputs)} {
        if (cycle_outputs_ == nullptr) {
            throw std::invalid_argument{"browser CycleOutputs binding requires a CycleOutputs"};
        }
    }

    std::size_t frame_count() const noexcept { return cycle_outputs_->frames().size(); }
    std::shared_ptr<WasmFrame> frame(std::size_t index) { return std::make_shared<WasmFrame>(cycle_outputs_, index); }
    std::int64_t evaluation_time() const noexcept {
        return cycle_outputs_->evaluation_time().time_since_epoch().count();
    }

  private:
    std::shared_ptr<CycleOutputs> cycle_outputs_;
};

class WasmGraphHost {
  public:
    explicit WasmGraphHost(std::string_view name)
        : host_{make_graph_host(name)}, values_{host_->values()},
          descriptors_{std::make_shared<BrowserDescriptorCache>()} {
        for (const auto &port : host_->ports()) {
            if (port.direction == PortDirection::queue) {
                queue_descriptor_ids_.emplace(port.id, port.type_id);
            }
        }
    }

    val ports() {
        auto result = val::array();
        const auto descriptions = host_->ports();
        for (auto index = std::size_t{}; index != descriptions.size(); ++index) {
            const auto &port = descriptions[index];
            auto item = val::object();
            item.set("adaptor", port.adaptor_key);
            item.set("id", port.id);
            item.set("slot", port.slot);
            item.set("name", port.name);
            item.set("direction", direction_name(port.direction));
            item.set("mode", mode_name(port.mode));
            item.set("type", descriptor_value(host_->types(), port.type_id, *descriptors_));
            result.set(index, std::move(item));
        }
        return result;
    }

    val adaptors() {
        auto result = val::array();
        const auto descriptions = host_->adaptors();
        for (auto index = std::size_t{}; index != descriptions.size(); ++index) {
            const auto &adaptor = descriptions[index];
            auto item = val::object();
            item.set("key", adaptor.key);
            item.set("contract", adaptor.contract);
            item.set("role", adaptor.role);
            if (adaptor.config) {
                auto values = WasmBrowserValues{values_, host_->types(), descriptors_};
                const auto handle = values_->retain(*adaptor.config);
                auto release = util::scope_exit{[&]() noexcept {
                    static_cast<void>(values_->release(handle));
                }};
                auto config = val::object();
                config.set("type", descriptor_value(host_->types(),
                                                     host_->types().describe(adaptor.config->type()).id,
                                                     *descriptors_));
                config.set("value", values.read(handle.slot));
                item.set("config", std::move(config));
            } else {
                item.set("config", val::null());
            }
            auto arguments = val::array();
            for (auto argument_index = std::size_t{}; argument_index != adaptor.arguments.size(); ++argument_index) {
                const auto &argument = adaptor.arguments[argument_index];
                auto values = WasmBrowserValues{values_, host_->types(), descriptors_};
                const auto handle = values_->retain(argument.value);
                auto release = util::scope_exit{[&]() noexcept {
                    static_cast<void>(values_->release(handle));
                }};
                auto value = val::object();
                value.set("name", argument.name);
                value.set("type", descriptor_value(host_->types(),
                                                     host_->types().describe(argument.value.type()).id,
                                                     *descriptors_));
                value.set("value", values.read(handle.slot));
                arguments.set(argument_index, std::move(value));
            }
            item.set("arguments", std::move(arguments));
            result.set(index, std::move(item));
        }
        return result;
    }

    std::shared_ptr<WasmBrowserValues> values() const {
        return std::make_shared<WasmBrowserValues>(values_, host_->types(), descriptors_);
    }
    bool queue_is_open(std::uint32_t port_id) const noexcept { return host_->queue_is_open(port_id); }

    val start(std::int64_t time) {
        try {
            host_->start(EvaluationTime{std::chrono::microseconds{time}});
            return val::null();
        } catch (const std::exception &error) {
            return val{error.what()};
        }
    }

    void set_wakeup(val callback) {
        if (callback.isNull() || callback.isUndefined()) {
            host_->set_wakeup_callback({});
            return;
        }
        if (callback.typeOf().as<std::string>() != "function") {
            throw std::invalid_argument{"browser graph wakeup callback must be a function"};
        }
        host_->set_wakeup_callback([callback = std::move(callback)]() mutable { callback(); });
    }

    bool write_skip(std::uint32_t port_id) {
        if (!host_->queue_is_open(port_id)) return false;
        return host_->write(port_id, literal::TimeSeriesLiteral(literal::SKIP));
    }

    bool write_invalidation(std::uint32_t port_id) {
        if (!host_->queue_is_open(port_id)) return false;
        return host_->write(port_id, literal::TimeSeriesLiteral(literal::INVALID));
    }

    bool write_js(std::uint32_t port_id, val input) {
        if (!host_->queue_is_open(port_id)) return false;
        const auto port = queue_descriptor_ids_.find(port_id);
        if (port == queue_descriptor_ids_.end()) {
            throw std::out_of_range{"browser queue port ID was not declared"};
        }
        auto owned_handles = std::vector<BrowserValueHandle>{};
        auto release_handles = util::scope_exit{[&]() noexcept {
            for (const auto handle : owned_handles) static_cast<void>(values_->release(handle));
        }};
        const auto prepared = prepared_value(host_->types(), *values_, owned_handles, port->second, input);
        return host_->write(port_id, prepared);
    }

    val write_js_result(std::uint32_t port_id, val input) {
        auto result = val::object();
        try {
            result.set("written", write_js(port_id, std::move(input)));
            result.set("error", val::null());
        } catch (const std::exception &error) {
            result.set("written", false);
            result.set("error", error.what());
        } catch (...) {
            result.set("written", false);
            result.set("error", "unknown browser queue write failure");
        }
        return result;
    }

    void stop() noexcept { host_->stop(); }
    void dispose() noexcept { host_->dispose(); }
    bool running() const noexcept { return host_->running(); }

    val evaluate(std::int64_t now, std::size_t cycle_budget) {
        auto outputs = std::vector<std::shared_ptr<CycleOutputs>>{};
        auto result = val::object();
        auto cycles = std::size_t{};
        auto paused = false;
        auto next_deadline = std::optional<std::int64_t>{};
        auto error = std::optional<std::string>{};
        try {
            auto evaluation = host_->evaluate(EvaluationTime{std::chrono::microseconds{now}}, cycle_budget);
            outputs = std::move(evaluation.outputs);
            cycles = evaluation.cycles;
            paused = evaluation.output_pressure;
            if (evaluation.next_deadline) {
                next_deadline = evaluation.next_deadline->time_since_epoch().count();
            }
        } catch (const std::exception &exception) {
            outputs = host_->drain_outputs();
            error = exception.what();
        }

        auto cycle_output_values = val::array();
        for (auto index = std::size_t{}; index != outputs.size(); ++index) {
            cycle_output_values.set(index, std::make_shared<WasmCycleOutputs>(std::move(outputs[index])));
        }
        result.set("outputs", std::move(cycle_output_values));
        result.set("cycles", cycles);
        result.set("outputPressure", paused);
        result.set("nextDeadline", next_deadline ? val{*next_deadline} : val::null());
        result.set("error", error ? val{*error} : val::null());
        return result;
    }

  private:
    std::unique_ptr<GraphHost> host_;
    std::shared_ptr<BrowserValues> values_;
    std::shared_ptr<BrowserDescriptorCache> descriptors_;
    std::unordered_map<std::uint32_t, std::uint32_t> queue_descriptor_ids_;
};

std::shared_ptr<WasmGraphHost> create_graph(std::string name) {
    return std::make_shared<WasmGraphHost>(name);
}

val graph_names() {
    auto result = val::array();
    const auto names = graph_factory_names();
    for (auto index = std::size_t{}; index != names.size(); ++index) {
        result.set(index, names[index]);
    }
    return result;
}

} // namespace
} // namespace hg::browser

EMSCRIPTEN_BINDINGS(hg_browser_wasm) {
    using namespace hg::browser;
    using namespace emscripten;

    class_<WasmBrowserValues>("BrowserValues")
        .smart_ptr<std::shared_ptr<WasmBrowserValues>>("BrowserValuesPtr")
        .function("reserveBytes", &WasmBrowserValues::reserve_bytes)
        .function("reserveString", &WasmBrowserValues::reserve_string)
        .function("sealBytes", &WasmBrowserValues::seal_bytes)
        .function("sealString", &WasmBrowserValues::seal_string)
        .function("read", &WasmBrowserValues::read)
        .function("readBorrowed", &WasmBrowserValues::read_borrowed)
        .function("release", &WasmBrowserValues::release);
    class_<WasmFrame>("Frame")
        .smart_ptr<std::shared_ptr<WasmFrame>>("FramePtr")
        .function("target", &WasmFrame::target)
        .function("size", &WasmFrame::size)
        .function("evaluationTime", &WasmFrame::evaluation_time)
        .function("read", &WasmFrame::read);
    class_<WasmCycleOutputs>("CycleOutputs")
        .smart_ptr<std::shared_ptr<WasmCycleOutputs>>("CycleOutputsPtr")
        .function("frameCount", &WasmCycleOutputs::frame_count)
        .function("frame", &WasmCycleOutputs::frame)
        .function("evaluationTime", &WasmCycleOutputs::evaluation_time);
    class_<WasmGraphHost>("NativeGraphHost")
        .smart_ptr<std::shared_ptr<WasmGraphHost>>("NativeGraphHostPtr")
        .function("ports", &WasmGraphHost::ports)
        .function("adaptors", &WasmGraphHost::adaptors)
        .function("values", &WasmGraphHost::values)
        .function("queueIsOpen", &WasmGraphHost::queue_is_open)
        .function("start", &WasmGraphHost::start)
        .function("setWakeup", &WasmGraphHost::set_wakeup)
        .function("writeSkip", &WasmGraphHost::write_skip)
        .function("writeInvalidation", &WasmGraphHost::write_invalidation)
        .function("writeJs", &WasmGraphHost::write_js)
        .function("writeJsResult", &WasmGraphHost::write_js_result)
        .function("evaluate", &WasmGraphHost::evaluate)
        .function("stop", &WasmGraphHost::stop)
        .function("dispose", &WasmGraphHost::dispose)
        .function("running", &WasmGraphHost::running);
    function("createGraph", &create_graph);
    function("graphNames", &graph_names);
}
