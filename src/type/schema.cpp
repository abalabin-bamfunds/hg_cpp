#include <hg/type/schema.hpp>
#include <hg/type/scalar_type.hpp>
#include <hg/scalar/builtins.hpp>
#include <hg/scalar/bundle/scalar_type.hpp>
#include <hg/scalar/dict/scalar_type.hpp>
#include <hg/scalar/list/scalar_type.hpp>
#include <hg/scalar/set/scalar_type.hpp>
#include <hg/scalar/tuple/scalar_type.hpp>
#include <hg/schema/name.hpp>
#include <hg/type/guarantee_variable.hpp>
#include <hg/type/size_variable.hpp>
#include <hg/type/time_series_bundle_type.hpp>
#include <hg/type/time_series_dict_type.hpp>
#include <hg/type/time_series_list_type.hpp>
#include <hg/type/time_series_reference_type.hpp>
#include <hg/type/time_series_set_type.hpp>
#include <hg/type/time_series_value_type.hpp>
#include <hg/type/time_series_variable.hpp>
#include <hg/type/type_of.hpp>
#include <hg/type/type_map.hpp>
#include <hg/type/type_resolution_error.hpp>
#include <hg/type/type_registry.hpp>
#include <hg/util/static_storage.hpp>

#include "type_registration.hpp"

#include <algorithm>
#include <atomic>
#include <limits>
#include <memory>
#include <array>
#include <cctype>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>

namespace hg {

namespace {

void collect_declared_variables(const Type &type, std::vector<const Variable *> &variables);

void collect_declared_variables(const Schema &schema, std::vector<const Variable *> &variables) {
    if (schema.is_resolved()) {
        return;
    }

    if (schema.base() != nullptr) {
        collect_declared_variables(*schema.base(), variables);
    }
    for (const auto &field : schema.direct_fields()) {
        collect_declared_variables(*field.type, variables);
    }
    if (const auto *identity = std::get_if<TemplateSchemaIdentity>(&schema.identity())) {
        for (const auto *argument : identity->arguments) {
            collect_declared_variables(*argument, variables);
        }
    }
}

void append_declared_variable(std::vector<const Variable *> &variables, const Variable &variable) {
    if (!std::ranges::contains(variables, &variable)) {
        variables.push_back(&variable);
    }
}

void collect_declared_variables(const Type &type, std::vector<const Variable *> &variables) {
    if (type.is_resolved()) {
        return;
    }

    if (const auto *variable = dynamic_cast<const Variable *>(&type)) {
        append_declared_variable(variables, *variable);
        return;
    }
    if (const auto *schema = dynamic_cast<const Schema *>(&type)) {
        collect_declared_variables(*schema, variables);
        return;
    }
    if (const auto *time_series_variable = dynamic_cast<const GenericTimeSeriesVariableType *>(&type)) {
        append_declared_variable(variables, time_series_variable->variable());
        if (const auto *guarantee = time_series_variable->guarantee().variable()) {
            append_declared_variable(variables, *guarantee);
        }
        return;
    }

    if (const auto *scalar = type_cast<ScalarType>(&type)) {
        if (const auto *hierarchical = type_cast<HierarchicalScalarType>(scalar)) {
            collect_declared_variables(hierarchical->schema_type(), variables);
        } else if (const auto *type_of = type_cast<TypeScalarType>(scalar)) {
            collect_declared_variables(type_of->type(), variables);
        } else if (const auto *list = type_cast<ListScalarType>(scalar)) {
            collect_declared_variables(list->item_type(), variables);
        } else if (const auto *set = type_cast<SetScalarType>(scalar)) {
            collect_declared_variables(set->item_type(), variables);
        } else if (const auto *dictionary = type_cast<DictScalarType>(scalar)) {
            collect_declared_variables(dictionary->key_type(), variables);
            collect_declared_variables(dictionary->mapped_type(), variables);
        } else if (const auto *tuple = type_cast<TupleScalarType>(scalar)) {
            for (const auto *item : tuple->item_types()) {
                collect_declared_variables(*item, variables);
            }
        }
        return;
    }

    const auto *time_series = type_cast<TimeSeriesType>(&type);
    if (time_series == nullptr) {
        return;
    }

    if (const auto *guarantee = time_series->guarantee().variable()) {
        append_declared_variable(variables, *guarantee);
    }
    if (const auto *reference = type_cast<TimeSeriesReferenceType>(time_series)) {
        collect_declared_variables(reference->target_type(), variables);
    } else if (const auto *value = type_cast<TimeSeriesValueType>(time_series)) {
        collect_declared_variables(value->value_type(), variables);
    } else if (const auto *bundle = type_cast<TimeSeriesBundleType>(time_series)) {
        collect_declared_variables(bundle->schema_type(), variables);
    } else if (const auto *dictionary = type_cast<TimeSeriesDictionaryType>(time_series)) {
        collect_declared_variables(dictionary->key_type(), variables);
        collect_declared_variables(dictionary->value_type(), variables);
    } else if (const auto *list = type_cast<TimeSeriesListType>(time_series)) {
        collect_declared_variables(list->item_type(), variables);
        if (const auto *size = list->size().variable()) {
            append_declared_variable(variables, *size);
        }
    } else if (const auto *set = type_cast<TimeSeriesSetType>(time_series)) {
        collect_declared_variables(set->item_type(), variables);
    }
}

void append_guarantee_name(std::string &result, TimeSeriesGuarantee guarantee) {
    constexpr auto names = std::array<std::string_view, 4>{"ordinary", "deduplicated", "final", "const"};
    result += names[static_cast<std::size_t>(guarantee)];
}

std::string type_map_value_name(const TypeMapValue &value) {
    return std::visit([](const auto &mapped) {
        using T = std::remove_cvref_t<decltype(mapped)>;
        if constexpr (std::same_as<T, const Type *>) {
            return std::string{mapped->format_qualified_name()};
        } else if constexpr (std::same_as<T, TimeSeriesGuarantee>) {
            auto result = std::string{};
            append_guarantee_name(result, mapped);
            return result;
        } else if constexpr (std::same_as<T, WindowPeriod>) {
            return std::string{mapped.mode == WindowPeriodMode::count ? "count:" : "duration:"} +
                   std::to_string(mapped.value);
        } else if constexpr (std::same_as<T, VariableAlias>) {
            return std::string{mapped.variable->name().text()};
        } else {
            return std::to_string(mapped.value);
        }
    }, value);
}

bool type_map_value_less(const TypeMapValue &left, const TypeMapValue &right) noexcept {
    if (left.index() != right.index()) {
        return left.index() < right.index();
    }
    return std::visit([](const auto &left_value, const auto &right_value) {
        using Left = std::remove_cvref_t<decltype(left_value)>;
        using Right = std::remove_cvref_t<decltype(right_value)>;
        if constexpr (!std::same_as<Left, Right>) {
            return false;
        } else if constexpr (std::same_as<Left, const Type *>) {
            return std::less<const Type *>{}(left_value, right_value);
        } else if constexpr (std::same_as<Left, TimeSeriesGuarantee>) {
            return left_value < right_value;
        } else if constexpr (std::same_as<Left, WindowPeriod>) {
            return left_value.mode == right_value.mode ? left_value.value < right_value.value
                                                       : left_value.mode < right_value.mode;
        } else if constexpr (std::same_as<Left, VariableAlias>) {
            return std::less<const Variable *>{}(left_value.variable, right_value.variable);
        } else {
            return left_value.value < right_value.value;
        }
    }, left, right);
}

void normalize_declared_variables(std::vector<const Variable *> &variables) {
    std::ranges::sort(variables, [](const Variable *left, const Variable *right) {
        if (left->name() != right->name()) {
            return left->name().text() < right->name().text();
        }
        return std::less<const Variable *>{}(left, right);
    });
    variables.erase(std::unique(variables.begin(), variables.end()), variables.end());
}

std::vector<const Variable *> infer_declared_variables(const SchemaIdentity &identity, const Schema *base,
                                                        std::span<const SchemaField> fields) {
    auto variables = std::vector<const Variable *>{};
    if (base != nullptr) {
        variables.assign(base->declared_variables().begin(), base->declared_variables().end());
        if (const auto *base_identity = std::get_if<TemplateSchemaIdentity>(&base->identity())) {
            for (const auto *argument : base_identity->arguments) {
                collect_declared_variables(*argument, variables);
            }
        }
    }
    for (const auto &field : fields) {
        if (field.type != nullptr) {
            collect_declared_variables(*field.type, variables);
        }
    }
    if (const auto *template_identity = std::get_if<TemplateSchemaIdentity>(&identity)) {
        template_identity->remove_argument_variables(variables);
    }
    return variables;
}

void normalize_schema_bindings(std::vector<SchemaBinding> &bindings) {
    std::ranges::sort(bindings, [](const SchemaBinding &left, const SchemaBinding &right) {
        if (left.name != right.name) {
            return left.name.text() < right.name.text();
        }
        return type_map_value_less(left.value, right.value);
    });
    bindings.erase(std::unique(bindings.begin(), bindings.end()), bindings.end());
}

util::symbol concrete_schema_qualified_name(util::symbol declaration_name, const SchemaIdentity &identity,
                                            std::span<const SchemaBinding> bindings) {
    if (!declaration_name.has_value()) {
        return declaration_name;
    }

    auto result = std::string{declaration_name.text()};
    if (const auto *template_identity = std::get_if<TemplateSchemaIdentity>(&identity)) {
        result += '<';
        for (const auto *argument : template_identity->arguments) {
            if (result.back() != '<') {
                result += ',';
            }
            result += argument->format_qualified_name();
        }
        result += '>';
    }
    if (bindings.empty()) {
        return util::symbol{result};
    }

    result += '[';
    for (const auto &binding : bindings) {
        if (result.back() != '[') {
            result += ", ";
        }
        result += binding.name.text();
        result += '=';
        result += type_map_value_name(binding.value);
    }
    result += ']';
    return util::symbol{result};
}

} // namespace

std::string details::normalize_schema_qualified_name(std::string_view name) {
    struct Replacement {
        std::string_view source;
        std::string target;
    };
    const auto canonical_spacing = [](std::string_view input) {
        auto output = std::string{};
        output.reserve(input.size());
        for (auto index = std::size_t{}; index < input.size(); ++index) {
            const auto character = input[index];
            if (!std::isspace(static_cast<unsigned char>(character))) {
                output.push_back(character);
                continue;
            }
            auto next = index + 1;
            while (next < input.size() && std::isspace(static_cast<unsigned char>(input[next]))) {
                ++next;
            }
            const auto previous = output.empty() ? '\0' : output.back();
            const auto following = next == input.size() ? '\0' : input[next];
            const auto punctuation = [](char value) {
                return value == '<' || value == '>' || value == ',' || value == ':';
            };
            if (!output.empty() && next != input.size() && !punctuation(previous) && !punctuation(following)) {
                output.push_back(' ');
            }
            index = next - 1;
        }
        return output;
    };

    const auto replacement = []<typename T>(std::string_view source) {
        auto target = std::string{cpp_scalar_type<T>().format_name()};
        return Replacement{source, std::move(target)};
    };
    const auto replacements = std::array{
        replacement.template operator()<date_t>(util::type_name<date_t>()),
        replacement.template operator()<date_time_t>(util::type_name<date_time_t>()),
        replacement.template operator()<timedelta_t>(util::type_name<timedelta_t>()),
        replacement.template operator()<string>(util::type_name<string>()),
        replacement.template operator()<string>(util::type_name<std::string>()),
        replacement.template operator()<byte>(util::type_name<byte>()),
        replacement.template operator()<i64>(util::type_name<i64>()),
        replacement.template operator()<bool>(util::type_name<bool>()),
        replacement.template operator()<int>(util::type_name<int>()),
        replacement.template operator()<float>(util::type_name<float>()),
        replacement.template operator()<double>(util::type_name<double>()),
        replacement.template operator()<bytes>(util::type_name<bytes>()),
        replacement.template operator()<symbol>(util::type_name<symbol>()),
    };

    auto sources = std::array<std::string, replacements.size()>{};
    for (auto index = std::size_t{}; index < replacements.size(); ++index) {
        auto source = canonical_spacing(replacements[index].source);
        for (const auto keyword : {std::string_view{"class "}, std::string_view{"struct "},
                                   std::string_view{"enum "}}) {
            if (source.starts_with(keyword)) {
                source.erase(0, keyword.size());
                break;
            }
        }
        sources[index] = std::move(source);
    }

    const auto normalize_expression = [&](auto &&self, std::string_view input) -> std::string {
        auto expression = canonical_spacing(input);
        for (const auto keyword : {std::string_view{"class "}, std::string_view{"struct "},
                                   std::string_view{"enum "}}) {
            if (expression.starts_with(keyword)) {
                expression.erase(0, keyword.size());
                break;
            }
        }
        for (auto index = std::size_t{}; index < replacements.size(); ++index) {
            if (!sources[index].empty() && expression == sources[index]) {
                return std::string{replacements[index].target};
            }
        }

        auto output = std::string{};
        output.reserve(expression.size());
        for (auto index = std::size_t{}; index < expression.size();) {
            if (expression[index] != '<') {
                output.push_back(expression[index++]);
                continue;
            }
            auto depth = 1;
            auto end = index + 1;
            for (; end < expression.size() && depth != 0; ++end) {
                if (expression[end] == '<') {
                    ++depth;
                } else if (expression[end] == '>') {
                    --depth;
                }
            }
            if (depth != 0) {
                output.append(expression.substr(index));
                break;
            }
            const auto body_end = end - 1;
            output.push_back('<');
            auto argument_start = index + 1;
            auto argument_depth = 0;
            for (auto cursor = argument_start; cursor <= body_end; ++cursor) {
                const auto at_end = cursor == body_end;
                if (!at_end && expression[cursor] == '<') {
                    ++argument_depth;
                } else if (!at_end && expression[cursor] == '>') {
                    --argument_depth;
                }
                if (at_end || (expression[cursor] == ',' && argument_depth == 0)) {
                    if (argument_start != index + 1) {
                        output.push_back(',');
                    }
                    output += self(self, std::string_view{expression}.substr(argument_start, cursor - argument_start));
                    argument_start = cursor + 1;
                }
            }
            output.push_back('>');
            index = end;
        }
        const auto normalized_output = canonical_spacing(output);
        for (auto index = std::size_t{}; index < replacements.size(); ++index) {
            if (!sources[index].empty() && normalized_output == sources[index]) {
                return std::string{replacements[index].target};
            }
        }
        return normalized_output;
    };

    return normalize_expression(normalize_expression, name);
}

namespace {

void cache_reserved_schema(const Schema &schema);

} // namespace

struct SchemaRegistration::Impl {
    details::SemanticTypeRegistration registration;
    std::vector<const Schema *> reserved_schemas;
    bool committed{};
};

SchemaRegistration::SchemaRegistration() {
    impl_ = std::make_unique<Impl>();
}
SchemaRegistration::~SchemaRegistration() = default;

Schema &SchemaRegistration::reserve_schema(util::symbol name, SchemaIdentity identity, const Schema *base,
                                           SchemaMetadata metadata, util::symbol qualified_name) {
    if (impl_->committed) {
        throw std::logic_error{"a committed schema registration cannot reserve descriptors"};
    }
    auto descriptor = std::make_unique<Schema>(name, std::move(identity), base, std::move(metadata), qualified_name);
    auto *result = descriptor.get();
    TypeRegistry::instance().register_owned(std::move(descriptor));
    impl_->reserved_schemas.push_back(result);
    return *result;
}

const Type &SchemaRegistration::register_owned(std::unique_ptr<Type> type) {
    if (impl_->committed) {
        throw std::logic_error{"a committed schema registration cannot own more descriptors"};
    }
    return TypeRegistry::instance().register_owned(std::move(type));
}

void SchemaRegistration::commit() {
    if (impl_->committed) {
        throw std::logic_error{"a schema registration can be committed only once"};
    }
    impl_->registration.complete();
    for (const auto *schema : impl_->reserved_schemas) {
        cache_reserved_schema(*schema);
    }
    impl_->committed = true;
}

namespace {

struct SchemaKey {
    util::symbol name;
    SchemaIdentity identity;
    const Schema *base;
    std::vector<SchemaField> direct_fields;
    SchemaMetadata metadata;
    std::vector<const Variable *> declared_variables;
    std::vector<SchemaBinding> bindings;

    bool operator==(const SchemaKey &) const = default;
};

void combine_hash(std::size_t &seed, std::size_t value) noexcept {
    seed ^= value + 0x9e3779b9 + (seed << 6) + (seed >> 2);
}

struct SchemaKeyHash {
    std::size_t operator()(const SchemaKey &key) const noexcept {
        auto result = std::size_t{};
        combine_hash(result, std::hash<std::string_view>{}(key.name.text()));
        combine_hash(result, std::visit(
                                 [](const auto &identity) -> std::size_t {
                                     using Identity = std::remove_cvref_t<decltype(identity)>;
                                     if constexpr (std::same_as<Identity, std::monostate>) {
                                         return 0;
                                     } else if constexpr (std::same_as<Identity, std::type_index>) {
                                         return std::hash<std::type_index>{}(identity);
                                     } else if constexpr (std::same_as<Identity, RuntimeSchemaId>) {
                                         return std::hash<std::uint64_t>{}(identity.value());
                                     } else {
                                         auto hash = std::visit(
                                             [](const auto &primary) {
                                                 using Primary = std::remove_cvref_t<decltype(primary)>;
                                                 if constexpr (std::same_as<Primary, std::type_index>) {
                                                     return std::hash<std::type_index>{}(primary);
                                                 } else {
                                                     return std::hash<std::uint64_t>{}(primary.value());
                                                 }
                                             },
                                             identity.primary);
                                         for (const auto *argument : identity.arguments) {
                                             combine_hash(hash, std::hash<const Type *>{}(argument));
                                         }
                                         return hash;
                                     }
                                 },
                                 key.identity));
        combine_hash(result, std::hash<const Schema *>{}(key.base));
        for (const auto &field : key.direct_fields) {
            combine_hash(result, std::hash<std::string_view>{}(field.name.text()));
            combine_hash(result, std::hash<const Type *>{}(field.type));
            combine_hash(result, std::hash<bool>{}(field.optional));
        }
        combine_hash(result, key.metadata.hash());
        for (const auto *variable : key.declared_variables) {
            combine_hash(result, std::hash<const Variable *>{}(variable));
        }
        for (const auto &binding : key.bindings) {
            combine_hash(result, std::hash<std::string_view>{}(binding.name.text()));
            combine_hash(result, std::visit([](const auto &mapped) -> std::size_t {
                using T = std::remove_cvref_t<decltype(mapped)>;
                if constexpr (std::same_as<T, const Type *>) {
                    return std::hash<const Type *>{}(mapped);
                } else if constexpr (std::same_as<T, TimeSeriesGuarantee>) {
                    return std::hash<TimeSeriesGuarantee>{}(mapped);
                } else if constexpr (std::same_as<T, WindowPeriod>) {
                    auto hash = std::hash<std::int64_t>{}(mapped.value);
                    combine_hash(hash, std::hash<WindowPeriodMode>{}(mapped.mode));
                    return hash;
                } else if constexpr (std::same_as<T, VariableAlias>) {
                    return std::hash<const Variable *>{}(mapped.variable);
                } else {
                    return std::hash<std::size_t>{}(mapped.value);
                }
            }, binding.value));
        }
        return result;
    }
};

using SchemaCache = std::unordered_map<SchemaKey, const Schema *, SchemaKeyHash>;

SchemaCache &schema_cache() {
    static auto cache = util::static_storage<SchemaCache>{};
    return cache.get();
}

void cache_reserved_schema(const Schema &schema) {
    if (!schema.is_finalized()) {
        throw std::logic_error{"a reserved schema must be finalized before commit"};
    }
    auto key = SchemaKey{schema.name(), schema.identity(), schema.base(),
                         {schema.direct_fields().begin(), schema.direct_fields().end()}, schema.direct_metadata(),
                         {schema.declared_variables().begin(), schema.declared_variables().end()},
                         {schema.bindings().begin(), schema.bindings().end()}};
    auto &cache = schema_cache();
    const auto [entry, inserted] = cache.try_emplace(std::move(key), &schema);
    if (!inserted && entry->second != &schema) {
        throw std::logic_error{"a schema registration conflicts with an existing canonical descriptor"};
    }
}

} // namespace

void TemplateSchemaIdentity::remove_argument_variables(std::vector<const Variable *> &variables) const {
    auto argument_variables = std::vector<const Variable *>{};
    for (const auto *argument : arguments) {
        collect_declared_variables(*argument, argument_variables);
    }
    std::erase_if(variables, [&](const Variable *variable) {
        return std::ranges::contains(argument_variables, variable);
    });
}

Schema::Schema(util::symbol name, SchemaIdentity identity, const Schema *base, std::vector<SchemaField> fields,
               SchemaMetadata metadata, util::symbol qualified_name,
               std::optional<std::vector<const Variable *>> declared_variables,
               std::span<const SchemaBinding> bindings, bool local_cpp_type)
    : Schema{name, std::move(identity), base, std::move(metadata), qualified_name, std::move(declared_variables),
             bindings, local_cpp_type} {
    finalize(fields);
}

Schema::Schema(util::symbol name, SchemaIdentity identity, const Schema *base, SchemaMetadata metadata,
               util::symbol qualified_name, std::optional<std::vector<const Variable *>> declared_variables,
               std::span<const SchemaBinding> bindings, bool local_cpp_type)
    : name_{name}, identity_{std::move(identity)}, base_{base}, direct_metadata_{std::move(metadata)},
      bindings_{bindings.begin(), bindings.end()}, infer_declared_variables_{!declared_variables.has_value()},
      local_cpp_type_{local_cpp_type} {
    if (declared_variables) {
        declared_variables_ = std::move(*declared_variables);
    }
    normalize_declared_variables(declared_variables_);
    normalize_schema_bindings(bindings_);
    bind_qualified_name(qualified_name);
}

void Schema::finalize(std::span<const SchemaField> fields) {
    if (finalized_) {
        throw std::logic_error{"a schema descriptor can be finalized only once"};
    }
    if (TypeRegistry::instance().contains(*this) && details::SemanticTypeRegistration::current() == nullptr) {
        throw std::logic_error{"finalizing a reserved schema requires its active schema registration"};
    }

    auto direct_fields = std::vector<SchemaField>{fields.begin(), fields.end()};
    auto resolved_fields = std::vector<SchemaField>{};
    for (auto index = std::size_t{}; index < direct_fields.size(); ++index) {
        const auto &field = direct_fields[index];
        if (field.type == nullptr) {
            throw std::invalid_argument{"a schema field requires a type"};
        }
        const auto remaining_fields = std::span{direct_fields}.subspan(index + 1);
        if (std::ranges::find(remaining_fields, field.name, &SchemaField::name) != remaining_fields.end()) {
            throw std::invalid_argument{"a schema has duplicate field names"};
        }

        const auto *inherited = base_ == nullptr ? nullptr : base_->find(field.name);
        if (inherited == nullptr) {
            continue;
        }
        if (!inherited->optional && field.optional) {
            throw std::invalid_argument{"a required schema field cannot become optional"};
        }
        if (inherited->type->is_resolved() && field.type->is_resolved() &&
            !inherited->type->accepts(*field.type)) {
            throw std::invalid_argument{"a redefined schema field must have a compatible narrower type"};
        }
    }

    if (base_ != nullptr) {
        resolved_fields.assign(base_->fields().begin(), base_->fields().end());
    }

    for (const auto &field : direct_fields) {
        const auto inherited = std::ranges::find(resolved_fields, field.name, &SchemaField::name);
        if (inherited == resolved_fields.end()) {
            resolved_fields.push_back(field);
        } else {
            *inherited = field;
        }
    }

    auto inherited_metadata = base_ == nullptr ? direct_metadata_ : base_->metadata().copy_with(direct_metadata_);
    if (infer_declared_variables_) {
        declared_variables_ = infer_declared_variables(identity_, base_, direct_fields);
        infer_declared_variables_ = false;
    }
    normalize_declared_variables(declared_variables_);
    direct_fields_ = std::move(direct_fields);
    fields_ = std::move(resolved_fields);
    metadata_ = std::move(inherited_metadata);
    finalized_ = true;
}

void Schema::bind_qualified_name(util::symbol qualified_name) const {
    if (!qualified_name.has_value()) {
        return;
    }
    if (!named()) {
        throw std::invalid_argument{"an anonymous schema cannot have a qualified name"};
    }
    if (declaration_qualified_name_.has_value()) {
        if (declaration_qualified_name_ != qualified_name) {
            throw std::invalid_argument{"a canonical schema has conflicting qualified names"};
        }
        return;
    }
    auto concrete_name = concrete_schema_qualified_name(qualified_name, identity_, bindings_);
    TypeRegistry::instance().bind_scalar_schema_name(*this, concrete_name);
    declaration_qualified_name_ = qualified_name;
    concrete_qualified_name_ = concrete_name;
    invalidate_qualified_name_cache();
    TypeRegistry::instance().invalidate_qualified_name_caches();
}

const SchemaField *Schema::find(util::symbol name) const noexcept {
    const auto field = std::ranges::find(fields_, name, &SchemaField::name);
    return field == fields_.end() ? nullptr : std::addressof(*field);
}

bool Schema::derives_from(const Schema &schema) const noexcept {
    if (!schema.named()) {
        return false;
    }
    for (auto current = this; current != nullptr; current = current->base()) {
        if (current->identity() == schema.identity()) {
            return true;
        }
    }
    return false;
}

bool Schema::is_resolved() const noexcept {
    return finalized_ && (base_ == nullptr || base_->is_resolved()) &&
           std::ranges::all_of(direct_fields_, [](const auto &field) { return field.type->is_resolved(); }) &&
           std::visit([](const auto &identity) {
               using Identity = std::remove_cvref_t<decltype(identity)>;
               if constexpr (std::same_as<Identity, TemplateSchemaIdentity>) {
                   return std::ranges::all_of(identity.arguments, [](const Type *argument) {
                       return argument->is_resolved();
                   });
               }
               return true;
           }, identity_);
}

const Schema &Schema::resolve(const TypeMap &type_map) const {
    if (!finalized_) {
        throw std::logic_error{"a reserved schema must be finalized before type resolution"};
    }
    if (is_resolved() && !bindings_.empty()) {
        return *this;
    }
    if (is_resolved() && declared_variables_.empty() && (base_ == nullptr || base_->bindings().empty())) {
        return *this;
    }

    auto fields = std::vector<SchemaField>{};
    fields.reserve(direct_fields_.size());
    for (const auto &field : direct_fields_) {
        fields.push_back({field.name, &field.type->resolve(type_map), field.optional});
    }

    const auto *resolved_base = base_ == nullptr ? nullptr : &base_->resolve(type_map);
    auto resolved_identity = identity_;
    if (auto *template_identity = std::get_if<TemplateSchemaIdentity>(&resolved_identity)) {
        for (auto *&argument : template_identity->arguments) {
            argument = &argument->resolve(type_map);
        }
    }

    auto bindings = std::vector<SchemaBinding>{};
    if (resolved_base != nullptr) {
        bindings.assign(resolved_base->bindings().begin(), resolved_base->bindings().end());
    }
    const auto add_binding = [&](SchemaBinding binding) {
        if (const auto *type = std::get_if<const Type *>(&binding.value)) {
            if (const auto *variable = dynamic_cast<const Variable *>(*type);
                variable == nullptr || type_map.find(*variable) != nullptr) {
                binding.value = &(*type)->resolve(type_map);
            }
        }
        bindings.push_back(std::move(binding));
    };
    for (const auto &binding : bindings_) {
        add_binding(binding);
    }
    bindings.reserve(bindings.size() + declared_variables_.size());
    for (const auto *variable : declared_variables_) {
        const auto *mapping = type_map.find(*variable);
        if (mapping == nullptr) {
            if (std::ranges::find(bindings, variable->name(), &SchemaBinding::name) != bindings.end()) {
                continue;
            }
            throw TypeResolutionError{TypeResolutionErrorCode::unmapped_variable, variable->name(),
                                      "variable has no type map entry"};
        }
        if (const auto *type = std::get_if<const Type *>(mapping);
            type != nullptr && dynamic_cast<const Variable *>(*type) == variable) {
            continue;
        }
        if (const auto *alias = std::get_if<VariableAlias>(mapping); alias != nullptr && alias->variable == variable) {
            continue;
        }
        add_binding({variable->name(), *mapping});
    }

    const auto fully_resolved =
        (resolved_base == nullptr || resolved_base->is_resolved()) &&
        std::ranges::all_of(fields, [](const SchemaField &field) { return field.type->is_resolved(); }) &&
        std::visit([](const auto &identity) {
            using Identity = std::remove_cvref_t<decltype(identity)>;
            if constexpr (std::same_as<Identity, TemplateSchemaIdentity>) {
                return std::ranges::all_of(identity.arguments, [](const Type *argument) {
                    return argument->is_resolved();
                });
            }
            return true;
        }, resolved_identity);
    return hg::schema(name_, std::move(resolved_identity), resolved_base, fields, direct_metadata_,
                      declaration_qualified_name_,
                      fully_resolved ? std::vector<const Variable *>{} : declared_variables_, bindings,
                      local_cpp_type_);
}

bool Schema::do_match(const Type &supplied, TypeMap &type_map) const {
    return do_match(supplied, type_map, std::nullopt);
}

bool Schema::do_match(const Type &supplied, TypeMap &type_map,
                      std::optional<TimeSeriesGuarantee> reference_limit) const {
    if (this == &supplied && !reference_limit) {
        return true;
    }

    const auto *schema = dynamic_cast<const Schema *>(&supplied);
    if (schema == nullptr) {
        return false;
    }

    const auto *parameter_identity = std::get_if<TemplateSchemaIdentity>(&identity_);
    const auto *supplied_identity = std::get_if<TemplateSchemaIdentity>(&schema->identity());
    if (parameter_identity == nullptr || supplied_identity == nullptr ||
        parameter_identity->primary != supplied_identity->primary ||
        parameter_identity->arguments.size() != supplied_identity->arguments.size() ||
        fields().size() != schema->fields().size()) {
        return false;
    }

    auto trial = type_map.overlay();
    for (auto index = std::size_t{}; index < parameter_identity->arguments.size(); ++index) {
        const auto *parameter = parameter_identity->arguments[index];
        const auto *argument = supplied_identity->arguments[index];
        if (parameter->is_resolved()) {
            if (parameter != argument) {
                return false;
            }
            continue;
        }
        if (!parameter->match(*argument, trial) || &parameter->resolve(trial) != argument) {
            return false;
        }
    }

    for (auto index = std::size_t{}; index < fields().size(); ++index) {
        const auto &parameter = fields()[index];
        const auto &argument = schema->fields()[index];
        if (parameter.name != argument.name || parameter.optional != argument.optional ||
            !parameter.type->match(*argument.type, trial, reference_limit)) {
            return false;
        }
    }

    type_map.apply(std::move(trial));
    return true;
}

RuntimeSchemaId new_runtime_schema_id() {
    static auto next_id = std::atomic<std::uint64_t>{1};
    auto id = next_id.load(std::memory_order_relaxed);
    while (id != std::numeric_limits<std::uint64_t>::max()) {
        if (next_id.compare_exchange_weak(id, id + 1, std::memory_order_relaxed)) {
            return RuntimeSchemaId{id};
        }
    }
    throw std::overflow_error{"runtime schema identity space is exhausted"};
}

const Schema &schema(util::symbol name, SchemaIdentity identity, const Schema *base,
                     std::span<const SchemaField> fields, SchemaMetadata metadata, util::symbol qualified_name,
                     std::optional<std::vector<const Variable *>> declared_variables,
                     std::span<const SchemaBinding> bindings, bool local_cpp_type) {
    auto declared_variable_list = declared_variables ? std::move(*declared_variables)
                                                     : infer_declared_variables(identity, base, fields);
    normalize_declared_variables(declared_variable_list);

    auto binding_list = std::vector<SchemaBinding>{bindings.begin(), bindings.end()};
    normalize_schema_bindings(binding_list);

    auto key = SchemaKey{name, std::move(identity), base, {fields.begin(), fields.end()}, std::move(metadata),
                         declared_variable_list, binding_list};
    auto &cache = schema_cache();
    if (const auto found = cache.find(key); found != cache.end()) {
        found->second->bind_qualified_name(qualified_name);
        return *found->second;
    }

    const auto &descriptor = TypeRegistry::instance().register_owned(
        std::make_unique<Schema>(key.name, key.identity, key.base, key.direct_fields, key.metadata, qualified_name,
                                 std::move(declared_variable_list), key.bindings, local_cpp_type));
    cache.emplace(key, &descriptor);
    return descriptor;
}

const Schema &anonymous_schema(std::span<const SchemaField> fields, SchemaMetadata metadata) {
    return schema(util::symbol{""}, std::monostate{}, nullptr, fields, std::move(metadata));
}

} // namespace hg
