#include <hg/scalar/bundle/scalar_type.hpp>
#include <hg/scalar/tuple/scalar_type.hpp>

#include <hg/type/type_map.hpp>
#include <hg/type/type_registry.hpp>
#include <hg/util/static_storage.hpp>
#include <hg/type/type_resolution_error.hpp>
#include <hg/util/scope_exit.hpp>

#include "../../type/type_registration.hpp"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <ranges>
#include <stdexcept>
#include <string>
#include <typeindex>
#include <unordered_map>
#include <utility>
#include <variant>

namespace hg {

void HierarchicalScalarType::append_name(std::string &result) const {
    if (is_resolved()) {
        result += schema_type().format_name();
        return;
    }

    result += "Bundle<";
    result += schema_type().format_name();
    result += '>';
}

void HierarchicalScalarType::append_qualified_name(std::string &result) const {
    result += "Bundle<";
    result += schema_type().format_qualified_name();
    result += '>';
}

GenericHierarchicalScalarType::GenericHierarchicalScalarType(const SchemaType &schema)
    : schema_{&schema} {}

bool ResolvedHierarchicalScalarType::derives_from(const ResolvedHierarchicalScalarType &type) const noexcept {
    for (auto current = this; current != nullptr; current = current->base()) {
        if (current == &type) {
            return true;
        }
    }
    return false;
}

bool ResolvedHierarchicalScalarType::do_match(const Type &supplied, TypeMap &) const {
    const auto *hierarchical = type_cast<HierarchicalScalarType>(&supplied);
    if (hierarchical == nullptr || !hierarchical->is_resolved()) {
        return false;
    }
    return static_cast<const ResolvedHierarchicalScalarType &>(*hierarchical).derives_from(*this);
}

bool GenericHierarchicalScalarType::do_match(const Type &supplied, TypeMap &type_map) const {
    const auto *hierarchical = type_cast<HierarchicalScalarType>(&supplied);
    if (hierarchical == nullptr) {
        return false;
    }

    auto trial = type_map.overlay();
    if (!schema_->match(hierarchical->schema_type(), trial)) {
        return false;
    }

    type_map.apply(std::move(trial));
    return true;
}

const Type &GenericHierarchicalScalarType::resolve(const TypeMap &type_map) const {
    const auto &resolved = schema_->resolve(type_map);
    const auto *resolved_schema = dynamic_cast<const SchemaType *>(&resolved);
    if (resolved_schema == nullptr) {
        auto subject = util::symbol{"HIERARCHICAL"};
        if (const auto *variable = dynamic_cast<const Variable *>(schema_)) {
            subject = variable->name();
        }
        throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, subject,
                                  "schema did not resolve to a schema type"};
    }

    if (const auto *schema = dynamic_cast<const Schema *>(resolved_schema)) {
        if (std::ranges::any_of(schema->fields(), [](const auto &field) {
                return type_cast<ScalarType>(field.type) == nullptr;
            })) {
            throw TypeResolutionError{TypeResolutionErrorCode::invalid_type_map, schema->name(),
                                      "schema did not resolve to scalar fields"};
        }
        if (schema->is_resolved()) {
            return hierarchical_scalar_type(*schema);
        }
        if (!schema->is_finalized()) {
            const auto *identity = std::get_if<TemplateSchemaIdentity>(&schema->identity());
            if (identity != nullptr && std::ranges::all_of(identity->arguments, [](const auto *argument) {
                    return argument->is_resolved();
                })) {
                return hierarchical_scalar_type(*schema);
            }
        }
    }

    return hierarchical_scalar_type(*resolved_schema);
}

void ResolvedHierarchicalScalarType::initialize(const Schema &schema) {
    schema_ = &schema;
}

bool ResolvedHierarchicalScalarType::finalize_capabilities() noexcept {
    const auto equality = std::ranges::all_of(fields(), [](const auto &field) {
        return static_cast<const ScalarType &>(*field.type).supports_equality();
    });
    const auto hash = std::ranges::all_of(fields(), [](const auto &field) {
        return static_cast<const ScalarType &>(*field.type).supports_hash();
    });
    const auto changed = equality != supports_equality_ || hash != supports_hash_;
    supports_equality_ = equality;
    supports_hash_ = hash;
    return changed;
}

namespace details {

namespace {

struct HierarchicalTypeEntry {
    const ResolvedHierarchicalScalarType *type;
    std::type_index declaration_identity;
    std::string name;
};

using HierarchicalSchemaAssociations =
    std::unordered_map<const Schema *, const ResolvedHierarchicalScalarType *>;

HierarchicalSchemaAssociations &hierarchical_schema_associations() {
    static auto associations = util::static_storage<HierarchicalSchemaAssociations>{};
    return associations.get();
}

} // namespace

const ResolvedHierarchicalScalarType &canonical_hierarchical_scalar_type(
    const std::type_info &identity, const std::type_info &declaration_identity, std::string_view name,
    void (*initialize)(ResolvedHierarchicalScalarType &)) {
    static auto types = util::static_storage<std::unordered_map<std::type_index, HierarchicalTypeEntry>>{};
    auto &cache = types.get();

    const auto find_or_construct = [&]() -> const ResolvedHierarchicalScalarType & {
        const auto key = std::type_index{identity};
        if (const auto entry = cache.find(key); entry != cache.end()) {
            if (entry->second.declaration_identity != std::type_index{declaration_identity} ||
                entry->second.name != name) {
                throw std::logic_error{"conflicting hierarchical scalar declaration: " + std::string{name}};
            }
            return *entry->second.type;
        }

        auto type = std::unique_ptr<ResolvedHierarchicalScalarType>{new ResolvedHierarchicalScalarType{}};
        auto *result = type.get();
        auto &associations = hierarchical_schema_associations();
        cache.try_emplace(key, HierarchicalTypeEntry{result, std::type_index{declaration_identity}, std::string{name}});
        auto rollback_entry = util::scope_exit{[&]() noexcept { cache.erase(key); }};

        initialize(*result);
        const auto &schema = result->schema();

        if (const auto association = associations.find(&schema); association != associations.end()) {
            cache.at(key).type = association->second;
            rollback_entry.release();
            return *association->second;
        }

        associations.try_emplace(&schema, result);
        auto rollback_association = util::scope_exit{[&]() noexcept { associations.erase(&schema); }};

        TypeRegistry::instance().register_owned(std::move(type));
        rollback_entry.release();
        rollback_association.release();
        SemanticTypeRegistration::current()->add_hierarchical_type(*result);
        return *result;
    };

    if (SemanticTypeRegistration::current() != nullptr) {
        return find_or_construct();
    }

    auto registration = SemanticTypeRegistration{};
    const auto &result = find_or_construct();
    registration.complete();
    return result;
}

const ResolvedHierarchicalScalarType &canonical_hierarchical_scalar_type(const Schema &schema) {
    auto &associations = hierarchical_schema_associations();
    if (const auto found = associations.find(&schema); found != associations.end()) {
        return *found->second;
    }
    if ((!schema.is_finalized() && SemanticTypeRegistration::current() == nullptr) ||
        (schema.is_finalized() && (!schema.is_resolved() || std::ranges::any_of(schema.fields(), [](const auto &field) {
             return type_cast<ScalarType>(field.type) == nullptr;
         })))) {
        throw std::invalid_argument{"a hierarchical scalar schema requires resolved scalar fields"};
    }

    const auto find_or_construct = [&]() -> const ResolvedHierarchicalScalarType & {
        if (const auto found = associations.find(&schema); found != associations.end()) {
            return *found->second;
        }

        auto type_owner = std::unique_ptr<ResolvedHierarchicalScalarType>{new ResolvedHierarchicalScalarType{}};
        auto *type = type_owner.get();
        TypeRegistry::instance().register_owned(std::move(type_owner));

        const ResolvedHierarchicalScalarType *base = nullptr;
        if (schema.base() != nullptr) {
            base = &canonical_hierarchical_scalar_type(*schema.base());
        }
        type->set_base(base);
        type->initialize(schema);
        associations.emplace(&schema, type);
        SemanticTypeRegistration::current()->add_hierarchical_type(*type);
        return *type;
    };

    if (SemanticTypeRegistration::current() != nullptr) {
        return find_or_construct();
    }

    auto registration = SemanticTypeRegistration{};
    const auto &result = find_or_construct();
    registration.complete();
    return result;
}

} // namespace details

const ResolvedHierarchicalScalarType &hierarchical_scalar_type(const Schema &schema) {
    return details::canonical_hierarchical_scalar_type(schema);
}

const HierarchicalScalarType &hierarchical_scalar_type(const SchemaType &schema) {
    if (const auto *resolved_schema = dynamic_cast<const Schema *>(&schema); resolved_schema != nullptr &&
        resolved_schema->is_resolved()) {
        return hierarchical_scalar_type(*resolved_schema);
    }

    return TypeRegistry::instance().get_or_create<GenericHierarchicalScalarType, std::hash<const SchemaType *>>(
        &schema, [&] { return std::make_unique<GenericHierarchicalScalarType>(schema); });
}

void ResolvedHierarchicalScalarType::finalize_base() {
    const auto *base_schema = schema_->base();
    base_ = base_schema == nullptr ? nullptr : &hierarchical_scalar_type(*base_schema);
}

} // namespace hg
