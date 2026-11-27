#include <hg/frame/frame.hpp>
#include <hg/graph.hpp>
#include <hg/library/operators.hpp>
#include <hg/scalar/bundle/scalar.hpp>
#include <hg/scalar/bundle/value.hpp>
#include <hg/scalar/list/scalar.hpp>
#include <hg/scalar/opaque.hpp>
#include <hg/scalar/tuple/scalar_type.hpp>
#include <hg/scalar/tuple/runtime_type.hpp>
#include <hg/time_series/ts/ts_input.hpp>
#include <hg/time_series/tsb/tsb_output.hpp>
#include <hg/time_series/tsd/tsd_input.hpp>
#include <hg/time_series/tsd/tsd_output.hpp>
#include <hg/type/time_series_dict_type.hpp>
#include <hg/type/time_series_bundle_type.hpp>
#include <hg/type/time_series_value_type.hpp>
#include <hg/scalar/tuple/scalar.hpp>
#include <hg/type/schema_metadata_values.hpp>
#include <hg/type/scalar_variable.hpp>

#include "expression_evaluation.hpp"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <memory_resource>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace hg::frame::details {
namespace {

using namespace hg::literals;

template <template <typename, auto...> typename Field>
using DICTIONARY_ROW = BundleSchemaVariableDeclaration<"FRAME_CONVERT_DICTIONARY_ROW", Field>;
template <template <typename, auto...> typename Field>
using FRAME_RESULT = SchemaVariableDeclaration<"FRAME_CONVERT_RESULT">;
template <template <typename, auto...> typename Field>
using FRAME_SOURCE_SCHEMA = SchemaVariableDeclaration<"FRAME_CONVERT_FRAME_SOURCE">;
template <template <typename, auto...> typename Field>
using DICTIONARY_PAYLOAD_SCHEMA = BundleSchemaVariableDeclaration<"FRAME_CONVERT_DICTIONARY_PAYLOAD", Field>;
using FRAME_CONVERT_KEY_NAMES = ScalarVariable<"FRAME_CONVERT_KEY_NAMES", string, List<string>>;

struct DictionaryFrameLayout {
    const Schema *schema{};
    std::vector<std::size_t> key_columns;
    std::vector<std::size_t> payload_columns;
    bool tuple_key{};
};

struct FrameDictionaryLayout {
    const Schema *payload_schema{};
    std::vector<std::size_t> payload_columns;
};

bool is_frame_cell(const Type &type) {
    try {
        static_cast<void>(visit_cell_type(type, []<typename Cell>(std::type_identity<Cell>) {}));
        return true;
    } catch (const std::invalid_argument &) {
        return false;
    }
}

const TimeSeriesType *requested_conversion_type(const WiringArguments &arguments) {
    const auto *mapping = arguments.type_map().find(::hg::details::type_parameter<operators::CONVERT_RESULT>());
    const auto *type = mapping == nullptr ? nullptr : std::get_if<const Type *>(mapping);
    return type == nullptr || *type == nullptr ? nullptr : type_cast<TimeSeriesType>(*type);
}

const FrameSeriesType *requested_frame_type(const WiringArguments &arguments) {
    const auto *requested = requested_conversion_type(arguments);
    return requested == nullptr ? nullptr : dynamic_cast<const FrameSeriesType *>(requested);
}

const Schema *requested_frame_schema(const WiringArguments &arguments) {
    const auto *requested = requested_frame_type(arguments);
    if (requested == nullptr)
        return nullptr;

    try {
        const auto &resolved = requested->resolve(arguments.type_map());
        const auto *frame = dynamic_cast<const FrameSeriesType *>(std::addressof(resolved));
        const auto *schema = frame == nullptr ? nullptr : dynamic_cast<const Schema *>(
                                                              std::addressof(frame->schema_type()));
        return schema != nullptr && schema->is_resolved() ? schema : nullptr;
    } catch (const TypeResolutionError &error) {
        if (error.code() == TypeResolutionErrorCode::unmapped_variable)
            return nullptr;
        throw;
    }
}

const Schema &dictionary_bundle_schema(const WiringPoint &source) {
    const auto *dictionary = type_cast<TimeSeriesDictionaryType>(std::addressof(source.type().dereferenced_type()));
    if (dictionary == nullptr)
        throw WiringError{"frame conversion requires a TSD input"};
    const auto *item = type_cast<TimeSeriesValueType>(std::addressof(dictionary->value_type().dereferenced_type()));
    if (item == nullptr)
        throw WiringError{"frame conversion requires TSD items of type TS<Bundle>"};
    const auto *bundle = type_cast<HierarchicalScalarType>(std::addressof(item->value_type()));
    if (bundle == nullptr)
        throw WiringError{"frame conversion requires TSD items of type TS<Bundle>"};
    const auto *schema = dynamic_cast<const Schema *>(std::addressof(bundle->schema_type()));
    if (schema == nullptr || !schema->is_resolved())
        throw WiringError{"frame conversion requires a resolved Bundle schema"};
    return *schema;
}

const Schema &dictionary_tsb_schema(const WiringPoint &source) {
    const auto *dictionary = type_cast<TimeSeriesDictionaryType>(std::addressof(source.type().dereferenced_type()));
    if (dictionary == nullptr)
        throw WiringError{"frame conversion requires a TSD input"};
    const auto *bundle = type_cast<TimeSeriesBundleType>(std::addressof(dictionary->value_type().dereferenced_type()));
    if (bundle == nullptr)
        throw WiringError{"frame conversion requires TSD items of type TSB"};
    const auto *schema = dynamic_cast<const Schema *>(std::addressof(bundle->schema_type()));
    if (schema == nullptr || !schema->is_resolved())
        throw WiringError{"frame conversion requires a resolved TSB schema"};
    return *schema;
}

const TimeSeriesDictionaryType *requested_dictionary_type(const WiringArguments &arguments) {
    const auto *requested = requested_conversion_type(arguments);
    return requested == nullptr ? nullptr : type_cast<TimeSeriesDictionaryType>(requested);
}

const TimeSeriesDictionaryType *requested_dictionary_type(const WiringArguments &arguments,
                                                          bool payload_is_time_series) {
    const auto *dictionary = requested_dictionary_type(arguments);
    if (dictionary == nullptr)
        return nullptr;
    const auto &item = dictionary->value_type().dereferenced_type();
    if (payload_is_time_series)
        return type_cast<TimeSeriesBundleType>(std::addressof(item)) == nullptr ? nullptr : dictionary;

    const auto *value = type_cast<TimeSeriesValueType>(std::addressof(item));
    return value != nullptr && type_cast<HierarchicalScalarType>(std::addressof(value->value_type())) != nullptr
               ? dictionary
               : nullptr;
}

bool dictionary_payload_is_time_series(const TimeSeriesDictionaryType &dictionary) {
    return type_cast<TimeSeriesBundleType>(std::addressof(dictionary.value_type().dereferenced_type())) != nullptr;
}

std::vector<util::symbol> read_key_names(const Scalar<> &value) {
    auto result = std::vector<util::symbol>{};
    if (std::addressof(value.type()) == std::addressof(cpp_scalar_type<string>())) {
        result.emplace_back(Scalar<string>::from(value).value());
        return result;
    }
    const auto names = Scalar<List<string>>::from(value);
    result.reserve(names.size());
    for (auto index = std::size_t{}; index != names.size(); ++index)
        result.emplace_back(names[index].value());
    return result;
}

std::optional<std::vector<util::symbol>> schema_key_names(const Schema &schema) {
    const auto *entry = schema.metadata().find("hg.frame.key");
    if (entry == nullptr)
        return std::nullopt;

    const auto names = Scalar<List<string>>::from(entry->runtime_type(), entry->data());
    auto result = std::vector<util::symbol>{};
    result.reserve(names.size());
    for (auto index = std::size_t{}; index != names.size(); ++index)
        result.emplace_back(names[index].value());
    return result;
}

const Schema *requested_dictionary_payload_schema(const WiringArguments &arguments,
                                                  const TimeSeriesDictionaryType &dictionary,
                                                  bool payload_is_time_series) {
    const auto &item = dictionary.value_type().dereferenced_type();
    const auto &schema_type = payload_is_time_series
                                  ? type_cast<TimeSeriesBundleType>(item).schema_type()
                                  : type_cast<HierarchicalScalarType>(
                                        type_cast<TimeSeriesValueType>(item).value_type())
                                        .schema_type();
    try {
        const auto &resolved = schema_type.resolve(arguments.type_map());
        const auto *schema = dynamic_cast<const Schema *>(std::addressof(resolved));
        return schema != nullptr && schema->is_resolved() ? schema : nullptr;
    } catch (const TypeResolutionError &error) {
        if (error.code() == TypeResolutionErrorCode::unmapped_variable)
            return nullptr;
        throw;
    }
}

const Schema &inferred_frame_dictionary_payload_schema(const Schema &frame_schema, bool payload_is_time_series) {
    const auto key_names = schema_key_names(frame_schema);
    if (!key_names)
        throw WiringError{"frame conversion requires a keyed source schema"};

    auto fields = std::vector<SchemaField>{};
    fields.reserve(frame_schema.field_count());
    for (const auto &field : frame_schema.fields()) {
        if (std::ranges::find(*key_names, field.name) != key_names->end())
            continue;

        const auto *cell_type = type_cast<ScalarType>(field.type);
        if (cell_type == nullptr)
            throw WiringError{"frame conversion requires scalar frame columns"};
        const Type *payload_type = cell_type;
        if (payload_is_time_series)
            payload_type = &time_series_value_type(*cell_type, TimeSeriesGuarantee::ordinary);
        fields.push_back({field.name, payload_type, !payload_is_time_series});
    }

    return anonymous_schema(fields, frame_schema.metadata().copy_with({}, {"hg.frame.key"}));
}

const ScalarType &inferred_frame_dictionary_key_type(const Schema &frame_schema,
                                                     const ScalarType &requested_key_type) {
    const auto key_names = schema_key_names(frame_schema);
    if (!key_names)
        throw WiringError{"frame conversion requires a keyed source schema"};

    auto key_types = std::vector<const ScalarType *>{};
    key_types.reserve(key_names->size());
    for (const auto name : *key_names) {
        const auto *field = frame_schema.find(name);
        const auto *type = field == nullptr ? nullptr : type_cast<ScalarType>(field->type);
        if (type == nullptr)
            throw WiringError{"frame key metadata names a missing or non-scalar field"};
        key_types.push_back(type);
    }

    if (type_cast<TupleScalarType>(&requested_key_type) != nullptr || key_types.size() != 1)
        return tuple_scalar_type(key_types);
    return *key_types.front();
}

std::vector<util::symbol> default_key_names(const ScalarType &key_type) {
    const auto *tuple_key = type_cast<TupleScalarType>(std::addressof(key_type));
    const auto key_count = tuple_key == nullptr ? std::size_t{1} : tuple_key->size();

    auto result = std::vector<util::symbol>{};
    result.reserve(key_count);
    if (tuple_key == nullptr) {
        result.emplace_back("key");
        return result;
    }

    for (auto index = std::size_t{}; index != key_count; ++index)
        result.emplace_back("key_" + std::to_string(index));
    return result;
}

std::vector<util::symbol> frame_key_names(const ScalarType &key_type, const Schema *requested_schema,
                                          std::optional<Scalar<>> supplied_names) {
    const auto declared = requested_schema == nullptr ? std::nullopt : schema_key_names(*requested_schema);
    auto names = supplied_names ? read_key_names(*supplied_names)
                                : (declared ? *declared : default_key_names(key_type));
    if (supplied_names && declared && names != *declared)
        throw WiringError{"frame conversion key_names must match the target schema key columns"};

    const auto *tuple_key = type_cast<TupleScalarType>(std::addressof(key_type));
    const auto key_count = tuple_key == nullptr ? std::size_t{1} : tuple_key->size();
    if (names.empty())
        throw WiringError{"frame conversion requires at least one key column name"};
    if (names.size() != key_count)
        throw WiringError{"frame conversion key_names must match the TSD key width"};
    for (auto index = std::size_t{}; index != names.size(); ++index) {
        if (names[index].text().empty())
            throw WiringError{"frame conversion key_names cannot contain an empty name"};
        if (std::ranges::find(std::span{names}.first(index), names[index]) != std::span{names}.first(index).end())
            throw WiringError{"frame conversion key_names cannot contain duplicate names"};
    }
    return names;
}

const Schema &inferred_dictionary_frame_schema(const TimeSeriesDictionaryType &dictionary, const Schema &payload,
                                               bool payload_is_time_series,
                                               std::span<const util::symbol> key_names) {
    const auto *tuple_key = type_cast<TupleScalarType>(std::addressof(dictionary.key_type()));
    auto fields = std::vector<SchemaField>{};
    fields.reserve(key_names.size() + payload.field_count());
    for (auto index = std::size_t{}; index != key_names.size(); ++index) {
        const auto &key_type = tuple_key == nullptr ? dictionary.key_type() : tuple_key->item_type(index);
        fields.push_back({key_names[index], &key_type, false});
    }

    for (const auto &field : payload.fields()) {
        if (std::ranges::find(key_names, field.name) != key_names.end())
            throw WiringError{"dictionary payload fields cannot map to frame key columns"};
        const auto *cell_type = field.type;
        if (payload_is_time_series) {
            const auto *value = type_cast<TimeSeriesValueType>(field.type);
            if (value == nullptr)
                throw WiringError{"frame conversion requires scalar time series in dictionary TSB fields"};
            cell_type = std::addressof(value->value_type());
        }
        if (!is_frame_cell(*cell_type))
            throw WiringError{"frame conversion supports only flat scalar columns"};
        fields.push_back({field.name, cell_type, false});
    }

    auto names = std::vector<std::string_view>{};
    names.reserve(key_names.size());
    for (const auto name : key_names)
        names.push_back(name.text());
    const auto metadata_value = ScalarValue<List<string>>{std::span<const std::string_view>{names}};
    const auto metadata = make_schema_metadata({schema_metadata_entry("hg.frame.key", metadata_value)});
    try {
        return anonymous_schema(fields, metadata);
    } catch (const std::invalid_argument &error) {
        throw WiringError{error.what()};
    }
}

FrameDictionaryLayout make_frame_dictionary_layout(const Schema &frame_schema, const Schema &payload_schema,
                                                    const ScalarType &dictionary_key_type,
                                                    bool payload_is_time_series) {
    const auto *entry = frame_schema.metadata().find("hg.frame.key");
    if (entry == nullptr)
        throw WiringError{"frame conversion requires a keyed source schema"};
    const auto key_names = Scalar<List<string>>::from(entry->runtime_type(), entry->data());
    if (key_names.empty())
        throw WiringError{"frame conversion requires at least one frame key column"};

    const auto *tuple_key = type_cast<TupleScalarType>(std::addressof(dictionary_key_type));
    if (tuple_key == nullptr && key_names.size() != 1)
        throw WiringError{"a scalar TSD key requires one frame key column"};
    if (tuple_key != nullptr && tuple_key->size() != key_names.size())
        throw WiringError{"TSD tuple key size does not match the frame key columns"};
    if (frame_schema.field_count() != payload_schema.field_count() + key_names.size())
        throw WiringError{"frame conversion requires one frame key per dictionary key item and one payload field per column"};

    auto key_columns = std::vector<std::size_t>{};
    key_columns.reserve(key_names.size());
    for (auto index = std::size_t{}; index != key_names.size(); ++index) {
        const auto *field = frame_schema.find(util::symbol{key_names[index].value()});
        const auto &key_type = tuple_key == nullptr ? dictionary_key_type : tuple_key->item_type(index);
        if (field == nullptr || field->type != std::addressof(key_type))
            throw WiringError{"frame key column does not match the corresponding TSD key item"};
        key_columns.push_back(static_cast<std::size_t>(field - frame_schema.fields().data()));
    }

    auto layout = FrameDictionaryLayout{std::addressof(payload_schema), {}};
    layout.payload_columns.reserve(payload_schema.field_count());
    for (const auto &payload_field : payload_schema.fields()) {
        const auto target = std::ranges::find(frame_schema.fields(), payload_field.name, &SchemaField::name);
        if (target == frame_schema.fields().end())
            throw WiringError{"dictionary payload fields must match non-key frame columns by name"};
        const auto target_index = static_cast<std::size_t>(target - frame_schema.fields().begin());
        if (std::ranges::find(key_columns, target_index) != key_columns.end())
            throw WiringError{"dictionary payload fields cannot map to frame key columns"};
        if (!is_frame_cell(*target->type))
            throw WiringError{"frame conversion supports only flat scalar columns"};

        const auto *cell_type = payload_field.type;
        if (payload_is_time_series) {
            const auto *value = type_cast<TimeSeriesValueType>(payload_field.type);
            if (value == nullptr)
                throw WiringError{"frame conversion requires scalar time series in dictionary TSB fields"};
            cell_type = std::addressof(value->value_type());
        }
        if (cell_type != target->type)
            throw WiringError{"dictionary payload field type does not match the frame column"};
        layout.payload_columns.push_back(target_index);
    }
    return layout;
}

template <template <template <typename, auto...> typename> typename FrameSchema>
std::optional<ScalarValue<>> read_frame_cell(const In<TSF<FrameSchema>> &source, std::size_t column, row_id_t id) {
    const auto field = source.column(column);
    const auto &column_type = static_cast<const ColumnSeriesType &>(field.runtime_type().type());
    return visit_cell_type(column_type.cell_type(), [&]<typename Cell>(std::type_identity<Cell>)
                               -> std::optional<ScalarValue<>> {
        const auto value = field.template input<Cell>().cell(id);
        if (!value)
            return std::nullopt;
        auto typed_value = ScalarValue<Cell>{*value};
        return ScalarValue<>{std::move(typed_value)};
    });
}

using FrameKeyParts = std::vector<ScalarValue<>>;

FrameKeyParts frame_key_parts(const FrameReadStorage &input, row_id_t id) {
    if (input.row_identity == nullptr || input.row_identity->keys.owner == nullptr)
        throw std::logic_error{"keyed frame input has no row key storage"};
    auto values = std::pmr::vector<KeyValue>{std::pmr::get_default_resource()};
    input.row_identity->keys.owner->append_key(id, values);
    auto result = FrameKeyParts{};
    result.reserve(values.size());
    for (const auto &value : values)
        std::visit([&](const auto &item) {
            using Value = std::remove_cvref_t<decltype(item)>;
            if constexpr (std::same_as<Value, std::monostate>) {
                throw std::invalid_argument{"frame conversion cannot use a null key"};
            } else {
                result.emplace_back(item);
            }
        }, value);
    return result;
}

struct TupleKeyConstruction {
    std::span<const Scalar<>> fields;
};

bool construct_tuple_key_field(void *context, std::size_t index, const ScalarRuntimeType &runtime_type,
                               void *destination, allocator &memory) {
    const auto &fields = static_cast<const TupleKeyConstruction *>(context)->fields;
    if (index >= fields.size())
        throw std::invalid_argument{"frame key tuple width does not match the TSD key type"};
    runtime_type.construct_from_input(destination, hg::details::scalar_data(fields[index]), memory);
    return true;
}

ScalarValue<> make_dictionary_key(const ScalarRuntimeType &key_type, std::span<const ScalarValue<>> parts) {
    auto views = std::vector<Scalar<>>{};
    views.reserve(parts.size());
    for (const auto &part : parts)
        views.push_back(Scalar<>::from(part));
    if (type_cast<TupleScalarType>(std::addressof(key_type.type())) == nullptr) {
        if (views.size() != 1)
            throw std::invalid_argument{"frame key width does not match the scalar TSD key type"};
        return ScalarValue<>{views.front()};
    }

    auto context = TupleKeyConstruction{views};
    const auto construct = [](void *context, const ScalarRuntimeType &runtime_type, void *destination,
                              allocator &memory) {
        static_cast<const ScalarTupleRuntimeType &>(runtime_type).construct_fields_with(
            destination, memory, ScalarFieldConstruction{context, &construct_tuple_key_field});
    };
    return ScalarValue<>::from_construction(key_type, ScalarConstruction{&context, construct});
}

ScalarValue<> make_dictionary_key(const FrameReadStorage &input, row_id_t id,
                                  const ScalarRuntimeType &key_type) {
    const auto parts = frame_key_parts(input, id);
    return make_dictionary_key(key_type, parts);
}

template <template <template <typename, auto...> typename> typename FrameSchema,
          template <template <typename, auto...> typename> typename PayloadSchema>
void write_bundle_value(const In<TSF<FrameSchema>> &source, const Out<TS<Bundle<PayloadSchema>>> &output,
                        const FrameDictionaryLayout &layout, row_id_t id,
                        bool full_row, std::pmr::vector<std::optional<ScalarValue<>>> &field_values) {
    if (!full_row) {
        const auto input = source.extension_descriptor();
        const auto changed = std::ranges::any_of(layout.payload_columns, [&](std::size_t source_column) {
            const auto *modified = input.modified_at(source_column);
            return modified != nullptr && modified->contains(id);
        });
        if (!changed)
            return;
    }

    auto required_fields_present = true;
    for (auto index = std::size_t{}; index != layout.payload_columns.size(); ++index) {
        field_values[index] = read_frame_cell(source, layout.payload_columns[index], id);
        if (!field_values[index] && !layout.payload_schema->field(index).optional)
            required_fields_present = false;
    }

    if (!required_fields_present) {
        output.invalidate();
        return;
    }

    const auto provider = [&](std::size_t index) -> std::optional<Scalar<>> {
        if (!field_values[index])
            return std::nullopt;
        return Scalar<>::from(*field_values[index]);
    };
    auto value = bundle(*layout.payload_schema, provider);
    output.set_value(std::move(value));
}

template <template <template <typename, auto...> typename> typename FrameSchema,
          template <template <typename, auto...> typename> typename PayloadSchema>
void write_tsb_value(const In<TSF<FrameSchema>> &source, const Out<TSB<PayloadSchema>> &output,
                     const FrameDictionaryLayout &layout, row_id_t id, bool full_row) {
    const auto input = source.extension_descriptor();
    for (auto index = std::size_t{}; index != layout.payload_columns.size(); ++index) {
        const auto source_column = layout.payload_columns[index];
        if (!full_row) {
            const auto *modified = input.modified_at(source_column);
            if (modified == nullptr || !modified->contains(id))
                continue;
        }
        auto value = read_frame_cell(source, source_column, id);
        auto field = output[index];
        field.visit([&](auto *typed_field) {
            if constexpr (requires { typed_field->set_value(std::declval<ScalarValue<>&&>()); }) {
                if (value)
                    typed_field->set_value(std::move(*value));
                else
                    typed_field->invalidate();
            } else {
                throw std::logic_error{"frame conversion resolved a non-scalar TSB field"};
            }
        });
    }
}

class FrameDictionaryState {
  public:
    explicit FrameDictionaryState(allocator memory) : memory_{memory} {}
    FrameDictionaryState(const FrameDictionaryState &) = delete;
    ~FrameDictionaryState() { clear(); }

    bool contains(row_id_t id) const noexcept { return mapped_.contains(id); }
    item_id_t item(row_id_t id) const noexcept { return item_ids_[id]; }

    void set(row_id_t id, item_id_t item_id) {
        if (mapped_.contains(id)) {
            item_ids_[id] = item_id;
            return;
        }
        item_ids_.emplace_at(id, memory_.memory_resource(), item_id);
        mapped_.set(id, memory_.memory_resource());
    }

    void erase(row_id_t id) noexcept {
        if (!mapped_.contains(id))
            return;
        item_ids_.erase_at(id, memory_.memory_resource());
        mapped_.reset(id);
    }

    void clear() noexcept {
        item_ids_.release(mapped_, memory_.memory_resource());
        mapped_.release(memory_.memory_resource());
    }

    template <template <template <typename, auto...> typename> typename FrameSchema, typename Output,
              typename WriteItem>
    void evaluate(const In<TSF<FrameSchema>> &source, const Output &output,
                  const FrameDictionaryLayout &layout, std::pmr::memory_resource &scratch, WriteItem &&write_item) {
        if (!output.valid() || source.became_valid()) {
            clear();
            output.clear();
            source.for_each_row([&](row_id_t id, std::size_t) { add(source, output, layout, id, write_item); });
            return;
        }
        if (!source.modified())
            return;

        const auto changes = source.changes();
        if (const auto *removed = changes.removed)
            for (const auto id : *removed) {
                if (!contains(id))
                    continue;
                static_cast<void>(output.erase(output.key(item(id))));
                erase(id);
            }

        struct Remapping {
            row_id_t old_id;
            row_id_t new_id;
            item_id_t item_id;
        };
        auto moved = std::pmr::vector<Remapping>{&scratch};
        source.for_each_row_id_remapping([&](row_id_t old_id, row_id_t new_id) {
            if (contains(old_id))
                moved.push_back({old_id, new_id, item(old_id)});
        });
        for (const auto &mapping : moved)
            erase(mapping.old_id);
        for (const auto &mapping : moved)
            set(mapping.new_id, mapping.item_id);

        if (changes.added != nullptr)
            for (const auto id : *changes.added)
                add(source, output, layout, id, write_item);
        if (changes.modified != nullptr)
            for (const auto id : *changes.modified) {
                if (!contains(id) || (changes.added != nullptr && changes.added->contains(id)))
                    continue;
                output.for_item_at(item(id), [&](auto item) {
                    std::invoke(write_item, std::move(item), id, false);
                });
            }
    }

  private:
    template <template <template <typename, auto...> typename> typename FrameSchema, typename Output,
              typename WriteItem>
    void add(const In<TSF<FrameSchema>> &source, const Output &output, const FrameDictionaryLayout &layout,
             row_id_t id, WriteItem &write_item) {
        const auto &dictionary_runtime =
            static_cast<const hg::details::TimeSeriesDictionaryRuntimeType &>(output.runtime_type());
        auto key = make_dictionary_key(source.extension_descriptor(), id, dictionary_runtime.key_runtime_type());
        const auto key_view = Scalar<>::from(key);
        output.for_item(key_view, [&](auto item) { std::invoke(write_item, std::move(item), id, true); });
        set(id, output.item_id(Scalar<operators::K1>::from(key_view)));
    }

    allocator memory_;
    util::sparse_bunch<item_id_t> item_ids_;
    util::index<> mapped_;
};

template <template <template <typename, auto...> typename> typename PayloadSchema>
struct FrameToBundleDictionaryNode {
    In<TSF<FRAME_SOURCE_SCHEMA>> source;
    Scalar<Opaque<FrameDictionaryLayout>> layout;
    State<FrameDictionaryState *> state;
    Out<TSD<operators::K1, TS<Bundle<PayloadSchema>>>> output;

    void start(EvaluationContext *context) const {
        *state = context->runtime_graph().allocation().new_object<FrameDictionaryState>(
            context->runtime_graph().allocation());
    }

    void evaluate(EvaluationContext *context) const {
        auto scratch = ScratchResource{context->scratch()};
        auto values = std::pmr::vector<std::optional<ScalarValue<>>>{&scratch};
        values.resize(layout.value().payload_columns.size());
        (*state)->evaluate(source, output, layout.value(), scratch,
                           [&](auto item, row_id_t id, bool full_row) {
                               write_bundle_value(source, item, layout.value(), id, full_row, values);
                           });
    }

    void on_invalidation() const {
        (*state)->clear();
        output.invalidate();
    }

    void stop(EvaluationContext *context) const noexcept {
        context->runtime_graph().allocation().delete_object(*state);
        *state = nullptr;
    }
};

template <template <template <typename, auto...> typename> typename PayloadSchema>
struct FrameToTsbDictionaryNode {
    In<TSF<FRAME_SOURCE_SCHEMA>> source;
    Scalar<Opaque<FrameDictionaryLayout>> layout;
    State<FrameDictionaryState *> state;
    Out<TSD<operators::K1, TSB<PayloadSchema>>> output;

    void start(EvaluationContext *context) const {
        *state = context->runtime_graph().allocation().new_object<FrameDictionaryState>(
            context->runtime_graph().allocation());
    }

    void evaluate(EvaluationContext *context) const {
        auto scratch = ScratchResource{context->scratch()};
        (*state)->evaluate(source, output, layout.value(), scratch, [&](auto item, row_id_t id, bool full_row) {
            write_tsb_value(source, item, layout.value(), id, full_row);
        });
    }

    void on_invalidation() const {
        (*state)->clear();
        output.invalidate();
    }

    void stop(EvaluationContext *context) const noexcept {
        context->runtime_graph().allocation().delete_object(*state);
        *state = nullptr;
    }
};

DictionaryFrameLayout make_dictionary_frame_layout(const WiringArguments &arguments,
                                                    const TimeSeriesDictionaryType &dictionary,
                                                    const Schema &payload, bool payload_is_time_series,
                                                    std::optional<Scalar<>> supplied_names) {
    const auto *requested_frame = requested_frame_type(arguments);
    const auto *target = requested_frame_schema(arguments);
    auto requested_schema = target;
    if (requested_schema == nullptr)
        requested_schema = dynamic_cast<const Schema *>(std::addressof(requested_frame->schema_type()));
    auto key_names = frame_key_names(dictionary.key_type(), requested_schema, std::move(supplied_names));
    if (target == nullptr)
        target = std::addressof(inferred_dictionary_frame_schema(dictionary, payload, payload_is_time_series,
                                                                 key_names));

    const auto *tuple_key = type_cast<TupleScalarType>(std::addressof(dictionary.key_type()));

    if (target->metadata().find("hg.frame.key") == nullptr)
        throw WiringError{"frame conversion requires a keyed target schema"};
    if (target->field_count() != payload.field_count() + key_names.size())
        throw WiringError{"frame conversion requires one frame key column per TSD key item and one column per payload field"};

    auto layout = DictionaryFrameLayout{target, {}, {}, tuple_key != nullptr};
    layout.key_columns.reserve(key_names.size());
    for (auto index = std::size_t{}; index != key_names.size(); ++index) {
        const auto key_name = key_names[index];
        const auto *key_column = target->find(key_name);
        const auto &key_type = tuple_key == nullptr ? dictionary.key_type() : tuple_key->item_type(index);
        if (key_column == nullptr || key_column->optional || key_column->type != std::addressof(key_type))
            throw WiringError{"frame key column does not match the corresponding TSD key item"};
        layout.key_columns.push_back(static_cast<std::size_t>(key_column - target->fields().data()));
    }

    for (const auto &field : target->fields()) {
        if (!is_frame_cell(*field.type))
            throw WiringError{"frame conversion supports only flat scalar columns"};
    }

    for (const auto &field : payload.fields()) {
        const auto *target_field = target->find(field.name);
        if (target_field == nullptr)
            throw WiringError{"frame conversion Bundle fields must match target frame columns by name"};
        if (std::ranges::find(key_names, field.name) != key_names.end())
            throw WiringError{"dictionary payload fields cannot map to frame key columns"};

        const auto target_index = static_cast<std::size_t>(target_field - target->fields().data());
        const auto *source_value = payload_is_time_series ? type_cast<TimeSeriesValueType>(field.type) : nullptr;
        const auto *source_cell_type = payload_is_time_series
                                           ? (source_value == nullptr ? nullptr : &source_value->value_type())
                                           : field.type;
        if (source_cell_type != target_field->type)
            throw WiringError{"frame conversion Bundle field type does not match the target frame column"};
        layout.payload_columns.push_back(target_index);
    }
    return layout;
}

class DictionaryFrameState {
  public:
    explicit DictionaryFrameState(allocator memory) : memory_{memory} {}
    DictionaryFrameState(const DictionaryFrameState &) = delete;
    ~DictionaryFrameState() { clear(); }

    bool contains(item_id_t id) const noexcept { return mapped_.contains(id); }
    row_id_t row(item_id_t id) const noexcept { return rows_[id]; }

    void set(item_id_t id, row_id_t row) {
        if (mapped_.contains(id)) {
            rows_[id] = row;
            return;
        }
        rows_.emplace_at(id, memory_.memory_resource(), row);
        mapped_.set(id, memory_.memory_resource());
    }

    void erase(item_id_t id) noexcept {
        if (!mapped_.contains(id))
            return;
        rows_.erase_at(id, memory_.memory_resource());
        mapped_.reset(id);
    }

    template <typename Source> void remap(const Source &source, std::pmr::memory_resource &scratch) {
        if (!source.has_item_id_remapping())
            return;
        struct Remapping {
            item_id_t old_id;
            item_id_t new_id;
            row_id_t row;
        };
        auto moved = std::pmr::vector<Remapping>{&scratch};
        source.for_each_item_id_remapping([&](item_id_t old_id, item_id_t new_id) {
            if (contains(old_id))
                moved.push_back({old_id, new_id, row(old_id)});
        });
        for (const auto &mapping : moved)
            erase(mapping.old_id);
        for (const auto &mapping : moved)
            set(mapping.new_id, mapping.row);
    }

    template <typename Key, typename Item>
    void evaluate(const In<TSD<Key, Item>> &source, const DictionaryFrameLayout &layout,
                  const Out<TSF<FRAME_RESULT>> &output, std::pmr::memory_resource &scratch) {
        auto values = std::pmr::vector<std::optional<Scalar<>>>{&scratch};
        values.resize(layout.schema->field_count());

        if (!output.valid()) {
            output.clear();
            for (auto id = source.next_item_id(0); id != util::occupancy_index::npos;
                 id = source.next_item_id(id + 1))
                add(source, id, layout, output, values);
            return;
        }
        if (!source.modified())
            return;

        source.for_each_removed_physical_id([&](item_id_t id) {
            if (contains(id))
                static_cast<void>(output.erase(row(id)));
            erase(id);
        });
        remap(source, scratch);
        for (auto id = source.next_added_id(0); id != util::occupancy_index::npos;
             id = source.next_added_id(id + 1))
            add(source, id, layout, output, values);
        for (auto id = source.next_updated_id(0); id != util::occupancy_index::npos;
             id = source.next_updated_id(id + 1))
            update(source, id, layout, output, values);
    }

    void clear() noexcept {
        rows_.release(mapped_, memory_.memory_resource());
        mapped_.release(memory_.memory_resource());
    }

  private:
    template <typename Key, template <template <typename, auto...> typename> typename Row, auto... Properties>
    static void read_payload(const In<TSD<Key, TS<Bundle<Row>, Properties...>>> &source, item_id_t id,
                             const DictionaryFrameLayout &layout,
                             std::span<std::optional<Scalar<>>> values) {
        std::ranges::fill(values, std::nullopt);
        const auto item = source.item_at(id);
        if (!item.valid())
            return;

        const auto bundle = item.value();
        for (auto source_field = std::size_t{}; source_field != layout.payload_columns.size(); ++source_field) {
            const auto target_column = layout.payload_columns[source_field];
            if (!bundle.present(source_field))
                continue;
            const auto field_value = bundle[source_field];
            values[target_column] = Scalar<>::from(field_value);
        }
    }

    template <typename Key, template <template <typename, auto...> typename> typename Row, auto... Properties>
    static void read_payload(const In<TSD<Key, TSB<Row, Properties...>>> &source, item_id_t id,
                             const DictionaryFrameLayout &layout,
                             std::span<std::optional<Scalar<>>> values) {
        std::ranges::fill(values, std::nullopt);
        const auto item = source.item_at(id);
        if (!item.valid())
            return;

        for (auto source_field = std::size_t{}; source_field != layout.payload_columns.size(); ++source_field) {
            const auto target_column = layout.payload_columns[source_field];
            const auto field_value = item[source_field];
            const auto input = In<TS<SCALAR>>{field_value.input_data()};
            if (input.valid()) {
                const auto value = input.value_view();
                values[target_column] = Scalar<>::from(value);
            }
        }
    }

    template <typename Key, typename Item>
    void add(const In<TSD<Key, Item>> &source, item_id_t id, const DictionaryFrameLayout &layout,
             const Out<TSF<FRAME_RESULT>> &output, std::span<std::optional<Scalar<>>> values) {
        read_payload(source, id, layout, values);
        const auto key = source.key_at(id);
        if (layout.tuple_key) {
            const auto tuple_key = Scalar<TUPLE>::from(key);
            for (auto index = std::size_t{}; index != layout.key_columns.size(); ++index) {
                const auto value = tuple_key[index];
                values[layout.key_columns[index]] = Scalar<>::from(value);
            }
        } else {
            values[layout.key_columns.front()] = Scalar<>::from(key);
        }
        set(id, output.add(values));
    }

    template <typename Key, typename Item>
    void update(const In<TSD<Key, Item>> &source, item_id_t id, const DictionaryFrameLayout &layout,
                const Out<TSF<FRAME_RESULT>> &output, std::span<std::optional<Scalar<>>> values) {
        read_payload(source, id, layout, values);
        for (const auto column : layout.payload_columns)
            output.set(column, row(id), values[column]);
    }

    template <typename Key, template <template <typename, auto...> typename> typename Row, auto... Properties>
    void update(const In<TSD<Key, TSB<Row, Properties...>>> &source, item_id_t id,
                const DictionaryFrameLayout &layout, const Out<TSF<FRAME_RESULT>> &output,
                std::span<std::optional<Scalar<>>> values) {
        const auto item = source.item_at(id);
        if (item.became_invalid()) {
            for (auto source_field = std::size_t{}; source_field != layout.payload_columns.size(); ++source_field) {
                const auto target_column = layout.payload_columns[source_field];
                output.set(target_column, row(id), std::optional<Scalar<>>{});
            }
            return;
        }
        if (!item.valid())
            return;

        if (item.became_valid()) {
            read_payload(source, id, layout, values);
            for (auto source_field = std::size_t{}; source_field != layout.payload_columns.size(); ++source_field) {
                const auto target_column = layout.payload_columns[source_field];
                output.set(target_column, row(id), values[target_column]);
            }
            return;
        }

        item.for_each_updated([&](item_id_t source_field) {
            const auto target_column = layout.payload_columns[source_field];
            const auto field_value = item[source_field];
            const auto input = In<TS<SCALAR>>{field_value.input_data()};
            if (input.valid()) {
                const auto value = input.value_view();
                output.set(target_column, row(id), Scalar<>::from(value));
            } else {
                output.set(target_column, row(id), std::nullopt);
            }
        });
    }

    allocator memory_;
    util::sparse_bunch<row_id_t> rows_;
    util::index<> mapped_;
};

template <typename Item> struct DictionaryToFrameNode {
    In<TSD<operators::K1, Item>> source;
    Scalar<Opaque<DictionaryFrameLayout>> layout;
    State<DictionaryFrameState *> state;
    Out<TSF<FRAME_RESULT>> output;

    void start(EvaluationContext *context) const {
        *state = context->runtime_graph().allocation().new_object<DictionaryFrameState>(
            context->runtime_graph().allocation());
    }

    void evaluate(EvaluationContext *context) const {
        auto scratch = ScratchResource{context->scratch()};
        (*state)->evaluate(source, layout.value(), output, scratch);
    }

    void on_invalidation() const {
        (*state)->clear();
        output.invalidate();
    }

    void stop(EvaluationContext *context) const noexcept {
        context->runtime_graph().allocation().delete_object(*state);
        *state = nullptr;
    }
};

const auto dictionary_to_frame_node = node<DictionaryToFrameNode<TS<Bundle<DICTIONARY_ROW>>>>();
const auto dictionary_tsb_to_frame_node = node<DictionaryToFrameNode<TSB<DICTIONARY_ROW>>>();
const auto frame_to_dictionary_bundle_node = node<FrameToBundleDictionaryNode<DICTIONARY_PAYLOAD_SCHEMA>>();
const auto frame_to_dictionary_tsb_node = node<FrameToTsbDictionaryNode<DICTIONARY_PAYLOAD_SCHEMA>>();

} // namespace
} // namespace hg::frame::details

namespace hg::frame {
namespace {

using namespace hg::literals;

const Schema &source_frame_schema(const WiringPoint &source) {
    const auto *time_series = type_cast<TimeSeriesType>(std::addressof(source.type().dereferenced_type()));
    const auto *frame = time_series == nullptr ? nullptr : dynamic_cast<const FrameSeriesType *>(time_series);
    if (frame == nullptr)
        throw WiringError{"frame conversion requires a TSF input"};
    const auto *schema = dynamic_cast<const Schema *>(std::addressof(frame->schema_type()));
    if (schema == nullptr || !schema->is_resolved())
        throw WiringError{"frame conversion requires a resolved TSF schema"};
    return *schema;
}

RequirementResult require_dictionary_frame(const WiringArguments &arguments, bool payload_is_time_series) {
    const auto *dictionary = type_cast<TimeSeriesDictionaryType>(std::addressof(arguments.resolved_type(0)));
    const auto *frame = details::requested_frame_type(arguments);
    if (dictionary == nullptr || details::dictionary_payload_is_time_series(*dictionary) != payload_is_time_series)
        return reject("frame conversion requires TSD values of the declared Bundle or TSB form");
    if (frame == nullptr || !frame->guarantee().is_resolved() ||
        frame->guarantee().value() != TimeSeriesGuarantee::ordinary)
        return reject("dictionary-to-frame conversion requires an ordinary TSF output type");
    return accept;
}

const auto registered_dictionary_to_frame = operators::convert.overload(graph<operators::CONVERT_RESULT>(
    "name"_n = "frame_convert_dictionary_bundle_to_frame",
    require = [](const WiringArguments &arguments) { return require_dictionary_frame(arguments, false); },
    [](const WiringArguments &arguments,
       wp<TSD<operators::K1, TS<Bundle<details::DICTIONARY_ROW>>>, "value"_n> source)
        -> wp<operators::CONVERT_RESULT> {
        const auto &dictionary = static_cast<const TimeSeriesDictionaryType &>(source.type().dereferenced_type());
        const auto &payload = details::dictionary_bundle_schema(source);
        auto layout = details::make_dictionary_frame_layout(arguments, dictionary, payload, false, std::nullopt);
        const auto *target = layout.schema;
        auto result = details::dictionary_to_frame_node[
            type<schema_type<details::FRAME_RESULT>> = *target](source, ScalarValue<Opaque<details::DictionaryFrameLayout>>{
                std::move(layout)});
        return wp<operators::CONVERT_RESULT>{result};
    }));

const auto registered_dictionary_to_frame_with_key_names = operators::convert.overload(
    graph<operators::CONVERT_RESULT>({"value"_n, "key_names"_n},
        "name"_n = "frame_convert_dictionary_bundle_to_frame_with_key_names",
        require = [](const WiringArguments &arguments) { return require_dictionary_frame(arguments, false); },
        [](const WiringArguments &arguments,
           wp<TSD<operators::K1, TS<Bundle<details::DICTIONARY_ROW>>>, "value"_n> source,
           Scalar<details::FRAME_CONVERT_KEY_NAMES> key_names) -> wp<operators::CONVERT_RESULT> {
            const auto &dictionary = static_cast<const TimeSeriesDictionaryType &>(source.type().dereferenced_type());
            const auto &payload = details::dictionary_bundle_schema(source);
            auto layout = details::make_dictionary_frame_layout(
                arguments, dictionary, payload, false, Scalar<>::from(key_names));
            const auto *target = layout.schema;
            auto result = details::dictionary_to_frame_node[
                type<schema_type<details::FRAME_RESULT>> = *target](
                source, ScalarValue<Opaque<details::DictionaryFrameLayout>>{std::move(layout)});
            return wp<operators::CONVERT_RESULT>{result};
        }));

const auto registered_dictionary_tsb_to_frame = operators::convert.overload(graph<operators::CONVERT_RESULT>(
    "name"_n = "frame_convert_dictionary_tsb_to_frame",
    require = [](const WiringArguments &arguments) { return require_dictionary_frame(arguments, true); },
    [](const WiringArguments &arguments,
       wp<TSD<operators::K1, TSB<details::DICTIONARY_ROW>>, "value"_n> source) -> wp<operators::CONVERT_RESULT> {
        const auto &dictionary = static_cast<const TimeSeriesDictionaryType &>(source.type().dereferenced_type());
        const auto &payload = details::dictionary_tsb_schema(source);
        auto layout = details::make_dictionary_frame_layout(arguments, dictionary, payload, true, std::nullopt);
        const auto *target = layout.schema;
        auto result = details::dictionary_tsb_to_frame_node[
            type<schema_type<details::FRAME_RESULT>> = *target](
            source, ScalarValue<Opaque<details::DictionaryFrameLayout>>{std::move(layout)});
        return wp<operators::CONVERT_RESULT>{result};
    }));

const auto registered_dictionary_tsb_to_frame_with_key_names = operators::convert.overload(
    graph<operators::CONVERT_RESULT>({"value"_n, "key_names"_n},
        "name"_n = "frame_convert_dictionary_tsb_to_frame_with_key_names",
        require = [](const WiringArguments &arguments) { return require_dictionary_frame(arguments, true); },
        [](const WiringArguments &arguments,
           wp<TSD<operators::K1, TSB<details::DICTIONARY_ROW>>, "value"_n> source,
           Scalar<details::FRAME_CONVERT_KEY_NAMES> key_names) -> wp<operators::CONVERT_RESULT> {
            const auto &dictionary = static_cast<const TimeSeriesDictionaryType &>(source.type().dereferenced_type());
            const auto &payload = details::dictionary_tsb_schema(source);
            auto layout = details::make_dictionary_frame_layout(
                arguments, dictionary, payload, true, Scalar<>::from(key_names));
            const auto *target = layout.schema;
            auto result = details::dictionary_tsb_to_frame_node[
                type<schema_type<details::FRAME_RESULT>> = *target](
                source, ScalarValue<Opaque<details::DictionaryFrameLayout>>{std::move(layout)});
            return wp<operators::CONVERT_RESULT>{result};
        }));

const auto registered_frame_to_dictionary_bundle = operators::convert.overload(graph<operators::CONVERT_RESULT>(
    "name"_n = "frame_convert_frame_to_dictionary_bundle",
    require = [](const WiringArguments &arguments) {
        return details::requested_dictionary_type(arguments, false) != nullptr;
    },
    [](const WiringArguments &arguments,
       wp<TSF<details::FRAME_SOURCE_SCHEMA>, "value"_n> source) -> wp<operators::CONVERT_RESULT> {
        const auto *dictionary = details::requested_dictionary_type(arguments);
        const auto &frame = source_frame_schema(source);
        const auto &key_type = details::inferred_frame_dictionary_key_type(frame, dictionary->key_type());
        const auto *requested_payload =
            details::requested_dictionary_payload_schema(arguments, *dictionary, false);
        const auto &payload = requested_payload == nullptr
                                  ? details::inferred_frame_dictionary_payload_schema(frame, false)
                                  : *requested_payload;
        auto layout = details::make_frame_dictionary_layout(frame, payload, key_type, false);
        auto result = details::frame_to_dictionary_bundle_node[
            type<schema_type<details::DICTIONARY_PAYLOAD_SCHEMA>> = payload,
            type<operators::K1> = key_type](
            source, ScalarValue<Opaque<details::FrameDictionaryLayout>>{std::move(layout)});
        return wp<operators::CONVERT_RESULT>{result};
    }));

const auto registered_frame_to_dictionary_tsb = operators::convert.overload(graph<operators::CONVERT_RESULT>(
    "name"_n = "frame_convert_frame_to_dictionary_tsb",
    require = [](const WiringArguments &arguments) {
        return details::requested_dictionary_type(arguments, true) != nullptr;
    },
    [](const WiringArguments &arguments,
       wp<TSF<details::FRAME_SOURCE_SCHEMA>, "value"_n> source) -> wp<operators::CONVERT_RESULT> {
        const auto *dictionary = details::requested_dictionary_type(arguments);
        const auto &frame = source_frame_schema(source);
        const auto &key_type = details::inferred_frame_dictionary_key_type(frame, dictionary->key_type());
        const auto *requested_payload =
            details::requested_dictionary_payload_schema(arguments, *dictionary, true);
        const auto &payload = requested_payload == nullptr
                                  ? details::inferred_frame_dictionary_payload_schema(frame, true)
                                  : *requested_payload;
        auto layout = details::make_frame_dictionary_layout(frame, payload, key_type, true);
        auto result = details::frame_to_dictionary_tsb_node[
            type<schema_type<details::DICTIONARY_PAYLOAD_SCHEMA>> = payload,
            type<operators::K1> = key_type](
            source, ScalarValue<Opaque<details::FrameDictionaryLayout>>{std::move(layout)});
        return wp<operators::CONVERT_RESULT>{result};
    }));

} // namespace
} // namespace hg::frame
