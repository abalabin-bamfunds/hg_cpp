#include <hg/frame/frame.hpp>
#include <hg/graph.hpp>
#include <hg/library/operators.hpp>
#include <hg/node.hpp>
#include <hg/scalar/list/scalar.hpp>
#include <hg/scalar/opaque.hpp>
#include <hg/time_series/tsb/tsb.hpp>
#include <hg/time_series/tsb/details/wiring.hpp>
#include <hg/util/linear_hash_table.hpp>
#include <hg/util/runtime_bunch.hpp>
#include <hg/util/sparse_bunch.hpp>
#include <hg/util/scope_exit.hpp>

#include "expression_evaluation.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <memory_resource>
#include <new>
#include <limits>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

namespace hg::frame::details {
namespace {

using namespace hg::literals;

template <template <typename, auto...> typename Field>
using LEFT_SCHEMA = SchemaVariableDeclaration<"FRAME_JOIN_LEFT_SCHEMA">;
template <template <typename, auto...> typename Field>
using RIGHT_SCHEMA = SchemaVariableDeclaration<"FRAME_JOIN_RIGHT_SCHEMA">;
template <template <typename, auto...> typename Field>
using RESULT_SCHEMA = SchemaVariableDeclaration<"FRAME_JOIN_RESULT_SCHEMA">;

enum class JoinMode { inner, left, right, full, semi, anti, cross };

struct JoinOptions {
    JoinMode mode{JoinMode::inner};
    bool nulls_equal{};
    bool coalesce{};
    bool has_coalesce{};
    bool has_on{};
    bool has_left_on{};
    bool has_right_on{};
    std::string suffix{"_right"};
    std::vector<util::symbol> left_keys;
    std::vector<util::symbol> right_keys;
};

struct JoinField {
    util::symbol name;
    const Type *type{};
    struct Source {
        std::size_t input_index{};
        std::size_t column_index{};
        friend bool operator==(const Source &, const Source &) = default;
    };
    std::array<std::optional<Source>, 2> sources;
    bool computed{};
    bool writable{};
};

struct JoinInputField {
    RowChanges (*changes)(const TimeSeriesInputData &){};
    bool matching{};
};

struct JoinKeyColumnStorage {
    void *values{};
    util::index<> valid;
    std::size_t column{};
    std::size_t (*hash_value)(const JoinKeyColumnStorage &, row_id_t){};
    bool (*equals)(const JoinKeyColumnStorage &, row_id_t, const JoinKeyColumnStorage &, row_id_t){};
    void (*compare_native_batch)(const JoinKeyColumnStorage &, std::span<const row_id_t>,
                                 std::span<const row_id_t>, const void *, std::span<std::uint8_t>){};
    void (*set_native_batch)(JoinKeyColumnStorage &, std::span<const row_id_t>, std::span<const row_id_t>,
                             const void *, allocator &){};
    void (*hash_batch)(const JoinKeyColumnStorage &, std::span<const row_id_t>, std::span<std::size_t>){};
    void (*clear_value)(JoinKeyColumnStorage &, row_id_t, allocator &) noexcept{};
    void (*release_values)(JoinKeyColumnStorage &, allocator &) noexcept{};
    void (*destroy_values)(JoinKeyColumnStorage &, allocator &) noexcept{};

    bool contains(row_id_t position) const noexcept { return valid.contains(position); }

    void compare_native(std::span<const row_id_t> positions, std::span<const row_id_t> slots,
                        const void *native, std::span<std::uint8_t> equal) const {
        assert(positions.size() == slots.size() && positions.size() == equal.size());
        compare_native_batch(*this, positions, slots, native, equal);
    }

    void set_native(std::span<const row_id_t> positions, std::span<const row_id_t> slots,
                    const void *native, allocator &memory) {
        assert(positions.size() == slots.size());
        set_native_batch(*this, positions, slots, native, memory);
    }

    void accumulate_hashes(std::span<const row_id_t> positions, std::span<std::size_t> hashes) const {
        assert(positions.size() == hashes.size());
        hash_batch(*this, positions, hashes);
    }

    std::size_t value_hash(row_id_t position) const {
        return contains(position) ? hash_value(*this, position) : std::size_t{0x9e3779b9};
    }

    bool value_equals(row_id_t position, const JoinKeyColumnStorage &other, row_id_t other_position) const {
        const auto left_valid = contains(position);
        if (left_valid != other.contains(other_position))
            return false;
        return !left_valid || equals(*this, position, other, other_position);
    }

    void erase(row_id_t position, allocator &memory) noexcept {
        if (!valid.reset(position))
            return;
        clear_value(*this, position, memory);
    }

    void release(allocator &memory) noexcept {
        release_values(*this, memory);
        valid.release(memory.memory_resource());
        destroy_values(*this, memory);
        values = nullptr;
    }
};

template <cell_type Cell> void configure_join_key_column(JoinKeyColumnStorage &column, std::size_t source_column,
                                                          allocator &memory) {
    using Traits = scalar_storage_traits<Cell>;
    using Stored = cell_stored_t<Cell>;
    using Storage = ColumnValueStorage<Cell>;
    column.column = source_column;
    auto *values = memory.new_object<Storage>();
    column.values = values;
    column.hash_value = [](const JoinKeyColumnStorage &self, row_id_t position) {
        return Traits::hash(static_cast<const Storage *>(self.values)->value(position));
    };
    column.equals = [](const JoinKeyColumnStorage &left, row_id_t left_position,
                       const JoinKeyColumnStorage &right, row_id_t right_position) {
        return Traits::equals(static_cast<const Storage *>(left.values)->value(left_position),
                              static_cast<const Storage *>(right.values)->value(right_position));
    };
    column.hash_batch = [](const JoinKeyColumnStorage &self, std::span<const row_id_t> positions,
                           std::span<std::size_t> hashes) {
        assert(positions.size() == hashes.size());
        const auto &stored_values = *static_cast<const Storage *>(self.values);
        for (auto index = std::size_t{}; index != positions.size(); ++index) {
            const auto position = positions[index];
            const auto value_hash = self.contains(position) ? Traits::hash(stored_values.value(position))
                                                            : std::size_t{0x9e3779b9};
            hashes[index] ^= value_hash + std::size_t{0x9e3779b9} + (hashes[index] << 6) + (hashes[index] >> 2);
        }
    };
    column.compare_native_batch = [](const JoinKeyColumnStorage &self, std::span<const row_id_t> positions,
                                     std::span<const row_id_t> slots, const void *native,
                                     std::span<std::uint8_t> equal) {
        assert(positions.size() == slots.size() && positions.size() == equal.size());
        const auto values = static_cast<const NativeColumnData<Cell> *>(native)->accessor();
        const auto &stored_values = *static_cast<const Storage *>(self.values);
        for (auto index = std::size_t{}; index != positions.size(); ++index) {
            const auto valid = values.is_valid(slots[index]);
            if (valid != self.contains(positions[index]) ||
                (valid && !Traits::equals(stored_values.value(positions[index]), values.value(slots[index]))))
                equal[index] = 0;
        }
    };
    column.set_native_batch = [](JoinKeyColumnStorage &self, std::span<const row_id_t> positions,
                                 std::span<const row_id_t> slots, const void *native, allocator &owner) {
        assert(positions.size() == slots.size());
        const auto values = static_cast<const NativeColumnData<Cell> *>(native)->accessor();
        auto &stored_values = *static_cast<Storage *>(self.values);
        for (auto index = std::size_t{}; index != positions.size(); ++index) {
            if (!values.is_valid(slots[index]))
                continue;

            struct Source {
                typename NativeColumnData<Cell>::const_accessor values;
                row_id_t slot;

                void construct_at(Stored *destination, std::size_t, allocator &memory) const {
                    values.construct_at(destination, slot, memory);
                }
            } source_value{values, slots[index]};

            stored_values.set_from(positions[index], source_value, 0, owner);
            try {
                const auto inserted = self.valid.set(positions[index], owner.memory_resource());
                assert(inserted);
            } catch (...) {
                stored_values.clear(positions[index], owner);
                throw;
            }
        }
    };
    column.clear_value = [](JoinKeyColumnStorage &self, row_id_t position, allocator &owner) noexcept {
        static_cast<Storage *>(self.values)->clear(position, owner);
    };
    column.release_values = [](JoinKeyColumnStorage &self, allocator &owner) noexcept {
        static_cast<Storage *>(self.values)->release(self.valid, owner);
    };
    column.destroy_values = [](JoinKeyColumnStorage &self, allocator &owner) noexcept {
        owner.delete_object(static_cast<Storage *>(self.values));
    };
}

struct JoinInputDefinition {
    const Schema *schema{};
    std::vector<std::size_t> keys;
    std::vector<JoinInputField> fields;
    std::vector<std::size_t> output_fields;
    bool keys_unique{};
};

struct JoinDefinition {
    JoinOptions options;
    std::array<JoinInputDefinition, 2> inputs;
    std::vector<JoinField> fields;
    std::vector<std::size_t> computed_fields;
    const Schema *result_schema{};
    std::optional<std::size_t> preserved_domain_input;
    std::vector<std::size_t> projection;
};

template <cell_type Cell> RowChanges join_column_changes(const TimeSeriesInputData &input) {
    return In<TSC<Cell>>{input}.changes();
}

JoinInputField input_field(const Schema &schema, std::size_t index, bool key) {
    const auto &type = *schema.field(index).type;
    return visit_cell_type(type, [&]<typename Cell>(std::type_identity<Cell>) {
        if (key) {
            if constexpr (!(std::same_as<Cell, i64> || std::same_as<Cell, string> || std::same_as<Cell, symbol>))
                throw WiringError{"frame::join matching columns must be i64, string, or symbol"};
        }
        return JoinInputField{&join_column_changes<Cell>, key};
    });
}

std::optional<std::vector<std::string>> declared_key(const Schema &schema) {
    const auto *entry = schema.metadata().find("hg.frame.key");
    if (entry == nullptr)
        return std::nullopt;

    const auto names = Scalar<List<string>>::from(entry->runtime_type(), entry->data());
    auto result = std::vector<std::string>{};
    result.reserve(names.size());
    for (auto index = std::size_t{}; index != names.size(); ++index)
        result.emplace_back(names[index].value());
    return result;
}

std::vector<WiringArgument> bundle_arguments(WiringPoint bundle) {
    const auto &type = static_cast<const TimeSeriesBundleType &>(bundle.type().dereferenced_type());
    auto result = std::vector<WiringArgument>{};
    result.reserve(type.item_count());
    for (auto index = std::size_t{}; index != type.item_count(); ++index) {
        auto argument = hg::details::time_series_bundle_argument(bundle, index);
        argument.set_name(type.item_name(index));
        result.push_back(std::move(argument));
    }
    return result;
}

std::string text_option(const WiringArgument &argument, std::string_view name) {
    if (!argument.is_scalar())
        throw WiringError{"frame::join option '" + std::string{name} + "' must be a string or symbol"};
    const auto value = argument.scalar();
    if (std::addressof(argument.type()) == std::addressof(cpp_scalar_type<string>()))
        return std::string{Scalar<string>::from(value).value()};
    if (std::addressof(argument.type()) == std::addressof(cpp_scalar_type<symbol>()))
        return std::string{Scalar<symbol>::from(value).value().text()};
    throw WiringError{"frame::join option '" + std::string{name} + "' must be a string or symbol"};
}

bool bool_option(const WiringArgument &argument, std::string_view name) {
    if (!argument.is_scalar() || std::addressof(argument.type()) != std::addressof(cpp_scalar_type<bool>()))
        throw WiringError{"frame::join option '" + std::string{name} + "' must be a bool"};
    const auto value = argument.scalar();
    return Scalar<bool>::from(value).value();
}

std::vector<util::symbol> key_names(const WiringArgument &argument, std::string_view name) {
    if (argument.is_scalar()) {
        const auto &type = argument.type();
        const auto value = argument.scalar();
        if (std::addressof(type) == std::addressof(cpp_scalar_type<string>()))
            return {util::symbol{Scalar<string>::from(value).value()}};
        if (std::addressof(type) == std::addressof(cpp_scalar_type<symbol>()))
            return {Scalar<symbol>::from(value).value()};
    }

    if (!argument.is_scalar() ||
        (std::addressof(argument.type()) != std::addressof(scalar_type_traits<List<string>>::type()) &&
         std::addressof(argument.type()) != std::addressof(scalar_type_traits<List<symbol>>::type())))
        throw WiringError{"frame::join option '" + std::string{name} + "' must be a column name or list of names"};

    auto result = std::vector<util::symbol>{};
    const auto value = argument.scalar();
    if (std::addressof(argument.type()) == std::addressof(scalar_type_traits<List<string>>::type())) {
        const auto names = Scalar<List<string>>::from(value);
        result.reserve(names.size());
        for (auto index = std::size_t{}; index != names.size(); ++index)
            result.emplace_back(names[index].value());
    } else {
        const auto names = Scalar<List<symbol>>::from(value);
        result.reserve(names.size());
        for (auto index = std::size_t{}; index != names.size(); ++index)
            result.push_back(names[index].value());
    }
    if (result.empty())
        throw WiringError{"frame::join key lists must not be empty"};
    return result;
}

JoinOptions parse_options(std::span<const WiringArgument> arguments) {
    auto options = JoinOptions{};
    auto seen = std::vector<util::symbol>{};
    for (const auto &argument : arguments) {
        if (!argument.name())
            throw WiringError{"frame::join options must be named"};
        const auto name = *argument.name();
        if (std::ranges::find(seen, name) != seen.end())
            throw WiringError{"frame::join option '" + std::string{name.text()} + "' is repeated"};
        seen.push_back(name);

        if (name.text() == "how") {
            const auto value = text_option(argument, "how");
            if (value == "inner")
                options.mode = JoinMode::inner;
            else if (value == "left")
                options.mode = JoinMode::left;
            else if (value == "right")
                options.mode = JoinMode::right;
            else if (value == "full")
                options.mode = JoinMode::full;
            else if (value == "semi")
                options.mode = JoinMode::semi;
            else if (value == "anti")
                options.mode = JoinMode::anti;
            else if (value == "cross")
                options.mode = JoinMode::cross;
            else
                throw WiringError{"frame::join option 'how' has an unsupported value"};
        } else if (name.text() == "on") {
            options.has_on = true;
            options.left_keys = key_names(argument, "on");
            options.right_keys = options.left_keys;
        } else if (name.text() == "left_on") {
            options.has_left_on = true;
            options.left_keys = key_names(argument, "left_on");
        } else if (name.text() == "right_on") {
            options.has_right_on = true;
            options.right_keys = key_names(argument, "right_on");
        } else if (name.text() == "suffix") {
            options.suffix = text_option(argument, "suffix");
        } else if (name.text() == "coalesce") {
            options.coalesce = bool_option(argument, "coalesce");
            options.has_coalesce = true;
        } else if (name.text() == "nulls_equal") {
            options.nulls_equal = bool_option(argument, "nulls_equal");
        } else {
            throw WiringError{"frame::join has unknown option '" + std::string{name.text()} + "'"};
        }
    }

    if (options.has_on && (options.has_left_on || options.has_right_on))
        throw WiringError{"frame::join cannot combine 'on' with 'left_on' or 'right_on'"};
    if (options.has_left_on != options.has_right_on)
        throw WiringError{"frame::join requires both 'left_on' and 'right_on'"};
    if (options.mode == JoinMode::cross) {
        if (!options.left_keys.empty() || !options.right_keys.empty())
            throw WiringError{"frame::join cross joins do not accept matching columns"};
    } else if (options.left_keys.empty() || options.right_keys.empty()) {
        throw WiringError{"frame::join requires 'on' or both 'left_on' and 'right_on'"};
    } else if (options.left_keys.size() != options.right_keys.size()) {
        throw WiringError{"frame::join left and right matching column counts differ"};
    }
    if (!options.has_coalesce)
        options.coalesce = options.mode != JoinMode::full;
    return options;
}

const Schema &resolved_frame_schema(WiringPoint source) {
    const auto *frame_type = dynamic_cast<const FrameSeriesType *>(std::addressof(source.type().dereferenced_type()));
    if (frame_type == nullptr)
        throw WiringError{"frame::join requires TSF inputs"};
    const auto *schema = dynamic_cast<const Schema *>(std::addressof(frame_type->schema_type()));
    if (schema == nullptr || !schema->is_resolved())
        throw WiringError{"frame::join requires resolved input schemas"};
    return *schema;
}

bool contains_complete_key(const Schema &schema, std::span<const util::symbol> keys) {
    const auto source_key = declared_key(schema);
    if (!source_key)
        return false;
    return std::ranges::all_of(*source_key, [&](const std::string &name) {
        return std::ranges::find(keys, util::symbol{name}) != keys.end();
    });
}

std::size_t field_index(const Schema &schema, util::symbol name) {
    const auto *field = schema.find(name);
    if (field == nullptr)
        throw WiringError{"frame::join names an unknown matching column '" + std::string{name.text()} + "'"};
    return static_cast<std::size_t>(field - schema.fields().data());
}

void validate_key_cell_type(const SchemaField &left, const SchemaField &right) {
    if (left.type != right.type)
        throw WiringError{"frame::join matching columns must have the same scalar type"};
    const auto supported = [&](const Type &type) {
        return std::addressof(type) == std::addressof(cpp_scalar_type<i64>()) ||
               std::addressof(type) == std::addressof(cpp_scalar_type<string>()) ||
               std::addressof(type) == std::addressof(cpp_scalar_type<symbol>());
    };
    if (!supported(*left.type))
        throw WiringError{"frame::join matching columns must be i64, string, or symbol"};
}

JoinDefinition make_definition(const Schema &left_schema, const Schema &right_schema, JoinOptions options) {
    auto result = JoinDefinition{};
    result.options = std::move(options);
    result.inputs[0].schema = std::addressof(left_schema);
    result.inputs[1].schema = std::addressof(right_schema);

    for (std::size_t index = 0; index != result.options.left_keys.size(); ++index) {
        const auto left_index = field_index(left_schema, result.options.left_keys[index]);
        const auto right_index = field_index(right_schema, result.options.right_keys[index]);
        validate_key_cell_type(left_schema.field(left_index), right_schema.field(right_index));
        if (std::ranges::find(result.inputs[0].keys, left_index) != result.inputs[0].keys.end() ||
            std::ranges::find(result.inputs[1].keys, right_index) != result.inputs[1].keys.end())
            throw WiringError{"frame::join matching columns must not be repeated"};
        result.inputs[0].keys.push_back(left_index);
        result.inputs[1].keys.push_back(right_index);
    }

    const auto semi_or_anti = result.options.mode == JoinMode::semi || result.options.mode == JoinMode::anti;
    const auto left_unique = contains_complete_key(left_schema, result.options.left_keys);
    const auto right_unique = contains_complete_key(right_schema, result.options.right_keys);
    result.inputs[0].keys_unique = left_unique;
    result.inputs[1].keys_unique = right_unique;
    if (semi_or_anti ||
        ((result.options.mode == JoinMode::left || result.options.mode == JoinMode::inner) && right_unique))
        result.preserved_domain_input = 0;
    else if ((result.options.mode == JoinMode::right && left_unique) ||
             (result.options.mode == JoinMode::inner && left_unique && !right_unique))
        result.preserved_domain_input = 1;

    result.inputs[0].fields.reserve(left_schema.field_count());
    result.inputs[1].fields.reserve(right_schema.field_count());
    for (std::size_t index = 0; index != left_schema.field_count(); ++index)
        result.inputs[0].fields.push_back(input_field(
            left_schema, index, std::ranges::find(result.inputs[0].keys, index) != result.inputs[0].keys.end()));
    for (std::size_t index = 0; index != right_schema.field_count(); ++index)
        result.inputs[1].fields.push_back(input_field(
            right_schema, index, std::ranges::find(result.inputs[1].keys, index) != result.inputs[1].keys.end()));

    auto output_fields = std::vector<SchemaField>{};
    for (std::size_t index = 0; index != left_schema.field_count(); ++index) {
        const auto &field = left_schema.field(index);
        auto output = JoinField{field.name, field.type};
        output.sources[0] = JoinField::Source{0, index};
        result.fields.push_back(std::move(output));
        result.inputs[0].output_fields.push_back(result.fields.size() - 1);
        output_fields.push_back({field.name, field.type, false});
    }
    result.inputs[1].output_fields.resize(right_schema.field_count(), std::numeric_limits<std::size_t>::max());

    if (!semi_or_anti) {
        for (std::size_t index = 0; index != right_schema.field_count(); ++index) {
            const auto &field = right_schema.field(index);
            auto coalesced_left = std::optional<std::size_t>{};
            if (result.options.coalesce) {
                const auto key = std::ranges::find(result.inputs[1].keys, index);
                if (key != result.inputs[1].keys.end()) {
                    const auto offset = static_cast<std::size_t>(key - result.inputs[1].keys.begin());
                    coalesced_left = result.inputs[0].keys[offset];
                }
            }
            if (coalesced_left) {
                const auto output = std::ranges::find_if(result.fields, [&](const JoinField &entry) {
                    return entry.sources[0] == JoinField::Source{0, *coalesced_left};
                });
                output->sources[1] = JoinField::Source{1, index};
                result.inputs[1].output_fields[index] = static_cast<std::size_t>(output - result.fields.begin());
                continue;
            }

            auto name = field.name;
            if (std::ranges::find(output_fields, name, &SchemaField::name) != output_fields.end())
                name = util::symbol{std::string{field.name.text()} + result.options.suffix};
            if (std::ranges::find(output_fields, name, &SchemaField::name) != output_fields.end())
                throw WiringError{"frame::join suffix creates a duplicate output column name"};
            auto output = JoinField{name, field.type};
            output.sources[1] = JoinField::Source{1, index};
            result.fields.push_back(std::move(output));
            result.inputs[1].output_fields[index] = result.fields.size() - 1;
            output_fields.push_back({name, field.type, false});
        }
    }
    const auto build_key_metadata = [&](std::size_t input_index) {
        const auto &source = *result.inputs[input_index].schema;
        const auto keys = declared_key(source);
        if (!keys)
            return source.metadata().copy_with({}, {"hg.frame.key"});
        auto output_keys = std::vector<std::string_view>{};
        output_keys.reserve(keys->size());
        for (const auto &key : *keys) {
            const auto source_index = field_index(source, util::symbol{key});
            const auto field = std::ranges::find_if(result.fields, [&](const JoinField &candidate) {
                return candidate.sources[input_index] == JoinField::Source{input_index, source_index};
            });
            if (field == result.fields.end())
                return source.metadata().copy_with({}, {"hg.frame.key"});
            output_keys.push_back(field->name.text());
        }
        const auto value = ScalarValue<List<string>>{std::span<const std::string_view>{output_keys}};
        const auto key_metadata = make_schema_metadata({schema_metadata_entry("hg.frame.key", value)});
        return source.metadata().copy_with(key_metadata);
    };
    const auto metadata = result.preserved_domain_input ? build_key_metadata(*result.preserved_domain_input)
                                                        : left_schema.metadata().copy_with({}, {"hg.frame.key"});
    result.result_schema = std::addressof(anonymous_schema(output_fields, metadata));
    if (result.preserved_domain_input) {
        const auto input_index = *result.preserved_domain_input;
        for (std::size_t index = 0; index != result.fields.size(); ++index) {
            if (const auto source = result.fields[index].sources[input_index]; source) {
                result.projection.push_back(source->column_index);
            } else {
                result.projection.push_back(0);
                result.fields[index].computed = true;
                result.computed_fields.push_back(index);
            }
        }
    }
    const auto result_keys = declared_key(*result.result_schema);
    for (std::size_t index = 0; index != result.fields.size(); ++index) {
        result.fields[index].writable = !result_keys ||
            std::ranges::find(*result_keys, std::string{result.fields[index].name.text()}) == result_keys->end();
    }
    return result;
}

struct JoinPair {
    std::array<row_id_t, 2> input_rows{no_row, no_row};

    JoinPair(row_id_t left = no_row, row_id_t right = no_row) : input_rows{left, right} {}
    friend bool operator==(const JoinPair &, const JoinPair &) = default;
};

struct JoinPairHash {
    std::size_t operator()(JoinPair pair) const noexcept {
        auto hash = static_cast<std::size_t>(pair.input_rows[0]);
        hash ^= static_cast<std::size_t>(pair.input_rows[1]) + std::size_t{0x9e3779b9} + (hash << 6) + (hash >> 2);
        return hash;
    }
};

using JoinRowIds = util::index<>;
using result_position_t = std::uint32_t;
inline constexpr auto no_result_position = std::numeric_limits<result_position_t>::max();
inline constexpr auto join_block_capacity = std::size_t{256};

struct BoundJoinKeyColumn {
    std::size_t key_index;
    FrameColumnReadBinding binding;
};

struct JoinKeyOwnerGroup {
    std::size_t first_column;
    std::size_t end_column;
    const NativeRowSlots *physical_rows;
    bool native;
};

struct JoinKeyInputWorkspace {
    std::pmr::vector<BoundJoinKeyColumn> columns;
    std::pmr::vector<JoinKeyOwnerGroup> groups;
    std::array<row_id_t, join_block_capacity> ids{};
    std::array<row_id_t, join_block_capacity> positions{};
    std::array<row_id_t, join_block_capacity> owner_slots{};
    std::array<std::uint8_t, join_block_capacity> equal{};
    std::array<std::size_t, join_block_capacity> hashes{};

    explicit JoinKeyInputWorkspace(std::pmr::memory_resource &scratch) : columns{&scratch}, groups{&scratch} {}
};

struct JoinKeyWorkspace {
    std::array<JoinKeyInputWorkspace, 2> inputs;

    explicit JoinKeyWorkspace(std::pmr::memory_resource &scratch)
        : inputs{JoinKeyInputWorkspace{scratch}, JoinKeyInputWorkspace{scratch}} {}
};

struct JoinResultRecord {
    std::array<row_id_t, 2> input_positions;
    row_id_t output_id;
};

template <typename Function>
void for_each_change(const util::index<> *ids, Function &&function) {
    if (ids != nullptr)
        for (const auto id : *ids)
            std::invoke(function, static_cast<row_id_t>(id));
}

class JoinState {
  public:
    explicit JoinState(allocator memory) : memory_{memory} {}
    JoinState(const JoinState &) = delete;
    ~JoinState() { clear(); }

    void clear() {
        auto &memory = memory_.memory_resource();
        for (auto &input : inputs_)
            input.clear(memory_);
        if (result_layout_.item)
            results_.release_with(result_positions_, *result_layout_.item, memory,
                                  [&](void *record) { result_layout_.destroy(record); });
        result_positions_.release(memory);
        result_index_.release(memory);
        result_layout_.reset();
        association_domain_.reset();
        changed_left_rows_.release(memory);
        changed_right_rows_.release(memory);
    }

    template <typename Output>
    void evaluate(const In<TSF<LEFT_SCHEMA>> &left, const In<TSF<RIGHT_SCHEMA>> &right,
                  const JoinDefinition &definition, const Output &output,
                  std::pmr::memory_resource &scratch) {
        auto key_workspace = JoinKeyWorkspace{scratch};
        auto work = JoinWork{scratch, {left.extension_descriptor(), right.extension_descriptor()}};
        const auto initialize_output = !output.valid();
        if (initialize_output) {
            clear();
            work.initialize_view = view_output<Output>;
            work.initial_load = true;
            if constexpr (!view_output<Output>)
                output.clear();
            initialize(left, right, definition, output, scratch, key_workspace, work);
            if constexpr (view_output<Output>) {
                bind_view(left, right, definition, true, output);
                const auto domain_input = *definition.preserved_domain_input;
                publish_view_fields(definition, inputs_[domain_input], output, work,
                                    inputs_[domain_input].source_rows);
            }
        } else {
            apply_changes(left, right, definition, output, scratch, key_workspace, work);
        }
    }

  private:
    template <typename Output>
    static constexpr bool view_output = requires(const Output &output) {
        output.bind_projection(std::declval<const In<TSF<LEFT_SCHEMA>> &>(), std::span<const std::size_t>{});
    };

    struct MatchLinks {
        row_id_t previous{no_row};
        row_id_t next{no_row};
    };

    struct AssociationLinks {
        row_id_t previous{no_row};
        row_id_t next{no_row};
    };

    struct ResultLinks {
        result_position_t previous{no_result_position};
        result_position_t next{no_result_position};
    };

    struct ResultRecordLayout {
        static constexpr auto missing = std::numeric_limits<std::size_t>::max();

        std::array<bool, 2> has_links{};
        std::array<std::size_t, 2> links_offsets{missing, missing};
        std::optional<util::runtime_item_layout> item;

        void configure(std::array<bool, 2> links) {
            assert(!item);
            has_links = links;
            auto size = sizeof(JoinResultRecord);
            auto alignment = alignof(JoinResultRecord);
            for (auto input_index = std::size_t{}; input_index != links.size(); ++input_index)
                if (has_links[input_index])
                    links_offsets[input_index] = append<ResultLinks>(size, alignment);
            item.emplace(size, alignment);
        }

        void reset() noexcept {
            has_links = {};
            links_offsets = {missing, missing};
            item.reset();
        }

        void construct(void *memory, JoinPair pair, row_id_t output_id) const noexcept {
            std::construct_at(static_cast<JoinResultRecord *>(memory), JoinResultRecord{pair.input_rows, output_id});
            for (auto input_index = std::size_t{}; input_index != has_links.size(); ++input_index)
                if (has_links[input_index])
                    std::construct_at(address<ResultLinks>(memory, links_offsets[input_index]), ResultLinks{});
        }

        void destroy(void *memory) const noexcept {
            for (auto input_index = has_links.size(); input_index != 0; --input_index)
                if (has_links[input_index - 1])
                    std::destroy_at(field<ResultLinks>(memory, links_offsets[input_index - 1]));
            std::destroy_at(static_cast<JoinResultRecord *>(memory));
        }

        JoinPair pair(const void *memory) const noexcept {
            return JoinPair{static_cast<const JoinResultRecord *>(memory)->input_positions[0],
                            static_cast<const JoinResultRecord *>(memory)->input_positions[1]};
        }
        ResultLinks &links(void *memory, std::size_t input_index) const noexcept {
            return *field<ResultLinks>(memory, links_offsets[input_index]);
        }
        const ResultLinks &links(const void *memory, std::size_t input_index) const noexcept {
            return *field<ResultLinks>(memory, links_offsets[input_index]);
        }

      private:
        template <typename T> static std::size_t append(std::size_t &size, std::size_t &alignment) noexcept {
            alignment = std::max(alignment, alignof(T));
            size = (size + alignof(T) - 1) & ~(alignof(T) - 1);
            const auto offset = size;
            size += sizeof(T);
            return offset;
        }
        template <typename T> static T *address(void *memory, std::size_t offset) noexcept {
            assert(offset != missing);
            return reinterpret_cast<T *>(static_cast<std::byte *>(memory) + offset);
        }
        template <typename T> static T *field(void *memory, std::size_t offset) noexcept {
            assert(offset != missing);
            return std::launder(reinterpret_cast<T *>(static_cast<std::byte *>(memory) + offset));
        }
        template <typename T> static const T *field(const void *memory, std::size_t offset) noexcept {
            assert(offset != missing);
            return std::launder(reinterpret_cast<const T *>(static_cast<const std::byte *>(memory) + offset));
        }
    };

    struct InputRecordLayout {
        static constexpr auto missing = std::numeric_limits<std::size_t>::max();

        struct Configuration {
            bool match_links{};
            bool match_count{};
            bool result_head{};
            bool association_contributor{};
            bool association_links{};
            bool association_head{};
            bool association_domain{};
        };

        bool has_match_links{};
        bool has_match_count{};
        bool has_result_head{};
        bool has_association_contributor{};
        bool has_association_links{};
        bool has_association_head{};
        bool has_association_domain{};
        std::size_t match_links_offset{missing};
        std::size_t match_count_offset{missing};
        std::size_t result_head_offset{missing};
        std::size_t association_contributor_offset{missing};
        std::size_t association_links_offset{missing};
        std::size_t association_head_offset{missing};
        std::size_t association_domain_offset{missing};
        std::optional<util::runtime_item_layout> item;

        void configure(Configuration configuration) {
            assert(!item);
            has_match_links = configuration.match_links;
            has_match_count = configuration.match_count;
            has_result_head = configuration.result_head;
            has_association_contributor = configuration.association_contributor;
            has_association_links = configuration.association_links;
            has_association_head = configuration.association_head;
            has_association_domain = configuration.association_domain;
            auto size = sizeof(row_id_t);
            auto alignment = alignof(row_id_t);
            if (has_match_links)
                match_links_offset = append<MatchLinks>(size, alignment);
            if (has_match_count)
                match_count_offset = append<std::uint32_t>(size, alignment);
            if (has_result_head)
                result_head_offset = append<result_position_t>(size, alignment);
            if (has_association_contributor)
                association_contributor_offset = append<row_id_t>(size, alignment);
            if (has_association_links)
                association_links_offset = append<AssociationLinks>(size, alignment);
            if (has_association_head)
                association_head_offset = append<row_id_t>(size, alignment);
            if (has_association_domain)
                association_domain_offset = append<row_id_t>(size, alignment);
            item.emplace(size, alignment);
        }

        void reset() noexcept {
            has_match_links = false;
            has_match_count = false;
            has_result_head = false;
            has_association_contributor = false;
            has_association_links = false;
            has_association_head = false;
            has_association_domain = false;
            match_links_offset = missing;
            match_count_offset = missing;
            result_head_offset = missing;
            association_contributor_offset = missing;
            association_links_offset = missing;
            association_head_offset = missing;
            association_domain_offset = missing;
            item.reset();
        }

        void construct(void *memory, row_id_t source_id) const noexcept {
            std::construct_at(static_cast<row_id_t *>(memory), source_id);
            if (has_match_links)
                std::construct_at(address<MatchLinks>(memory, match_links_offset), MatchLinks{});
            if (has_match_count)
                std::construct_at(address<std::uint32_t>(memory, match_count_offset), std::uint32_t{});
            if (has_result_head)
                std::construct_at(address<result_position_t>(memory, result_head_offset), no_result_position);
            if (has_association_contributor)
                std::construct_at(address<row_id_t>(memory, association_contributor_offset), no_row);
            if (has_association_links)
                std::construct_at(address<AssociationLinks>(memory, association_links_offset), AssociationLinks{});
            if (has_association_head)
                std::construct_at(address<row_id_t>(memory, association_head_offset), no_row);
            if (has_association_domain)
                std::construct_at(address<row_id_t>(memory, association_domain_offset), no_row);
        }

        void destroy(void *memory) const noexcept {
            if (has_association_domain)
                std::destroy_at(field<row_id_t>(memory, association_domain_offset));
            if (has_association_head)
                std::destroy_at(field<row_id_t>(memory, association_head_offset));
            if (has_association_links)
                std::destroy_at(field<AssociationLinks>(memory, association_links_offset));
            if (has_association_contributor)
                std::destroy_at(field<row_id_t>(memory, association_contributor_offset));
            if (has_result_head)
                std::destroy_at(field<result_position_t>(memory, result_head_offset));
            if (has_match_count)
                std::destroy_at(field<std::uint32_t>(memory, match_count_offset));
            if (has_match_links)
                std::destroy_at(field<MatchLinks>(memory, match_links_offset));
            std::destroy_at(static_cast<row_id_t *>(memory));
        }

        row_id_t &source_id(void *memory) const noexcept { return *static_cast<row_id_t *>(memory); }
        const row_id_t &source_id(const void *memory) const noexcept { return *static_cast<const row_id_t *>(memory); }
        MatchLinks &match_links(void *memory) const noexcept { return *field<MatchLinks>(memory, match_links_offset); }
        const MatchLinks &match_links(const void *memory) const noexcept {
            return *field<MatchLinks>(memory, match_links_offset);
        }
        std::uint32_t &match_count(void *memory) const noexcept {
            return *field<std::uint32_t>(memory, match_count_offset);
        }
        const std::uint32_t &match_count(const void *memory) const noexcept {
            return *field<std::uint32_t>(memory, match_count_offset);
        }
        result_position_t &result_head(void *memory) const noexcept {
            return *field<result_position_t>(memory, result_head_offset);
        }
        const result_position_t &result_head(const void *memory) const noexcept {
            return *field<result_position_t>(memory, result_head_offset);
        }
        row_id_t &association_contributor(void *memory) const noexcept {
            return *field<row_id_t>(memory, association_contributor_offset);
        }
        const row_id_t &association_contributor(const void *memory) const noexcept {
            return *field<row_id_t>(memory, association_contributor_offset);
        }
        AssociationLinks &association_links(void *memory) const noexcept {
            return *field<AssociationLinks>(memory, association_links_offset);
        }
        const AssociationLinks &association_links(const void *memory) const noexcept {
            return *field<AssociationLinks>(memory, association_links_offset);
        }
        row_id_t &association_head(void *memory) const noexcept {
            return *field<row_id_t>(memory, association_head_offset);
        }
        const row_id_t &association_head(const void *memory) const noexcept {
            return *field<row_id_t>(memory, association_head_offset);
        }
        row_id_t &association_domain(void *memory) const noexcept {
            return *field<row_id_t>(memory, association_domain_offset);
        }
        const row_id_t &association_domain(const void *memory) const noexcept {
            return *field<row_id_t>(memory, association_domain_offset);
        }

      private:
        template <typename T> static std::size_t append(std::size_t &size, std::size_t &alignment) noexcept {
            alignment = std::max(alignment, alignof(T));
            size = (size + alignof(T) - 1) & ~(alignof(T) - 1);
            const auto offset = size;
            size += sizeof(T);
            return offset;
        }

        template <typename T> static T *field(void *memory, std::size_t offset) noexcept {
            assert(offset != missing);
            return std::launder(reinterpret_cast<T *>(static_cast<std::byte *>(memory) + offset));
        }
        template <typename T> static const T *field(const void *memory, std::size_t offset) noexcept {
            assert(offset != missing);
            return std::launder(reinterpret_cast<const T *>(static_cast<const std::byte *>(memory) + offset));
        }
        template <typename T> static T *address(void *memory, std::size_t offset) noexcept {
            assert(offset != missing);
            return reinterpret_cast<T *>(static_cast<std::byte *>(memory) + offset);
        }
    };

    struct InputState {
        JoinKeyColumnStorage *key_columns{};
        std::size_t key_count{};
        bool tracks_match_count{};
        bool keys_unique{};
        bool nulls_equal{};
        InputRecordLayout record_layout;
        util::occupancy_index cache_rows;
        util::occupancy_index source_rows;
        util::runtime_sparse_bunch records;
        util::sparse_bunch<row_id_t> source_positions;
        JoinRowIds key_rows;
        util::linear_hash_table matching_index;
        bool uses_result_links{};

        void configure_keys(const JoinInputDefinition &definition, bool equal_nulls, allocator memory) {
            const auto count = definition.keys.size();
            if (key_columns != nullptr) {
                assert(key_count == count);
                return;
            }
            keys_unique = definition.keys_unique;
            nulls_equal = equal_nulls;
            if (count == 0)
                return;
            auto *columns = static_cast<JoinKeyColumnStorage *>(
                memory.allocate_bytes(sizeof(JoinKeyColumnStorage) * count, alignof(JoinKeyColumnStorage)));
            auto constructed = std::size_t{};
            auto configured = std::size_t{};
            try {
                for (; constructed != count; ++constructed)
                    std::construct_at(columns + constructed);
                for (auto index = std::size_t{}; index != count; ++index) {
                    const auto field_index = definition.keys[index];
                    visit_cell_type(*definition.schema->field(field_index).type, [&](auto cell) {
                        using Cell = typename decltype(cell)::type;
                        if constexpr (std::same_as<Cell, i64> || std::same_as<Cell, string> ||
                                      std::same_as<Cell, symbol>)
                            configure_join_key_column<Cell>(columns[index], field_index, memory);
                        else
                            throw WiringError{"frame::join matching columns must be i64, string, or symbol"};
                    });
                    ++configured;
                }
            } catch (...) {
                for (auto index = std::size_t{}; index != configured; ++index)
                    columns[index].release(memory);
                for (auto index = std::size_t{}; index != constructed; ++index)
                    std::destroy_at(columns + index);
                memory.deallocate_bytes(columns, sizeof(JoinKeyColumnStorage) * count,
                                        alignof(JoinKeyColumnStorage));
                throw;
            }
            key_columns = columns;
            key_count = count;
        }

        void bind_key_columns(const FrameReadStorage &input_storage, JoinKeyInputWorkspace &workspace) const {
            auto &columns = workspace.columns;
            auto &groups = workspace.groups;
            columns.clear();
            groups.clear();
            columns.reserve(key_count);
            for (auto key_index = std::size_t{}; key_index != key_count; ++key_index) {
                const auto binding = input_storage.column(key_columns[key_index].column);
                columns.emplace_back(BoundJoinKeyColumn{key_index, binding});
            }

            std::ranges::sort(columns, [](const auto &left, const auto &right) {
                if (left.binding.physical_rows != right.binding.physical_rows)
                    return std::less<const NativeRowSlots *>{}(left.binding.physical_rows,
                                                               right.binding.physical_rows);
                return std::less<const void *>{}(left.binding.visible_rows.identity,
                                                 right.binding.visible_rows.identity);
            });

            for (auto first = std::size_t{}; first != columns.size();) {
                auto end = first + 1;
                const auto *physical_rows = columns[first].binding.physical_rows;
                const auto domain = columns[first].binding.visible_rows.identity;
                while (end != columns.size() && columns[end].binding.physical_rows == physical_rows &&
                       columns[end].binding.visible_rows.identity == domain)
                    ++end;

                const auto native = physical_rows != nullptr &&
                                    std::ranges::all_of(columns.begin() + first, columns.begin() + end,
                                                        [](const auto &column) {
                                                            return column.binding.native != nullptr;
                                                        });
                groups.push_back({first, end, physical_rows, native});
                first = end;
            }
        }

        void set_key_batch(JoinKeyInputWorkspace &workspace, std::span<const row_id_t> ids, allocator memory) {
            auto positions = std::span<row_id_t>{workspace.positions}.first(ids.size());
            for (auto index = std::size_t{}; index != ids.size(); ++index) {
                positions[index] = position(ids[index]);
                assert(positions[index] != no_row);
            }
            for (const auto &group : workspace.groups) {
                assert(group.native);
                auto slots = std::span<row_id_t>{workspace.owner_slots}.first(ids.size());
                for (auto index = std::size_t{}; index != ids.size(); ++index)
                    slots[index] = group.physical_rows->slot_of(ids[index]);
                for (auto column_index = group.first_column; column_index != group.end_column; ++column_index) {
                    const auto &bound = workspace.columns[column_index];
                    auto &column = key_columns[bound.key_index];
                    column.set_native(positions, slots, bound.binding.native, memory);
                }
            }
        }

        void compare_key_batch(JoinKeyInputWorkspace &workspace, std::span<const row_id_t> ids,
                               std::span<std::uint8_t> equal) const {
            assert(ids.size() == equal.size());
            auto positions = std::span<row_id_t>{workspace.positions}.first(ids.size());
            for (auto index = std::size_t{}; index != ids.size(); ++index) {
                positions[index] = position(ids[index]);
                assert(positions[index] != no_row);
            }
            for (const auto &group : workspace.groups) {
                assert(group.native);
                auto slots = std::span<row_id_t>{workspace.owner_slots}.first(ids.size());
                for (auto index = std::size_t{}; index != ids.size(); ++index)
                    slots[index] = group.physical_rows->slot_of(ids[index]);
                for (auto column_index = group.first_column; column_index != group.end_column; ++column_index) {
                    const auto &bound = workspace.columns[column_index];
                    const auto &column = key_columns[bound.key_index];
                    column.compare_native(positions, slots, bound.binding.native, equal);
                }
            }
        }

        void read_keys(const FrameReadStorage &input_storage, JoinKeyInputWorkspace &workspace, allocator memory) {
            bind_key_columns(input_storage, workspace);
            auto count = std::size_t{};
            input_storage.rows.each([&](row_id_t id) {
                workspace.ids[count++] = id;
                if (count != join_block_capacity)
                    return;
                set_key_batch(workspace, std::span<const row_id_t>{workspace.ids}.first(count), memory);
                count = 0;
            });
            if (count != 0)
                set_key_batch(workspace, std::span<const row_id_t>{workspace.ids}.first(count), memory);
        }

        void clear(allocator memory) {
            auto &resource = memory.memory_resource();
            for (auto index = std::size_t{}; index != key_count; ++index)
                key_columns[index].release(memory);
            if (key_columns != nullptr) {
                for (auto index = std::size_t{}; index != key_count; ++index)
                    std::destroy_at(key_columns + index);
                memory.deallocate_bytes(key_columns, sizeof(JoinKeyColumnStorage) * key_count,
                                        alignof(JoinKeyColumnStorage));
                key_columns = nullptr;
                key_count = 0;
            }
            if (record_layout.item)
                records.release_with(cache_rows, *record_layout.item, resource,
                                     [&](void *record) { record_layout.destroy(record); });
            source_positions.release(source_rows, resource);
            cache_rows.release(resource);
            source_rows.release(resource);
            key_rows.release(resource);
            matching_index.release(resource);
            record_layout.reset();
            tracks_match_count = false;
            keys_unique = false;
            nulls_equal = false;
            uses_result_links = false;
        }

        row_id_t position(row_id_t id) const noexcept {
            return source_rows.contains(id) ? source_positions[id] : no_row;
        }

        row_id_t source_id(row_id_t position) const noexcept {
            return cache_rows.contains(position)
                       ? record_layout.source_id(records.get(position, *record_layout.item))
                       : no_row;
        }

        void configure_records(InputRecordLayout::Configuration configuration) {
            configuration.match_links = key_count != 0 && !keys_unique;
            configuration.match_count = tracks_match_count;
            record_layout.configure(configuration);
        }

        row_id_t add_source(row_id_t id, allocator memory) {
            auto &resource = memory.memory_resource();
            const auto position = cache_rows.acquire(resource);
            auto release_position = util::scope_exit{[&]() noexcept { cache_rows.reset(position); }};
            const auto inserted = source_rows.set(id, resource);
            assert(inserted);
            static_cast<void>(inserted);
            auto release_source = util::scope_exit{[&]() noexcept { source_rows.reset(id); }};
            source_positions.emplace_at(id, resource, position);
            auto erase_source_position = util::scope_exit{[&]() noexcept {
                source_positions.erase_at(id, resource);
            }};
            records.emplace_at_with(position, *record_layout.item, resource,
                                    [&](void *record) { record_layout.construct(record, id); });
            release_position.release();
            release_source.release();
            erase_source_position.release();
            return position;
        }

        void remove_source(row_id_t id, allocator memory) noexcept {
            if (!source_rows.reset(id))
                return;
            const auto position = source_positions[id];
            source_positions.erase_at(id, memory.memory_resource());
            records.erase_at_with(position, *record_layout.item, memory.memory_resource(),
                                  [&](void *record) { record_layout.destroy(record); });
            cache_rows.reset(position);
        }

        template <typename Input>
        void apply_remappings(const Input &input, allocator memory, std::pmr::memory_resource &scratch) {
            auto remapped_positions = JoinRowIds{};
            input.for_each_row_id_remapping([&](row_id_t old_id, row_id_t new_id) {
                if (old_id == new_id) {
                    return;
                }
                const auto position = this->position(old_id);
                if (position == no_row)
                    return;
                const auto inserted = remapped_positions.set(position, scratch);
                assert(inserted);
                static_cast<void>(inserted);
                source_rows.reset(old_id);
                source_positions.erase_at(old_id, memory.memory_resource());
                record_layout.source_id(records.get(position, *record_layout.item)) = new_id;
            });
            for (const auto position : remapped_positions) {
                const auto new_id = record_layout.source_id(records.get(position, *record_layout.item));
                const auto inserted = source_rows.set(new_id, memory.memory_resource());
                assert(inserted);
                static_cast<void>(inserted);
                auto release_source = util::scope_exit{[&]() noexcept { source_rows.reset(new_id); }};
                source_positions.emplace_at(new_id, memory.memory_resource(), position);
                release_source.release();
            }
        }

        bool key_has_null(row_id_t id) const noexcept {
            for (auto index = std::size_t{}; index != key_count; ++index)
                if (!key_columns[index].contains(id))
                    return true;
            return false;
        }

        bool key_matchable(row_id_t position) const noexcept { return nulls_equal || !key_has_null(position); }

        void accumulate_key_hashes(std::span<const row_id_t> positions, std::span<std::size_t> hashes) const {
            assert(positions.size() == hashes.size());
            for (auto index = std::size_t{}; index != key_count; ++index)
                key_columns[index].accumulate_hashes(positions, hashes);
        }

        std::size_t key_hash(row_id_t id) const {
            auto result = std::size_t{};
            for (auto index = std::size_t{}; index != key_count; ++index)
                result ^= key_columns[index].value_hash(id) + std::size_t{0x9e3779b9} + (result << 6) + (result >> 2);
            return result;
        }

        bool key_equals(row_id_t id, const InputState &other, row_id_t other_id) const {
            assert(key_count == other.key_count);
            for (auto index = std::size_t{}; index != key_count; ++index)
                if (!key_columns[index].value_equals(id, other.key_columns[index], other_id))
                    return false;
            return true;
        }

        void insert_key(row_id_t position, bool matchable, allocator memory,
                        std::optional<std::size_t> batch_hash = std::nullopt) {
            if (key_count == 0)
                return;
            auto &resource = memory.memory_resource();
            const auto inserted = key_rows.set(position, resource);
            assert(inserted);
            static_cast<void>(inserted);
            auto release_key_row = util::scope_exit{[&]() noexcept { key_rows.reset(position); }};
            if (!matchable) {
                release_key_row.release();
                return;
            }

            if (batch_hash)
                link_match(position, memory, *batch_hash);
            else
                link_match(position, memory);
            release_key_row.release();
        }

        row_id_t find_matching_position(const InputState &query, row_id_t query_id, bool matchable) const {
            if (!matchable)
                return no_row;
            const auto hash = static_cast<util::linear_hash_table::hash_type>(query.key_hash(query_id));
            return find_matching_position(query, query_id, hash);
        }

        row_id_t find_matching_position(const InputState &query, row_id_t query_id,
                                        util::linear_hash_table::hash_type hash) const {
            const auto position = matching_index.find(hash, [&](row_id_t candidate) {
                return key_equals(candidate, query, query_id);
            });
            return position.value_or(no_row);
        }

        row_id_t matching_representative(const InputState &query, row_id_t query_id, bool matchable) const {
            return find_matching_position(query, query_id, matchable);
        }

        void link_match(row_id_t id, allocator memory) {
            const auto hash = static_cast<util::linear_hash_table::hash_type>(key_hash(id));
            link_match(id, memory, hash);
        }

        void link_match(row_id_t id, allocator memory, util::linear_hash_table::hash_type hash) {
            auto &resource = memory.memory_resource();
            const auto existing = find_matching_position(*this, id, hash);
            if (keys_unique) {
                assert(existing == no_row);
                matching_index.insert(hash, id, resource);
                return;
            }

            if (existing == no_row) {
                matching_index.insert(hash, id, resource);
                return;
            }

            auto &links = record_layout.match_links(records.get(id, *record_layout.item));
            auto &existing_links = record_layout.match_links(records.get(existing, *record_layout.item));
            const auto next = existing_links.next;
            links = MatchLinks{existing, next};
            existing_links.next = id;
            if (next != no_row)
                record_layout.match_links(records.get(next, *record_layout.item)).previous = id;
        }

        void unlink_match(row_id_t id, allocator memory) {
            auto &resource = memory.memory_resource();
            if (!key_matchable(id))
                return;
            const auto hash = static_cast<util::linear_hash_table::hash_type>(key_hash(id));
            if (keys_unique) {
                const auto removed = matching_index.erase(hash, id, resource);
                assert(removed);
                static_cast<void>(removed);
                return;
            }

            auto &links = record_layout.match_links(records.get(id, *record_layout.item));
            if (links.previous == no_row) {
                if (links.next == no_row)
                    matching_index.erase(hash, id, resource);
                else {
                    matching_index.erase(hash, id, resource);
                    matching_index.insert(hash, links.next, resource);
                    record_layout.match_links(records.get(links.next, *record_layout.item)).previous = no_row;
                }
            } else {
                record_layout.match_links(records.get(links.previous, *record_layout.item)).next = links.next;
            }
            if (links.next != no_row)
                record_layout.match_links(records.get(links.next, *record_layout.item)).previous = links.previous;
            links = {};
        }

        void erase_key_storage(row_id_t position, allocator memory) {
            for (auto index = std::size_t{}; index != key_count; ++index)
                key_columns[index].erase(position, memory);
            key_rows.reset(position);
        }

        void erase_key(row_id_t position, allocator memory) {
            if (!key_rows.contains(position))
                return;
            unlink_match(position, memory);
            erase_key_storage(position, memory);
        }

        std::uint32_t &match_count(row_id_t position) noexcept {
            return record_layout.match_count(records.get(position, *record_layout.item));
        }
        const std::uint32_t &match_count(row_id_t position) const noexcept {
            return record_layout.match_count(records.get(position, *record_layout.item));
        }

        std::uint32_t *find_match_count(row_id_t position) noexcept {
            return tracks_match_count ? std::addressof(match_count(position)) : nullptr;
        }

        result_position_t result_head(row_id_t position) const noexcept {
            return has_result_head() && cache_rows.contains(position)
                       ? record_layout.result_head(records.get(position, *record_layout.item))
                       : no_result_position;
        }

        bool has_result_head() const noexcept { return record_layout.has_result_head; }

        row_id_t association_contributor(row_id_t position) const noexcept {
            return record_layout.association_contributor(records.get(position, *record_layout.item));
        }

        void set_association_contributor(row_id_t position, row_id_t contributor) noexcept {
            record_layout.association_contributor(records.get(position, *record_layout.item)) = contributor;
        }

        AssociationLinks &association_links(row_id_t position) noexcept {
            return record_layout.association_links(records.get(position, *record_layout.item));
        }

        const AssociationLinks &association_links(row_id_t position) const noexcept {
            return record_layout.association_links(records.get(position, *record_layout.item));
        }

        row_id_t association_head(row_id_t position) const noexcept {
            return record_layout.association_head(records.get(position, *record_layout.item));
        }

        void set_association_head(row_id_t position, row_id_t domain) noexcept {
            record_layout.association_head(records.get(position, *record_layout.item)) = domain;
        }

        row_id_t association_domain(row_id_t position) const noexcept {
            return record_layout.association_domain(records.get(position, *record_layout.item));
        }

        void set_association_domain(row_id_t position, row_id_t domain) noexcept {
            record_layout.association_domain(records.get(position, *record_layout.item)) = domain;
        }

        template <typename Function>
        void for_each_matching_from(row_id_t id, Function &&function) const {
            if (id == no_row)
                return;
            do {
                std::invoke(function, id);
                if (keys_unique)
                    return;
                id = record_layout.match_links(records.get(id, *record_layout.item)).next;
            } while (id != no_row);
        }

        template <typename Function>
        void for_each_matching(const InputState &query, row_id_t query_id, bool matchable,
                               Function &&function) const {
            for_each_matching_from(find_matching_position(query, query_id, matchable),
                                   std::forward<Function>(function));
        }

        bool has_matching(const InputState &query, row_id_t query_id, bool matchable) const {
            return find_matching_position(query, query_id, matchable) != no_row;
        }
    };

    struct JoinWork {
        static constexpr auto output_capacity = join_block_capacity;
        static constexpr auto no_copy_column = std::numeric_limits<std::size_t>::max();

        struct ModifiedColumn {
            std::size_t output_column{};
            const util::index<> *rows{};
        };

        struct InputFieldUpdates {
            std::pmr::vector<ModifiedColumn> columns;

            explicit InputFieldUpdates(std::pmr::memory_resource &resource) : columns{&resource} {}
            InputFieldUpdates(const InputFieldUpdates &) = delete;
            InputFieldUpdates &operator=(const InputFieldUpdates &) = delete;

            void add(std::size_t output_column, const util::index<> *rows) {
                columns.push_back({output_column, rows});
            }
        };

        allocator memory;
        std::pmr::vector<JoinPair> pending_owned_pairs;
        std::pmr::vector<row_id_t> pending_erase_ids;
        JoinRowIds added_output_rows;
        JoinRowIds pending_view_rows;
        bool initialize_view{};
        bool initial_load{};
        std::array<row_id_t, output_capacity> output_ids;
        std::array<FrameReadStorage, 2> input_storage;
        std::pmr::vector<std::array<FrameColumnSource, 2>> copy_sources;
        std::pmr::vector<FrameColumnCopy> copy_columns;
        std::pmr::vector<std::size_t> copy_fields;
        std::pmr::vector<std::size_t> field_copy_columns;
        std::pmr::vector<std::array<std::uint64_t, (output_capacity + 63) / 64>> selection_words;
        std::pmr::vector<BatchSelection> selections;
        std::array<InputFieldUpdates, 2> input_field_updates;
        std::array<std::array<row_id_t, output_capacity>, 2> source_rows;
        std::optional<FrameCopy> copy;

        JoinWork(std::pmr::memory_resource &scratch, std::array<FrameReadStorage, 2> input_descriptors)
            : memory{scratch}, pending_owned_pairs{&scratch}, pending_erase_ids{&scratch},
              input_storage{input_descriptors},
              copy_sources{&scratch}, copy_columns{&scratch}, copy_fields{&scratch}, field_copy_columns{&scratch},
              selection_words{&scratch}, selections{&scratch},
              input_field_updates{InputFieldUpdates{scratch}, InputFieldUpdates{scratch}} {
        }

        JoinWork(const JoinWork &) = delete;
        JoinWork &operator=(const JoinWork &) = delete;

        template <typename Output>
        void prepare_copy(const JoinDefinition &definition, const Output &output, bool all_columns) {
            assert(!copy);

            if (all_columns) {
                if constexpr (view_output<Output>) {
                    copy_fields.assign(definition.computed_fields.begin(), definition.computed_fields.end());
                } else {
                    copy_fields.reserve(definition.fields.size());
                    for (auto field_index = std::size_t{}; field_index != definition.fields.size(); ++field_index)
                        if (definition.fields[field_index].writable)
                            copy_fields.push_back(field_index);
                }
            } else {
                const auto update_count = input_field_updates[0].columns.size() + input_field_updates[1].columns.size();
                copy_fields.reserve(std::min(definition.fields.size(), update_count));
                auto active_fields = std::pmr::vector<bool>(std::addressof(memory.memory_resource()));
                active_fields.resize(definition.fields.size());
                for (const auto &updates : input_field_updates)
                    for (const auto &column : updates.columns)
                        active_fields[column.output_column] = true;
                for (auto field_index = std::size_t{}; field_index != active_fields.size(); ++field_index)
                    if (active_fields[field_index])
                        copy_fields.push_back(field_index);
            }

            copy_columns.reserve(copy_fields.size());
            copy_sources.resize(copy_fields.size());
            field_copy_columns.assign(definition.fields.size(), no_copy_column);
            for (auto copy_index = std::size_t{}; copy_index != copy_fields.size(); ++copy_index) {
                const auto output_index = copy_fields[copy_index];
                const auto &field = definition.fields[output_index];
                auto &sources = copy_sources[copy_index];
                auto source_count = std::size_t{};
                for (auto input_index = std::size_t{}; input_index != 2; ++input_index)
                    if (field.sources[input_index])
                        sources[source_count++] = {static_cast<std::uint32_t>(input_index),
                                                   static_cast<std::uint32_t>(
                                                       field.sources[input_index]->column_index)};
                copy_columns.push_back({static_cast<std::uint32_t>(output_index),
                                        std::span<const FrameColumnSource>{sources.data(), source_count}});
                field_copy_columns[output_index] = copy_index;
            }
            selection_words.resize(copy_columns.size());
            selections.resize(copy_columns.size());
            begin_publication();
            copy.emplace(output.prepare_copy(input_storage, copy_columns));
        }

        std::size_t copy_column(std::size_t field) const noexcept { return field_copy_columns[field]; }

        void begin_publication() {
            std::ranges::fill(selection_words, std::array<std::uint64_t, (output_capacity + 63) / 64>{});
        }

        void select_copy_cell(std::size_t copy_column_index, std::size_t position) {
            assert(copy_column_index < selection_words.size() && position < output_capacity);
            selection_words[copy_column_index][position / 64] |= std::uint64_t{1} << (position % 64);
        }

        void select_copy_all(std::size_t copy_column_index, std::size_t count) {
            assert(copy_column_index < selection_words.size() && count <= output_capacity);
            auto &words = selection_words[copy_column_index];
            for (auto index = std::size_t{}; index != words.size(); ++index) {
                const auto first = index * 64;
                const auto bits = count > first ? std::min(std::size_t{64}, count - first) : 0;
                words[index] = bits == 64 ? std::numeric_limits<std::uint64_t>::max()
                                          : (bits == 0 ? 0 : (std::uint64_t{1} << bits) - 1);
            }
        }

        BatchSelection selection(std::size_t copy_column_index, std::size_t count) const {
            const auto &words = selection_words[copy_column_index];
            auto selected = std::size_t{};
            for (const auto word : words)
                selected += std::popcount(word);
            return selected == count ? BatchSelection{} : BatchSelection{words.data(), 0};
        }

    };

    struct InputChanges {
        JoinRowIds removed;
        JoinRowIds key_changed;
        JoinRowIds remapped_old_rows;
        JoinRowIds remapped_rows;
    };

    static row_id_t cached_position(const void *context, row_id_t id) noexcept {
        return static_cast<const InputState *>(context)->position(id);
    }

    static bool matchable(const InputState &input, row_id_t position, const JoinDefinition &definition) noexcept {
        return definition.options.nulls_equal || !input.key_has_null(position);
    }

    JoinResultRecord &result(result_position_t position) noexcept {
        return *static_cast<JoinResultRecord *>(results_.get(position, *result_layout_.item));
    }

    const JoinResultRecord &result(result_position_t position) const noexcept {
        return *static_cast<const JoinResultRecord *>(results_.get(position, *result_layout_.item));
    }

    JoinPair result_pair(result_position_t position) const noexcept {
        return result_layout_.pair(std::addressof(result(position)));
    }

    result_position_t find_result(JoinPair pair) const {
        const auto hash = static_cast<util::linear_hash_table::hash_type>(JoinPairHash{}(pair));
        const auto position = result_index_.find(hash, [&](result_position_t candidate) {
            return result_pair(candidate) == pair;
        });
        return position.value_or(no_result_position);
    }

    bool has_result(JoinPair pair, const JoinDefinition &definition) const {
        if (!association_domain_)
            return find_result(pair) != no_result_position;

        const auto domain_index = *association_domain_;
        const auto contributor_index = 1 - domain_index;
        const auto domain_position = pair.input_rows[domain_index];
        if (domain_position == no_row || !inputs_[domain_index].cache_rows.contains(domain_position))
            return false;
        const auto contributor_position = inputs_[domain_index].association_contributor(domain_position);
        if (pair.input_rows[contributor_index] != no_row)
            return contributor_position == pair.input_rows[contributor_index];
        return contributor_position == no_row &&
               ((definition.options.mode == JoinMode::left && domain_index == 0) ||
                (definition.options.mode == JoinMode::right && domain_index == 1));
    }

    bool has_associations() const noexcept { return association_domain_.has_value(); }

    void link_association(row_id_t domain_position, row_id_t contributor_position) noexcept {
        assert(association_domain_);
        const auto domain_index = *association_domain_;
        const auto contributor_index = 1 - domain_index;
        auto &domain = inputs_[domain_index];
        auto &contributor = inputs_[contributor_index];
        assert(domain.cache_rows.contains(domain_position));
        assert(contributor.cache_rows.contains(contributor_position));
        assert(domain.association_contributor(domain_position) == no_row);
        domain.set_association_contributor(domain_position, contributor_position);
        if (domain.keys_unique) {
            assert(contributor.association_domain(contributor_position) == no_row);
            contributor.set_association_domain(contributor_position, domain_position);
            return;
        }

        auto &links = domain.association_links(domain_position);
        const auto head = contributor.association_head(contributor_position);
        links = AssociationLinks{no_row, head};
        if (head != no_row)
            domain.association_links(head).previous = domain_position;
        contributor.set_association_head(contributor_position, domain_position);
    }

    template <typename Function>
    void for_each_associated_domain(row_id_t contributor_position, Function &&function) const {
        assert(association_domain_);
        const auto domain_index = *association_domain_;
        const auto contributor_index = 1 - domain_index;
        const auto &domain = inputs_[domain_index];
        const auto &contributor = inputs_[contributor_index];
        if (domain.keys_unique) {
            const auto domain_position = contributor.association_domain(contributor_position);
            if (domain_position != no_row)
                std::invoke(function, domain_position);
            return;
        }

        auto domain_position = contributor.association_head(contributor_position);
        while (domain_position != no_row) {
            const auto next = domain.association_links(domain_position).next;
            std::invoke(function, domain_position);
            domain_position = next;
        }
    }

    void unlink_association(row_id_t domain_position, JoinWork &work) {
        assert(association_domain_);
        const auto domain_index = *association_domain_;
        const auto contributor_index = 1 - domain_index;
        auto &domain = inputs_[domain_index];
        auto &contributor = inputs_[contributor_index];
        const auto contributor_position = domain.association_contributor(domain_position);
        if (contributor_position == no_row)
            return;

        if (domain.keys_unique) {
            assert(contributor.association_domain(contributor_position) == domain_position);
            contributor.set_association_domain(contributor_position, no_row);
        } else {
            auto &links = domain.association_links(domain_position);
            const auto previous = links.previous;
            const auto next = links.next;
            if (previous == no_row) {
                assert(contributor.association_head(contributor_position) == domain_position);
                contributor.set_association_head(contributor_position, next);
            } else {
                domain.association_links(previous).next = next;
            }
            if (next != no_row)
                domain.association_links(next).previous = previous;
            links = {};
        }
        domain.set_association_contributor(domain_position, no_row);
        if (!work.initial_load && domain.cache_rows.contains(domain_position))
            work.pending_view_rows.set(domain.source_id(domain_position), work.memory.memory_resource());
    }

    row_id_t result_output_id(result_position_t position) const noexcept {
        return result(position).output_id;
    }

    void add_reverse(std::size_t input_index, row_id_t position, result_position_t result_position) {
        auto &input = inputs_[input_index];
        auto *record = input.records.get(position, *input.record_layout.item);
        auto &head = input.record_layout.result_head(record);
        if (!input.uses_result_links) {
            assert(head == no_result_position);
            head = result_position;
            return;
        }

        auto &links = result_layout_.links(std::addressof(result(result_position)), input_index);
        links = ResultLinks{no_result_position, head};
        if (head != no_result_position)
            result_layout_.links(std::addressof(result(head)), input_index).previous = result_position;
        head = result_position;
    }

    void add_reverse(JoinPair pair, result_position_t result_position) {
        if (pair.input_rows[0] != no_row) {
            add_reverse(0, pair.input_rows[0], result_position);
            auto remove_left = util::scope_exit{[&]() noexcept {
                erase_reverse(0, pair.input_rows[0], result_position);
            }};
            if (pair.input_rows[1] != no_row)
                add_reverse(1, pair.input_rows[1], result_position);
            remove_left.release();
            return;
        }
        if (pair.input_rows[1] != no_row)
            add_reverse(1, pair.input_rows[1], result_position);
    }

    void erase_reverse(std::size_t input_index, row_id_t row_position, result_position_t result_position) {
        if (row_position == no_row)
            return;
        auto &input = inputs_[input_index];
        auto *record = input.records.get(row_position, *input.record_layout.item);
        auto &head = input.record_layout.result_head(record);
        if (!input.uses_result_links) {
            assert(head == result_position);
            head = no_result_position;
            return;
        }

        auto &links = result_layout_.links(std::addressof(result(result_position)), input_index);
        const auto previous = links.previous;
        const auto next = links.next;

        if (previous == no_result_position) {
            assert(head == result_position);
            if (next == no_result_position) {
                head = no_result_position;
            } else {
                head = next;
            }
        } else {
            result_layout_.links(std::addressof(result(previous)), input_index).next = next;
        }
        if (next != no_result_position)
            result_layout_.links(std::addressof(result(next)), input_index).previous = previous;
        links = {};
    }

    template <typename Function>
    void for_each_reverse(std::size_t input_index, row_id_t row_position, const JoinDefinition &definition,
                          Function &&function) const {
        const auto &input = inputs_[input_index];
        if (!input.cache_rows.contains(row_position))
            return;
        if (association_domain_) {
            const auto domain_index = *association_domain_;
            const auto contributor_index = 1 - domain_index;
            if (input_index == domain_index) {
                const auto contributor_position = input.association_contributor(row_position);
                if (contributor_position == no_row && definition.options.mode == JoinMode::inner)
                    return;
                auto pair = JoinPair{};
                pair.input_rows[domain_index] = row_position;
                pair.input_rows[contributor_index] = contributor_position;
                std::invoke(function, pair, input.source_id(row_position));
                return;
            }
            for_each_associated_domain(row_position, [&](row_id_t domain_position) {
                auto pair = JoinPair{};
                pair.input_rows[domain_index] = domain_position;
                pair.input_rows[contributor_index] = row_position;
                std::invoke(function, pair, inputs_[domain_index].source_id(domain_position));
            });
            return;
        }
        auto position = input.result_head(row_position);
        if (position == no_result_position)
            return;
        if (!input.uses_result_links) {
            std::invoke(function, result_pair(position), result_output_id(position));
            return;
        }
        while (position != no_result_position) {
            const auto next = result_layout_.links(std::addressof(result(position)), input_index).next;
            std::invoke(function, result_pair(position), result_output_id(position));
            position = next;
        }
    }

    template <typename Output>
    void remove_source_rows(const InputChanges &changes, std::size_t input_index,
                            const JoinDefinition &definition, const Output &output, JoinWork &work,
                            JoinRowIds &affected_other) {
        auto &input = inputs_[input_index];
        const auto other_index = 1 - input_index;
        auto visited_match_groups = JoinRowIds{};
        const auto emits_pairs = definition.options.mode != JoinMode::semi &&
                                 definition.options.mode != JoinMode::anti;
        const auto semi_or_anti = definition.options.mode == JoinMode::semi ||
                                  definition.options.mode == JoinMode::anti;
        for (const auto id : changes.removed) {
            if (changes.remapped_old_rows.contains(id))
                continue;
            const auto position = input.position(id);
            if (position == no_row)
                continue;

            if (input.key_rows.contains(position) &&
                (inputs_[other_index].tracks_match_count || definition.preserved_domain_input == other_index ||
                 (semi_or_anti && input_index == 1))) {
                auto &other = inputs_[other_index];
                const auto representative = other.matching_representative(
                    input, position, matchable(input, position, definition));
                const auto should_visit = !semi_or_anti || input_index != 1 ||
                                          (representative != no_row &&
                                           visited_match_groups.set(representative,
                                                                    work.memory.memory_resource()));
                if (should_visit)
                    other.for_each_matching_from(representative, [&](row_id_t other_position) {
                    affected_other.set(other_position, work.memory.memory_resource());
                    if (other.tracks_match_count && !semi_or_anti)
                        --other.match_count(other_position);
                });
            }

            if (emits_pairs) {
                if (association_domain_) {
                    if (input_index == *association_domain_)
                        unlink_association(position, work);
                    else
                        for_each_associated_domain(position, [&](row_id_t domain_position) {
                            unlink_association(domain_position, work);
                        });
                } else {
                    while (input.result_head(position) != no_result_position) {
                        const auto result_position = input.result_head(position);
                        erase_result(result_pair(result_position), output, work);
                    }
                }
            }
            input.erase_key(position, memory_);
            input.remove_source(id, memory_);
        }
    }

    bool result_required(JoinPair pair, const JoinDefinition &definition) const {
        const auto left_position = pair.input_rows[0];
        const auto right_position = pair.input_rows[1];
        return inputs_[0].cache_rows.contains(left_position) && inputs_[1].cache_rows.contains(right_position) &&
               inputs_[0].key_rows.contains(left_position) && inputs_[1].key_rows.contains(right_position) &&
               matchable(inputs_[0], left_position, definition) &&
               matchable(inputs_[1], right_position, definition) &&
               inputs_[0].key_equals(left_position, inputs_[1], right_position);
    }

    void reconcile_results(const JoinRowIds &structurally_changed_left,
                           const JoinRowIds &structurally_changed_right,
                           const JoinDefinition &definition, const auto &output, JoinWork &work) {
        const auto reconcile = [&](std::size_t input_index, const JoinRowIds &structurally_changed) {
            for (const auto row_position : structurally_changed)
                for_each_reverse(input_index, row_position, definition, [&](JoinPair pair, row_id_t) {
                    if (pair.input_rows[0] != no_row && pair.input_rows[1] != no_row &&
                        !result_required(pair, definition))
                        erase_result(pair, output, work);
                });
        };
        reconcile(0, structurally_changed_left);
        reconcile(1, structurally_changed_right);
    }

    bool output_member(const InputState &input, row_id_t position, const JoinDefinition &definition) const noexcept {
        if (position == no_row || !input.cache_rows.contains(position))
            return false;
        if (definition.options.mode == JoinMode::semi)
            return input.match_count(position) != 0;
        if (definition.options.mode == JoinMode::anti)
            return input.match_count(position) == 0;
        if (association_domain_ && std::addressof(input) == std::addressof(inputs_[*association_domain_])) {
            if (definition.options.mode == JoinMode::left || definition.options.mode == JoinMode::right)
                return true;
            return input.association_contributor(position) != no_row;
        }
        return input.result_head(position) != no_result_position;
    }

    template <typename Output>
    void sync_left_unmatched(row_id_t position, const JoinDefinition &definition,
                             const Output &output, JoinWork &work) {
        if (association_domain_ && *association_domain_ == 0 && definition.options.mode == JoinMode::left)
            return;
        const auto required = inputs_[0].match_count(position) == 0;

        const auto pair = JoinPair{position, no_row};
        if (required && !has_result(pair, definition))
            add_result(pair, definition, output, work);
        else if (!required)
            erase_result(pair, output, work);
    }

    template <typename Output>
    void sync_right_unmatched(row_id_t position, const JoinDefinition &definition,
                              const Output &output, JoinWork &work) {
        if (association_domain_ && *association_domain_ == 1 && definition.options.mode == JoinMode::right)
            return;
        const auto required = inputs_[1].match_count(position) == 0;
        const auto pair = JoinPair{no_row, position};
        if (required && !has_result(pair, definition))
            add_result(pair, definition, output, work);
        else if (!required)
            erase_result(pair, output, work);
    }

    void record_result(JoinPair pair, row_id_t output_id) {
        auto &memory = memory_.memory_resource();
        const auto position = result_positions_.acquire(memory);
        auto release_position = util::scope_exit{[&]() noexcept { result_positions_.reset(position); }};
        results_.emplace_at_with(position, *result_layout_.item, memory,
                                 [&](void *record) { result_layout_.construct(record, pair, output_id); });
        auto erase_record = util::scope_exit{[&]() noexcept {
            results_.erase_at_with(position, *result_layout_.item, memory,
                                   [&](void *record) { result_layout_.destroy(record); });
        }};
        const auto hash = static_cast<util::linear_hash_table::hash_type>(JoinPairHash{}(pair));
        result_index_.insert(hash, position, memory);
        auto erase_index = util::scope_exit{[&]() noexcept { result_index_.erase(hash, position, memory); }};
        add_reverse(pair, position);
        erase_index.release();
        erase_record.release();
        release_position.release();
    }

    template <typename Output>
    void publish_selected_block(const Output &output, JoinWork &work,
                                std::span<const row_id_t> ids, bool add_rows) {
        const auto count = ids.size();
        if (count == 0)
            return;
        assert(work.copy);
        const auto source_rows = std::array{
            std::span<const row_id_t>{work.source_rows[0].data(), count},
            std::span<const row_id_t>{work.source_rows[1].data(), count},
        };
        if (add_rows) {
            if constexpr (!view_output<Output>) {
                const auto block = FrameCopyBlock{source_rows, {}};
                output.add_batch(*work.copy, block, std::span<row_id_t>{work.output_ids.data(), count});
            } else {
                assert(false);
            }
            return;
        }

        for (auto index = std::size_t{}; index != work.copy_fields.size(); ++index)
            work.selections[index] = work.selection(index, count);
        const auto block = FrameCopyBlock{source_rows, work.selections};
        output.set_batch(*work.copy, block, ids);
    }

    template <typename Output>
    void flush_owned_results(const JoinDefinition &definition, const Output &output, JoinWork &work) {
        if (work.pending_owned_pairs.empty())
            return;

        flush_pending_erases(output, work);

        const auto count = work.pending_owned_pairs.size();
        if (!work.copy)
            work.prepare_copy(definition, output, true);
        for (auto position = std::size_t{}; position != count; ++position) {
            const auto &pair = work.pending_owned_pairs[position];
            for (auto input_index = std::size_t{}; input_index != 2; ++input_index)
                work.source_rows[input_index][position] = pair.input_rows[input_index] == no_row
                                                              ? no_row
                                                              : inputs_[input_index].source_id(
                                                                    pair.input_rows[input_index]);
        }
        publish_selected_block(output, work, std::span<const row_id_t>{work.output_ids.data(), count}, true);
        if (!work.initial_load)
            for (auto position = std::size_t{}; position != count; ++position)
                work.added_output_rows.set(work.output_ids[position], work.memory.memory_resource());
        for (auto position = std::size_t{}; position != count; ++position)
            record_result(work.pending_owned_pairs[position], work.output_ids[position]);
        work.pending_owned_pairs.clear();
    }

    template <typename Output, typename Input>
    void read_changes(const Input &input, std::size_t input_index, const JoinDefinition &definition,
                      std::pmr::memory_resource &scratch, InputChanges &result,
                      JoinWork &work) const {
        const auto &input_definition = definition.inputs[input_index];
        auto &field_updates = work.input_field_updates[input_index];
        for_each_change(input.changes().removed, [&](row_id_t id) {
            result.removed.set(id, scratch);
        });
        if (!input.valid())
            return;

        auto key_changes = std::pmr::vector<const util::index<> *>{&scratch};
        if (input.changes().added != nullptr)
            key_changes.push_back(input.changes().added);

        input.for_each_updated([&](item_id_t field) {
            if (field >= input_definition.fields.size())
                return;
            const auto index = static_cast<std::size_t>(field);
            const auto is_key = input_definition.fields[index].matching;
            const auto output_index = input_definition.output_fields[index];
            auto publish_field = false;
            if (output_index != std::numeric_limits<std::size_t>::max()) {
                const auto &output_field = definition.fields[output_index];
                if constexpr (view_output<Output>)
                    publish_field = output_field.computed && output_field.sources[input_index].has_value();
                else
                    publish_field = output_field.writable && output_field.sources[input_index].has_value();
            }
            if (!is_key && !publish_field)
                return;
            const auto column = input.input_data().item(field);
            const auto changes = input_definition.fields[index].changes(column);
            if (publish_field && changes.modified != nullptr) {
                field_updates.add(output_index, changes.modified);
            }
            if (is_key && changes.modified != nullptr)
                key_changes.push_back(changes.modified);
        });
        util::index<>::for_each_set_union(key_changes, [&](std::uint32_t id) {
            result.key_changed.set(id, scratch);
        });

        input.for_each_row_id_remapping([&](row_id_t old_id, row_id_t new_id) {
            result.removed.set(old_id, scratch);
            result.remapped_old_rows.set(old_id, scratch);
            result.remapped_rows.set(new_id, scratch);
        });
    }

    void insert_initial_keys(std::size_t input_index, const auto &input, const JoinDefinition &definition,
                             JoinKeyInputWorkspace &workspace) {
        auto &state = inputs_[input_index];
        if (state.key_count == 0)
            return;
        auto count = std::size_t{};
        const auto insert_batch = [&](std::size_t batch_size) {
            auto ids = std::span<const row_id_t>{workspace.ids}.first(batch_size);
            auto positions = std::span<row_id_t>{workspace.positions}.first(batch_size);
            for (auto index = std::size_t{}; index != batch_size; ++index)
                positions[index] = state.position(ids[index]);
            auto hashes = std::span<std::size_t>{workspace.hashes}.first(batch_size);
            std::ranges::fill(hashes, std::size_t{});
            state.accumulate_key_hashes(positions, hashes);
            for (auto index = std::size_t{}; index != batch_size; ++index)
                state.insert_key(positions[index], matchable(state, positions[index], definition), memory_,
                                 hashes[index]);
        };
        input.for_each_row([&](row_id_t id, std::size_t) {
            workspace.ids[count++] = id;
            if (count != join_block_capacity)
                return;
            insert_batch(count);
            count = 0;
        });
        if (count != 0)
            insert_batch(count);
    }

    template <typename Output>
    void initialize(const In<TSF<LEFT_SCHEMA>> &left, const In<TSF<RIGHT_SCHEMA>> &right,
                    const JoinDefinition &definition, const Output &output,
                    std::pmr::memory_resource &scratch, JoinKeyWorkspace &key_workspace, JoinWork &work) {
        const auto cross = definition.options.mode == JoinMode::cross;
        const auto emits_pairs = definition.options.mode != JoinMode::semi &&
                                 definition.options.mode != JoinMode::anti;
        const auto association_enabled = view_output<Output> && definition.preserved_domain_input.has_value() &&
                                         emits_pairs;
        if (association_enabled)
            association_domain_ = *definition.preserved_domain_input;
        inputs_[0].tracks_match_count =
            (definition.options.mode == JoinMode::left || definition.options.mode == JoinMode::full ||
             definition.options.mode == JoinMode::semi || definition.options.mode == JoinMode::anti) &&
            !(association_enabled && *association_domain_ == 0 && definition.options.mode == JoinMode::left);
        inputs_[1].tracks_match_count =
            (definition.options.mode == JoinMode::right || definition.options.mode == JoinMode::full) &&
            !(association_enabled && *association_domain_ == 1 && definition.options.mode == JoinMode::right);
        inputs_[0].configure_keys(definition.inputs[0], definition.options.nulls_equal, memory_);
        inputs_[1].configure_keys(definition.inputs[1], definition.options.nulls_equal, memory_);
        inputs_[0].uses_result_links = emits_pairs && !inputs_[1].keys_unique;
        inputs_[1].uses_result_links = emits_pairs && !inputs_[0].keys_unique;
        if (association_enabled) {
            const auto domain_index = *association_domain_;
            const auto contributor_index = 1 - domain_index;
            const auto domain_is_unique = inputs_[domain_index].keys_unique;
            inputs_[domain_index].configure_records({
                .association_contributor = true,
                .association_links = !domain_is_unique,
            });
            inputs_[contributor_index].configure_records({
                .association_head = !domain_is_unique,
                .association_domain = domain_is_unique,
            });
        } else {
            const auto owns_results = emits_pairs && !view_output<Output>;
            inputs_[0].configure_records({.result_head = owns_results});
            inputs_[1].configure_records({.result_head = owns_results});
        }
        if (emits_pairs && !view_output<Output>)
            result_layout_.configure({inputs_[0].uses_result_links, inputs_[1].uses_result_links});
        left.for_each_row([&](row_id_t id, std::size_t) { inputs_[0].add_source(id, memory_); });
        right.for_each_row([&](row_id_t id, std::size_t) { inputs_[1].add_source(id, memory_); });
        if (!cross) {
            inputs_[0].read_keys(left.extension_descriptor(), key_workspace.inputs[0], memory_);
            inputs_[1].read_keys(right.extension_descriptor(), key_workspace.inputs[1], memory_);
            insert_initial_keys(0, left, definition, key_workspace.inputs[0]);
            insert_initial_keys(1, right, definition, key_workspace.inputs[1]);
        }

        if (cross) {
            for (const auto left_position : inputs_[0].cache_rows)
                for (const auto right_position : inputs_[1].cache_rows)
                    add_result({left_position, right_position}, definition, output, work);
            if constexpr (!view_output<Output>)
                flush_owned_results(definition, output, work);
            return;
        }

        const auto tracks_existence = !emits_pairs;
        left.for_each_row([&](row_id_t left_id, std::size_t) {
            const auto left_position = inputs_[0].position(left_id);
            if (tracks_existence) {
                inputs_[0].match_count(left_position) = inputs_[1].has_matching(
                    inputs_[0], left_position, matchable(inputs_[0], left_position, definition));
                return;
            }
            auto count = std::uint32_t{};
            inputs_[1].for_each_matching(inputs_[0], left_position,
                                         matchable(inputs_[0], left_position, definition), [&](row_id_t right_position) {
                ++count;
                if (inputs_[1].tracks_match_count)
                    ++inputs_[1].match_count(right_position);
                if (emits_pairs)
                    add_result({left_position, right_position}, definition, output, work);
            });
            if (inputs_[0].tracks_match_count)
                inputs_[0].match_count(left_position) = count;
            if (definition.options.mode == JoinMode::left || definition.options.mode == JoinMode::full)
                sync_left_unmatched(left_position, definition, output, work);
        });
        if (definition.options.mode == JoinMode::right || definition.options.mode == JoinMode::full)
            right.for_each_row([&](row_id_t id, std::size_t) {
                sync_right_unmatched(inputs_[1].position(id), definition, output, work);
            });
        if constexpr (!view_output<Output>)
            flush_owned_results(definition, output, work);
    }

    template <typename Input>
    void update_key_rows(std::size_t input_index, const Input &input, const InputChanges &changes,
                         const JoinDefinition &definition, std::pmr::memory_resource &scratch,
                         JoinKeyInputWorkspace &workspace,
                         JoinRowIds &affected, JoinRowIds &affected_other, JoinRowIds &structurally_changed) {
        auto &state = inputs_[input_index];
        auto &other = inputs_[1 - input_index];
        const auto semi_or_anti = definition.options.mode == JoinMode::semi ||
                                  definition.options.mode == JoinMode::anti;
        auto visited_match_groups = JoinRowIds{};
        auto has_key_changes = false;
        for (const auto id : changes.key_changed) {
            if (!input.contains(id))
                continue;
            auto position = state.position(id);
            if (position == no_row) {
                position = state.add_source(id, memory_);
            }
            has_key_changes = true;
        }
        if (!has_key_changes)
            return;

        state.bind_key_columns(input.extension_descriptor(), workspace);
        auto count = std::size_t{};
        const auto process_batch = [&](std::size_t batch_size) {
            auto ids = std::span<const row_id_t>{workspace.ids}.first(batch_size);
            auto equal = std::span<std::uint8_t>{workspace.equal}.first(batch_size);
            std::ranges::fill(equal, std::uint8_t{1});
            state.compare_key_batch(workspace, ids, equal);
            auto positions = std::span<row_id_t>{workspace.positions}.first(batch_size);
            for (auto index = std::size_t{}; index != batch_size; ++index) {
                const auto position = positions[index];
                if (state.key_rows.contains(position) && equal[index] != 0)
                    continue;

                if (state.key_rows.contains(position) &&
                    (other.tracks_match_count || !semi_or_anti || input_index == 1)) {
                    const auto representative = other.matching_representative(
                        state, position, matchable(state, position, definition));
                    const auto should_visit = !semi_or_anti || input_index != 1 ||
                                              (representative != no_row &&
                                               visited_match_groups.set(representative, scratch));
                    if (should_visit)
                        other.for_each_matching_from(representative, [&](row_id_t other_position) {
                            affected_other.set(other_position, scratch);
                            if (other.tracks_match_count && !semi_or_anti)
                                --other.match_count(other_position);
                        });
                }
                affected.set(position, scratch);
                structurally_changed.set(position, scratch);
                if (state.tracks_match_count)
                    state.match_count(position) = 0;
            }
        };
        for (const auto id : changes.key_changed) {
            if (!input.contains(id))
                continue;
            workspace.ids[count++] = id;
            if (count == join_block_capacity) {
                process_batch(count);
                count = 0;
            }
        }
        if (count != 0)
            process_batch(count);
    }

    void install_key_rows(std::size_t input_index, const auto &input, const JoinDefinition &definition,
                          const JoinRowIds &structurally_changed, JoinKeyInputWorkspace &workspace) {
        if (inputs_[input_index].key_count == 0)
            return;
        auto &state = inputs_[input_index];
        auto count = std::size_t{};
        const auto process_batch = [&](std::size_t batch_size) {
            const auto ids = std::span<const row_id_t>{workspace.ids}.first(batch_size);
            auto positions = std::span<row_id_t>{workspace.positions}.first(batch_size);
            state.set_key_batch(workspace, ids, memory_);
            auto hashes = std::span<std::size_t>{workspace.hashes}.first(batch_size);
            std::ranges::fill(hashes, std::size_t{});
            state.accumulate_key_hashes(positions, hashes);
            for (auto index = std::size_t{}; index != batch_size; ++index) {
                const auto position = positions[index];
                state.insert_key(position, matchable(state, position, definition), memory_, hashes[index]);
            }
        };
        for (const auto position : structurally_changed) {
            const auto id = state.source_id(position);
            if (!input.contains(id))
                continue;
            state.erase_key(position, memory_);
            workspace.ids[count++] = id;
            if (count == join_block_capacity) {
                process_batch(count);
                count = 0;
            }
        }
        if (count != 0)
            process_batch(count);
    }

    void add_new_matches(const JoinRowIds &changed_left, const JoinRowIds &changed_right,
                         const JoinDefinition &definition, const auto &output, JoinWork &work,
                         JoinRowIds &affected_left,
                         JoinRowIds &affected_right) {
        const auto emits_pairs = definition.options.mode != JoinMode::semi &&
                                 definition.options.mode != JoinMode::anti;
        if (definition.options.mode == JoinMode::cross) {
            for (const auto left_position : changed_left) {
                if (!inputs_[0].cache_rows.contains(left_position))
                    continue;
                for (const auto right_position : inputs_[1].cache_rows)
                    add_result({left_position, right_position}, definition, output, work);
            }
            for (const auto right_position : changed_right) {
                if (!inputs_[1].cache_rows.contains(right_position))
                    continue;
                for (const auto left_position : inputs_[0].cache_rows) {
                    if (changed_left.contains(left_position))
                        continue;
                    add_result({left_position, right_position}, definition, output, work);
                }
            }
            return;
        }
        if (!emits_pairs) {
            for (const auto position : affected_left)
                if (inputs_[0].cache_rows.contains(position))
                    inputs_[0].match_count(position) = inputs_[1].has_matching(
                        inputs_[0], position, matchable(inputs_[0], position, definition));
            return;
        }
        for (const auto left_position : changed_left) {
            if (!inputs_[0].cache_rows.contains(left_position) || !inputs_[0].key_rows.contains(left_position))
                continue;
            auto count = std::uint32_t{};
            inputs_[1].for_each_matching(inputs_[0], left_position,
                                         matchable(inputs_[0], left_position, definition),
                                         [&](row_id_t right_position) {
                ++count;
                if (definition.options.mode == JoinMode::left || definition.options.mode == JoinMode::full)
                    erase_result({left_position, no_row}, output, work);
                if (definition.options.mode == JoinMode::right || definition.options.mode == JoinMode::full)
                    erase_result({no_row, right_position}, output, work);
                if (inputs_[1].tracks_match_count) {
                    ++inputs_[1].match_count(right_position);
                    affected_right.set(right_position, work.memory.memory_resource());
                }
                const auto pair = JoinPair{left_position, right_position};
                if (!has_result(pair, definition))
                    add_result(pair, definition, output, work);
            });
            if (inputs_[0].tracks_match_count)
                inputs_[0].match_count(left_position) = count;
        }
        for (const auto right_position : changed_right) {
            if (!inputs_[1].cache_rows.contains(right_position) || !inputs_[1].key_rows.contains(right_position))
                continue;
            auto count = std::uint32_t{};
            inputs_[0].for_each_matching(inputs_[1], right_position,
                                         matchable(inputs_[1], right_position, definition),
                                         [&](row_id_t left_position) {
                ++count;
                if (definition.options.mode == JoinMode::right || definition.options.mode == JoinMode::full)
                    erase_result({no_row, right_position}, output, work);
                if (changed_left.contains(left_position))
                    return;
                if (inputs_[0].tracks_match_count) {
                    ++inputs_[0].match_count(left_position);
                    affected_left.set(left_position, work.memory.memory_resource());
                }
                if (definition.options.mode == JoinMode::left || definition.options.mode == JoinMode::full)
                    erase_result({left_position, no_row}, output, work);
                const auto pair = JoinPair{left_position, right_position};
                if (!has_result(pair, definition))
                    add_result(pair, definition, output, work);
            });
            if (inputs_[1].tracks_match_count)
                inputs_[1].match_count(right_position) = count;
        }
    }

    template <typename Output>
    void apply_changes(const In<TSF<LEFT_SCHEMA>> &left, const In<TSF<RIGHT_SCHEMA>> &right,
                       const JoinDefinition &definition, const Output &output,
                       std::pmr::memory_resource &scratch, JoinKeyWorkspace &key_workspace, JoinWork &work) {
        auto left_delta = InputChanges{};
        auto right_delta = InputChanges{};
        read_changes<Output>(left, 0, definition, scratch, left_delta, work);
        read_changes<Output>(right, 1, definition, scratch, right_delta, work);
        changed_left_rows_.clear();
        changed_right_rows_.clear();
        auto affected_left = JoinRowIds{};
        auto affected_right = JoinRowIds{};
        auto structurally_changed_left = JoinRowIds{};
        auto structurally_changed_right = JoinRowIds{};

        remove_source_rows(left_delta, 0, definition, output, work, affected_right);
        remove_source_rows(right_delta, 1, definition, output, work, affected_left);
        flush_pending_erases(output, work);

        inputs_[0].apply_remappings(left, memory_, scratch);
        inputs_[1].apply_remappings(right, memory_, scratch);

        for (const auto id : left_delta.remapped_rows)
            if (left.contains(id))
                changed_left_rows_.set(id, memory_.memory_resource());
        for (const auto id : right_delta.remapped_rows)
            if (right.contains(id))
                changed_right_rows_.set(id, memory_.memory_resource());

        update_key_rows(0, left, left_delta, definition, scratch, key_workspace.inputs[0], affected_left, affected_right,
                        structurally_changed_left);
        update_key_rows(1, right, right_delta, definition, scratch, key_workspace.inputs[1], affected_right, affected_left,
                        structurally_changed_right);

        install_key_rows(0, left, definition, structurally_changed_left, key_workspace.inputs[0]);
        install_key_rows(1, right, definition, structurally_changed_right, key_workspace.inputs[1]);

        const auto mark_new_matches = [&](const JoinRowIds &changed, std::size_t input_index,
                                          JoinRowIds &affected_other) {
            auto &input = inputs_[input_index];
            auto &other = inputs_[1 - input_index];
            auto visited_match_groups = JoinRowIds{};
            const auto semi_or_anti = definition.options.mode == JoinMode::semi ||
                                      definition.options.mode == JoinMode::anti;
            if (semi_or_anti && input_index == 0)
                return;
            for (const auto position : changed) {
                if (!input.cache_rows.contains(position) || !input.key_rows.contains(position))
                    continue;
                const auto representative = other.matching_representative(
                    input, position, matchable(input, position, definition));
                if (semi_or_anti && representative != no_row &&
                    !visited_match_groups.set(representative, work.memory.memory_resource()))
                    continue;
                other.for_each_matching_from(representative, [&](row_id_t other_position) {
                    affected_other.set(other_position, work.memory.memory_resource());
                });
            }
        };
        mark_new_matches(structurally_changed_left, 0, affected_right);
        mark_new_matches(structurally_changed_right, 1, affected_left);

        const auto emits_pairs = definition.options.mode != JoinMode::semi &&
                                 definition.options.mode != JoinMode::anti;
        if (emits_pairs)
            reconcile_results(structurally_changed_left, structurally_changed_right, definition, output, work);
        add_new_matches(structurally_changed_left, structurally_changed_right, definition, output, work, affected_left,
                        affected_right);

        for (const auto position : affected_left)
            if (inputs_[0].cache_rows.contains(position))
                changed_left_rows_.set(inputs_[0].source_id(position), memory_.memory_resource());
        for (const auto position : affected_right)
            if (inputs_[1].cache_rows.contains(position))
                changed_right_rows_.set(inputs_[1].source_id(position), memory_.memory_resource());

        if (definition.options.mode == JoinMode::left || definition.options.mode == JoinMode::full)
            for (const auto position : affected_left)
                if (inputs_[0].cache_rows.contains(position))
                    sync_left_unmatched(position, definition, output, work);
        if (definition.options.mode == JoinMode::right || definition.options.mode == JoinMode::full)
            for (const auto position : affected_right)
                if (inputs_[1].cache_rows.contains(position))
                    sync_right_unmatched(position, definition, output, work);

        flush_pending_erases(output, work);

        if constexpr (!view_output<Output>)
            flush_owned_results(definition, output, work);

        if constexpr (view_output<Output>) {
            bind_view(left, right, definition, false, output);
            collect_added_view_rows(definition, output, work);
            const auto domain_input = *definition.preserved_domain_input;
            publish_view_fields(definition, inputs_[domain_input], output, work,
                                work.pending_view_rows);
        }

        publish_modified_fields<Output>(0, definition, output, work);
        publish_modified_fields<Output>(1, definition, output, work);
        work.pending_view_rows.clear();
    }

    template <typename Output>
    void add_result(JoinPair pair, const JoinDefinition &definition, const Output &output, JoinWork &work) {
        if constexpr (view_output<Output>) {
            assert(association_domain_);
            const auto domain_index = *association_domain_;
            const auto contributor_index = 1 - domain_index;
            const auto domain_position = pair.input_rows[domain_index];
            const auto contributor_position = pair.input_rows[contributor_index];
            if (contributor_position != no_row)
                link_association(domain_position, contributor_position);
            if (!work.initial_load)
                work.pending_view_rows.set(inputs_[domain_index].source_id(domain_position),
                                           work.memory.memory_resource());
            return;
        } else {
            flush_pending_erases(output, work);
            work.pending_owned_pairs.push_back(pair);
            if (work.pending_owned_pairs.size() == JoinWork::output_capacity)
                flush_owned_results(definition, output, work);
        }
    }

    template <typename Output>
    void flush_pending_erases(const Output &output, JoinWork &work) {
        if constexpr (!view_output<Output>) {
            if (work.pending_erase_ids.empty())
                return;
            output.erase_batch(std::span<const row_id_t>{work.pending_erase_ids});
            work.pending_erase_ids.clear();
        }
    }

    template <typename Output>
    void erase_result(JoinPair pair, const Output &output, JoinWork &work) {
        if (association_domain_) {
            const auto domain_index = *association_domain_;
            const auto contributor_index = 1 - domain_index;
            const auto domain_position = pair.input_rows[domain_index];
            if (domain_position == no_row || !inputs_[domain_index].cache_rows.contains(domain_position))
                return;
            const auto contributor_position = inputs_[domain_index].association_contributor(domain_position);
            if (contributor_position != pair.input_rows[contributor_index] || contributor_position == no_row)
                return;
            unlink_association(domain_position, work);
            return;
        }
        const auto position = find_result(pair);
        if (position == no_result_position)
            return;
        if constexpr (!view_output<Output>) {
            const auto output_id = result_output_id(position);
            work.pending_erase_ids.push_back(output_id);
            if (work.pending_erase_ids.size() == JoinWork::output_capacity)
                flush_pending_erases(output, work);
        }
        erase_reverse(0, pair.input_rows[0], position);
        erase_reverse(1, pair.input_rows[1], position);
        const auto hash = static_cast<util::linear_hash_table::hash_type>(JoinPairHash{}(pair));
        const auto erased = result_index_.erase(hash, position, memory_.memory_resource());
        assert(erased);
        static_cast<void>(erased);
        results_.erase_at_with(position, *result_layout_.item, memory_.memory_resource(),
                               [&](void *record) { result_layout_.destroy(record); });
        result_positions_.reset(position);
    }

    template <typename Output>
    void publish_modified_fields(std::size_t input_index, const JoinDefinition &definition,
                                 const Output &output, JoinWork &work) {
        const auto &field_updates = work.input_field_updates[input_index];
        if (field_updates.columns.empty())
            return;

        auto changed_columns = std::pmr::vector<const util::index<> *>{&work.memory.memory_resource()};
        changed_columns.reserve(field_updates.columns.size());
        for (const auto &column : field_updates.columns)
            changed_columns.push_back(column.rows);

        auto changed_output_fields = std::pmr::vector<std::size_t>{&work.memory.memory_resource()};
        changed_output_fields.reserve(field_updates.columns.size());
        auto size = std::size_t{};
        work.begin_publication();
        const auto flush = [&] {
            if (size == 0)
                return;
            publish_selected_block(output, work, std::span<const row_id_t>{work.output_ids.data(), size}, false);
            size = 0;
            work.begin_publication();
        };
        util::index<>::for_each_set_union(changed_columns, [&](row_id_t id) {
            const auto row_position = inputs_[input_index].position(id);
            if (row_position == no_row)
                return;

            changed_output_fields.clear();
            for (const auto &column : field_updates.columns) {
                if (!column.rows->contains(id))
                    continue;
                const auto output_index = column.output_column;
                changed_output_fields.push_back(output_index);
            }
            if (changed_output_fields.empty())
                return;

            for_each_reverse(input_index, row_position, definition, [&](JoinPair pair, row_id_t result_output) {
                auto output_id = row_id_t{};
                if constexpr (view_output<Output>) {
                    output_id = inputs_[*definition.preserved_domain_input].source_id(
                        pair.input_rows[*definition.preserved_domain_input]);
                    if (work.pending_view_rows.contains(output_id))
                        return;
                } else {
                    output_id = result_output;
                    if (work.added_output_rows.contains(output_id))
                        return;
                }
                const auto position = size;
                auto has_fields = false;
                for (const auto output_index : changed_output_fields) {
                    const auto &field = definition.fields[output_index];
                    if (input_index == 1 && pair.input_rows[0] != no_row && field.sources[0])
                        continue;
                    if (!work.copy)
                        work.prepare_copy(definition, output, false);
                    work.select_copy_cell(work.copy_column(output_index), position);
                    has_fields = true;
                }
                if (!has_fields)
                    return;
                work.output_ids[position] = output_id;
                for (auto source = std::size_t{}; source != 2; ++source)
                    work.source_rows[source][position] = pair.input_rows[source] == no_row
                                                              ? no_row
                                                              : inputs_[source].source_id(pair.input_rows[source]);
                ++size;
                if (size == JoinWork::output_capacity)
                    flush();
            });
        });
        flush();
    }

    template <typename Output>
    void bind_view(const In<TSF<LEFT_SCHEMA>> &left, const In<TSF<RIGHT_SCHEMA>> &right,
                   const JoinDefinition &definition, bool rebuild_predicate, const Output &output) {
        const auto domain_input = *definition.preserved_domain_input;
        const auto left_domain = domain_input == 0;
        const auto &source_indices = definition.projection;

        const auto filters = definition.options.mode == JoinMode::inner ||
                             definition.options.mode == JoinMode::semi ||
                             definition.options.mode == JoinMode::anti;
        if (!filters) {
            if (left_domain)
                output.bind_projection(left, std::span<const std::size_t>{source_indices});
            else
                output.bind_projection(right, std::span<const std::size_t>{source_indices});
            return;
        }

        const auto &changed_rows = left_domain ? changed_left_rows_ : changed_right_rows_;
        const auto evaluator = [&](const RowSet &rows, auto &&consume) {
            constexpr auto capacity = std::size_t{256};
            auto ids = std::array<row_id_t, capacity>{};
            auto values = std::array<std::uint8_t, (capacity + 7) / 8>{};
            auto size = std::size_t{};
            const auto flush = [&] {
                if (size == 0)
                    return;
                std::invoke(consume, std::span<const row_id_t>{ids.data(), size},
                            ColumnBatch<bool>{0, size, values.data(), ColumnBatch<bool>::Validity::all_valid()});
                values.fill(0);
                size = 0;
            };
            rows.each([&](row_id_t id) {
                ids[size] = id;
                const auto &domain = inputs_[left_domain ? 0 : 1];
                const auto position = domain.position(id);
                const auto keep = output_member(domain, position, definition);
                if (keep)
                    values[size / 8] |= static_cast<std::uint8_t>(std::uint8_t{1} << (size % 8));
                if (++size == capacity)
                    flush();
            });
            flush();
        };
        if (left_domain)
            output.bind_filter(left, std::span<const std::size_t>{source_indices}, rebuild_predicate,
                               changed_rows, evaluator);
        else
            output.bind_filter(right, std::span<const std::size_t>{source_indices}, rebuild_predicate,
                               changed_rows, evaluator);
    }

    template <typename Output>
    void collect_added_view_rows(const JoinDefinition &definition, const Output &output, JoinWork &work) {
        output.for_each_added([&](row_id_t id) {
            const auto &rows = inputs_[*definition.preserved_domain_input];
            const auto position = rows.position(id);
            if (!output_member(rows, position, definition))
                return;
            work.pending_view_rows.set(id, work.memory.memory_resource());
        });
    }

    template <typename Output, std::ranges::input_range Rows>
    void publish_view_fields(const JoinDefinition &definition,
                             const InputState &domain_results, const Output &output, JoinWork &work, Rows &&rows) {
        if (definition.computed_fields.empty())
            return;

        const auto domain_input = *definition.preserved_domain_input;
        auto size = std::size_t{};
        const auto flush = [&] {
            if (size == 0)
                return;
            if (!work.copy)
                work.prepare_copy(definition, output, true);
            work.begin_publication();
            for (auto position = std::size_t{}; position != size; ++position) {
                const auto id = work.output_ids[position];
                const auto domain_position = domain_results.position(id);
                const auto contributor_position = domain_results.association_contributor(domain_position);
                work.source_rows[domain_input][position] = id;
                work.source_rows[1 - domain_input][position] =
                    contributor_position == no_row ? no_row : inputs_[1 - domain_input].source_id(contributor_position);
            }
            for (const auto field_index : definition.computed_fields)
                work.select_copy_all(work.copy_column(field_index), size);
            publish_selected_block(output, work, std::span<const row_id_t>{work.output_ids.data(), size}, false);
            size = 0;
        };

        for (const auto id : rows) {
            const auto row_id = static_cast<row_id_t>(id);
            const auto position = domain_results.position(row_id);
            if (position == no_row ||
                (definition.options.mode == JoinMode::inner &&
                 domain_results.association_contributor(position) == no_row))
                continue;
            work.output_ids[size++] = row_id;
            if (size == JoinWork::output_capacity)
                flush();
        }
        flush();
    }

    allocator memory_;
    std::array<InputState, 2> inputs_;
    util::runtime_sparse_bunch results_;
    util::occupancy_index result_positions_;
    util::linear_hash_table result_index_;
    ResultRecordLayout result_layout_;
    std::optional<std::size_t> association_domain_;
    util::index<> changed_left_rows_;
    util::index<> changed_right_rows_;
};

struct JoinNode {
    In<TSF<LEFT_SCHEMA>> left;
    In<TSF<RIGHT_SCHEMA>> right;
    Scalar<Opaque<JoinDefinition>> definition;
    State<JoinState *> state;
    Out<TSF<RESULT_SCHEMA>> output;

    void start(EvaluationContext *context) const {
        *state = context->runtime_graph().allocation().new_object<JoinState>(context->runtime_graph().allocation());
    }
    void evaluate(EvaluationContext *context) const {
        auto scratch = ScratchResource{context->scratch()};
        (*state)->evaluate(left, right, *definition, output, scratch);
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

struct JoinViewNode {
    In<TSF<LEFT_SCHEMA>> left;
    In<TSF<RIGHT_SCHEMA>> right;
    Scalar<Opaque<JoinDefinition>> definition;
    State<JoinState *> state;
    Out<TSF<RESULT_SCHEMA>, computed<>> output;

    static const TimeSeriesRuntimeType &output_runtime_type(const WiringArguments &arguments) {
        const auto scalar = arguments.scalar("definition");
        const auto definition = Scalar<Opaque<JoinDefinition>>::from(*scalar);
        auto names = std::vector<util::symbol>{};
        names.reserve(definition.value().computed_fields.size());
        for (const auto index : definition.value().computed_fields)
            names.push_back(definition.value().fields[index].name);
        return frame_computed_time_series_runtime_type(*arguments.resolved_output_type(), names);
    }

    void start(EvaluationContext *context) const {
        *state = context->runtime_graph().allocation().new_object<JoinState>(context->runtime_graph().allocation());
    }
    void evaluate(EvaluationContext *context) const {
        auto scratch = ScratchResource{context->scratch()};
        (*state)->evaluate(left, right, *definition, output, scratch);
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

const auto join_node = node<JoinNode>();
const auto join_view_node = node<JoinViewNode>();

} // namespace
} // namespace hg::frame::details

namespace hg::frame {
namespace {

using namespace hg::literals;

const Schema *requested_output_schema(const TypeMap &type_map) {
    const auto *mapping = type_map.find(hg::details::resolver_variable<OUT>());
    if (mapping == nullptr)
        return nullptr;
    const auto *mapped_type = std::get_if<const Type *>(mapping);
    const auto *time_series = mapped_type == nullptr || *mapped_type == nullptr
                                  ? nullptr
                                  : type_cast<TimeSeriesType>(*mapped_type);
    const auto *frame_type = dynamic_cast<const FrameSeriesType *>(time_series);
    if (frame_type == nullptr || !frame_type->guarantee().is_resolved() ||
        frame_type->guarantee().value() != TimeSeriesGuarantee::ordinary)
        throw WiringError{"frame::join requires an ordinary TSF output"};
    const auto *schema = dynamic_cast<const Schema *>(std::addressof(frame_type->schema_type()));
    if (schema == nullptr || !schema->is_resolved())
        throw WiringError{"frame::join requires a resolved output schema"};
    return schema;
}

void validate_output_schema(const Schema &expected, const Schema &requested) {
    if (expected.field_count() != requested.field_count())
        throw WiringError{"frame::join output schema has a different number of columns"};
    for (auto index = std::size_t{}; index != expected.field_count(); ++index) {
        const auto &field = expected.field(index);
        const auto &candidate = requested.field(index);
        if (candidate.name != field.name || candidate.type != field.type || candidate.optional != field.optional)
            throw WiringError{"frame::join output schema fields do not match the join result"};
    }
    const auto expected_key = details::declared_key(expected);
    const auto requested_key = details::declared_key(requested);
    if (expected_key != requested_key)
        throw WiringError{"frame::join output schema has incompatible key metadata"};
}

const auto registered_join = operators::join.overload(graph<OUT>(
    "name"_n = "frame_join",
    [](const WiringArguments &arguments, wp<TSF<details::LEFT_SCHEMA>, "left"_n> left,
       wp<TSF<details::RIGHT_SCHEMA>, "right"_n> right,
       wp<TSB<operators::JOIN_OPTIONS>, var_kwargs> options) -> wp<OUT> {
        auto definition = details::make_definition(
            details::resolved_frame_schema(left), details::resolved_frame_schema(right),
            details::parse_options(details::bundle_arguments(options)));
        if (const auto *requested = requested_output_schema(arguments.type_map()); requested != nullptr) {
            validate_output_schema(*definition.result_schema, *requested);
            definition.result_schema = requested;
        }

        const auto &result_schema = *definition.result_schema;
        const auto view_output = definition.preserved_domain_input.has_value();
        auto definition_value = ScalarValue<Opaque<details::JoinDefinition>>{std::move(definition)};
        if (view_output) {
            auto result = details::join_view_node[type<schema_type<details::RESULT_SCHEMA>> = result_schema](
                wp<TSF<details::LEFT_SCHEMA>>{left}, wp<TSF<details::RIGHT_SCHEMA>>{right},
                std::move(definition_value));
            return wp<OUT>{result};
        }
        auto result = details::join_node[type<schema_type<details::RESULT_SCHEMA>> = result_schema](
            wp<TSF<details::LEFT_SCHEMA>>{left}, wp<TSF<details::RIGHT_SCHEMA>>{right},
            std::move(definition_value));
        return wp<OUT>{result};
    }));

} // namespace
} // namespace hg::frame
