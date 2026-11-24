#include <hg/type/type_registry.hpp>

#include <hg/scalar/bundle/scalar_type.hpp>
#include <hg/type/schema.hpp>
#include <hg/util/scope_exit.hpp>

#include <algorithm>
#include <cstddef>
#include <new>
#include <utility>

namespace hg {

TypeRegistry &TypeRegistry::instance() noexcept {
    alignas(TypeRegistry) static std::byte storage[sizeof(TypeRegistry)];
    static auto *registry = ::new (static_cast<void *>(storage)) TypeRegistry{};
    return *registry;
}

void TypeRegistry::register_static_type(const Type &type) noexcept {
    type.registry_entry().link(instance().static_entries_);
}

void TypeRegistry::register_static_type(const Type &type, const std::type_info &declaration,
                                        const std::type_info &descriptor) {
    if (!type.registry_entry().link(static_entries_, declaration, descriptor)) {
        throw std::invalid_argument{"a static declaration factory returned a registered type"};
    }
}

const Type *TypeRegistry::find_static_type(const std::type_info &declaration,
                                          const std::type_info &descriptor) const noexcept {
    for (auto *entry = static_entries_; entry != nullptr; entry = entry->next()) {
        if (entry->matches(declaration, descriptor)) {
            return &entry->object();
        }
    }
    return nullptr;
}

void TypeRegistry::register_owned_type(std::unique_ptr<Type> type) {
    owned_types_.push_back(std::move(type));
}

bool TypeRegistry::contains(const Type &type) const {
    for (auto *entry = static_entries_; entry != nullptr; entry = entry->next()) {
        if (&entry->object() == &type) {
            return true;
        }
    }

    return std::ranges::any_of(owned_types_, [&](const auto &candidate) { return candidate.get() == &type; });
}

void TypeRegistry::invalidate_qualified_name_caches() noexcept {
    for (auto *entry = static_entries_; entry != nullptr; entry = entry->next()) {
        entry->object().invalidate_qualified_name_cache();
    }
    for (const auto &type : owned_types_) {
        type->invalidate_qualified_name_cache();
    }
}

const ResolvedHierarchicalScalarType *TypeRegistry::find_scalar_schema(util::symbol qualified_name) const noexcept {
    if (!qualified_name.has_value()) {
        return nullptr;
    }
    const auto found = scalar_schemas_.find(qualified_name);
    return found == scalar_schemas_.end() ? nullptr : found->second;
}

void TypeRegistry::register_scalar_schema(const ResolvedHierarchicalScalarType &type) {
    const auto &schema = type.schema();
    if (schema.is_local_cpp_type()) {
        return;
    }
    const auto name = schema.qualified_name();
    const auto [schema_entry, schema_inserted] = scalar_schemas_by_schema_.try_emplace(&schema, &type);
    if (!schema_inserted && schema_entry->second != &type) {
        throw std::logic_error{"a schema already has a different hierarchical scalar type"};
    }
    auto rollback = util::scope_exit{[&]() noexcept {
        if (schema_inserted) {
            scalar_schemas_by_schema_.erase(&schema);
        }
    }};

    if (name.has_value()) {
        const auto [entry, inserted] = scalar_schemas_.try_emplace(name, &type);
        if (!inserted && entry->second != &type) {
            throw std::invalid_argument{"a scalar schema qualified name is already registered"};
        }
    }
    rollback.release();
}

void TypeRegistry::bind_scalar_schema_name(const Schema &schema, util::symbol qualified_name) {
    if (!qualified_name.has_value()) {
        return;
    }
    const auto type = scalar_schemas_by_schema_.find(&schema);
    if (type == scalar_schemas_by_schema_.end()) {
        return;
    }

    const auto [entry, inserted] = scalar_schemas_.try_emplace(qualified_name, type->second);
    if (!inserted && entry->second != type->second) {
        throw std::invalid_argument{"a scalar schema qualified name is already registered"};
    }
}

} // namespace hg
